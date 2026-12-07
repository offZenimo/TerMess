#include "chat_window.hpp"

#include "conversation_widgets.hpp"
#include "protocol.hpp"

#include <QBuffer>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QImageReader>
#include <QLineEdit>
#include <QNetworkReply>
#include <QPushButton>
#include <algorithm>
#include <utility>

namespace {

QUrl avatarUrl(const QString& value) {
    const QUrl url(value, QUrl::StrictMode);
    return url.isValid() && url.scheme() == QStringLiteral("https") &&
        !url.host().isEmpty() && url.userInfo().isEmpty() ? url : QUrl{};
}

bool validProfileText(const QByteArray& text, int limit) {
    return text.size() <= limit && std::none_of(text.cbegin(), text.cend(),
        [](unsigned char ch) { return ch < 32 || ch == 127; });
}

QByteArray preparePhoto(const QString& path) {
    if (QFileInfo(path).size() > 12 * 1024 * 1024) return {};
    QImageReader reader(path);
    const auto size = reader.size();
    if (!size.isValid() || qint64(size.width()) * size.height() > 24000000) return {};
    reader.setAutoTransform(true);
    reader.setScaledSize(size.scaled(256, 256, Qt::KeepAspectRatio));
    const auto decoded = reader.read();
    const auto side = qMin(decoded.width(), decoded.height());
    if (side == 0) return {};
    const auto square = decoded.copy((decoded.width() - side) / 2, (decoded.height() - side) / 2, side, side)
        .scaled(144, 144, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    for (auto quality : {84, 70, 52}) {
        QByteArray jpeg;
        QBuffer output(&jpeg);
        if (!output.open(QIODevice::WriteOnly) || !square.save(&output, "JPEG", quality)) return {};
        auto encoded = jpeg.toBase64();
        if (encoded.size() <= qsizetype(protocol::maxAvatarBase64Bytes)) return encoded;
    }
    return {};
}

QPixmap decodePhoto(const QByteArray& encoded) {
    auto bytes = QByteArray::fromBase64(encoded, QByteArray::AbortOnBase64DecodingErrors);
    QBuffer source(&bytes);
    source.open(QIODevice::ReadOnly);
    QImageReader reader(&source, "JPEG");
    const auto size = reader.size();
    if (!size.isValid() || size.width() > 256 || size.height() > 256) return {};
    return QPixmap::fromImage(reader.read());
}

}  // namespace

QString ChatWindow::displayName(const QString& nickname) const {
    const auto profile = profiles_.constFind(nickname);
    return profile == profiles_.cend() || profile->name.isEmpty() ? nickname : profile->name;
}

QPixmap ChatWindow::avatarPhoto(const QString& nickname) const {
    const auto profile = profiles_.constFind(nickname);
    return profile == profiles_.cend() ? QPixmap{} : profile->photo;
}

void ChatWindow::showProfile(const QString& nickname) {
    if (!signedIn_) return;
    if (account_ && pending_.command == Command::none && requestProfile(nickname, QStringLiteral("open"))) return;
    openProfileEditor(nickname);
}

bool ChatWindow::requestProfile(const QString& nickname, const QString& action) {
    if (pending_.command != Command::none) return false;
    profileImage_.clear();
    profileFields_.clear();
    const auto command = extendedProfile_ ? "PROFILE2 " : "PROFILE ";
    return request(command + nickname.toLatin1(), {Command::profileRead, nickname, action, extendedProfile_ ? 1 : 0});
}

void ChatWindow::openProfileEditor(const QString& nickname) {
    const bool own = nickname == self_;
    const bool editable = own && account_ && profiles_.contains(nickname);
    const auto profile = profiles_.value(nickname);
    QDialog dialog(this);
    dialog.setWindowTitle(own ? tr("My profile") : tr("Profile"));
    dialog.setObjectName(QStringLiteral("profileEditor"));
    auto* layout = new QFormLayout(&dialog);
    auto* picture = new QLabel;
    picture->setPixmap(conversationAvatar(displayName(nickname), 72, devicePixelRatioF(), profile.photo));
    layout->addRow(picture);
    auto* username = new QLineEdit(QStringLiteral("@") + nickname);
    username->setReadOnly(true);
    layout->addRow(tr("Username"), username);
    auto* name = new QLineEdit(profile.name);
    name->setObjectName(QStringLiteral("profileDisplayName"));
    name->setReadOnly(!editable);
    name->setMaxLength(64);
    layout->addRow(tr("Display name"), name);
    auto* bio = new QLineEdit(profile.bio);
    bio->setObjectName(QStringLiteral("profileBio"));
    bio->setReadOnly(!editable);
    bio->setMaxLength(240);
    layout->addRow(tr("Bio"), bio);
    auto* avatar = new QLineEdit(profile.avatar.toString());
    avatar->setObjectName(QStringLiteral("profileAvatarUrl"));
    avatar->setReadOnly(!editable);
    avatar->setMaxLength(240);
    avatar->setPlaceholderText(QStringLiteral("https://"));
    layout->addRow(tr("Avatar URL"), avatar);
    auto* notice = new QLabel;
    notice->setWordWrap(true);
    notice->setTextFormat(Qt::PlainText);
    if (!editable && own)
        notice->setText(account_ ? tr("Profile data is unavailable.") : tr("Sign in with a device key to edit your profile."));
    QByteArray localPhoto = profile.image;
    if (editable && extendedProfile_) {
        auto* tools = new QHBoxLayout;
        auto* browse = new QPushButton(tr("Choose image…"));
        browse->setObjectName(QStringLiteral("profileChooseImage"));
        auto* remove = new QPushButton(tr("Remove avatar"));
        tools->addWidget(browse);
        tools->addWidget(remove);
        layout->addRow(tools);
        connect(browse, &QPushButton::clicked, &dialog, [&, this] {
            const auto file = QFileDialog::getOpenFileName(&dialog, tr("Choose image"), {},
                tr("Images (*.jpg *.jpeg *.png *.webp *.bmp)"));
            if (file.isEmpty()) return;
            auto data = preparePhoto(file);
            const auto preview = decodePhoto(data);
            if (preview.isNull()) {
                notice->setText(tr("Could not read the image. Choose a smaller JPEG, PNG, WebP or BMP file."));
                return;
            }
            localPhoto = std::move(data);
            picture->setPixmap(conversationAvatar(displayName(nickname), 72, devicePixelRatioF(), preview));
            avatar->clear();
            notice->clear();
        });
        connect(remove, &QPushButton::clicked, &dialog, [&, this] {
            localPhoto.clear();
            avatar->clear();
            picture->setPixmap(conversationAvatar(displayName(nickname), 72, devicePixelRatioF()));
        });
        connect(avatar, &QLineEdit::textEdited, &dialog, [&, this](const QString& text) {
            if (text.isEmpty() || localPhoto.isEmpty()) return;
            localPhoto.clear();
            picture->setPixmap(conversationAvatar(displayName(nickname), 72, devicePixelRatioF()));
        });
    }
    layout->addRow(notice);
    auto* buttons = new QDialogButtonBox(editable ? QDialogButtonBox::Save | QDialogButtonBox::Cancel
                                                 : QDialogButtonBox::Close);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&, this] {
        const auto display = name->text().trimmed().toUtf8();
        const auto description = bio->text().trimmed().toUtf8();
        const auto url = avatar->text().trimmed();
        const auto photo = avatarUrl(url).toEncoded();
        if (!validProfileText(display, 64) || !validProfileText(description, 240) || photo.size() > 240 ||
            (!url.isEmpty() && photo.isEmpty())) {
            notice->setText(tr("Use an HTTPS avatar URL and shorten the name, bio, or link."));
            return;
        }
        if (!signedIn_ || pending_.command != Command::none) {
            notice->setText(tr("Wait for the current request and try again."));
            return;
        }
        if (display != profile.name.toUtf8()) profileUpdates_.append("SETPROFILE display " + display);
        if (description != profile.bio.toUtf8()) profileUpdates_.append("SETPROFILE bio " + description);
        if (!localPhoto.isEmpty() && localPhoto != profile.image) {
            profileUpdates_.append("SETPROFILE_IMAGE BEGIN");
            for (qsizetype offset = 0; offset < localPhoto.size(); offset += protocol::avatarChunkBytes)
                profileUpdates_.append("SETPROFILE_IMAGE CHUNK " + localPhoto.mid(offset, protocol::avatarChunkBytes));
            profileUpdates_.append("SETPROFILE_IMAGE END");
        } else if (photo != profile.avatar.toEncoded() || (localPhoto.isEmpty() && !profile.image.isEmpty())) {
            profileUpdates_.append("SETPROFILE avatar " + photo);
        }
        if (!profileUpdates_.isEmpty() && !sendProfileUpdate()) {
            profileUpdates_.clear();
            notice->setText(tr("Could not save your profile."));
            return;
        }
        dialog.accept();
    });
    dialog.resize(475, dialog.sizeHint().height());
    dialog.exec();
}

