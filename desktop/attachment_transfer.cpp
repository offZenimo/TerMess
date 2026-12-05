#include "attachment_transfer.hpp"

#include "protocol.hpp"
#include "server_connection.hpp"

#include <QFileInfo>
#include <QRegularExpression>

#include <utility>

namespace {

constexpr qsizetype receivedByteLimit = 20 * 1024 * 1024;
constexpr qsizetype receivedFileLimit = 32;
constexpr qint64 receiveTimeout = 35000;

QString safeFileName(const QByteArray& encoded) {
    auto name = QString::fromUtf8(encoded);
    static const QRegularExpression forbidden(QStringLiteral(R"([<>:"/\\|?*\p{Cc}\p{Cf}])"));
    name.replace(forbidden, QStringLiteral("_"));
    name = name.trimmed();
    while (name.endsWith(QLatin1Char('.'))) {
        name.chop(1);
    }
    static const QRegularExpression reserved(QStringLiteral(R"(^(?:CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:\.|$))"),
        QRegularExpression::CaseInsensitiveOption);
    if (reserved.match(name).hasMatch()) {
        name.prepend(QStringLiteral("_"));
    }
    return name.isEmpty() ? QStringLiteral("attachment") : name;
}

}  // namespace

AttachmentTransfer::AttachmentTransfer(ServerConnection& connection) : connection_(connection) {
    timeout_.setSingleShot(true);
    connect(&timeout_, &QTimer::timeout, this, [this] {
        finishSend(tr("The file transfer timed out."));
        connection_.close();
    });
}

void AttachmentTransfer::sendFile(const QString& path, const QString& chat) {
    if (isSending() || !connection_.supportsFiles() || chat.size() < 2) {
        return;
    }
    const QFileInfo info(path);
    source_.setFileName(path);
    if (!info.isFile() || !source_.open(QIODevice::ReadOnly)) {
        emit problem(tr("Could not open the selected file."));
        return;
    }

    const auto name = info.fileName();
    const auto nameBytes = name.toUtf8();
    const auto size = source_.size();
    if (size < 0 || size > static_cast<qint64>(protocol::maxFileBytes)) {
        source_.close();
        emit problem(tr("Files may be up to 5 MiB."));
        return;
    }
    if (nameBytes.isEmpty() || nameBytes.size() > static_cast<qsizetype>(protocol::maxFileNameBytes)) {
        source_.close();
        emit problem(tr("The file name exceeds 180 UTF-8 bytes."));
        return;
    }

    const auto kind = chat.startsWith(QLatin1Char('#')) ? "ROOM " : "USER ";
    outgoing_ = Outgoing{chat, name, size, size, 0, Step::begin, false, {}};
    emit sendingChanged();
    queue(QByteArray("FILE BEGIN ") + kind + chat.mid(1).toLatin1() + ' ' + QByteArray::number(size) +
          ' ' + nameBytes.toBase64());
}

void AttachmentTransfer::cancelSend() {
    if (outgoing_ && outgoing_->waiting != Step::end && outgoing_->waiting != Step::cancel) {
        outgoing_->cancelRequested = true;
        outgoing_->cancelReason = tr("File transfer cancelled.");
    }
}

void AttachmentTransfer::queue(const QByteArray& command) {
    if (connection_.send(command)) {
        timeout_.start(10000);
    } else if (outgoing_) {
        finishSend(tr("Could not send the file."));
    }
}

void AttachmentTransfer::advanceSend() {
    auto& upload = *outgoing_;
    const auto id = QByteArray::number(upload.id);
    if (!upload.cancelRequested && upload.remaining > 0) {
        const auto count = qMin<qint64>(upload.remaining, protocol::maxFileChunkBytes);
        const auto chunk = source_.read(count);
        if (chunk.size() == count) {
            upload.remaining -= chunk.size();
            upload.waiting = Step::data;
            queue("FILE DATA " + id + ' ' + chunk.toBase64());
            return;
        }
        upload.cancelRequested = true;
        upload.cancelReason = tr("Could not read the selected file.");
    }
    if (upload.cancelRequested) {
        upload.waiting = Step::cancel;
        queue("FILE CANCEL " + id);
    } else {
        upload.waiting = Step::end;
        queue("FILE END " + id);
    }
}

void AttachmentTransfer::processAcknowledgement(const QList<QByteArray>& fields) {
    if (!outgoing_ || fields.size() != 4) {
        return;
    }
    bool valid = false;
    const auto id = fields[3].toULongLong(&valid);
    if (!valid || id == 0) {
        return;
    }
    const auto action = fields[2];
    if (outgoing_->waiting == Step::begin && action == "BEGIN") {
        outgoing_->id = id;
        advanceSend();
    } else if (id == outgoing_->id) {
        if (outgoing_->waiting == Step::data && action == "DATA") {
            advanceSend();
        } else if (outgoing_->waiting == Step::end && action == "END") {
            const auto sentFile = *outgoing_;
            finishSend();
            emit sent(sentFile.chat, sentFile.name, sentFile.size);
        } else if (outgoing_->waiting == Step::cancel && action == "CANCEL") {
            const auto reason = outgoing_->cancelReason;
            finishSend(reason);
        }
    }
}

