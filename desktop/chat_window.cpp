#include "chat_window.hpp"

#include "protocol.hpp"

#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

ChatWindow::ChatWindow() {
    setWindowTitle(QStringLiteral("TerMess"));
    resize(960, 640);

    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    auto* form = new QFormLayout;
    host_ = new QLineEdit(QStringLiteral("127.0.0.1"));
    port_ = new QSpinBox;
    port_->setRange(1, 65535);
    port_->setValue(protocol::defaultPort);
    nickname_ = new QLineEdit;
    nickname_->setMaxLength(protocol::maxNameLength);
    connect_ = new QPushButton(tr("Connect"));
    connect_->setEnabled(false);

    form->addRow(tr("&Server IPv4"), host_);
    form->addRow(tr("&Port"), port_);
    form->addRow(tr("&Nickname"), nickname_);
    layout->addLayout(form);
    layout->addWidget(connect_);
    layout->addStretch();
    setCentralWidget(page);
}