bool ChatWindow::sendProfileUpdate() {
    if (profileUpdates_.isEmpty()) return false;
    return request(profileUpdates_.takeFirst(), {Command::profileSave, self_});
}

void ChatWindow::receiveProfile(const QByteArray& fields) {
    const auto parts = fields.split('\t');
    if (parts.size() != 4 || QString::fromLatin1(parts.first()) != pending_.chat) {
        finishRequest(tr("Profile data is unavailable."));
        return;
    }
    const auto nickname = pending_.chat;
    const auto action = pending_.body;
    auto& profile = profiles_[nickname];
    profile.name = QString::fromUtf8(parts.at(1));
    profile.bio = QString::fromUtf8(parts.at(2));
    const auto url = avatarUrl(QString::fromUtf8(parts.at(3)));
    if (url != profile.avatar || profileImage_ != profile.image) {
        profile.avatar = url;
        profile.image = std::exchange(profileImage_, {});
        profile.photo = profile.image.isEmpty() ? QPixmap{} : decodePhoto(profile.image);
        if (profile.image.isEmpty() && !url.isEmpty()) loadAvatar(nickname);
    }
    updateProfileWidgets();
    finishRequest();
    if (action == QStringLiteral("saved")) feedback_->setText(tr("Profile saved."));
    if (action == QStringLiteral("open"))
        QTimer::singleShot(0, this, [this, nickname] { if (signedIn_) openProfileEditor(nickname); });
}