void AttachmentTransfer::processIncoming(const QList<QByteArray>& fields) {
    if (fields.size() < 3) {
        return;
    }
    bool validId = false;
    const auto id = fields[2].toULongLong(&validId);
    if (!validId || id == 0) {
        return;
    }
    const auto action = fields[1];
    if (action == "START" && fields.size() == 7) {
        incoming_.removeIf([](QHash<quint64, Incoming>::iterator entry) { return entry->deadline.hasExpired(); });
        bool validSize = false;
        const auto size = fields[5].toLongLong(&validSize);
        const auto name = QByteArray::fromBase64Encoding(fields[6], QByteArray::AbortOnBase64DecodingErrors);
        const auto sender = fields[3].toStdString();
        const auto room = fields[4].toStdString();
        if (validSize && size >= 0 && size <= static_cast<qint64>(protocol::maxFileBytes) &&
            name && !name.decoded.isEmpty() && name.decoded.size() <= static_cast<qsizetype>(protocol::maxFileNameBytes) &&
            protocol::isValidName(sender) && (room == "-" || protocol::isValidName(room)) &&
            !incoming_.contains(id) && !received_.contains(id) &&
            incoming_.size() < protocol::maxIncomingFiles) {
            Incoming transfer{QString::fromLatin1(fields[3]),
                room == "-" ? QString{} : QString::fromLatin1(fields[4]), size, {safeFileName(name.decoded), {}},
                QDeadlineTimer(receiveTimeout)};
            incoming_.insert(id, std::move(transfer));
        }
        return;
    }

    const auto found = incoming_.find(id);
    if (found == incoming_.end()) {
        return;
    }
    if (action == "DATA" && fields.size() == 4) {
        const auto chunk = QByteArray::fromBase64Encoding(fields[3], QByteArray::AbortOnBase64DecodingErrors);
        if (chunk && !chunk.decoded.isEmpty() &&
            chunk.decoded.size() <= static_cast<qsizetype>(protocol::maxFileChunkBytes) &&
            chunk.decoded.size() <= found->size - found->file.contents.size()) {
            found->file.contents.append(chunk.decoded);
            found->deadline.setRemainingTime(receiveTimeout);
            return;
        }
    } else if (action == "END" && fields.size() == 3 && found->file.contents.size() == found->size) {
        auto transfer = std::move(*found);
        incoming_.erase(found);
        const auto name = transfer.file.name;
        retainFile(id, std::move(transfer.file));
        emit received(transfer.sender, transfer.room, name, transfer.size, id);
        return;
    }
    incoming_.erase(found);
}

void AttachmentTransfer::retainFile(quint64 id, File file) {
    while (receivedOrder_.size() >= receivedFileLimit || receivedBytes_ + file.contents.size() > receivedByteLimit) {
        receivedBytes_ -= received_.take(receivedOrder_.dequeue()).contents.size();
    }
    receivedBytes_ += file.contents.size();
    receivedOrder_.enqueue(id);
    received_.insert(id, std::move(file));
}

std::optional<AttachmentTransfer::File> AttachmentTransfer::receivedFile(quint64 id) const {
    const auto found = received_.constFind(id);
    if (found == received_.cend()) {
        return {};
    }
    return *found;
}

bool AttachmentTransfer::consume(const QByteArray& response) {
    if (response.startsWith("OK FILE ")) {
        processAcknowledgement(response.split(' '));
    } else if (response.startsWith("FILE ")) {
        processIncoming(response.split(' '));
    } else if (response.startsWith("ERR FILE_")) {
        const auto fields = response.split(' ');
        if (outgoing_ && ((fields.size() == 2 && outgoing_->waiting == Step::begin) ||
            (fields.size() == 3 && outgoing_->id != 0 && fields[2] == QByteArray::number(outgoing_->id)))) {
            finishSend(serverError(fields[1]));
        }
    } else {
        return false;
    }
    return true;
}

void AttachmentTransfer::finishSend(const QString& error) {
    timeout_.stop();
    source_.close();
    outgoing_.reset();
    emit sendingChanged();
    if (!error.isEmpty()) {
        emit problem(error);
    }
}

void AttachmentTransfer::reset() {
    if (outgoing_) {
        finishSend();
    }
    incoming_.clear();
    received_.clear();
    receivedOrder_.clear();
    receivedBytes_ = 0;
}

QString AttachmentTransfer::serverError(const QByteArray& response) const {
    if (response == "FILE_UNSUPPORTED") {
        return tr("The recipient's client does not support attachments.");
    }
    if (response == "FILE_NO_RECIPIENT") {
        return tr("There are no connected recipients for this file.");
    }
    if (response == "FILE_BUSY") {
        return tr("A recipient is busy receiving files. Try again shortly.");
    }
    if (response == "FILE_PEER_LOST") {
        return tr("The file transfer stopped when a participant left.");
    }
    return tr("The server rejected the attachment.");
}
