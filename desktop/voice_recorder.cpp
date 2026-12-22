#include "voice_recorder.hpp"

#include <QAudioDevice>
#include <QAudioSource>
#include <QCoreApplication>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <utility>
#include <QMediaDevices>
#include <QSaveFile>
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
#include <QPermissions>
#endif

VoiceRecorder::VoiceRecorder(QObject* parent) : QObject(parent), directory_(QDir::temp().filePath(QStringLiteral("termess-voice-XXXXXX"))) {
    limit_.setSingleShot(true);
    connect(&limit_, &QTimer::timeout, this, [this] { stop(true); });
}

void VoiceRecorder::start() {
    if (active() || starting_) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const QMicrophonePermission microphone;
    const auto permission = qApp->checkPermission(microphone);
    if (permission == Qt::PermissionStatus::Undetermined) {
        starting_ = true;
        emit activeChanged();
        qApp->requestPermission(microphone, this, [this](const QPermission& result) {
            if (!starting_) return;
            starting_ = false;
            emit activeChanged();
            if (result.status() == Qt::PermissionStatus::Granted) start();
            else emit problem(tr("Allow microphone access in your system settings."));
        });
        return;
    }
    if (permission == Qt::PermissionStatus::Denied) {
        emit problem(tr("Allow microphone access in your system settings."));
        return;
    }
#endif
    const auto device = QMediaDevices::defaultAudioInput();
    if (device.isNull()) {
        emit problem(tr("No microphone was found. Check the system recording device."));
        return;
    }
    const auto preferred = device.preferredFormat();
    auto format = preferred;
    format.setSampleFormat(QAudioFormat::Int16);
    if (!device.isFormatSupported(format)) format = preferred;
    if (!format.isValid() || !device.isFormatSupported(format)) {
        emit problem(tr("A microphone with a supported recording format is required."));
        return;
    }
    if (!directory_.isValid()) {
        emit problem(tr("Could not save the recording."));
        return;
    }
    audio_.clear();
    source_ = new QAudioSource(device, format, this);
    auto* input = source_->start();
    if (!input) {
        stop(false);
        emit problem(tr("The microphone could not be opened."));
        return;
    }
    const auto read = [this, input, limit = qMin<qint64>(4500000, format.bytesForDuration(30000000))] {
        if (!source_) return;
        audio_.append(input->read(limit - audio_.size()));
        if (audio_.size() >= limit) stop(true);
    };
    connect(input, &QIODevice::readyRead, this, read);
    connect(source_, &QAudioSource::stateChanged, this, [this](QAudio::State state) {
        if (source_ && state == QAudio::StoppedState && source_->error() != QAudio::NoError) {
            stop(false);
            emit problem(tr("Recording stopped because the microphone became unavailable."));
        }
    });
    limit_.start(30000);
    emit activeChanged();
    read();
}

void VoiceRecorder::stop(bool keep) {
    const bool awaitingPermission = std::exchange(starting_, false);
    if (!source_) {
        if (awaitingPermission) emit activeChanged();
        return;
    }
    limit_.stop();
    auto* source = source_;
    source_ = nullptr;
    source->stop();
    const auto format = source->format();
    source->deleteLater();
    emit activeChanged();
    const auto data = std::exchange(audio_, {});
    const auto size = data.size() - data.size() % format.bytesPerFrame();
    if (!keep || size == 0) return;

    const auto stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
    const auto path = directory_.filePath(QStringLiteral("voice-%1.wav").arg(stamp));
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly)) {
        QDataStream header(&file);
        header.setByteOrder(QDataStream::LittleEndian);
        const bool floating = format.sampleFormat() == QAudioFormat::Float;
        header.writeRawData("RIFF", 4);
        header << quint32(size + size % 2 + (floating ? 48 : 36));
        header.writeRawData("WAVEfmt ", 8);
        header << quint32(16) << quint16(floating ? 3 : 1) << quint16(format.channelCount())
               << quint32(format.sampleRate()) << quint32(format.sampleRate() * format.bytesPerFrame())
               << quint16(format.bytesPerFrame()) << quint16(format.bytesPerSample() * 8);
        if (floating) {
            header.writeRawData("fact", 4);
            header << quint32(4) << quint32(size / format.bytesPerFrame());
        }
        header.writeRawData("data", 4);
        header << quint32(size);
        if (header.status() == QDataStream::Ok && file.write(data.constData(), size) == size &&
            (size % 2 == 0 || file.putChar('\0')) && file.commit()) {
            emit recorded(path);
            return;
        }
    }
    emit problem(tr("Could not save the recording."));
}

void VoiceRecorder::clearFiles() {
    if (!directory_.isValid()) return;
    QDir directory(directory_.path());
    for (const auto& file : directory.entryList(QDir::Files)) directory.remove(file);
}
