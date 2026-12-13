#ifdef TERMESS_EMBEDDED_ROOM
#include "local_room_server.hpp"
#endif
#include "appearance.hpp"
#include "chat_window.hpp"
#include "media_preview.hpp"
#include "server_connection.hpp"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QBuffer>
#include <QCalendarWidget>
#include <QDate>
#include <QDragEnterEvent>
#include <QDir>
#include <QFileDialog>
#include <QInputDialog>
#include <QGraphicsView>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QTabBar>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBrowser>
#include <QTextBlock>
#include <QTreeWidget>
#include <QUrl>

#include <functional>
#include <algorithm>

namespace {

template <typename Widget>
Widget* widget(ChatWindow& window, const char* name) {
    auto* found = window.findChild<Widget*>(QString::fromLatin1(name));
    Q_ASSERT(found);
    return found;
}

void login(ChatWindow& window, quint16 port, const QString& name, const QString& key = {}) {
    window.show();
    widget<QSpinBox>(window, "port")->setValue(port);
    widget<QLineEdit>(window, "nickname")->setText(name);
    widget<QLineEdit>(window, "deviceKey")->setText(key);
    widget<QPushButton>(window, "connectButton")->click();
}

void openDialog(ChatWindow& window, const char* button, const QString& value) {
    QTimer::singleShot(0, &window, [value] {
        auto* dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
        if (dialog) {
            dialog->setTextValue(value);
            dialog->accept();
        }
    });
    if (auto* action = window.findChild<QAction*>(QString::fromLatin1(button))) action->trigger();
    else widget<QPushButton>(window, button)->click();
}

void selectFileInDialog(ChatWindow& window, const QString& path) {
    QTimer::singleShot(0, &window, [path] {
        auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        if (dialog) {
            dialog->selectFile(path);
            QMetaObject::invokeMethod(dialog, "accept", Qt::QueuedConnection);
        }
    });
}

std::function<void()> forwardDialogInput(const QString& recipient, bool showAuthor) {
    return [recipient, showAuthor] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (dialog && dialog->objectName() == QStringLiteral("forwardMessageDialog")) {
            dialog->findChild<QLineEdit*>(QStringLiteral("forwardRecipient"))->setText(recipient);
            dialog->findChild<QCheckBox*>(QStringLiteral("forwardAttribution"))->setChecked(showAuthor);
            dialog->accept();
        }
    };
}

bool triggerMessageAction(ChatWindow& window, const QString& text, const QString& label,
                          const QString& submenu = {}, const std::function<void()>& fillDialog = {}) {
    auto* transcript = widget<QTextBrowser>(window, "transcript");
    auto cursor = transcript->document()->find(text);
    if (cursor.isNull()) {
        return false;
    }
    cursor.setPosition(cursor.selectionStart());
    transcript->setTextCursor(cursor);
    transcript->ensureCursorVisible();
    const auto position = transcript->cursorRect(cursor).center();

    bool triggered = false;
    QTimer::singleShot(0, &window, [&] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) {
            return;
        }
        auto* actions = menu;
        if (!submenu.isEmpty()) {
            for (auto* item : menu->actions()) {
                if (item->text() == submenu && item->menu()) {
                    actions = item->menu();
                    break;
                }
            }
        }
        for (auto* action : actions->actions()) {
            if (action->text() != label || !action->isEnabled()) {
                continue;
            }
            if (fillDialog) {
                QTimer::singleShot(0, &window, fillDialog);
            }
            menu->close();
            triggered = true;
            action->trigger();
            return;
        }
        menu->close();
    });
    return QMetaObject::invokeMethod(transcript, "customContextMenuRequested", Qt::DirectConnection,
        Q_ARG(QPoint, position)) && triggered;
}

void sendMessage(ChatWindow& window, const QString& text) {
    widget<QLineEdit>(window, "composer")->setText(text);
    widget<QPushButton>(window, "sendButton")->click();
}

}  // namespace

class DesktopTest final : public QObject {
    Q_OBJECT

private slots:
    void receivesFragmentedFramesAndRejectsOversizedResponse();
#ifdef TERMESS_EMBEDDED_ROOM
    void embeddedRoomRequiresInvitationAndRelaysMessages();
#endif
    void clientShowsSignInErrorAndCanRetry();
    void loadsBundledReactionFont();
    void previewsCachedImageAtOriginalResolution();
    void previewsUtf8TextAsPlainText();
    void acknowledgesArrivalAndReadsOnlyVisibleMessages();
    void chatsWithExistingServer();
};

