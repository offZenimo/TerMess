#pragma once

#include <QObject>

#include <memory>

class QHostAddress;

class LocalRoomServer final : public QObject {
public:
    explicit LocalRoomServer(QObject* parent);
    ~LocalRoomServer() override;

    bool listen(const QHostAddress& address, const QByteArray& secret);
    quint16 port() const;
    QByteArray fingerprint() const;

private:
    class Session;
    std::unique_ptr<Session> session_;
};
