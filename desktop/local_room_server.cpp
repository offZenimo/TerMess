#include "local_room_server.hpp"

#include "chat.hpp"
#include "protocol.hpp"

#include <QCryptographicHash>
#include <QHash>
#include <QHostAddress>
#include <QSslCertificate>
#include <QSslKey>
#include <QSslServer>
#include <QTimer>

#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509v3.h>

#include <algorithm>

namespace {

constexpr auto maxClients = 32;
constexpr auto maxSocketBacklog = 128 * 1024;
constexpr auto signingTimeout = 5000;

QByteArray pemBytes(BIO* bio) {
    char* data = nullptr;
    const auto size = BIO_get_mem_data(bio, &data);
    return size > 0 ? QByteArray(data, size) : QByteArray{};
}

QSslConfiguration makeCertificate(const QHostAddress& address) {
    using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
    using Cert = std::unique_ptr<X509, decltype(&X509_free)>;
    using Name = std::unique_ptr<X509_NAME, decltype(&X509_NAME_free)>;
    using Bio = std::unique_ptr<BIO, decltype(&BIO_free)>;
    const Key key(EVP_RSA_gen(2048), EVP_PKEY_free);
    const Cert cert(X509_new(), X509_free);
    const Name name(X509_NAME_new(), X509_NAME_free);
    if (!key || !cert || !name) return {};
    if (X509_set_version(cert.get(), 2) != 1 || ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 1) != 1 ||
        !X509_gmtime_adj(X509_getm_notBefore(cert.get()), -60) || !X509_gmtime_adj(X509_getm_notAfter(cert.get()), 86400) ||
        X509_set_pubkey(cert.get(), key.get()) != 1 ||
        X509_NAME_add_entry_by_txt(name.get(), "CN", MBSTRING_ASC,
            reinterpret_cast<const unsigned char*>("TerMess Local Room"), -1, -1, 0) != 1 ||
        X509_set_subject_name(cert.get(), name.get()) != 1 ||
        X509_set_issuer_name(cert.get(), name.get()) != 1) return {};
    const auto san = "IP:" + address.toString().toLatin1();
    const std::unique_ptr<X509_EXTENSION, decltype(&X509_EXTENSION_free)> ip(
        X509V3_EXT_conf_nid(nullptr, nullptr, NID_subject_alt_name, san.constData()), X509_EXTENSION_free);
    if (!ip || X509_add_ext(cert.get(), ip.get(), -1) != 1 || X509_sign(cert.get(), key.get(), EVP_sha256()) <= 0) return {};
    const Bio keyPem(BIO_new(BIO_s_mem()), BIO_free);
    const Bio certPem(BIO_new(BIO_s_mem()), BIO_free);
    if (!keyPem || !certPem || PEM_write_bio_PrivateKey(keyPem.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1 ||
        PEM_write_bio_X509(certPem.get(), cert.get()) != 1) return {};
    auto config = QSslConfiguration::defaultConfiguration();
    config.setProtocol(QSsl::TlsV1_2OrLater);
    config.setPeerVerifyMode(QSslSocket::VerifyNone);
    config.setLocalCertificate(QSslCertificate(pemBytes(certPem.get())));
    config.setPrivateKey(QSslKey(pemBytes(keyPem.get()), QSsl::Rsa));
    return config;
}

}  // namespace

class LocalRoomServer::Session final : public QObject {
public:
    explicit Session(const QByteArray& secret)
        : token(secret.toHex().toStdString()), chat(clients, nullptr, token) {
        clients.reserve(maxClients);
        listener.setHandshakeTimeout(signingTimeout);
        listener.setMaxPendingConnections(maxClients);
        connect(&listener, &QSslServer::startedEncryptionHandshake, this, [this](QSslSocket* socket) {
            if (listener.findChildren<QSslSocket*>(QString{}, Qt::FindDirectChildrenOnly).size() > maxClients)
                QTimer::singleShot(0, socket, &QSslSocket::abort);
        });
        connect(&listener, &QSslServer::pendingConnectionAvailable, this, [this] {
            while (listener.hasPendingConnections()) {
                auto* socket = qobject_cast<QSslSocket*>(listener.nextPendingConnection());
                if (socket) accept(socket);
            }
        });
        connect(&clock, &QTimer::timeout, this, [this] {
            chat.expireMessages();
            chat.expireFileUploads();
            flush();
        });
        clock.start(1000);
    }