#ifdef TERMESS_EMBEDDED_ROOM
void DesktopTest::embeddedRoomRequiresInvitationAndRelaysMessages() {
    if (!QSslSocket::supportsSsl()) QSKIP("No TLS backend is available.");
    QHostAddress address(QHostAddress::LocalHost);
    const QByteArray secret(24, 'a');
    LocalRoomServer room(nullptr);
    QVERIFY(room.listen(address, secret));

    ServerConnection wrong;
    QSignalSpy rejected(&wrong, &ServerConnection::closed);
    QSignalSpy unauthorized(&wrong, &ServerConnection::signedIn);
    wrong.open(address, room.port(), "wrong", {}, QByteArray(32, 'b'), secret);
    QTRY_COMPARE(rejected.size(), 1);
    QCOMPARE(unauthorized.size(), 0);
    wrong.open(address, room.port(), "wrong", {}, room.fingerprint(), QByteArray(24, 'b'));
    QTRY_COMPARE(rejected.size(), 2);
    QCOMPARE(unauthorized.size(), 0);

    ServerConnection alice;
    ServerConnection bob;
    QSignalSpy aliceSignIn(&alice, &ServerConnection::signedIn);
    QSignalSpy bobSignIn(&bob, &ServerConnection::signedIn);
    QSignalSpy aliceMessages(&alice, &ServerConnection::response);
    QSignalSpy bobMessages(&bob, &ServerConnection::response);
    alice.open(address, room.port(), "alice", {}, room.fingerprint(), secret);
    bob.open(address, room.port(), "bob", {}, room.fingerprint(), secret);
    QTRY_COMPARE(aliceSignIn.size(), 1);
    QTRY_COMPARE(bobSignIn.size(), 1);
    QVERIFY(alice.send("JOIN local"));
    QVERIFY(bob.send("JOIN local"));
    const auto contains = [](const QSignalSpy& messages, const QByteArray& ending) {
        return std::any_of(messages.cbegin(), messages.cend(), [&ending](const QList<QVariant>& frame) {
            return frame.first().toByteArray().endsWith(ending);
        });
    };
    QTRY_VERIFY(contains(aliceMessages, "OK JOIN local"));
    QTRY_VERIFY(contains(bobMessages, "OK JOIN local"));
    QVERIFY(alice.send("POST2 local 0 Wi-Fi test"));
    QTRY_VERIFY(contains(bobMessages, "Wi-Fi test"));
}
#endif

void DesktopTest::loadsBundledReactionFont() {
    QCOMPARE(reactionFontFamily(), QStringLiteral("TerMess Reactions"));
}

void DesktopTest::previewsCachedImageAtOriginalResolution() {
    QImage original(1024, 640, QImage::Format_RGB32);
    original.fill(Qt::darkGreen);
    QByteArray image;
    QBuffer buffer(&image);
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(original.save(&buffer, "PNG"));

    MediaPreview preview;
    preview.resize(500, 300);
    preview.show();
    QVERIFY(preview.openCached(QStringLiteral("image.png"), image));
    auto* viewport = preview.findChild<QGraphicsView*>();
    auto* zoom = preview.findChild<QSlider*>(QStringLiteral("imageZoom"));
    QVERIFY(viewport && zoom);
    QCOMPARE(viewport->scene()->sceneRect().size(), QSizeF(original.size()));
    zoom->setValue(200);
    QCOMPARE(viewport->transform().m11(), 2.0);
    preview.reset();
    QCOMPARE(viewport->scene()->items().size(), 0);
}

void DesktopTest::previewsUtf8TextAsPlainText() {
    MediaPreview preview;
    preview.show();
    const auto text = QStringLiteral("Строка\n<b>Без HTML</b>");
    QVERIFY(preview.openCached(QStringLiteral("notes.txt"), text.toUtf8()));
    auto* document = preview.findChild<QPlainTextEdit*>(QStringLiteral("attachmentTextPreview"));
    QVERIFY(document && document->isVisible());
    QCOMPARE(document->toPlainText(), text);
    preview.reset();
    QVERIFY(document->toPlainText().isEmpty());
}

