#pragma once

#include <QWidget>

class QAudioOutput;
class QGraphicsScene;
class QGraphicsView;
class QLabel;
class QMediaPlayer;
class QPlainTextEdit;
class QSlider;
class QStackedWidget;
class QTemporaryFile;
class QToolButton;
class QVideoWidget;

class MediaPreview final : public QWidget {
    Q_OBJECT

public:
    explicit MediaPreview(QWidget* parent = nullptr);
    bool openFile(const QString& path);
    bool openCached(const QString& name, const QByteArray& contents);
    static bool canPreviewName(const QString& name);
    void reset();

signals:
    void closed();

private:
    void fitImage();
    QStackedWidget* body_;
    QLabel* title_;
    QLabel* status_;
    QGraphicsScene* scene_;
    QGraphicsView* image_;
    QSlider* zoom_;
    QVideoWidget* video_;
    QPlainTextEdit* document_;
    QMediaPlayer* player_;
    QAudioOutput* audio_;
    QToolButton* play_;
    QSlider* seek_;
    QTemporaryFile* temporary_ = nullptr;
};
