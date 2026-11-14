#pragma once

#include <QMainWindow>

class QLineEdit;
class QPushButton;
class QSpinBox;

class ChatWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit ChatWindow();

private:
    QLineEdit* host_;
    QSpinBox* port_;
    QLineEdit* nickname_;
    QPushButton* connect_;
};