void DesktopTest::acknowledgesArrivalAndReadsOnlyVisibleMessages() {
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    ChatWindow window;
    window.resize(640, 420);
    login(window, server.serverPort(), QStringLiteral("alice"));
    QTRY_VERIFY(server.hasPendingConnections());
    auto* peer = server.nextPendingConnection();
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("NAME alice\n"));
    peer->write("OK NAME\nOK CAPS FILES\nOK CAPS CHAT_ACTIONS\nOK CAPS CHAT_ACTIONS2\nOK CAPS FILES2\nOK CAPS CHAT_ACTIONS3\nOK CAPS FILE_BATCH\n");
    for (const auto* capability : {"CAPS FILES\n", "CAPS CHAT_ACTIONS\n", "CAPS CHAT_ACTIONS2\n", "CAPS FILES2\n", "CAPS CHAT_ACTIONS3\n", "CAPS FILE_BATCH\n"}) {
        QTRY_VERIFY(peer->canReadLine());
        QCOMPARE(peer->readLine(), QByteArray(capability));
    }

    peer->write("MSG2 -1 bob 0 first message\n");
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("ACK -1\n"));
    auto* chats = widget<QListWidget>(window, "chatList");
    QTRY_COMPARE(chats->count(), 1);
    window.activateWindow();
    QTRY_VERIFY(window.isActiveWindow());
    chats->setCurrentRow(0);
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("CHAT_TTL USER bob\n"));
    peer->write("TIMER USER bob 0\nOK CHAT_TTL\n");
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("READ -1\n"));
    peer->write("OK READ -1\n");

    auto* transcript = widget<QTextBrowser>(window, "transcript");
    auto* scroll = transcript->verticalScrollBar();
    for (int id = 2; id <= 28; ++id) {
        const auto number = QByteArray::number(-id);
        peer->write("MSG2 " + number + " bob 0 filler " + number + '\n');
        QTRY_VERIFY(peer->canReadLine());
        QCOMPARE(peer->readLine(), "ACK " + number + '\n');
        QTRY_VERIFY(peer->canReadLine());
        QCOMPARE(peer->readLine(), "READ " + number + '\n');
        peer->write("OK READ " + number + '\n');
    }
    QVERIFY(scroll->maximum() > 0);
    scroll->setValue(0);
    peer->write("MSG2 -29 bob 0 below the viewport\n");
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("ACK -29\n"));
    QTest::qWait(50);
    QVERIFY(!peer->canReadLine());
    scroll->setValue(scroll->maximum());
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("READ -29\n"));
    peer->write("OK READ -29\n");
}

void DesktopTest::receivesFragmentedFramesAndRejectsOversizedResponse() {
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    ServerConnection connection;
    QSignalSpy signedIn(&connection, &ServerConnection::signedIn);
    QSignalSpy frames(&connection, &ServerConnection::response);
    QSignalSpy closed(&connection, &ServerConnection::closed);
    connection.open(QHostAddress::LocalHost, server.serverPort(), "alice", {});
    QTRY_VERIFY(server.hasPendingConnections());
    auto* peer = server.nextPendingConnection();
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("NAME alice\n"));

    QSignalSpy bytesWritten(peer, &QTcpSocket::bytesWritten);
    peer->write("OK NA");
    QTRY_COMPARE(bytesWritten.size(), 1);
    QCOMPARE(signedIn.size(), 0);
    peer->write("ME\r\nMSG bob first\nMSG");
    QTRY_COMPARE(signedIn.size(), 1);
    QTRY_COMPARE(frames.size(), 1);
    QCOMPARE(frames.at(0).at(0).toByteArray(), QByteArray("MSG bob first"));
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("CAPS FILES\n"));
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("CAPS CHAT_ACTIONS\n"));
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("CAPS CHAT_ACTIONS2\n"));
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("CAPS FILES2\n"));
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("CAPS CHAT_ACTIONS3\n"));
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("CAPS FILE_BATCH\n"));

    QVERIFY(!connection.send("POST room text\nQUIT"));
    QVERIFY(connection.send("SEND2 bob hello"));
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(peer->readLine(), QByteArray("SEND2 bob hello\n"));

    peer->write(" bob second\nERR UNKNOWN_COMMAND\nERR UNKNOWN_COMMAND\nERR UNKNOWN_COMMAND\nERR UNKNOWN_COMMAND\nERR UNKNOWN_COMMAND\nERR UNKNOWN_COMMAND\n");
    QTRY_COMPARE(frames.size(), 2);
    QCOMPARE(frames.at(1).at(0).toByteArray(), QByteArray("MSG bob second"));
    peer->write(QByteArray(4096, 'x'));
    QTRY_COMPARE(closed.size(), 1);
}

