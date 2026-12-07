#pragma once

#include <QDeadlineTimer>
#include <QFile>
#include <QHash>
#include <QObject>
#include <QQueue>
#include <QTimer>

#include <optional>

class ServerConnection;

class AttachmentTransfer final : public QObject {
    Q_OBJECT

public:
    struct File {
        QString name;
        QByteArray contents;
        QString caption;
    };

    explicit AttachmentTransfer(ServerConnection& connection);

    bool isSending() const { return outgoing_.has_value(); }
    void sendFile(const QString& path, const QString& chat, const QString& caption, quint64 group);
    void forwardFile(quint64 id, const QString& chat);
    void cancelSend();
    bool consume(const QByteArray& response);
    std::optional<File> cachedFile(quint64 id) const;
    void forgetFile(quint64 id);
    void reset();

signals:
    void sendingChanged();
    void sent(const QString& chat, const QString& name, const QString& caption, qint64 size, quint64 id, bool forwarded);
    void received(const QString& sender, const QString& room, const QString& name, const QString& caption,
                  qint64 size, quint64 id);
    void problem(const QString& reason);

private:
    enum class Step { begin, data, end, cancel };
    struct Outgoing {
        QString chat;
        File file;
        qint64 size;
        qint64 remaining;
        quint64 id = 0;
        Step waiting = Step::begin;
        bool cancelRequested = false;
        QString cancelReason;
    };
    struct Incoming {
        QString sender;
        QString room;
        qint64 size;
        File file;
        QDeadlineTimer deadline;
    };

    void queue(const QByteArray& command);
    void beginSend(const QString& chat, File file, qint64 size, quint64 group = 0);
    void advanceSend();
    void processAcknowledgement(const QList<QByteArray>& fields);
    void processIncoming(const QList<QByteArray>& fields);
    void retainFile(quint64 id, File file);
    void finishSend(const QString& error = {});
    QString serverError(const QByteArray& response) const;

    ServerConnection& connection_;
    QFile source_;
    QTimer timeout_;
    std::optional<Outgoing> outgoing_;
    QHash<quint64, Incoming> incoming_;
    QHash<quint64, File> received_;
    QQueue<quint64> receivedOrder_;
    qsizetype receivedBytes_ = 0;
};
