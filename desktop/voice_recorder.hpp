#pragma once

#include <QByteArray>
#include <QObject>
#include <QTemporaryDir>
#include <QTimer>

class QAudioSource;

class VoiceRecorder final : public QObject {
    Q_OBJECT

public:
    explicit VoiceRecorder(QObject* parent);
    bool active() const { return source_ != nullptr || starting_; }
    bool recording() const { return source_ != nullptr; }
    void start();
    void stop(bool keep);
    void clearFiles();

signals:
    void activeChanged();
    void recorded(const QString& path);
    void problem(const QString& reason);

private:
    QAudioSource* source_ = nullptr;
    QTemporaryDir directory_;
    QTimer limit_;
    QByteArray audio_;
    bool starting_ = false;
};
