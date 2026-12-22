#include "server_connection.hpp"

#include "protocol.hpp"

#include <QCryptographicHash>
#include <QFile>
#include <QSslConfiguration>
#include <QHostAddress>
#include <QNetworkInterface>
#include <QNetworkProxy>

namespace {

ServerConnection::Mode tcpMode(const QHostAddress& source, const QHostAddress& peer) {
    using Mode = ServerConnection::Mode;
    if (peer.isLoopback() || peer == source) {
        return Mode::loopback;
    }
    for (const auto& interface : QNetworkInterface::allInterfaces()) {
        for (const auto& entry : interface.addressEntries()) {
            const int prefix = entry.prefixLength();
            if (entry.ip() == source && prefix > 0 && peer.isInSubnet(source, prefix)) {
                return Mode::lan;
            }
        }
    }
    return Mode::network;
}

}  // namespace

ServerConnection::ServerConnection(QObject* parent) : QObject(parent) {
    socket_.setProxy(QNetworkProxy::NoProxy);
    socket_.setReadBufferSize(protocol::maxResponseLength + 2);
    timeout_.setSingleShot(true);

    connect(&timeout_, &QTimer::timeout, this, [this] { stop(tr("The server did not respond.")); });
    connect(&socket_, &QTcpSocket::connected, this, [this] {
        if (!requireTls_) sendLogin();
    });
    connect(&socket_, &QSslSocket::sslErrors, this, [this](const QList<QSslError>& errors) {
        if (certificatePin_.isEmpty() ||
            socket_.peerCertificate().digest(QCryptographicHash::Sha256) != certificatePin_) return;
        for (const auto& error : errors) {
            if (error.error() != QSslError::SelfSignedCertificate &&
                error.error() != QSslError::CertificateUntrusted &&
                error.error() != QSslError::UnableToGetIssuerCertificate &&
                error.error() != QSslError::UnableToGetLocalIssuerCertificate &&
                error.error() != QSslError::SelfSignedCertificateInChain &&
                error.error() != QSslError::UnableToVerifyFirstCertificate) return;
        }
        socket_.ignoreSslErrors(errors);
    });
    connect(&socket_, &QSslSocket::encrypted, this, [this] {
        if (!certificatePin_.isEmpty() &&
            socket_.peerCertificate().digest(QCryptographicHash::Sha256) != certificatePin_) {
            stop(tr("The local server certificate does not match the invitation."));
            return;
        }
        sendLogin();
    });
    connect(&socket_, &QTcpSocket::readyRead, this, &ServerConnection::receiveLines);
    connect(&socket_, &QTcpSocket::disconnected, this, [this] { stop(tr("Connection closed.")); });
    connect(&socket_, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError error) {
        if (error != QAbstractSocket::RemoteHostClosedError) {
            stop(error == QAbstractSocket::SslHandshakeFailedError && !certificatePin_.isEmpty()
                ? tr("Could not verify the local room invitation or establish TLS.") : socket_.errorString());
        }
    });
}

void ServerConnection::sendLogin() {
    if (phase_ != Phase::signingIn || (requireTls_ && !socket_.isEncrypted())) return;
    if (socket_.write(login_) != login_.size()) stop(tr("Could not send the sign-in request."));
    login_.clear();
}

ServerConnection::~ServerConnection() {
    // Cancel callbacks before destroying the session state and socket members.
    socket_.disconnect(this);
    socket_.abort();
}

void ServerConnection::open(const QHostAddress& address, quint16 port, const QByteArray& nickname,
                            const QByteArray& key, const QByteArray& certificatePin, const QByteArray& roomSecret) {
    if (phase_ != Phase::idle) {
        return;
    }
    if (!protocol::isValidName(nickname.toStdString()) ||
        (!key.isEmpty() && (address != QHostAddress::LocalHost ||
                           !protocol::isValidDeviceKey(key.toStdString())))) {
        emit closed(tr("Invalid nickname or device key. Account sign-in requires 127.0.0.1."));
        return;
    }
    if ((!certificatePin.isEmpty() || !roomSecret.isEmpty()) &&
        (certificatePin.size() != 32 || roomSecret.size() != 24 || !key.isEmpty())) {
        emit closed(tr("Invalid local room invitation."));
        return;
    }
    certificatePin_ = certificatePin;
    socket_.ignoreSslErrors(QList<QSslError>{});
    login_ = key.isEmpty() ? "NAME " + nickname + '\n' : "AUTH " + nickname + ' ' + key + '\n';
    if (!roomSecret.isEmpty()) login_ = "INVITE " + roomSecret.toHex() + ' ' + nickname + '\n';
    phase_ = Phase::signingIn;
    setMode(Mode::connecting);
    timeout_.start(5000);
    requireTls_ = !certificatePin_.isEmpty() || address != QHostAddress::LocalHost || qEnvironmentVariableIsSet("TERMESS_TLS_CA");
    if (!requireTls_) {
        socket_.connectToHost(address, port);
        return;
    }
    auto config = QSslConfiguration::defaultConfiguration();
    config.setProtocol(QSsl::TlsV1_2OrLater);
    config.setPeerVerifyMode(QSslSocket::VerifyPeer);
    if (certificatePin_.isEmpty() && qEnvironmentVariableIsSet("TERMESS_TLS_CA")) {
        QFile file(qEnvironmentVariable("TERMESS_TLS_CA"));
        if (!file.open(QIODevice::ReadOnly)) {
            stop(tr("Cannot open the trusted TLS certificate file."));
            return;
        }
        const auto certificates = QSslCertificate::fromData(file.readAll(), QSsl::Pem);
        if (certificates.isEmpty()) {
            stop(tr("No trusted TLS certificates in the configured file."));
            return;
        }
        config.setCaCertificates(certificates);
    }
    socket_.setSslConfiguration(config);
    socket_.connectToHostEncrypted(address.toString(), port);
}

