#pragma once

#include <QWidget>

class QAudioOutput;
class QGraphicsScene;
class QGraphicsView;
class QLabel;
class QMediaPlayer;
class QSlider;
class QStackedWidget;
class QToolButton;
class QVideoWidget;

class MediaPreview final : public QWidget {
    Q_OBJECT

public:
    explicit MediaPreview(QWidget* parent = nullptr);
    bool openFile(const QString& path);
    void reset();

signals:
    void closed();

private:
    QStackedWidget* body_;
    QLabel* title_;
    QLabel* status_;
    QGraphicsScene* scene_;
    QGraphicsView* image_;
    QSlider* zoom_;
    QVideoWidget* video_;
    QMediaPlayer* player_;
    QAudioOutput* audio_;
    QToolButton* play_;
    QSlider* seek_;
};
