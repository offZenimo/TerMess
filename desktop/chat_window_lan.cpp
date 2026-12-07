#include "chat_window.hpp"

#include "conversation_widgets.hpp"
#include "local_room.hpp"
#include "protocol.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QNetworkDatagram>
#include <QPushButton>
#include <QTimer>

void ChatWindow::showLocalRooms(bool hostRoom) {
    if (signedIn_ || !connect_->isEnabled()) {
        feedback_->setText(tr("Disconnect before switching to a local room."));
        return;
    }
    const auto addresses = LocalRoom::localAddresses();
    QDialog dialog(this);
    dialog.setWindowTitle(hostRoom ? tr("Create a Wi-Fi room") : tr("Find a Wi-Fi room"));
    auto* layout = new QFormLayout(&dialog);
    auto* nickname = new QLineEdit(nickname_->text());
    nickname->setMaxLength(protocol::maxNameLength);
    layout->addRow(tr("Nickname"), nickname);
    auto* interfaces = new QComboBox;
    for (const auto& address : addresses) interfaces->addItem(address.toString());
    auto* invite = new QLineEdit;
    invite->setPlaceholderText(QStringLiteral("termess://…"));
    invite->setMaxLength(200);
    auto* list = new QListWidget;
    list->setAccessibleName(tr("Nearby rooms"));
    list->setFixedHeight(140);
    auto* description = new QLabel(hostRoom ?
        tr("Use the address on your Wi-Fi network. Share the invitation with the people you want to join.") :
        tr("Choose a nearby room and paste its invitation. You can also paste an invitation directly if discovery is unavailable."));
    description->setWordWrap(true);
    layout->addRow(description);
    QUdpSocket discovery;
    QTimer scan;
    auto* rescan = new QPushButton(tr("Scan again"));
    if (hostRoom) {
        layout->addRow(tr("Local IPv4 address"), interfaces);
        invite->hide();
        list->hide();
        rescan->hide();
    } else {
        layout->addRow(list);
        layout->addRow(rescan);
        layout->addRow(tr("Invitation"), invite);
        interfaces->hide();
        discovery.bind(QHostAddress::AnyIPv4, 0);
        connect(&discovery, &QUdpSocket::readyRead, &dialog, [&] {
            while (discovery.hasPendingDatagrams()) {
                const auto datagram = discovery.receiveDatagram(128);
                const auto bytes = datagram.data();
                if (list->count() >= 32 || !bytes.startsWith(LocalRoom::discoveryResponse)) continue;
                const auto parts = bytes.mid(qstrlen(LocalRoom::discoveryResponse)).split(' ');
                if (parts.size() != 3 || !protocol::isValidName(parts.at(1).toStdString())) continue;
                const QHostAddress address(QString::fromLatin1(parts.last()));
                const auto port = parts.first().toUShort();
                if (!port || !LocalRoom::isLocalPeer(datagram.senderAddress()) || !LocalRoom::isLocalPeer(address)) continue;
                const auto endpoint = QStringLiteral("%1:%2").arg(address.toString()).arg(port);
                bool known = false;
                for (int i = 0; i < list->count(); ++i) {
                    if (list->item(i)->data(Qt::UserRole).toString() == endpoint) {
                        known = true;
                        break;
                    }
                }
                if (!known) {
                    auto* entry = new QListWidgetItem(QStringLiteral("%1 · %2").arg(QString::fromLatin1(parts.at(1)), endpoint), list);
                    entry->setData(Qt::UserRole, endpoint);
                }
            }
        });
        scan.setInterval(900);
        connect(&scan, &QTimer::timeout, &dialog, [&] { LocalRoom::scan(discovery); });
        connect(rescan, &QPushButton::clicked, &dialog, [&] {
            list->clear();
            LocalRoom::scan(discovery);
        });
        LocalRoom::scan(discovery);
        scan.start();
    }
    auto* error = new QLabel;
    error->setWordWrap(true);
    layout->addRow(error);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto* go = buttons->addButton(hostRoom ? tr("Create room") : tr("Join room"), QDialogButtonBox::AcceptRole);
    layout->addRow(buttons);
    go->setEnabled(!hostRoom || !addresses.isEmpty());
    if (hostRoom && addresses.isEmpty()) error->setText(tr("Connect to a local IPv4 network first."));
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    LocalRoom::Invitation invitation;
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (!protocol::isValidName(nickname->text().toLatin1().toStdString())) {
            error->setText(tr("Use 1–24 Latin letters, digits or underscores."));
            return;
        }
        if (!hostRoom) {
            invitation = LocalRoom::Invitation::decode(invite->text());
            if (!invitation.valid()) {
                error->setText(tr("Paste a valid invitation for your local network."));
                return;
            }
            const auto* entry = list->currentItem();
            const auto endpoint = QStringLiteral("%1:%2").arg(invitation.address.toString()).arg(invitation.port);
            if (entry && entry->data(Qt::UserRole).toString() != endpoint) {
                error->setText(tr("This invitation belongs to another room. Clear the selection or choose the matching room."));
                return;
            }
        }
        dialog.accept();
    });
    connect(invite, &QLineEdit::textEdited, &dialog, [&] {
        list->clearSelection();
        list->setCurrentRow(-1);
    });
    dialog.resize(510, dialog.sizeHint().height());
    if (dialog.exec() != QDialog::Accepted || signedIn_ || !connect_->isEnabled()) return;
    nickname_->setText(nickname->text());
    self_ = nickname->text();
    account_ = false;
    resetSessionPreferences();
    key_->clear();
    connect_->setEnabled(false);
    joiningLocalRoom_ = true;
    localRoomSession_ = true;
    if (hostRoom) {
        loginNotice_->setText(tr("Starting your local room…"));
        localRoom_->host(QHostAddress(interfaces->currentText()), self_);
    } else {
        loginNotice_->setText(tr("Joining the local room…"));
        connection_.open(invitation.address, invitation.port, self_.toLatin1(), {}, invitation.fingerprint, invitation.secret);
    }
}
