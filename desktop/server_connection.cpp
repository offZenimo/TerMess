#include "server_connection.hpp"

#include "protocol.hpp"

#include <QHostAddress>
#include <QNetworkProxy>

ServerConnection::ServerConnection(QObject* parent) : QObject(parent) {
    socket_.setProxy(QNetworkProxy::NoProxy);
    socket_.setReadBufferSize(protocol::maxResponseLength + 2);
    timeout_.setSingleShot(true);

    connect(&timeout_, &QTimer::timeout, this, [this] { stop(tr("The server did not respond.")); });
    connect(&socket_, &QTcpSocket::connected, this, [this] {
        if (socket_.write(login_) != login_.size()) {
            stop(tr("Could not send the sign-in request."));
        }
        login_.clear();
    });
    connect(&socket_, &QTcpSocket::readyRead, this, &ServerConnection::receiveLines);
    connect(&socket_, &QTcpSocket::disconnected, this, [this] { stop(tr("Connection closed.")); });
    connect(&socket_, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError error) {
        if (error != QAbstractSocket::RemoteHostClosedError) {
            stop(socket_.errorString());
        }
    });
}

ServerConnection::~ServerConnection() {
    // Cancel callbacks before destroying the session state and socket members.
    socket_.disconnect(this);
    socket_.abort();
}

void ServerConnection::open(const QHostAddress& address, quint16 port, const QByteArray& nickname,
                            const QByteArray& key) {
    if (phase_ != Phase::idle) {
        return;
    }
    if (!protocol::isValidName(nickname.toStdString()) ||
        (!key.isEmpty() && (address != QHostAddress::LocalHost ||
                           !protocol::isValidDeviceKey(key.toStdString())))) {
        emit closed(tr("Invalid nickname or device key. Account sign-in requires 127.0.0.1."));
        return;
    }
    login_ = key.isEmpty() ? "NAME " + nickname + '\n' : "AUTH " + nickname + ' ' + key + '\n';
    phase_ = Phase::signingIn;
    timeout_.start(5000);
    socket_.connectToHost(address, port);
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
            emit response(line);
        } else if (line == "OK NAME") {
            phase_ = Phase::active;
            timeout_.stop();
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

void ServerConnection::stop(const QString& reason) {
    if (phase_ == Phase::idle) {
        return;
    }
    phase_ = Phase::idle;
    timeout_.stop();
    login_.clear();
    socket_.abort();
    emit closed(reason);
}
