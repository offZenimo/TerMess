#include "local_room.hpp"
#ifdef TERMESS_EMBEDDED_ROOM
#include "local_room_server.hpp"
#endif

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QRegularExpression>
#include <QRandomGenerator>
#include <QSslCertificate>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTimer>
#include <QUrl>
#include <algorithm>

namespace {

QList<QNetworkAddressEntry> lanAddresses() {
    QList<QNetworkAddressEntry> addresses;
    for (const auto& device : QNetworkInterface::allInterfaces()) {
        const auto flags = device.flags();
        if (!flags.testFlag(QNetworkInterface::IsUp) || !flags.testFlag(QNetworkInterface::IsRunning) ||
            flags.testFlag(QNetworkInterface::IsLoopBack)) continue;
        for (const auto& entry : device.addressEntries()) {
            if (entry.ip().protocol() == QAbstractSocket::IPv4Protocol && entry.prefixLength() > 0) addresses.append(entry);
        }
    }
    return addresses;
}

}  // namespace

QString LocalRoom::Invitation::encode() const {
    return QStringLiteral("termess://%1:%2/local/%3/%4").arg(address.toString()).arg(port)
        .arg(QString::fromLatin1(fingerprint.toHex()), QString::fromLatin1(secret.toHex()));
}

LocalRoom::Invitation LocalRoom::Invitation::decode(const QString& text) {
    const QUrl url(text.trimmed(), QUrl::StrictMode);
    const auto path = url.path();
    static const QRegularExpression hash(QStringLiteral("^/local/[0-9a-f]{64}/[0-9a-f]{48}$"));
    if (!url.isValid() || url.scheme() != QLatin1String("termess") || !url.userInfo().isEmpty() ||
        url.hasQuery() || url.hasFragment() || !hash.match(path).hasMatch() || url.port() <= 0) return {};
    return {QHostAddress(url.host()), static_cast<quint16>(url.port()), QByteArray::fromHex(path.mid(7, 64).toLatin1()), QByteArray::fromHex(path.mid(72).toLatin1())};
}

bool LocalRoom::Invitation::valid() const {
    return port > 0 && fingerprint.size() == 32 && secret.size() == 24 && LocalRoom::isLocalPeer(address);
}

LocalRoom::LocalRoom(QObject* parent) : QObject(parent), timer_(new QTimer(this)) {
    timer_->setSingleShot(true);
    connect(timer_, &QTimer::timeout, this, [this] { fail(tr("The local server did not start in time.")); });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) fail(tr("Could not start the local server helper."));
    });
    connect(&process_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        if (!credentials_) return;
        if (startingServer_ || code != 0 || status != QProcess::NormalExit) {
            fail(startingServer_ ? tr("The local room has closed.") : tr("Could not create the room certificate."));
            return;
        }
        QFile certificate(credentials_->filePath(QStringLiteral("room.pem")));
        if (!certificate.open(QIODevice::ReadOnly)) {
            fail(tr("Could not read the room certificate."));
            return;
        }
        const QSslCertificate ssl(certificate.readAll());
        if (ssl.isNull()) {
            fail(tr("The room certificate is invalid."));
            return;
        }
        invitation_.fingerprint = ssl.digest(QCryptographicHash::Sha256);
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("TERMESS_ROOM_TOKEN"), QString::fromLatin1(invitation_.secret.toHex()));
        environment.insert(QStringLiteral("TERMESS_TLS_CERT"), certificate.fileName());
        environment.insert(QStringLiteral("TERMESS_TLS_KEY"), credentials_->filePath(QStringLiteral("key.pem")));
        process_.setProcessEnvironment(environment);
        startingServer_ = true;
        output_.clear();
        process_.start(serverExecutable(), {QString::number(invitation_.port), invitation_.address.toString()});
    });
    connect(&process_, &QProcess::readyReadStandardError, this, [this] { process_.readAllStandardError(); });
    connect(&process_, &QProcess::readyReadStandardOutput, this, [this] {
        const auto bytes = process_.readAllStandardOutput();
        if (!startingServer_ || ready_) return;
        output_ += bytes;
        if (!output_.contains("Listening on ")) return;
        publish();
    });
    connect(&responder_, &QUdpSocket::readyRead, this, [this] {
        while (responder_.hasPendingDatagrams()) {
            const auto request = responder_.receiveDatagram(128);
            const auto interfaces = lanAddresses();
            const auto reachable = std::any_of(interfaces.cbegin(), interfaces.cend(), [this, &request](const auto& net) {
                return net.ip() == invitation_.address && request.senderAddress().isInSubnet(net.ip(), net.prefixLength());
            });
            if (request.data() != discoveryQuery || !request.senderPort() || !reachable) continue;
            const auto answer = QByteArray(discoveryResponse) + QByteArray::number(invitation_.port) + ' ' +
                nickname_.toLatin1() + ' ' + invitation_.address.toString().toLatin1();
            responder_.writeDatagram(answer, request.senderAddress(), request.senderPort());
        }
    });
}

