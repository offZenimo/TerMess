#pragma once

#include <QSslSocket>
#include <QTimer>

class ServerConnection final : public QObject {
    Q_OBJECT

public:
    enum class Mode { offline, connecting, loopback, lan, network };
    Q_ENUM(Mode)

    explicit ServerConnection(QObject* parent = nullptr);
    ~ServerConnection() override;

    void open(const QHostAddress& address, quint16 port, const QByteArray& nickname,
              const QByteArray& key, const QByteArray& certificatePin = {},
              const QByteArray& roomSecret = {});
    void close();
    bool send(const QByteArray& command);
    Mode mode() const { return mode_; }
    bool supportsFiles() const { return supportsFiles_; }
    bool supportsExtendedFiles() const { return supportsExtendedFiles_; }
    bool supportsChatActions() const { return supportsChatActions_; }
    bool supportsExtendedChatActions() const { return supportsExtendedChatActions_; }
    bool supportsFileBatches() const { return supportsFileBatches_; }
    bool supportsRoomActions() const { return supportsRoomActions_; }

signals:
    void signedIn();
    void modeChanged(Mode mode);
    void fileSupportChanged();
    void closed(const QString& reason);
    void response(const QByteArray& line);

private:
    enum class Phase { idle, signingIn, active };
    enum class Capability { none, files, chatActions, extendedActions, extendedFiles, roomActions, fileBatches };

    void receiveLines();
    void setMode(Mode mode);
    bool handleCapability(const QByteArray& line);
    void stop(const QString& reason);

    QSslSocket socket_;
    bool requireTls_ = false;
    void sendLogin();
    QTimer timeout_;
    QByteArray login_;
    QByteArray certificatePin_;
    Phase phase_ = Phase::idle;
    Mode mode_ = Mode::offline;
    Capability awaitingCapability_ = Capability::none;
    bool supportsFiles_ = false;
    bool supportsExtendedFiles_ = false;
    bool supportsChatActions_ = false;
    bool supportsExtendedChatActions_ = false;
    bool supportsRoomActions_ = false;
    bool supportsFileBatches_ = false;
};
