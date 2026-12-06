#pragma once

#include <QTcpSocket>
#include <QTimer>

class ServerConnection final : public QObject {
    Q_OBJECT

public:
    explicit ServerConnection(QObject* parent = nullptr);
    ~ServerConnection() override;

    void open(const QHostAddress& address, quint16 port, const QByteArray& nickname,
              const QByteArray& key);
    void close();
    bool send(const QByteArray& command);

signals:
    void signedIn();
    void closed(const QString& reason);
    void response(const QByteArray& line);

private:
    enum class Phase { idle, signingIn, active };

    void receiveLines();
    void stop(const QString& reason);

    QTcpSocket socket_;
    QTimer timeout_;
    QByteArray login_;
    Phase phase_ = Phase::idle;
};
