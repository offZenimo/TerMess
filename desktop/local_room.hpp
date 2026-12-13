#pragma once

#include <QHostAddress>
#include <QObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QUdpSocket>

#include <memory>

class QTimer;
class LocalRoomServer;

class LocalRoom final : public QObject {
    Q_OBJECT

public:
    struct Invitation {
        QHostAddress address;
        quint16 port = 0;
        QByteArray fingerprint;
        QByteArray secret;

        QString encode() const;
        static Invitation decode(const QString& text);
        bool valid() const;
    };

    explicit LocalRoom(QObject* parent);
    ~LocalRoom() override;
    static QList<QHostAddress> localAddresses();
    static void scan(QUdpSocket& socket);
    static bool isLocalPeer(const QHostAddress& address);
    static QString serverExecutable();
    void host(const QHostAddress& address, const QString& nickname);
    void stop();
    bool isHosting() const { return ready_; }
    const Invitation& invitation() const { return invitation_; }

    static constexpr int discoveryPort = 47321;
    static constexpr auto discoveryQuery = "TERMESS_ROOM_QUERY_1";
    static constexpr auto discoveryResponse = "TERMESS_ROOM_1 ";

signals:
    void started();
    void problem(const QString& message);

private:
    void fail(const QString& message);
    void publish();
    LocalRoomServer* embedded_ = nullptr;
    QProcess process_;
    QUdpSocket responder_;
    QTimer* timer_;
    std::unique_ptr<QTemporaryDir> credentials_;
    Invitation invitation_;
    QString nickname_;
    QByteArray output_;
    bool startingServer_ = false;
    bool ready_ = false;
};
