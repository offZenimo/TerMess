#include "bluetooth_dialog.hpp"

#include "bluetooth_conversation.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QVBoxLayout>

#include <algorithm>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {

bool running(const QProcess& process) {
    return process.state() != QProcess::NotRunning;
}

QByteArray readFrame(QProcess& process) {
    auto line = process.readLine();
    if (line.endsWith('\n')) {
        line.chop(1);
    }
    if (line.endsWith('\r')) {
        line.chop(1);
    }
    return line;
}

const QRegularExpression& bluetoothAddress() {
    static const QRegularExpression pattern(QStringLiteral("^(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}$"));
    return pattern;
}

}  // namespace

BluetoothDialog::BluetoothDialog(const QString& nickname, QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Bluetooth chat"));
    setAttribute(Qt::WA_DeleteOnClose);
    auto* layout = new QVBoxLayout(this);
    auto* setup = new QLabel(tr("Pair the devices in your system Bluetooth settings. One person accepts nearby requests, and the other finds and selects them."));
    setup->setWordWrap(true);
    layout->addWidget(setup);
    auto* form = new QFormLayout;
    nickname_ = new QLineEdit(nickname);
    nickname_->setMaxLength(protocol::maxNameLength);
    form->addRow(tr("Your nickname"), nickname_);
    address_ = new QLineEdit;
    address_->setPlaceholderText(QStringLiteral("AA:BB:CC:DD:EE:FF"));
    address_->setMaxLength(17);
    form->addRow(tr("Peer Bluetooth address"), address_);
    localAddress_ = new QLineEdit(tr("Unavailable"));
    localAddress_->setReadOnly(true);
    form->addRow(tr("Your Bluetooth address"), localAddress_);
    connect(&radio_, &QProcess::readyReadStandardOutput, this, [this] {
        while (radio_.canReadLine()) {
            const auto address = QString::fromLatin1(readFrame(radio_));
            if (bluetoothAddress().match(address).hasMatch()) localAddress_->setText(address.toUpper());
        }
    });
    layout->addLayout(form);

    auto* nearby = new QGroupBox(tr("Nearby users"));
    auto* nearbyLayout = new QVBoxLayout(nearby);
    auto* scanButtons = new QHBoxLayout;
    search_ = new QPushButton(tr("Find nearby"));
    advertise_ = new QPushButton(tr("Accept nearby requests"));
    scanButtons->addWidget(search_);
    scanButtons->addWidget(advertise_);
    nearbyLayout->addLayout(scanButtons);
    searchStatus_ = new QLabel;
    visibilityStatus_ = new QLabel;
    peers_ = new QListWidget;
    peers_->setMaximumHeight(110);
    nearbyLayout->addWidget(peers_);
    nearbyLayout->addWidget(searchStatus_);
    nearbyLayout->addWidget(visibilityStatus_);
    layout->addWidget(nearby);

    auto* connectionButtons = new QHBoxLayout;
    listen_ = new QPushButton(tr("Listen by address"));
    listen_->setToolTip(tr("Accept a request from someone who already knows your Bluetooth address."));
    connect_ = new QPushButton(tr("Connect"));
    stop_ = new QPushButton(tr("Disconnect"));
    connectionButtons->addWidget(listen_);
    connectionButtons->addWidget(connect_);
    connectionButtons->addWidget(stop_);
    layout->addLayout(connectionButtons);
    chatStatus_ = new QLabel(tr("Bluetooth · Disconnected"));
    chatStatus_->setObjectName(QStringLiteral("bluetoothStatus"));
    layout->addWidget(chatStatus_);
    for (auto* label : {chatStatus_, searchStatus_, visibilityStatus_}) {
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
    }
    auto* approval = new QHBoxLayout;
    accept_ = new QPushButton(tr("Accept"));
    reject_ = new QPushButton(tr("Reject"));
    approval->addWidget(accept_);
    approval->addWidget(reject_);
    layout->addLayout(approval);
    transcript_ = new QPlainTextEdit;
    transcript_->setReadOnly(true);
    transcript_->setMaximumBlockCount(250);
    layout->addWidget(transcript_);
    auto* input = new QHBoxLayout;
    composer_ = new QLineEdit;
    composer_->setMaxLength(bluetooth::messageLimit);
    composer_->setPlaceholderText(tr("Write a message"));
    send_ = new QPushButton(tr("Send"));
    input->addWidget(composer_, 1);
    input->addWidget(send_);
    layout->addLayout(input);

    for (auto* process : {&chat_, &scan_, &visibility_, &radio_}) {
#ifdef Q_OS_WIN
        process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
            args->flags |= CREATE_NO_WINDOW;
        });