    ~Session() override {
        for (auto* socket : std::as_const(peers)) socket->disconnect(this);
        listener.close();
    }

    QSslServer listener;

private:
    void accept(QSslSocket* socket) {
        if (clients.size() >= maxClients) {
            socket->abort();
            socket->deleteLater();
            return;
        }
        // IDs are local to the protocol core and independent of native socket handles.
        int id = 1;
        while (peers.contains(id)) ++id;
        peers.insert(id, socket);
        clients.emplace_back(id);
        socket->setReadBufferSize(protocol::maxLineLength + 2);
        connect(socket, &QSslSocket::disconnected, this, [this, id, socket] {
            peers.remove(id);
            const auto client = find(id);
            if (client != clients.end()) {
                client->disconnected = true;
                chat.leave(*client);
                clients.erase(client);
            }
            socket->deleteLater();
            QTimer::singleShot(0, this, [this] { flush(); });
        }, Qt::QueuedConnection);
        QTimer::singleShot(signingTimeout, socket, [this, id, socket] {
            const auto client = find(id);
            if (client != clients.end() && client->name.empty()) socket->abort();
        });
        connect(socket, &QSslSocket::readyRead, this, [this, id] { receive(id); });
        receive(id);
    }

    std::vector<Client>::iterator find(int id) {
        return std::find_if(clients.begin(), clients.end(), [id](const Client& client) { return client.fd == id; });
    }

    void receive(int id) {
        const auto client = find(id);
        if (client == clients.end() || client->disconnected || client->closeAfterWrite) return;
        auto* socket = peers.value(id);
        while (!client->disconnected && !client->closeAfterWrite) {
            if (!socket->canReadLine() && socket->bytesAvailable() < qsizetype(protocol::maxLineLength + 2)) break;
            auto wire = socket->readLine(protocol::maxLineLength + 3);
            if (!wire.endsWith('\n') || wire.size() > qsizetype(protocol::maxLineLength + (wire.endsWith("\r\n") ? 2 : 1))) {
                client->queue("ERR LINE_TOO_LONG");
                client->closeAfterWrite = true;
                break;
            }
            wire.chop(wire.endsWith("\r\n") ? 2 : 1);
            chat.handle(*client, std::string_view(wire.constData(), std::size_t(wire.size())));
        }
        flush();
    }

    void flush() {
        QList<QSslSocket*> abort;
        QList<QSslSocket*> close;
        for (auto& client : clients) {
            auto* socket = peers.value(client.fd);
            if (!socket) continue;
            const auto size = static_cast<qint64>(client.output.size());
            if (client.disconnected || socket->bytesToWrite() + socket->encryptedBytesToWrite() + size > maxSocketBacklog ||
                (size && socket->write(client.output.data(), size) != size)) {
                abort.append(socket);
                continue;
            }
            client.output.clear();
            if (client.closeAfterWrite) close.append(socket);
        }
        for (auto* socket : abort) socket->abort();
        for (auto* socket : close) socket->disconnectFromHost();
    }

    const std::string token;
    QHash<int, QSslSocket*> peers;
    std::vector<Client> clients;
    Chat chat;
    QTimer clock;
};

LocalRoomServer::LocalRoomServer(QObject* parent) : QObject(parent) {}
LocalRoomServer::~LocalRoomServer() = default;

bool LocalRoomServer::listen(const QHostAddress& address, const QByteArray& secret) {
    if (session_ || !QSslSocket::supportsSsl()) return false;
    const auto config = makeCertificate(address);
    if (config.localCertificate().isNull() || config.privateKey().isNull()) return false;
    auto session = std::make_unique<Session>(secret);
    session->listener.setSslConfiguration(config);
    if (!session->listener.listen(address, 0)) return false;
    session_ = std::move(session);
    return true;
}

quint16 LocalRoomServer::port() const {
    return session_->listener.serverPort();
}

QByteArray LocalRoomServer::fingerprint() const {
    return session_->listener.sslConfiguration().localCertificate().digest(QCryptographicHash::Sha256);
}
