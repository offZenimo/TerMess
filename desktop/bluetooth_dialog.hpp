#pragma once

#include <QDialog>
#include <QProcess>
#include <QTimer>

class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;

class BluetoothDialog final : public QDialog {
    Q_OBJECT

public:
    explicit BluetoothDialog(const QString& nickname, QWidget* parent = nullptr);
    ~BluetoothDialog() override;

private:
    void start(QProcess& process, const QString& mode, QLabel* status);
    void connectToPeer();
    void readChat();
    void readScan();
    void readVisibility();
    void refresh();
    void sendText();

    QProcess chat_;
    QProcess scan_;
    QProcess visibility_;
    QProcess radio_;
    QTimer connectTimeout_;
    QTimer scanTimeout_;
    QString peer_;
    bool pendingRequest_ = false;
    bool listening_ = false;
    bool listenerReady_ = false;
    bool nearbyPending_ = false;
    bool automaticListener_ = false;
    bool restartScan_ = false;
    bool scanTimedOut_ = false;
    QLineEdit* nickname_;
    QLineEdit* address_;
    QLineEdit* localAddress_;
    QPushButton* connect_;
    QPushButton* listen_;
    QPushButton* stop_;
    QPushButton* accept_;
    QPushButton* reject_;
    QPushButton* search_;
    QPushButton* advertise_;
    QLabel* chatStatus_;
    QLabel* searchStatus_;
    QLabel* visibilityStatus_;
    QListWidget* peers_;
    QPlainTextEdit* transcript_;
    QLineEdit* composer_;
    QPushButton* send_;
};