#endif
        connect(process, &QProcess::stateChanged, this, &BluetoothDialog::refresh);
    }
    const auto reportFailure = [this](QProcess& process, QLabel* status) {
        connect(&process, &QProcess::errorOccurred, this, [this, &process, status](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) {
                if (&process == &chat_) {
                    listening_ = false;
                    listenerReady_ = false;
                    nearbyPending_ = false;
                    automaticListener_ = false;
                    if (running(visibility_)) visibility_.kill();
                } else if (&process == &visibility_ && automaticListener_ && listening_) {
                    chat_.kill();
                }
                status->setText(tr("Could not start the Bluetooth helper."));
                refresh();
            } else if (error == QProcess::WriteError) {
                status->setText(tr("Could not send to the Bluetooth helper."));
                process.kill();
            }
        });
    };
    reportFailure(chat_, chatStatus_);
    reportFailure(scan_, searchStatus_);
    reportFailure(visibility_, visibilityStatus_);

    connect(&chat_, &QProcess::readyReadStandardOutput, this, &BluetoothDialog::readChat);
    connect(&scan_, &QProcess::readyReadStandardOutput, this, &BluetoothDialog::readScan);
    connect(&visibility_, &QProcess::readyReadStandardOutput, this, &BluetoothDialog::readVisibility);
    connect(&chat_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus exit) {
        connectTimeout_.stop();
        pendingRequest_ = false;
        listening_ = false;
        listenerReady_ = false;
        nearbyPending_ = false;
        automaticListener_ = false;
        peer_.clear();
        if (running(visibility_)) visibility_.kill();
        const auto error = QString::fromUtf8(chat_.readAllStandardError()).trimmed();
        if (exit == QProcess::NormalExit && code != 0) {
            chatStatus_->setText(error.isEmpty() ? tr("Bluetooth connection failed.") : error);
        } else {
            chatStatus_->setText(tr("Bluetooth · Disconnected"));
        }
        refresh();
    });
    connect(&scan_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus exit) {
        scanTimeout_.stop();
        readScan();
        if (restartScan_) {
            restartScan_ = false;
            peers_->clear();
            start(scan_, QStringLiteral("scan"), searchStatus_);
        } else if (scanTimedOut_) {
            searchStatus_->setText(tr("Search timed out. Results may be incomplete."));
        } else if (exit == QProcess::NormalExit && code == 0) {
            searchStatus_->setText(peers_->count() == 0
                ? tr("No TerMess users found. Check pairing and ask the other person to accept nearby requests.")
                : QString{});
        } else {
            const auto error = QString::fromUtf8(scan_.readAllStandardError()).trimmed();
            searchStatus_->setText(error.isEmpty() ? tr("Bluetooth search failed.") : error);
        }
    });
    connect(&visibility_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus exit) {
        const auto error = QString::fromUtf8(visibility_.readAllStandardError()).trimmed();
        visibilityStatus_->setText(exit == QProcess::NormalExit && code != 0
            ? (error.isEmpty() ? tr("Could not enable Bluetooth visibility.") : error)
            : tr("Visibility is off."));
        if (automaticListener_ && listening_) chat_.kill();
    });
    connect(nickname_, &QLineEdit::textChanged, this, &BluetoothDialog::refresh);
    connect(address_, &QLineEdit::textChanged, this, &BluetoothDialog::refresh);
    connect(connect_, &QPushButton::clicked, this, &BluetoothDialog::connectToPeer);
    connect(listen_, &QPushButton::clicked, this, [this] {
        transcript_->clear();
        start(chat_, QStringLiteral("listen"), chatStatus_);
    });
    connect(stop_, &QPushButton::clicked, &chat_, &QProcess::kill);
    connect(accept_, &QPushButton::clicked, this, [this] {
        chat_.write("/accept\n");
        pendingRequest_ = false;
        connectTimeout_.start();
        chatStatus_->setText(tr("Waiting for the peer nickname…"));
        refresh();
    });
    connect(reject_, &QPushButton::clicked, this, [this] {
        chat_.write("/reject\n");
        pendingRequest_ = false;
        refresh();
    });
    connect(search_, &QPushButton::clicked, this, [this] {
        if (running(scan_)) {
            restartScan_ = true;
            scan_.kill();
        } else {
            peers_->clear();
            start(scan_, QStringLiteral("scan"), searchStatus_);
        }
    });
    connect(advertise_, &QPushButton::clicked, this, [this] {
        if (nearbyPending_ || running(visibility_)) {
            nearbyPending_ = false;
            if (running(visibility_)) visibility_.kill();
            if (automaticListener_ && listening_) chat_.kill();
        } else {
            nearbyPending_ = true;
            if (!running(chat_)) {
                transcript_->clear();
                automaticListener_ = true;
                start(chat_, QStringLiteral("listen"), chatStatus_);
            }
            if (listenerReady_) {
                nearbyPending_ = false;
                start(visibility_, QStringLiteral("visible"), visibilityStatus_);
            }
        }
        refresh();
    });
    connect(peers_, &QListWidget::currentItemChanged, this, [this](const QListWidgetItem* item) {
        if (item) {
            address_->setText(item->data(Qt::UserRole).toString());
        }
    });
    connect(peers_, &QListWidget::itemDoubleClicked, this, [this] {
        if (connect_->isEnabled()) {
            connectToPeer();
        }
    });
    connect(send_, &QPushButton::clicked, this, &BluetoothDialog::sendText);
    connect(composer_, &QLineEdit::returnPressed, this, &BluetoothDialog::sendText);
    connectTimeout_.setSingleShot(true);
    connectTimeout_.setInterval(30000);
    connect(&connectTimeout_, &QTimer::timeout, &chat_, &QProcess::kill);
    scanTimeout_.setSingleShot(true);
    scanTimeout_.setInterval(60000);
    connect(&scanTimeout_, &QTimer::timeout, this, [this] {
        if (running(scan_)) {
            scanTimedOut_ = true;
            scan_.kill();
        }
    });
    refresh();
    start(radio_, QStringLiteral("address"), searchStatus_);
    searchStatus_->clear();
    resize(520, 630);
}