void DesktopTest::clientShowsSignInErrorAndCanRetry() {
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    ChatWindow window;
    auto* mode = widget<QLabel>(window, "networkMode");
    QCOMPARE(mode->text(), QStringLiteral("Disconnected"));
    login(window, server.serverPort(), QStringLiteral("alice"));
    QCOMPARE(mode->text(), QStringLiteral("TCP · Connecting"));
    QTRY_VERIFY(server.hasPendingConnections());
    auto* first = server.nextPendingConnection();
    QTRY_VERIFY(first->canReadLine());
    first->write("ERR NAME_IN_USE\n");
    auto* button = widget<QPushButton>(window, "connectButton");
    QTRY_VERIFY(button->isEnabled());
    QCOMPARE(mode->text(), QStringLiteral("Disconnected"));

    button->click();
    QTRY_VERIFY(server.hasPendingConnections());
    auto* next = server.nextPendingConnection();
    QTRY_VERIFY(next->canReadLine());
    QCOMPARE(next->readLine(), QByteArray("NAME alice\n"));
    next->write("OK NAME\nMSG bob hello hello\nMSG bob second hello\n");
    auto* chats = widget<QListWidget>(window, "chatList");
    QTRY_COMPARE(chats->count(), 1);
    QCOMPARE(mode->text(), QStringLiteral("TCP · This computer"));
    chats->setCurrentRow(0);
    auto* transcript = widget<QTextEdit>(window, "transcript");
    QTRY_VERIFY(transcript->toPlainText().contains(QStringLiteral("second hello")));

    widget<QPushButton>(window, "findInChat")->click();
    auto* search = widget<QLineEdit>(window, "searchInChat");
    QVERIFY(search->isVisible());
    search->setText(QStringLiteral("HELLO"));
    QCOMPARE(transcript->textCursor().selectedText(), QStringLiteral("hello"));
    auto* results = widget<QListWidget>(window, "chatSearchResults");
    QCOMPARE(results->count(), 2);
    auto* nextMatch = widget<QPushButton>(window, "nextSearchMatch");
    nextMatch->click();
    QVERIFY(transcript->textCursor().block().text().startsWith(QStringLiteral("second hello")));
    widget<QComboBox>(window, "searchMode")->setCurrentIndex(1);
    QVERIFY(!results->isVisible());
    QCOMPARE(widget<QLabel>(window, "searchStatus")->text(), QStringLiteral("1/3"));
    nextMatch->click();
    QVERIFY(transcript->textCursor().block().text().startsWith(QStringLiteral("hello hello")));
    search->setText(QStringLiteral("Missing phrase"));
    QCOMPARE(widget<QLabel>(window, "searchStatus")->text(), QStringLiteral("No matches"));
    widget<QPushButton>(window, "closeChatSearch")->click();
    QVERIFY(!search->isVisible());
    QVERIFY(QMetaObject::invokeMethod(transcript, "anchorClicked", Qt::DirectConnection,
        Q_ARG(QUrl, QUrl(QStringLiteral("termess-author:carol")))));
    QCOMPARE(chats->currentItem()->text(), QStringLiteral("carol"));
    auto* chatSearch = widget<QLineEdit>(window, "chatListSearch");
    chatSearch->setText(QStringLiteral("BOB"));
    QVERIFY(chats->item(1)->isHidden());
    QVERIFY(!chats->item(0)->isHidden());
    chatSearch->clear();
    chats->setCurrentRow(0);
    next->write("MSG bob **Readable** search\n");
    QTRY_VERIFY(transcript->toPlainText().contains(QStringLiteral("Readable search")));
    widget<QPushButton>(window, "findInChat")->click();
    search->setText(QStringLiteral("Readable"));
    QCOMPARE(transcript->textCursor().selectedText(), QStringLiteral("Readable"));
    widget<QPushButton>(window, "closeChatSearch")->click();

    window.resize(440, 520);
    QTRY_VERIFY(!chats->isVisible());
    QTRY_VERIFY(transcript->width() >= 400);
    widget<QPushButton>(window, "toggleChats")->click();
    QVERIFY(chats->isVisible());
}

