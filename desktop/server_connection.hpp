#pragma once

#include <QTcpSocket>
#include <QTimer>

class ServerConnection final : public QObject {
    Q_OBJECT

public:
    enum class Mode { offline, connecting, loopback, lan, network };
    Q_ENUM(Mode)

    explicit ServerConnection(QObject* parent = nullptr);
    ~ServerConnection() override;

    void open(const QHostAddress& address, quint16 port, const QByteArray& nickname,
              const QByteArray& key);
    void close();
    bool send(const QByteArray& command);
    Mode mode() const { return mode_; }

signals:
    void signedIn();
    void modeChanged(Mode mode);
    void closed(const QString& reason);
    void response(const QByteArray& line);

private:
    enum class Phase { idle, signingIn, active };

    void receiveLines();
    void setMode(Mode mode);
    void stop(const QString& reason);

    QTcpSocket socket_;
    QTimer timeout_;
    QByteArray login_;
    Phase phase_ = Phase::idle;
    Mode mode_ = Mode::offline;
};