BluetoothDialog::~BluetoothDialog() {
    for (auto* process : {&chat_, &scan_, &visibility_, &radio_}) {
        process->disconnect(this);
        if (running(*process)) {
            process->kill();
            process->waitForFinished(1000);
        }
    }
}

void BluetoothDialog::start(QProcess& process, const QString& mode, QLabel* status) {
#ifdef Q_OS_WIN
    const auto helper = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("termess-client.exe"));
#elif defined(Q_OS_MACOS)
    const auto helper = QCoreApplication::applicationFilePath();
#else
    const auto helper = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("termess-bluetooth"));
#endif
    status->setText(tr("Starting Bluetooth…"));
    if (&process == &chat_) {
        listening_ = mode == QStringLiteral("listen");
        listenerReady_ = false;
    }
    if (&process == &scan_) {
        scanTimedOut_ = false;
        scanTimeout_.start();
    }
    const auto name = &process == &radio_ ? QStringLiteral("TerMess") : nickname_->text();
    process.start(helper, {name, QStringLiteral("--bluetooth-control"), mode});
}

void BluetoothDialog::connectToPeer() {
    transcript_->clear();
    start(chat_, address_->text(), chatStatus_);
    connectTimeout_.start();
}

void BluetoothDialog::readChat() {
    while (chat_.canReadLine()) {
        const auto line = readFrame(chat_);
        if (line == "LISTENING") {
            listenerReady_ = true;
            chatStatus_->setText(tr("Listening for a Bluetooth request…"));
            if (nearbyPending_) {
                nearbyPending_ = false;
                start(visibility_, QStringLiteral("visible"), visibilityStatus_);
            }
        } else if (line.startsWith("REQUEST ")) {
            listening_ = false;
            listenerReady_ = false;
            nearbyPending_ = false;
            if (running(visibility_)) visibility_.kill();
            chatStatus_->setText(tr("Incoming request from %1").arg(QString::fromLatin1(line.mid(8))));
            pendingRequest_ = true;
            connectTimeout_.start();
        } else if (line.startsWith("READY ") && protocol::isValidName(line.mid(6).toStdString())) {
            peer_ = QString::fromLatin1(line.mid(6));
            connectTimeout_.stop();
            chatStatus_->setText(tr("Bluetooth · Connected to %1").arg(peer_));
        } else if (line.startsWith("MESSAGE ") && !peer_.isEmpty()) {
            transcript_->appendPlainText(peer_ + QStringLiteral(": ") + QString::fromUtf8(line.mid(8)));
        } else if (line.startsWith("Waiting for approval")) {
            chatStatus_->setText(tr("Waiting for approval…"));
        }
    }
    refresh();
}