void ChatWindow::loadAvatar(const QString& nickname) {
    const auto url = profiles_.value(nickname).avatar;
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    request.setTransferTimeout(6000);
    auto* reply = avatarNetwork_.get(request);
    constexpr qint64 limit = 1024 * 1024;
    reply->setReadBufferSize(limit + 1);
    connect(reply, &QNetworkReply::readyRead, reply, [reply] {
        if (reply->bytesAvailable() > limit) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, nickname, url, session = profileSession_] {
        reply->deleteLater();
        if (session != profileSession_ || reply->error() != QNetworkReply::NoError ||
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200 ||
            reply->bytesAvailable() > limit || profiles_.value(nickname).avatar != url) return;
        auto bytes = reply->readAll();
        QBuffer source(&bytes);
        source.open(QIODevice::ReadOnly);
        QImageReader reader(&source);
        const auto size = reader.size();
        if (!size.isValid() || size.width() > 4096 || size.height() > 4096) return;
        reader.setAutoTransform(true);
        reader.setScaledSize(size.scaled(192, 192, Qt::KeepAspectRatio));
        const auto image = reader.read();
        if (image.isNull()) return;
        profiles_[nickname].photo = QPixmap::fromImage(image);
        updateProfileWidgets();
    });
}

void ChatWindow::updateOwnProfileLabel() {
    const auto name = displayName(self_);
    const auto width = ownProfile_->width() - ownProfile_->iconSize().width() - 16;
    ownProfile_->setText(ownProfile_->fontMetrics().elidedText(name, Qt::ElideRight, qMax(0, width)));
    ownProfile_->setAccessibleName(tr("My profile") + QStringLiteral(" · ") + name);
    ownProfile_->setToolTip(name);
}

void ChatWindow::updateProfileWidgets() {
    updateOwnProfileLabel();
    ownProfile_->setIcon(QIcon(conversationAvatar(displayName(self_), 40, devicePixelRatioF(), avatarPhoto(self_))));
    for (auto& chat : chats_) updateEntry(chat);
    filterChats();
    refreshControls();
    if (!activeChat_.isEmpty()) renderChat();
}