LocalRoom::~LocalRoom() { stop(); }

void LocalRoom::publish() {
    timer_->stop();
    ready_ = true;
    responder_.bind(QHostAddress::AnyIPv4, discoveryPort, QUdpSocket::DontShareAddress);
    emit started();
}

QList<QHostAddress> LocalRoom::localAddresses() {
    QList<QHostAddress> result;
    for (const auto& entry : lanAddresses()) if (!result.contains(entry.ip())) result.append(entry.ip());
    return result;
}

bool LocalRoom::isLocalPeer(const QHostAddress& address) {
    if (address.protocol() != QAbstractSocket::IPv4Protocol || address.isLoopback() || address.isMulticast() ||
        address == QHostAddress::AnyIPv4 || address == QHostAddress::Broadcast) return false;
    for (const auto& entry : lanAddresses()) {
        if (address != entry.broadcast() && address.isInSubnet(entry.ip(), entry.prefixLength())) return true;
    }
    return false;
}

void LocalRoom::scan(QUdpSocket& socket) {
    for (const auto& entry : lanAddresses()) {
        if (!entry.broadcast().isNull()) socket.writeDatagram(discoveryQuery, entry.broadcast(), discoveryPort);
    }
}

QString LocalRoom::serverExecutable() {
    const auto nextToApp = QCoreApplication::applicationDirPath() + QStringLiteral("/termess-server");
    return QFileInfo(nextToApp).isExecutable() ? nextToApp : QStandardPaths::findExecutable(QStringLiteral("termess-server"));
}

void LocalRoom::host(const QHostAddress& address, const QString& nickname) {
    if (embedded_ || credentials_ || !localAddresses().contains(address)) {
        emit problem(tr("The selected Wi-Fi address is no longer available."));
        return;
    }
    QByteArray secret;
    for (int i = 0; i < 6; ++i) {
        const auto word = QRandomGenerator::system()->generate();
        secret.append(reinterpret_cast<const char*>(&word), sizeof(word));
    }
    nickname_ = nickname;
#ifdef TERMESS_EMBEDDED_ROOM
    embedded_ = new LocalRoomServer(this);
    if (!embedded_->listen(address, secret)) {
        fail(tr("Could not start TLS on the selected network."));
        return;
    }
    invitation_ = {address, embedded_->port(), embedded_->fingerprint(), secret};
    publish();
    return;
#endif
    const auto openssl = QStandardPaths::findExecutable(QStringLiteral("openssl"));
    if (openssl.isEmpty() || serverExecutable().isEmpty()) {
        emit problem(tr("Hosting requires termess-server and OpenSSL on this computer."));
        return;
    }
    QTcpServer freePort;
    if (!freePort.listen(address)) {
        emit problem(tr("Could not open a port on the selected network."));
        return;
    }
    invitation_ = {address, freePort.serverPort(), {}, secret};
    freePort.close();
    credentials_ = std::make_unique<QTemporaryDir>();
    if (!credentials_->isValid()) {
        fail(tr("Could not create a temporary folder for the room."));
        return;
    }
    const auto configPath = credentials_->filePath(QStringLiteral("room.conf"));
    QFile config(configPath);
    const QByteArray configText = "[req]\nprompt=no\ndistinguished_name=subject\nx509_extensions=extensions\n"
        "[subject]\nCN=TerMess Local Room\n[extensions]\nbasicConstraints=critical,CA:FALSE\n"
        "keyUsage=critical,digitalSignature,keyEncipherment\nextendedKeyUsage=serverAuth\nsubjectAltName=IP:" +
        address.toString().toLatin1() + '\n';
    if (!config.open(QIODevice::WriteOnly) || config.write(configText) != configText.size() || !config.flush()) {
        fail(tr("Could not configure the local room certificate."));
        return;
    }
    config.close();
    process_.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
    process_.start(openssl, {QStringLiteral("req"), QStringLiteral("-x509"), QStringLiteral("-nodes"),
        QStringLiteral("-newkey"), QStringLiteral("rsa:2048"), QStringLiteral("-days"), QStringLiteral("1"),
        QStringLiteral("-config"), configPath, QStringLiteral("-keyout"), credentials_->filePath(QStringLiteral("key.pem")),
        QStringLiteral("-out"), credentials_->filePath(QStringLiteral("room.pem"))});
    timer_->start(10000);
}

void LocalRoom::stop() {
    timer_->stop();
    responder_.close();
    ready_ = false;
    startingServer_ = false;
    invitation_ = {};
#ifdef TERMESS_EMBEDDED_ROOM
    delete embedded_;
    embedded_ = nullptr;
#endif
    auto temporary = std::move(credentials_);
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(1500);
    }
}

void LocalRoom::fail(const QString& message) {
    stop();
    emit problem(message);
}