void BluetoothDialog::readScan() {
    static const QRegularExpression result(QStringLiteral("^([A-Za-z0-9_]{1,24})  ((?:[0-9A-F]{2}:){5}[0-9A-F]{2})$"));
    while (scan_.canReadLine()) {
        const auto match = result.match(QString::fromLatin1(readFrame(scan_)));
        if (match.hasMatch()) {
            auto* item = new QListWidgetItem(tr("%1 (%2)").arg(match.captured(1), match.captured(2)), peers_);
            item->setData(Qt::UserRole, match.captured(2));
        }
    }
}

void BluetoothDialog::readVisibility() {
    while (visibility_.canReadLine()) {
        if (readFrame(visibility_).startsWith("Visible as ")) {
            visibilityStatus_->setText(tr("Visible as %1").arg(nickname_->text()));
        }
    }
}

void BluetoothDialog::refresh() {
    const bool validNickname = protocol::isValidName(nickname_->text().toStdString());
    const bool active = running(chat_);
    nickname_->setEnabled(!active && !running(scan_) && !running(visibility_));
    address_->setEnabled(!active);
    listen_->setEnabled(validNickname && !active);
    connect_->setEnabled(validNickname && !active && bluetoothAddress().match(address_->text()).hasMatch());
    stop_->setEnabled(active);
    accept_->setVisible(pendingRequest_);
    reject_->setVisible(pendingRequest_);
    search_->setEnabled(validNickname);
    search_->setText(running(scan_) ? tr("Restart search") : tr("Find nearby"));
    advertise_->setEnabled(validNickname && (!active || listening_ || running(visibility_)));
    advertise_->setText(nearbyPending_ || running(visibility_) ? tr("Stop accepting nearby requests")
                                                              : tr("Accept nearby requests"));
    composer_->setEnabled(active && !peer_.isEmpty());
    send_->setEnabled(composer_->isEnabled());
}

void BluetoothDialog::sendText() {
    const auto text = composer_->text();
    const auto bytes = text.toUtf8();
    if (peer_.isEmpty() || text.trimmed().isEmpty()) {
        return;
    }
    if (bytes.size() > static_cast<qsizetype>(bluetooth::messageLimit) ||
        std::any_of(bytes.begin(), bytes.end(), [](unsigned char ch) { return ch < 32 || ch == 127; })) {
        chatStatus_->setText(tr("Use a single line of up to 512 UTF-8 bytes."));
        return;
    }
    if (chat_.write("/say " + bytes + '\n') > 0) {
        transcript_->appendPlainText(tr("You: %1").arg(text));
        composer_->clear();
        chatStatus_->setText(tr("Bluetooth · Connected to %1").arg(peer_));
    }
}