void ServerConnection::close() {
    stop(tr("Disconnected."));
}

bool ServerConnection::send(const QByteArray& command) {
    if (phase_ != Phase::active || command.isEmpty() ||
        command.size() > static_cast<qsizetype>(protocol::maxLineLength) ||
        command.contains('\r') || command.contains('\n')) {
        return false;
    }
    const auto frame = command + '\n';
    if (socket_.write(frame) != frame.size()) {
        stop(tr("Could not send the command."));
        return false;
    }
    return true;
}

void ServerConnection::receiveLines() {
    while (phase_ != Phase::idle && socket_.canReadLine()) {
        auto line = socket_.readLine();
        line.chop(line.endsWith("\r\n") ? 2 : 1);
        if (line.size() > static_cast<qsizetype>(protocol::maxResponseLength)) {
            stop(tr("The server response exceeded the protocol limit."));
            return;
        }

        if (phase_ == Phase::active) {
            if (!handleCapability(line)) {
                emit response(line);
            }
        } else if (line == "OK NAME") {
            phase_ = Phase::active;
            timeout_.stop();
            awaitingCapability_ = Capability::files;
            if (!send("CAPS FILES") || !send("CAPS CHAT_ACTIONS") || !send("CAPS CHAT_ACTIONS2") ||
                !send("CAPS FILES2") || !send("CAPS CHAT_ACTIONS3") || !send("CAPS FILE_BATCH")) {
                return;
            }
            setMode(tcpMode(socket_.localAddress(), socket_.peerAddress()));
            emit signedIn();
        } else {
            const QString reason = line.startsWith("ERR ")
                ? tr("Sign-in rejected (%1).").arg(QString::fromLatin1(line.mid(4)))
                : tr("Unexpected sign-in response.");
            stop(reason);
        }
    }

    if (socket_.bytesAvailable() > static_cast<qint64>(protocol::maxResponseLength + 1)) {
        stop(tr("The server response exceeded the protocol limit."));
    }
}

bool ServerConnection::handleCapability(const QByteArray& line) {
    const bool unsupported = line == "ERR UNKNOWN_COMMAND";
    if (awaitingCapability_ == Capability::files && (unsupported || line == "OK CAPS FILES")) {
        supportsFiles_ = !unsupported;
        awaitingCapability_ = Capability::chatActions;
        emit fileSupportChanged();
        return true;
    }
    if (awaitingCapability_ == Capability::chatActions && (unsupported || line == "OK CAPS CHAT_ACTIONS")) {
        supportsChatActions_ = !unsupported;
        awaitingCapability_ = Capability::extendedActions;
        return true;
    }
    if (awaitingCapability_ == Capability::extendedActions && (unsupported || line == "OK CAPS CHAT_ACTIONS2")) {
        supportsExtendedChatActions_ = !unsupported;
        awaitingCapability_ = Capability::extendedFiles;
        return true;
    }
    if (awaitingCapability_ == Capability::extendedFiles && (unsupported || line == "OK CAPS FILES2")) {
        supportsExtendedFiles_ = !unsupported;
        if (supportsExtendedFiles_) {
            supportsFiles_ = true;
            emit fileSupportChanged();
        }
        awaitingCapability_ = Capability::roomActions;
        return true;
    }
    if (awaitingCapability_ == Capability::roomActions && (unsupported || line == "OK CAPS CHAT_ACTIONS3")) {
        supportsRoomActions_ = !unsupported;
        awaitingCapability_ = Capability::fileBatches;
        emit fileSupportChanged();
        return true;
    }
    if (awaitingCapability_ == Capability::fileBatches && (unsupported || line == "OK CAPS FILE_BATCH")) {
        supportsFileBatches_ = !unsupported;
        awaitingCapability_ = Capability::none;
        return true;
    }
    return false;
}

void ServerConnection::setMode(Mode mode) {
    if (mode_ != mode) {
        mode_ = mode;
        emit modeChanged(mode_);
    }
}

void ServerConnection::stop(const QString& reason) {
    if (phase_ == Phase::idle) {
        return;
    }
    phase_ = Phase::idle;
    timeout_.stop();
    login_.clear();
    certificatePin_.clear();
    awaitingCapability_ = Capability::none;
    supportsFiles_ = false;
    supportsExtendedFiles_ = false;
    supportsChatActions_ = false;
    supportsExtendedChatActions_ = false;
    supportsRoomActions_ = false;
    supportsFileBatches_ = false;
    socket_.abort();
    setMode(Mode::offline);
    emit closed(reason);
}
