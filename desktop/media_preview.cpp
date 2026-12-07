#include "media_preview.hpp"

#include <QAudioOutput>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGraphicsPixmapItem>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QMediaPlayer>
#include <QMimeDatabase>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QStringConverter>
#include <QTemporaryFile>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QVideoWidget>

#include <limits>
#include <memory>

MediaPreview::MediaPreview(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("mediaPreview"));
    auto* layout = new QVBoxLayout(this);
    auto* header = new QHBoxLayout;
    auto* back = new QPushButton(tr("Back to messages"));
    header->addWidget(back);
    title_ = new QLabel;
    title_->setTextFormat(Qt::PlainText);
    title_->setWordWrap(true);
    header->addWidget(title_, 1);
    layout->addLayout(header);
    connect(back, &QPushButton::clicked, this, &MediaPreview::closed);
    body_ = new QStackedWidget;
    layout->addWidget(body_, 1);
    auto* imagePage = new QWidget;
    auto* imageLayout = new QVBoxLayout(imagePage);
    scene_ = new QGraphicsScene(this);
    image_ = new QGraphicsView(scene_);
    image_->setDragMode(QGraphicsView::ScrollHandDrag);
    image_->setRenderHint(QPainter::SmoothPixmapTransform);
    imageLayout->addWidget(image_, 1);
    auto* imageTools = new QHBoxLayout;
    auto* fit = new QPushButton(tr("Fit to window"));
    imageTools->addWidget(fit);
    zoom_ = new QSlider(Qt::Horizontal);
    zoom_->setObjectName(QStringLiteral("imageZoom"));
    zoom_->setAccessibleName(tr("Image zoom"));
    zoom_->setRange(10, 300);
    zoom_->setValue(100);
    imageTools->addWidget(zoom_, 1);
    imageLayout->addLayout(imageTools);
    connect(fit, &QPushButton::clicked, this, &MediaPreview::fitImage);
    connect(zoom_, &QSlider::valueChanged, this, [this](int value) {
        image_->resetTransform();
        image_->scale(value / 100.0, value / 100.0);
    });
    body_->addWidget(imagePage);

    auto* mediaPage = new QWidget;
    auto* mediaLayout = new QVBoxLayout(mediaPage);
    video_ = new QVideoWidget;
    mediaLayout->addWidget(video_, 1);
    status_ = new QLabel;
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::PlainText);
    mediaLayout->addWidget(status_);
    auto* mediaTools = new QHBoxLayout;
    play_ = new QToolButton;
    play_->setText(tr("Play"));
    mediaTools->addWidget(play_);
    seek_ = new QSlider(Qt::Horizontal);
    seek_->setAccessibleName(tr("Playback position"));
    seek_->setRange(0, 0);
    mediaTools->addWidget(seek_, 1);
    mediaLayout->addLayout(mediaTools);
    body_->addWidget(mediaPage);

    document_ = new QPlainTextEdit;
    document_->setObjectName(QStringLiteral("attachmentTextPreview"));
    document_->setAccessibleName(tr("Text attachment"));
    document_->setReadOnly(true);
    body_->addWidget(document_);

    player_ = new QMediaPlayer(this);
    audio_ = new QAudioOutput(this);
    player_->setVideoOutput(video_);
    player_->setAudioOutput(audio_);
    connect(play_, &QToolButton::clicked, this, [this] {
        if (player_->playbackState() == QMediaPlayer::PlayingState) player_->pause();
        else player_->play();
    });
    connect(player_, &QMediaPlayer::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState state) {
        play_->setText(state == QMediaPlayer::PlayingState ? tr("Pause") : tr("Play"));
    });
    connect(player_, &QMediaPlayer::durationChanged, this, [this](qint64 duration) {
        seek_->setMaximum(static_cast<int>(qMin(duration, qint64(std::numeric_limits<int>::max()))));
    });
    connect(player_, &QMediaPlayer::positionChanged, this, [this](qint64 position) {
        if (!seek_->isSliderDown()) {
            seek_->setValue(static_cast<int>(qMin(position, qint64(seek_->maximum()))));
        }
    });
    connect(seek_, &QSlider::sliderMoved, player_, &QMediaPlayer::setPosition);
    connect(player_, &QMediaPlayer::errorOccurred, this, [this](QMediaPlayer::Error, const QString&) {
        status_->setText(tr("This media file could not be played."));
    });
}

bool MediaPreview::openFile(const QString& path) {
    reset();
    title_->setText(QFileInfo(path).fileName());
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const auto size = reader.size();
    if (size.isValid() && qint64(size.width()) * size.height() <= 40000000) {
        const auto pixmap = QPixmap::fromImage(reader.read());
        if (!pixmap.isNull()) {
            auto* item = scene_->addPixmap(pixmap);
            item->setTransformationMode(Qt::SmoothTransformation);
            scene_->setSceneRect(item->boundingRect());
            zoom_->setValue(100);
            image_->resetTransform();
            body_->setCurrentIndex(0);
            QMetaObject::invokeMethod(this, &MediaPreview::fitImage, Qt::QueuedConnection);
            return true;
        }
    }
    const auto type = QMimeDatabase().mimeTypeForFile(path, QMimeDatabase::MatchContent).name();
    if (type.startsWith(QLatin1String("audio/")) || type.startsWith(QLatin1String("video/"))) {
        video_->setVisible(type.startsWith(QLatin1String("video/")));
        body_->setCurrentIndex(1);
        player_->setSource(QUrl::fromLocalFile(path));
        return true;
    }
    if (type.startsWith(QLatin1String("text/"))) {
        constexpr qint64 maxTextBytes = 512 * 1024;
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly) || file.size() > maxTextBytes) return false;
        const auto bytes = file.read(maxTextBytes + 1);
        QStringDecoder decoder(QStringDecoder::Utf8);
        const QString text = decoder(bytes);
        if (bytes.size() > maxTextBytes || decoder.hasError() || text.contains(QChar::Null)) return false;
        document_->setPlainText(text);
        body_->setCurrentWidget(document_);
        return true;
    }
    return false;
}

bool MediaPreview::canPreviewName(const QString& name) {
    const auto mime = QMimeDatabase().mimeTypeForFile(name, QMimeDatabase::MatchExtension).name();
    return mime.startsWith(QLatin1String("image/")) || mime.startsWith(QLatin1String("audio/")) ||
           mime.startsWith(QLatin1String("video/")) || mime.startsWith(QLatin1String("text/"));
}

void MediaPreview::fitImage() {
    if (scene_->items().isEmpty()) return;
    image_->fitInView(scene_->sceneRect(), Qt::KeepAspectRatio);
    const QSignalBlocker blocker(zoom_);
    zoom_->setValue(qRound(100.0 * image_->transform().m11()));
}

bool MediaPreview::openCached(const QString& name, const QByteArray& contents) {
    const auto suffix = QFileInfo(name).suffix();
    auto file = std::make_unique<QTemporaryFile>(QDir::temp().filePath(QStringLiteral("termess-preview-XXXXXX.") + suffix));
    if (!file->open() || file->write(contents) != contents.size() || !file->flush()) return false;
    file->close();
    if (!openFile(file->fileName())) return false;
    file->setParent(this);
    temporary_ = file.release();
    title_->setText(name);
    return true;
}

void MediaPreview::reset() {
    player_->stop();
    player_->setSource({});
    delete temporary_;
    temporary_ = nullptr;
    document_->clear();
    status_->clear();
    scene_->clear();
}