void DesktopTest::chatsWithExistingServer() {
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    const auto executable = qEnvironmentVariable("TERMESS_TEST_SERVER");
    if (executable.isEmpty()) {
        QSKIP("Set TERMESS_TEST_SERVER to the existing server binary to test SQLite and rooms.");
    }
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto canonicalDirectory = QDir(directory.path()).canonicalPath();
    QVERIFY(!canonicalDirectory.isEmpty());
    const QDir databaseDirectory(canonicalDirectory);
    QTcpServer portPicker;
    QVERIFY(portPicker.listen(QHostAddress::LocalHost, 0));
    const auto port = portPicker.serverPort();
    portPicker.close();

    QProcess server;
    server.setProcessChannelMode(QProcess::MergedChannels);
    server.start(executable, {QString::number(port), QStringLiteral("127.0.0.1"),
        QStringLiteral("16"), databaseDirectory.filePath(QStringLiteral("test.sqlite"))});
    QVERIFY(server.waitForStarted());
    QByteArray startup;
    auto ready = [&] {
        startup += server.readAll();
        return startup.contains("Listening on");
    };
    QTRY_VERIFY2(ready(), startup.constData());

    ChatWindow alice;
    ChatWindow bob;
    const auto aliceKey = QString(64, QLatin1Char('a'));
    const auto bobKey = QString(64, QLatin1Char('b'));
    login(alice, port, QStringLiteral("alice"), aliceKey);
    login(bob, port, QStringLiteral("bob"), bobKey);
    QTRY_VERIFY(widget<QPushButton>(alice, "newChat")->isVisible());
    QTRY_VERIFY(widget<QPushButton>(bob, "newChat")->isVisible());
    QTRY_VERIFY(widget<QPushButton>(alice, "newChat")->isEnabled());
    auto* ownProfile = widget<QPushButton>(alice, "ownProfile");
    const auto displayName = QStringLiteral("Алиса");
    const auto avatarPath = directory.filePath(QStringLiteral("avatar.png"));
    QImage avatar(96, 96, QImage::Format_RGB32);
    avatar.fill(QColor(210, 57, 55));
    QVERIFY(avatar.save(avatarPath));
    bool editedProfile = false;
    QTimer editor;
    connect(&editor, &QTimer::timeout, &alice, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog || dialog->objectName() != QStringLiteral("profileEditor")) return;
        editor.stop();
        auto* name = dialog->findChild<QLineEdit*>(QStringLiteral("profileDisplayName"));
        auto* bio = dialog->findChild<QLineEdit*>(QStringLiteral("profileBio"));
        auto* buttons = dialog->findChild<QDialogButtonBox*>();
        if (name && bio && !name->isReadOnly() && buttons && buttons->button(QDialogButtonBox::Save)) {
            name->setText(displayName);
            bio->setText(QStringLiteral("Desktop test"));
            auto* choose = dialog->findChild<QPushButton*>(QStringLiteral("profileChooseImage"));
            if (choose) {
                selectFileInDialog(alice, avatarPath);
                choose->click();
            }
            editedProfile = true;
            buttons->button(QDialogButtonBox::Save)->click();
        } else {
            dialog->reject();
        }
    });
    editor.start(20);
    ownProfile->click();
    QTRY_VERIFY(editedProfile);
    QTRY_COMPARE(ownProfile->text(), displayName);
    QTRY_VERIFY(widget<QPushButton>(alice, "newChat")->isEnabled());
    openDialog(alice, "newChat", QStringLiteral("bob"));
    auto* aliceSend = widget<QPushButton>(alice, "sendButton");
    QTRY_VERIFY(aliceSend->isVisible() && aliceSend->isEnabled());

    const auto text = QStringLiteral("Привет, Bob! <b>Текст</b>");
    sendMessage(alice, text);
    auto* bobsChats = widget<QListWidget>(bob, "chatList");
    QTRY_COMPARE(bobsChats->count(), 1);
    bobsChats->setCurrentRow(0);
    auto* bobsTranscript = widget<QTextBrowser>(bob, "transcript");
    QTRY_VERIFY(bobsTranscript->toPlainText().contains(text));
    QTRY_COMPARE(widget<QLabel>(bob, "chatTitle")->text(), displayName);
    const auto hasAvatar = [&] {
        const auto image = widget<QLabel>(bob, "chatAvatar")->pixmap().toImage();
        if (image.isNull()) return false;
        const auto color = image.pixelColor(image.width() / 2, image.height() / 2);
        return color.red() > 190 && color.green() < 80 && color.blue() < 80;
    };
    QTRY_VERIFY(hasAvatar());
    QTRY_VERIFY(widget<QLineEdit>(alice, "composer")->text().isEmpty());

    bob.activateWindow();
    QTRY_VERIFY(widget<QPushButton>(bob, "newChat")->isEnabled());
    QVERIFY(triggerMessageAction(bob, text, QStringLiteral("Copy message")));
    QCOMPARE(QApplication::clipboard()->text(), text);
    QVERIFY(triggerMessageAction(bob, text, QStringLiteral("High"), QStringLiteral("Organize message")));
    auto* conversationTabs = widget<QTabBar>(bob, "conversationTabs");
    conversationTabs->setCurrentIndex(1);
    auto* importantMessages = widget<QTreeWidget>(bob, "importantMessages");
    QVERIFY(importantMessages->isVisible());
    QCOMPARE(importantMessages->topLevelItemCount(), 1);
    QCOMPARE(importantMessages->topLevelItem(0)->text(0), QStringLiteral("High"));
    QCOMPARE(importantMessages->topLevelItem(0)->child(0)->text(0), text);
    conversationTabs->setCurrentIndex(0);
    QVERIFY(triggerMessageAction(bob, text, QStringLiteral("Reply")));
    QVERIFY(widget<QPushButton>(bob, "replyPreview")->isVisible());
    const auto reply = QStringLiteral("Reply from Bob");
    sendMessage(bob, reply);
    auto* alicesTranscript = widget<QTextBrowser>(alice, "transcript");
    QTRY_VERIFY(alicesTranscript->toPlainText().contains(reply));
    QVERIFY(alicesTranscript->toPlainText().contains(QStringLiteral("Reply to %1:").arg(displayName)));
    QVERIFY(alicesTranscript->toHtml().contains(QStringLiteral("termess-reply:1")));
    QTRY_VERIFY(!widget<QPushButton>(bob, "replyPreview")->isVisible());
    QTRY_VERIFY(widget<QPushButton>(bob, "newChat")->isEnabled());
    QVERIFY(triggerMessageAction(bob, text, QStringLiteral("Pin message")));
    QTRY_VERIFY(widget<QPushButton>(alice, "pinnedMessages")->isVisible());
    QTRY_VERIFY(widget<QPushButton>(bob, "newChat")->isEnabled());
    QVERIFY(triggerMessageAction(bob, text, QStringLiteral("Like"), QStringLiteral("React")));
    QTRY_VERIFY(alicesTranscript->toHtml().contains(QStringLiteral("termess-emoji:/like.png")));
    QTRY_VERIFY(widget<QPushButton>(bob, "newChat")->isEnabled());
    QVERIFY(triggerMessageAction(bob, text, QStringLiteral("More emoji…"), QStringLiteral("React"), [] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (dialog && dialog->objectName() == QStringLiteral("emojiReactionDialog")) {
            for (auto* emoji : dialog->findChildren<QPushButton*>()) {
                if (emoji->accessibleName() == QStringLiteral("🔥") && !emoji->icon().isNull()) {
                    emoji->click();
                    return;
                }
            }
            dialog->reject();
        }
    }));
    QTRY_VERIFY(alicesTranscript->toHtml().contains(QStringLiteral("termess-emoji:/fire.png")));
    QTRY_VERIFY(widget<QPushButton>(bob, "newChat")->isEnabled());
    QVERIFY(triggerMessageAction(bob, text, QStringLiteral("Forward message…"), {},
        forwardDialogInput(QStringLiteral("alice"), true)));
    QTRY_VERIFY(alicesTranscript->toPlainText().contains(QStringLiteral("Forwarded from alice")));
    QVERIFY(alicesTranscript->toHtml().contains(QStringLiteral("termess-author:alice")));
    QTRY_VERIFY(widget<QPushButton>(bob, "newChat")->isEnabled());
    QVERIFY(triggerMessageAction(bob, text, QStringLiteral("Forward message…"), {},
        forwardDialogInput(QStringLiteral("alice"), false)));
    QTRY_COMPARE(alicesTranscript->toPlainText().count(text), 3);
    QVERIFY(!alicesTranscript->toPlainText().contains(QStringLiteral("Forwarded message")));
    QCOMPARE(alicesTranscript->toHtml().count(QStringLiteral("termess-author:alice")), 1);

    const auto latest = QStringLiteral("A newer message");
    QTRY_VERIFY(widget<QPushButton>(alice, "sendButton")->isEnabled());
    sendMessage(alice, latest);
    QTRY_VERIFY(bobsTranscript->toPlainText().contains(latest));
    QTRY_VERIFY(widget<QPushButton>(bob, "newChat")->isEnabled());
    QVERIFY(triggerMessageAction(bob, latest, QStringLiteral("Pin message")));
    auto* pinnedPreview = widget<QPushButton>(alice, "pinnedPreview");
    QTRY_COMPARE(pinnedPreview->text(), latest);
    QTRY_VERIFY(widget<QPushButton>(bob, "newChat")->isEnabled());
    QVERIFY(triggerMessageAction(bob, text, QStringLiteral("Unpin message")));
    QTRY_VERIFY(widget<QPushButton>(bob, "newChat")->isEnabled());
    QVERIFY(triggerMessageAction(bob, text, QStringLiteral("Pin message")));
    QCOMPARE(pinnedPreview->text(), latest);
    pinnedPreview->click();
    QVERIFY(alicesTranscript->textCursor().block().text().startsWith(latest));
    QVERIFY(triggerMessageAction(alice, reply, QStringLiteral("Delete for me")));
    QVERIFY(!alicesTranscript->toPlainText().contains(reply));
    QVERIFY(bobsTranscript->toPlainText().contains(reply));
    QTRY_VERIFY(widget<QPushButton>(bob, "newChat")->isEnabled());
    QVERIFY(triggerMessageAction(bob, reply, QStringLiteral("Delete for everyone")));
    QTRY_VERIFY(bobsTranscript->toPlainText().contains(QStringLiteral("Message deleted")));

    const auto path = directory.filePath(QStringLiteral("данные.bin"));
    QByteArray payload(1741, '\0');
    for (qsizetype i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<char>(i % 251);
    }
    {
        QFile selected(path);
        QVERIFY(selected.open(QIODevice::WriteOnly));
        QCOMPARE(selected.write(payload), payload.size());
    }

    auto* attach = widget<QPushButton>(alice, "attachButton");
    QTRY_VERIFY(attach->isEnabled());
    QTRY_VERIFY(!attach->toolTip().isEmpty());
    const auto caption = QStringLiteral("Подпись к вложению");
    selectFileInDialog(alice, path);
    attach->click();
    auto* attachmentDraft = widget<QListWidget>(alice, "attachmentDraft");
    QCOMPARE(attachmentDraft->count(), 1);
    QVERIFY(!bobsTranscript->toPlainText().contains(QStringLiteral("данные.bin")));
    sendMessage(alice, caption);
    QTRY_VERIFY(bobsTranscript->toPlainText().contains(QStringLiteral("данные.bin")));
    QVERIFY(bobsTranscript->toPlainText().contains(caption));
    QTRY_COMPARE(attach->accessibleName(), QStringLiteral("Attach file…"));
    QTRY_VERIFY(widget<QPushButton>(bob, "newChat")->isEnabled());
    QVERIFY(triggerMessageAction(bob, QStringLiteral("данные.bin"), QStringLiteral("Pin message")));
    QTRY_COMPARE(widget<QPushButton>(alice, "pinnedPreview")->text(), caption);
    const QRegularExpression linkPattern(QStringLiteral(R"rx(href="(termess-attachment:[0-9]+)")rx"));
    const auto link = linkPattern.match(bobsTranscript->toHtml());
    QVERIFY(link.hasMatch());
    const auto savePath = directory.filePath(QStringLiteral("received.bin"));
    selectFileInDialog(bob, savePath);
    QVERIFY(QMetaObject::invokeMethod(bobsTranscript, "anchorClicked", Qt::DirectConnection,
        Q_ARG(QUrl, QUrl(link.captured(1)))));
    QFile saved(savePath);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    QCOMPARE(saved.readAll(), payload);
    QVERIFY(bobsTranscript->toPlainText().contains(QStringLiteral("Show in folder")));
    QVERIFY(triggerMessageAction(bob, caption, QStringLiteral("Forward attachment…"), {},
        forwardDialogInput(QStringLiteral("alice"), false)));
    QTRY_COMPARE(alicesTranscript->toPlainText().count(caption), 2);

    QTRY_VERIFY(widget<QAction>(bob, "joinRoom")->isEnabled());
    openDialog(alice, "joinRoom", QStringLiteral("team"));
    openDialog(bob, "joinRoom", QStringLiteral("team"));
    QTRY_COMPARE(bobsChats->count(), 2);
    auto* alicesChats = widget<QListWidget>(alice, "chatList");
    QTRY_COMPARE(alicesChats->count(), 2);
    QTRY_VERIFY(aliceSend->isEnabled());
    sendMessage(alice, QStringLiteral("Hello room"));
    QTRY_VERIFY(bobsTranscript->toPlainText().contains(QStringLiteral("Hello room")));
    QTRY_VERIFY(!bobsTranscript->toPlainText().contains(QStringLiteral("данные.bin")));
    selectFileInDialog(alice, path);
    attach->click();
    const auto secondPath = directory.filePath(QStringLiteral("second.bin"));
    QVERIFY(QFile::copy(path, secondPath));
    QMimeData dropData;
    dropData.setUrls({QUrl::fromLocalFile(secondPath)});
    QDragEnterEvent drag(QPoint(40, 100), Qt::CopyAction, &dropData, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&alice, &drag);
    QVERIFY(drag.isAccepted());
    QDropEvent drop(QPointF(40, 100), Qt::CopyAction, &dropData, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&alice, &drop);
    QVERIFY(drop.isAccepted());
    QCOMPARE(attachmentDraft->count(), 2);
    const auto batchCaption = QStringLiteral("Caption shared by two files");
    sendMessage(alice, batchCaption);
    QTRY_VERIFY(bobsTranscript->toPlainText().contains(QStringLiteral("данные.bin")));
    QTRY_VERIFY(bobsTranscript->toPlainText().contains(QStringLiteral("second.bin")));
    QTRY_COMPARE(bobsTranscript->toPlainText().count(batchCaption), 1);

    auto* disconnect = bob.findChild<QAction*>(QStringLiteral("disconnectAction"));
    QVERIFY(disconnect);
    disconnect->trigger();
    ChatWindow restored;
    login(restored, port, QStringLiteral("bob"), bobKey);
    QTRY_VERIFY(widget<QPushButton>(restored, "newChat")->isVisible());
    openDialog(restored, "newChat", QStringLiteral("alice"));
    QTRY_VERIFY(widget<QTextEdit>(restored, "transcript")->toPlainText().contains(text));
    auto* calendar = widget<QPushButton>(restored, "chatCalendar");
    QTRY_VERIFY(calendar->isEnabled());
    QTimer::singleShot(0, &restored, [] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto* dates = dialog->findChild<QCalendarWidget*>(QStringLiteral("messageCalendar"));
        if (!dates) { dialog->reject(); return; }
        dates->setSelectedDate(QDate::currentDate());
        dialog->accept();
    });
    calendar->click();
    QTRY_VERIFY(calendar->isEnabled());
    QVERIFY(widget<QTextEdit>(restored, "transcript")->textCursor().block().text().contains(text));
    QVERIFY(!widget<QTextEdit>(restored, "transcript")->toPlainText().contains(QStringLiteral("данные.bin")));
    QTRY_VERIFY(widget<QPushButton>(restored, "pinnedMessages")->isVisible());
    widget<QTabBar>(restored, "conversationTabs")->setCurrentIndex(1);
    const auto* restoredPriority = widget<QTreeWidget>(restored, "importantMessages")->topLevelItem(0);
    QVERIFY(restoredPriority && restoredPriority->childCount() == 1);
    QCOMPARE(restoredPriority->child(0)->text(0), text);
    QVERIFY(widget<QTextEdit>(restored, "transcript")->toPlainText().contains(QStringLiteral("Forwarded from alice")));

    server.terminate();
    QVERIFY(server.waitForFinished());
}

QTEST_MAIN(DesktopTest)
#include "desktop_test.moc"
