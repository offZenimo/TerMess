#include "chat_window.hpp"

#include "appearance.hpp"
#include "protocol.hpp"

#ifdef TERMESS_DESKTOP_BLUETOOTH
#include "bluetooth_dialog.hpp"
#endif

#include <QActionGroup>
#include <QApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QHostAddress>
#include <QImageReader>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStatusBar>
#include <QSystemTrayIcon>
#include <QTabBar>
#include <QTextCursor>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace {

QByteArray takeField(QByteArray& line) {
    const auto space = line.indexOf(' ');
    if (space < 0) {
        return std::exchange(line, {});
    }
    const auto field = line.left(space);
    line.remove(0, space + 1);
    return field;
}

bool validName(const QString& name) {
    return protocol::isValidName(name.toUtf8().toStdString());
}

QString reactionIcon(const QByteArray& code) {
    const auto emoji = protocol::reactionEmoji(
        std::string_view(code.constData(), static_cast<std::size_t>(code.size())));
    return QString::fromUtf8(emoji.data(), static_cast<qsizetype>(emoji.size()));
}

QString chatKey(const QString& name, bool room) {
    return (room ? QStringLiteral("#") : QStringLiteral("@")) + name;
}

constexpr qsizetype maxVisibleMessages = 250;

}  // namespace

ChatWindow::ChatWindow() {
    setWindowTitle(QStringLiteral("TerMess"));
    setWindowIcon(desktopIcon());

    pages_ = new QStackedWidget;
    pages_->addWidget(buildLogin());
    pages_->addWidget(buildChats());
    setCentralWidget(pages_);
    networkMode_ = new QLabel;
    networkMode_->setObjectName(QStringLiteral("networkMode"));
    networkMode_->setAccessibleName(tr("Network mode"));
    accountLabel_ = new QLabel;
    accountLabel_->setObjectName(QStringLiteral("activeAccount"));
    accountLabel_->setTextFormat(Qt::PlainText);
    accountLabel_->hide();
    statusBar()->addWidget(accountLabel_);
    statusBar()->addPermanentWidget(networkMode_, 1);
    updateNetworkMode(connection_.mode());
    connect(&connection_, &ServerConnection::modeChanged, this, &ChatWindow::updateNetworkMode);
    buildMenus();
    setupTray();
    setMinimumSize(420, 400);
    resize(960, 640);
    nickname_->setFocus();

    requestTimer_.setSingleShot(true);
    visibilityTimer_.setSingleShot(true);
    connect(&visibilityTimer_, &QTimer::timeout, this, &ChatWindow::runChatRequests);
    connect(&requestTimer_, &QTimer::timeout, this, [this] {
        endSession(tr("The server did not finish the request. Reconnect to continue."));
        connection_.close();
    });
    connect(&connection_, &ServerConnection::closed, this, [this](const QString& reason) {
        if (signedIn_ || !connect_->isEnabled()) {
            endSession(reason);
        }
    });
    connect(&connection_, &ServerConnection::signedIn, this, [this] {
        signedIn_ = true;
        lastNotification_.invalidate();
        syncTray();
        pages_->setCurrentIndex(1);
        setSidebarVisible(true);
        const auto accountLabel = account_ ? tr("Account: %1") : tr("Guest: %1");
        accountLabel_->setText(accountLabel.arg(self_));
        accountLabel_->show();
        feedback_->clear();
        newChat_->setFocus();
        refreshControls();
    });
    connect(&connection_, &ServerConnection::response, this, &ChatWindow::handleResponse);
    connect(&connection_, &ServerConnection::fileSupportChanged, this, &ChatWindow::refreshControls);
    connect(&attachments_, &AttachmentTransfer::sendingChanged, this, &ChatWindow::refreshControls);
    connect(&attachments_, &AttachmentTransfer::problem, feedback_, &QLabel::setText);
    connect(&attachments_, &AttachmentTransfer::sent, this,
        [this](const QString& chat, const QString& name, const QString& caption, qint64 size, quint64 id, bool forwarded) {
            if (chat != chatKey(self_, false)) {
                showAttachment(chat, self_, name, caption, size, id);
            }
            if (!forwarded && !caption.isEmpty()) {
                if (auto target = chats_.find(chat); target != chats_.end() && target->draft == caption) {
                    target->draft.clear();
                    if (chat == activeChat_) {
                        composer_->clear();
                    }
                }
            }
        });
    connect(&attachments_, &AttachmentTransfer::received, this,
        [this](const QString& sender, const QString& room, const QString& name, const QString& caption,
            qint64 size, quint64 id) {
            const bool isRoom = !room.isEmpty();
            const auto key = ensureChat(isRoom ? room : sender, isRoom);
            showAttachment(key, sender, name, caption, size, id);
        });
}

QWidget* ChatWindow::buildLogin() {
    auto* page = new QWidget;
    auto* outer = new QGridLayout(page);
    auto* card = new QWidget;
    card->setMinimumWidth(360);
    card->setMaximumWidth(420);
    outer->addWidget(card, 0, 0, Qt::AlignCenter);
    auto* layout = new QVBoxLayout(card);
    layout->setSpacing(12);
    auto* brand = new QLabel(QStringLiteral("TerMess"));
    brand->setObjectName(QStringLiteral("brand"));
    layout->addWidget(brand);

    auto* form = new QFormLayout;
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    host_ = new QLineEdit(QStringLiteral("127.0.0.1"));
    host_->setObjectName(QStringLiteral("host"));
    port_ = new QSpinBox;
    port_->setObjectName(QStringLiteral("port"));
    port_->setRange(1, 65535);
    port_->setValue(protocol::defaultPort);
    port_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    nickname_ = new QLineEdit;
    nickname_->setObjectName(QStringLiteral("nickname"));
    nickname_->setMaxLength(protocol::maxNameLength);
    nickname_->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("[A-Za-z0-9_]{1,24}")), nickname_));
    key_ = new QLineEdit;
    key_->setObjectName(QStringLiteral("deviceKey"));
    key_->setEchoMode(QLineEdit::Password);
    const auto keyHint = tr("For guest access, leave the device key empty.");
    key_->setAccessibleDescription(keyHint);
    key_->setToolTip(keyHint);
    form->addRow(tr("&Nickname"), nickname_);
    form->addRow(tr("&Server IPv4"), host_);
    form->addRow(tr("&Port"), port_);
    form->addRow(tr("Device &key"), key_);
    layout->addLayout(form);
    auto* keyHelp = new QLabel(keyHint, card);
    keyHelp->setObjectName(QStringLiteral("deviceKeyHelp"));
    keyHelp->setWordWrap(true);
    layout->addWidget(keyHelp);

    connect_ = new QPushButton(tr("Connect"));
    connect_->setObjectName(QStringLiteral("connectButton"));
    connect_->setProperty("primary", true);
    layout->addWidget(connect_);
    loginNotice_ = new QLabel;
    loginNotice_->setTextFormat(Qt::PlainText);
    loginNotice_->setWordWrap(true);
    layout->addWidget(loginNotice_);
    connect(connect_, &QPushButton::clicked, this, &ChatWindow::startSession);
    for (auto* field : {nickname_, host_, key_}) {
        connect(field, &QLineEdit::returnPressed, this, &ChatWindow::startSession);
    }
    return page;
}

QWidget* ChatWindow::buildChats() {
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);

    splitter_ = new QSplitter;
    splitter_->setObjectName(QStringLiteral("workspace"));
    sidebarPanel_ = new QWidget;
    sidebarPanel_->setObjectName(QStringLiteral("sidebarPanel"));
    auto* listLayout = new QVBoxLayout(sidebarPanel_);
    listLayout->setContentsMargins(14, 14, 14, 14);
    auto* listTitle = new QLabel(tr("Chats"));
    listTitle->setProperty("heading", true);
    listLayout->addWidget(listTitle);
    sidebar_ = new QListWidget;
    sidebar_->setObjectName(QStringLiteral("chatList"));
    sidebar_->setAccessibleName(tr("Chat list"));
    listLayout->addWidget(sidebar_, 1);
    newChat_ = new QPushButton(tr("New chat"));
    newChat_->setObjectName(QStringLiteral("newChat"));
    joinRoom_ = new QPushButton(tr("Join room"));
    joinRoom_->setObjectName(QStringLiteral("joinRoom"));
    listLayout->addWidget(newChat_);
    listLayout->addWidget(joinRoom_);

    auto* right = new QWidget;
    auto* conversationLayout = new QVBoxLayout(right);
    conversationLayout->setContentsMargins(18, 14, 18, 14);
    auto* header = new QHBoxLayout;
    toggleChats_ = new QPushButton(tr("Hide chats"));
    toggleChats_->setObjectName(QStringLiteral("toggleChats"));
    toggleChats_->setAccessibleName(tr("Show or hide the chat list"));
    header->addWidget(toggleChats_);
    chatTitle_ = new QLabel;
    chatTitle_->setTextFormat(Qt::PlainText);
    chatTitle_->setProperty("heading", true);
    chatTitle_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    header->addWidget(chatTitle_, 1);
    findButton_ = new QPushButton(tr("Find"));
    findButton_->setObjectName(QStringLiteral("findInChat"));
    header->addWidget(findButton_);
    leaveRoom_ = new QPushButton(tr("Leave room"));
    header->addWidget(leaveRoom_);
    conversationLayout->addLayout(header);
    conversationTabs_ = new QTabBar;
    conversationTabs_->setObjectName(QStringLiteral("conversationTabs"));
    conversationTabs_->addTab(tr("Messages"));
    conversationTabs_->addTab(tr("Important"));
    conversationTabs_->hide();
    conversationLayout->addWidget(conversationTabs_);
    pinnedBar_ = buildPinnedBar();
    conversationLayout->addWidget(pinnedBar_);
    searchBar_ = buildSearchBar();
    conversationLayout->addWidget(searchBar_);
    conversationLayout->addWidget(searchResults_);

    transcript_ = new QTextBrowser;
    transcript_->setOpenLinks(false);
    transcript_->setOpenExternalLinks(false);
    transcript_->setObjectName(QStringLiteral("transcript"));
    transcript_->setAccessibleName(tr("Conversation messages"));
    transcript_->setReadOnly(true);
    transcript_->setContextMenuPolicy(Qt::CustomContextMenu);
    transcript_->viewport()->installEventFilter(this);
    connect(transcript_->verticalScrollBar(), &QScrollBar::valueChanged, this, &ChatWindow::scheduleChatRequests);
    conversationBody_ = new QStackedWidget;
    conversationBody_->addWidget(transcript_);
    importantMessages_ = new QTreeWidget;
    importantMessages_->setObjectName(QStringLiteral("importantMessages"));
    importantMessages_->setAccessibleName(tr("Important messages"));
    importantMessages_->setHeaderHidden(true);
    conversationBody_->addWidget(importantMessages_);
    conversationLayout->addWidget(conversationBody_, 1);
    connect(conversationTabs_, &QTabBar::currentChanged, this, [this](int index) {
        conversationBody_->setCurrentIndex(index);
        if (index == 1) {
            closeSearch();
        }
        renderChat();
        refreshControls();
    });
    connect(importantMessages_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item) {
        if (const auto id = item->data(0, Qt::UserRole).toLongLong(); id != 0) {
            conversationTabs_->setCurrentIndex(0);
            jumpToMessage(id);
        }
    });

    composerBar_ = new QWidget;
    auto* composeLayout = new QHBoxLayout(composerBar_);
    composeLayout->setContentsMargins(0, 0, 0, 0);
    replyBar_ = new QWidget;
    auto* replyLayout = new QHBoxLayout(replyBar_);
    replyLayout->setContentsMargins(0, 0, 0, 0);
    replyPreview_ = new QPushButton(tr("Go to message"));
    replyPreview_->setObjectName(QStringLiteral("replyPreview"));
    auto* cancelReply = new QPushButton(tr("Cancel reply"));
    replyLayout->addWidget(replyPreview_, 1);
    replyLayout->addWidget(cancelReply);
    replyBar_->hide();
    conversationLayout->addWidget(replyBar_);
    connect(replyPreview_, &QPushButton::clicked, this, [this] {
        if (const auto chat = chats_.constFind(activeChat_); chat != chats_.cend()) {
            jumpToMessage(chat->replyTo);
        }
    });
    connect(cancelReply, &QPushButton::clicked, this, [this] {
        if (auto chat = chats_.find(activeChat_); chat != chats_.end()) {
            chat->replyTo = 0;
            refreshControls();
        }
    });
    composer_ = new QLineEdit;
    composer_->setObjectName(QStringLiteral("composer"));
    composer_->setAccessibleName(tr("Message"));
    composer_->setPlaceholderText(tr("Write a message"));
    attach_ = new QPushButton(tr("Attach file…"));
    attach_->setObjectName(QStringLiteral("attachButton"));
    composeLayout->addWidget(attach_);
    composeLayout->addWidget(composer_, 1);
    send_ = new QPushButton(tr("Send"));
    send_->setObjectName(QStringLiteral("sendButton"));
    send_->setFocusPolicy(Qt::TabFocus);
    send_->setProperty("primary", true);
    composeLayout->addWidget(send_);
    conversationLayout->addWidget(composerBar_);
    feedback_ = new QLabel;
    feedback_->setObjectName(QStringLiteral("feedback"));
    feedback_->setTextFormat(Qt::PlainText);
    feedback_->setWordWrap(true);
    conversationLayout->addWidget(feedback_);

    splitter_->addWidget(sidebarPanel_);
    splitter_->addWidget(right);
    splitter_->setSizes({235, 725});
    splitter_->setStretchFactor(1, 1);
    splitter_->setChildrenCollapsible(false);
    layout->addWidget(splitter_);

    connect(newChat_, &QPushButton::clicked, this, [this] { addChat(false); });
    connect(joinRoom_, &QPushButton::clicked, this, [this] { addChat(true); });
    connect(leaveRoom_, &QPushButton::clicked, this, &ChatWindow::leaveRoom);
    connect(findButton_, &QPushButton::clicked, this, &ChatWindow::openSearch);
    connect(transcript_, &QTextBrowser::customContextMenuRequested, this, &ChatWindow::showMessageMenu);
    connect(toggleChats_, &QPushButton::clicked, this, [this] {
        setSidebarVisible(sidebarPanel_->isHidden());
        if (!sidebarPanel_->isHidden()) {
            sidebar_->setFocus();
        }
    });
    connect(sidebar_, &QListWidget::currentItemChanged, this, &ChatWindow::chooseChat);
    connect(composer_, &QLineEdit::returnPressed, this, &ChatWindow::sendMessage);
    connect(send_, &QPushButton::clicked, this, &ChatWindow::sendMessage);
    connect(attach_, &QPushButton::clicked, this, &ChatWindow::chooseAttachment);
    connect(transcript_, &QTextBrowser::anchorClicked, this, &ChatWindow::openMessageLink);
    connect(composer_, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (auto chat = chats_.find(activeChat_); chat != chats_.end()) {
            chat->draft = text;
        }
    });
    return page;
}

void ChatWindow::buildMenus() {
    auto* chat = menuBar()->addMenu(tr("&Chat"));
    auto* newChat = chat->addAction(tr("New chat"), QKeySequence::New, this, [this] {
        if (newChat_->isEnabled() && signedIn_) {
            addChat(false);
        }
    });
    newChat->setToolTip(tr("New chat by nickname"));
    chat->addAction(tr("Notes"), this, [this] {
        if (signedIn_) {
            const auto key = ensureChat(self_, false);
            sidebar_->setCurrentItem(chats_[key].entry);
            composer_->setFocus();
        }
    });
    auto* blockUser = chat->addAction(tr("Block user…"), this, &ChatWindow::chooseUserToBlock);
    auto* blockedUsers = chat->addAction(tr("Blocked users…"), this, [this] {
        blockedUsers_.clear();
        request("BLOCKS", {Command::blockedList, {}, {}, 0});
    });
    connect(chat, &QMenu::aboutToShow, this, [this, blockUser, blockedUsers] {
        const auto enabled = signedIn_ && pending_.command == Command::none;
        blockUser->setEnabled(enabled);
        blockedUsers->setEnabled(enabled);
    });
    chat->addAction(tr("Chat list"), QKeySequence(QStringLiteral("Ctrl+L")), this, [this] {
        if (signedIn_) {
            setSidebarVisible(true);
            sidebar_->setFocus();
        }
    });
#ifdef TERMESS_DESKTOP_BLUETOOTH
    chat->addAction(tr("Bluetooth chat…"), this, [this] {
        auto* dialog = findChild<BluetoothDialog*>();
        if (!dialog) {
            dialog = new BluetoothDialog(signedIn_ ? self_ : nickname_->text(), this);
        }
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
    });
#endif
    chat->addAction(tr("Message field"), QKeySequence(QStringLiteral("Ctrl+M")), this, [this] {
        if (signedIn_ && !activeChat_.isEmpty()) {
            composer_->setFocus();
        }
    });
    findAction_ = chat->addAction(tr("Find in chat"), QKeySequence::Find, this, &ChatWindow::openSearch);
    findAction_->setEnabled(false);
    disconnectAction_ = chat->addAction(tr("Disconnect"), &connection_, &ServerConnection::close);
    disconnectAction_->setObjectName(QStringLiteral("disconnectAction"));
    disconnectAction_->setEnabled(false);
    chat->addAction(tr("Quit"), QKeySequence::Quit, qApp, &QApplication::quit);

    auto* view = menuBar()->addMenu(tr("&View"));
    auto* theme = view->addMenu(tr("Theme"));
    auto* themes = new QActionGroup(theme);
    const auto addTheme = [theme, themes](const QString& label, const QString& value) {
        auto* action = theme->addAction(label);
        action->setCheckable(true);
        action->setChecked(QSettings().value(QStringLiteral("theme"), QStringLiteral("system")) == value);
        themes->addAction(action);
        QObject::connect(action, &QAction::triggered, [value] {
            QSettings settings;
            settings.setValue(QStringLiteral("theme"), value);
            applyAppearance(value, settings.value(QStringLiteral("scale"), 100).toInt());
        });
    };
    addTheme(tr("System"), QStringLiteral("system"));
    addTheme(tr("Light"), QStringLiteral("light"));
    addTheme(tr("Dark"), QStringLiteral("dark"));

    auto* scaleMenu = view->addMenu(tr("Text size"));
    auto* scales = new QActionGroup(scaleMenu);
    for (int scale : {100, 115, 130, 150}) {
        auto* action = scaleMenu->addAction(QStringLiteral("%1%").arg(scale));
        action->setCheckable(true);
        action->setChecked(QSettings().value(QStringLiteral("scale"), 100).toInt() == scale);
        scales->addAction(action);
        connect(action, &QAction::triggered, this, [this, scale] {
            QSettings settings;
            settings.setValue(QStringLiteral("scale"), scale);
            applyAppearance(settings.value(QStringLiteral("theme"), QStringLiteral("system")).toString(), scale);
            renderChat();
        });
    }

    auto* languages = view->addMenu(tr("Language on next launch"));
    auto* languageGroup = new QActionGroup(languages);
    const auto current = QSettings().value(QStringLiteral("language"), QStringLiteral("system")).toString();
    const QList<QPair<QString, QString>> options = {
        {tr("System"), QStringLiteral("system")},
        {QStringLiteral("English"), QStringLiteral("en")},
        {QStringLiteral("Русский"), QStringLiteral("ru")}
    };
    for (const auto& option : options) {
        auto* action = languages->addAction(option.first);
        action->setCheckable(true);
        action->setChecked(current == option.second);
        languageGroup->addAction(action);
        connect(action, &QAction::triggered, this, [language = option.second] {
            QSettings().setValue(QStringLiteral("language"), language);
        });
    }
    notificationsAction_ = view->addAction(tr("Desktop notifications"));
    notificationsAction_->setObjectName(QStringLiteral("desktopNotifications"));
    notificationsAction_->setCheckable(true);
    notificationsAction_->setChecked(QSettings().value(QStringLiteral("desktopNotifications"), true).toBool());
    connect(notificationsAction_, &QAction::toggled, this, [this](bool enabled) {
        QSettings().setValue(QStringLiteral("desktopNotifications"), enabled);
        syncTray();
    });
    minimizeAction_ = view->addAction(tr("Minimize to tray"), this, [this] {
        if (QSystemTrayIcon::isSystemTrayAvailable()) {
            hiddenInTray_ = true;
            syncTray();
            hide();
        }
    });
    minimizeAction_->setEnabled(false);
    connect(view, &QMenu::aboutToShow, this, [this] {
        minimizeAction_->setEnabled(QSystemTrayIcon::isSystemTrayAvailable());
    });

    auto* help = menuBar()->addMenu(tr("&Help"));
    auto* about = help->addAction(tr("About TerMess"), this, [this] {
        QMessageBox dialog(QMessageBox::Information, tr("About TerMess"),
            tr("TerMess v.%1").arg(QCoreApplication::applicationVersion()),
            QMessageBox::Close, this);
        const QStringList authors{
            QStringLiteral("offZenimo"),
            QStringLiteral("mishaniader-png"),
            QStringLiteral("VadimKurlenia")
        };
        QStringList links;
        for (const auto& author : authors) {
            links.append(QStringLiteral("<a href=\"https://github.com/%1\">%1</a>").arg(author));
        }
        dialog.setInformativeText(tr("Authors") + QStringLiteral("<br>") + links.join(QStringLiteral("<br>")));
        dialog.setTextInteractionFlags(Qt::TextBrowserInteraction);
        QFile license(QStringLiteral(":/fonts/OFL.txt"));
        if (license.open(QIODevice::ReadOnly)) {
            dialog.setDetailedText(QString::fromUtf8(license.readAll()));
        }
        dialog.exec();
    });
    about->setMenuRole(QAction::AboutRole);
}

void ChatWindow::setupTray() {
    tray_ = new QSystemTrayIcon(windowIcon(), this);
    tray_->setToolTip(windowTitle());
    auto* menu = new QMenu(this);
    const auto restore = [this] {
        hiddenInTray_ = false;
        showNormal();
        raise();
        activateWindow();
        syncTray();
    };
    menu->addAction(tr("Restore TerMess"), this, restore);
    menu->addAction(tr("Quit"), qApp, &QApplication::quit);
    tray_->setContextMenu(menu);
    connect(tray_, &QSystemTrayIcon::messageClicked, this, restore);
    connect(tray_, &QSystemTrayIcon::activated, this, [restore](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
            restore();
        }
    });
}

void ChatWindow::syncTray() {
    const bool notifications = signedIn_ && notificationsAction_->isChecked() && QSystemTrayIcon::supportsMessages();
    tray_->setVisible(QSystemTrayIcon::isSystemTrayAvailable() && (hiddenInTray_ || notifications));
}

void ChatWindow::notifyIncoming(const Conversation& chat) {
    if (!notificationsAction_->isChecked() || !QSystemTrayIcon::isSystemTrayAvailable() ||
        !QSystemTrayIcon::supportsMessages() ||
        (isVisible() && !isMinimized() && QApplication::applicationState() == Qt::ApplicationActive) ||
        (lastNotification_.isValid() && lastNotification_.elapsed() < 1000)) {
        return;
    }
    syncTray();
    lastNotification_.start();
    const auto title = chat.room ? QStringLiteral("# ") + chat.name : chat.name;
    tray_->showMessage(windowTitle(), tr("New message in %1").arg(title), QSystemTrayIcon::Information);
}

void ChatWindow::updateNetworkMode(ServerConnection::Mode mode) {
    using Mode = ServerConnection::Mode;
    switch (mode) {
    case Mode::offline:
        networkMode_->setText(tr("Disconnected"));
        break;
    case Mode::connecting:
        networkMode_->setText(tr("TCP · Connecting"));
        break;
    case Mode::loopback:
        networkMode_->setText(tr("TCP · This computer"));
        break;
    case Mode::lan:
        networkMode_->setText(tr("TCP · Local network"));
        break;
    case Mode::network:
        networkMode_->setText(tr("TCP · Network"));
        break;
    }
}

void ChatWindow::setSidebarVisible(bool visible) {
    sidebarPanel_->setVisible(visible);
    toggleChats_->setText(visible ? tr("Hide chats") : tr("Show chats"));
    if (visible) {
        splitter_->setSizes({235, qMax(185, width() - 235)});
    }
}

void ChatWindow::updateLayout() {
    const bool narrow = width() < 700;
    if (compact_ != narrow) {
        compact_ = narrow;
        setSidebarVisible(!compact_);
    }
}

void ChatWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    updateLayout();
}

void ChatWindow::markActiveChatRead() {
    if (auto chat = chats_.find(activeChat_); chat != chats_.end()) {
        chat->unread = 0;
        updateEntry(*chat);
        scheduleChatRequests();
    }
}

bool ChatWindow::eventFilter(QObject* watched, QEvent* event) {
    if (transcript_ && watched == transcript_->viewport() &&
        (event->type() == QEvent::Resize || event->type() == QEvent::Show)) {
        scheduleChatRequests();
    }
    return QMainWindow::eventFilter(watched, event);
}

void ChatWindow::scheduleChatRequests() {
    if (signedIn_ && !visibilityTimer_.isActive()) {
        visibilityTimer_.start(0);
    }
}

bool ChatWindow::messageBodyVisible(int position) const {
    QTextCursor cursor(transcript_->document());
    cursor.setPosition(position);
    const auto top = transcript_->cursorRect(cursor).top();
    cursor.movePosition(QTextCursor::EndOfBlock);
    const auto bottom = transcript_->cursorRect(cursor).bottom();
    return top < transcript_->viewport()->height() && bottom >= 0;
}

void ChatWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (signedIn_ && (event->type() == QEvent::ActivationChange || event->type() == QEvent::WindowStateChange)) {
        QTimer::singleShot(0, this, [this] {
            if (signedIn_ && isActiveWindow() && isVisible() && !isMinimized()) {
                markActiveChatRead();
            }
        });
    }
}

void ChatWindow::startSession() {
    if (!connect_->isEnabled()) {
        return;
    }
    const QHostAddress address(host_->text().trimmed());
    if (!validName(nickname_->text()) || address.protocol() != QAbstractSocket::IPv4Protocol) {
        loginNotice_->setText(tr("Enter a nickname and a numeric IPv4 address."));
        return;
    }
    const auto key = key_->text().trimmed().toLatin1();
    if (!key.isEmpty() && (address != QHostAddress::LocalHost ||
                           !protocol::isValidDeviceKey(key.toStdString()))) {
        loginNotice_->setText(tr("Use a 64-digit lowercase hex key with server 127.0.0.1."));
        return;
    }
    self_ = nickname_->text();
    account_ = !key.isEmpty();
    hiddenMessages_.clear();
    messagePriorities_.clear();
    hiddenMessagesSetting_.clear();
    importantMessagesSetting_.clear();
    if (account_) {
        const auto scope = QStringLiteral("%1/%2/%3").arg(address.toString()).arg(port_->value()).arg(self_);
        hiddenMessagesSetting_ = QStringLiteral("hiddenMessages/") + scope;
        importantMessagesSetting_ = QStringLiteral("importantMessages/") + scope;
        const auto saved = QSettings().value(hiddenMessagesSetting_).toStringList();
        for (const auto& id : saved) {
            if (const auto value = id.toLongLong(); value > 0) {
                hiddenMessages_.insert(value);
            }
        }
        const auto priorities = QSettings().value(importantMessagesSetting_).toMap();
        for (auto item = priorities.cbegin(); item != priorities.cend(); ++item) {
            const auto id = item.key().toLongLong();
            const auto level = item.value().toInt();
            if (id > 0 && level > 0 && level <= 3) {
                messagePriorities_.insert(id, level);
            }
        }
    }
    connect_->setEnabled(false);
    loginNotice_->setText(tr("Connecting…"));
    connection_.open(address, static_cast<quint16>(port_->value()), self_.toLatin1(), key);
    key_->clear();
}

void ChatWindow::endSession(const QString& reason) {
    signedIn_ = false;
    accountLabel_->clear();
    accountLabel_->hide();
    syncTray();
    attachments_.reset();
    blockedUsers_.clear();
    savedAttachments_.clear();
    requestTimer_.stop();
    pending_ = {};
    history_.clear();
    activeChat_.clear();
    importantMessages_->clear();
    closeSearch();
    chats_.clear();
    {
        const QSignalBlocker blocker(sidebar_);
        sidebar_->clear();
    }
    composer_->clear();
    transcript_->clear();
    pages_->setCurrentIndex(0);
    disconnectAction_->setEnabled(false);
    loginNotice_->setText(reason);
    connect_->setEnabled(true);
    connect_->setFocus();
}

void ChatWindow::addChat(bool room) {
    bool accepted = false;
    const auto name = QInputDialog::getText(this, room ? tr("Join room") : tr("New chat"),
        room ? tr("Room name") : tr("Recipient nickname"), QLineEdit::Normal, {}, &accepted).trimmed();
    if (!accepted || !signedIn_) {
        return;
    }
    if (!validName(name)) {
        feedback_->setText(tr("Use 1–24 Latin letters, digits or underscores."));
        return;
    }
    const auto key = chatKey(name, room);
    if (room && !chats_.contains(key)) {
        request("JOIN " + name.toLatin1(), {Command::join, key, {}, 0});
    } else {
        const auto chat = ensureChat(name, room);
        sidebar_->setCurrentItem(chats_[chat].entry);
        composer_->setFocus();
    }
}

void ChatWindow::leaveRoom() {
    const auto chat = chats_.constFind(activeChat_);
    if (chat != chats_.cend() && chat->room) {
        request("LEAVE " + chat->name.toLatin1(), {Command::leave, activeChat_, {}, 0});
    }
}

QString ChatWindow::ensureChat(const QString& name, bool room) {
    const auto key = chatKey(name, room);
    if (chats_.contains(key)) {
        return key;
    }
    Conversation chat;
    chat.name = name;
    chat.room = room;
    chat.entry = new QListWidgetItem;
    chat.entry->setData(Qt::UserRole, key);
    updateEntry(chat);
    chats_.insert(key, chat);
    sidebar_->addItem(chat.entry);
    return key;
}

void ChatWindow::updateEntry(Conversation& chat) {
    QString text = chat.room ? QStringLiteral("# ") + chat.name : chat.name == self_ ? tr("Notes") : chat.name;
    if (chat.unread) {
        text += tr(" (%1 unread)").arg(chat.unread);
    }
    chat.entry->setText(text);
}

void ChatWindow::chooseChat() {
    const auto* entry = sidebar_->currentItem();
    activeChat_ = entry ? entry->data(Qt::UserRole).toString() : QString{};
    if (conversationTabs_->currentIndex() != 0) {
        const QSignalBlocker tabs(conversationTabs_);
        conversationTabs_->setCurrentIndex(0);
        conversationBody_->setCurrentIndex(0);
    }
    searchInput_->clear();
    searchStatus_->clear();
    if (activeChat_.isEmpty()) {
        closeSearch();
    }
    if (auto chat = chats_.find(activeChat_); chat != chats_.end()) {
        chat->unread = 0;
        updateEntry(*chat);
        composer_->setText(chat->draft);
    } else {
        composer_->clear();
    }
    if (compact_ && !activeChat_.isEmpty()) {
        setSidebarVisible(false);
        composer_->setFocus();
    }
    renderChat(true);
    refreshControls();
    runChatRequests();
}

void ChatWindow::sendMessage() {
    auto chat = chats_.find(activeChat_);
    if (!signedIn_ || pending_.command != Command::none || chat == chats_.end()) {
        return;
    }
    const auto body = composer_->text();
    const auto encoded = body.toUtf8();
    if (body.trimmed().isEmpty()) {
        return;
    }
    if (std::any_of(encoded.begin(), encoded.end(), [](unsigned char ch) { return ch < 32 || ch == 127; })) {
        feedback_->setText(tr("Send a single line of text."));
        return;
    }
    QByteArray wire;
    if (chat->replyTo != 0) {
        wire = "REPLY " + chat->name.toLatin1() + ' ' + QByteArray::number(chat->replyTo) + ' ' + encoded;
    } else {
        wire = (chat->room ? "POST " : "SEND2 ") + chat->name.toLatin1() + ' ' + encoded;
    }
    if (wire.size() > static_cast<qsizetype>(protocol::maxLineLength)) {
        feedback_->setText(tr("This message exceeds the server's UTF-8 length limit."));
        return;
    }
    request(wire, {Command::send, activeChat_, body, chat->replyTo});
}

void ChatWindow::chooseAttachment() {
    if (attachments_.isSending()) {
        attachments_.cancelSend();
        return;
    }
    const auto chat = activeChat_;
    if (!signedIn_ || !connection_.supportsFiles() || !chats_.contains(chat)) {
        return;
    }
    const auto path = QFileDialog::getOpenFileName(this, tr("Choose a file to send"),
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
    if (!path.isEmpty() && signedIn_ && chats_.contains(chat)) {
        feedback_->clear();
        const auto caption = connection_.supportsExtendedFiles() ? chats_[chat].draft : QString{};
        attachments_.sendFile(path, chat, caption);
    }
}

void ChatWindow::saveAttachment(const QUrl& link) {
    if (link.scheme() != QStringLiteral("termess-attachment")) {
        return;
    }
    bool valid = false;
    const auto id = link.path().toULongLong(&valid);
    if (valid && savedAttachments_.contains(id)) {
        previewAttachment(id);
        return;
    }
    const auto attachment = valid ? attachments_.cachedFile(id) : std::nullopt;
    if (!attachment) {
        feedback_->setText(tr("This attachment is no longer available."));
        return;
    }
    const QDir downloads(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
    const auto path = QFileDialog::getSaveFileName(this, tr("Save attachment"), downloads.filePath(attachment->name));
    if (path.isEmpty()) {
        return;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(attachment->contents) != attachment->contents.size() ||
        !file.commit()) {
        feedback_->setText(tr("Could not save the attachment."));
        return;
    }
    savedAttachments_.insert(id, path);
    feedback_->setText(tr("Attachment saved."));
    renderChat();
}

void ChatWindow::previewAttachment(quint64 id) {
    const QFileInfo file(savedAttachments_.value(id));
    if (!file.isFile()) {
        savedAttachments_.remove(id);
        renderChat();
        feedback_->setText(tr("The saved file is no longer available."));
        return;
    }
    QImageReader reader(file.absoluteFilePath());
    if (!reader.canRead() || !reader.size().isValid()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(file.absolutePath()));
        return;
    }
    const auto size = reader.size();
    if (size.width() > 720 || size.height() > 480) {
        reader.setScaledSize(size.scaled(720, 480, Qt::KeepAspectRatio));
    }
    const auto image = reader.read();
    if (image.isNull()) {
        feedback_->setText(tr("Could not preview the image."));
        return;
    }
    QDialog preview(this);
    preview.setWindowTitle(file.fileName());
    auto* layout = new QVBoxLayout(&preview);
    auto* label = new QLabel(&preview);
    label->setPixmap(QPixmap::fromImage(image));
    layout->addWidget(label);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &preview);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &preview, &QDialog::reject);
    preview.exec();
}

void ChatWindow::showAttachment(const QString& chat, const QString& sender, const QString& name,
                                const QString& caption, qint64 size, quint64 id) {
    if (!chats_.contains(chat)) {
        return;
    }
    const auto sizeLabel = QLocale().formattedDataSize(size, 1, QLocale::DataSizeIecFormat);
    Message message{0, sender, tr("File: %1 (%2)").arg(name, sizeLabel), {}, false, 0, id};
    message.attachmentCaption = caption.simplified();
    appendMessage(chat, std::move(message), sender != self_);
}

bool ChatWindow::request(const QByteArray& wire, Request pending) {
    if (pending_.command != Command::none || !connection_.send(wire)) {
        return false;
    }
    if (pending.command != Command::read) {
        feedback_->clear();
    }
    pending_ = std::move(pending);
    requestTimer_.start(5000);
    refreshControls();
    return true;
}

void ChatWindow::completeSend(qint64 id) {
    // When sending to oneself, the inbound event may already have added this message.
    if (!findMessage(id)) {
        const auto replyTo = pending_.command == Command::send ? pending_.messageId : 0;
        appendMessage(pending_.chat, {id, self_, pending_.body, "SENT", false, replyTo}, false);
    }
    auto& draft = chats_[pending_.chat].draft;
    if (pending_.command == Command::send && draft == pending_.body) {
        draft.clear();
        if (pending_.chat == activeChat_) {
            composer_->clear();
        }
    }
    if (pending_.command == Command::send && chats_[pending_.chat].replyTo == pending_.messageId) {
        chats_[pending_.chat].replyTo = 0;
    }
    finishRequest();
}

void ChatWindow::finishRequest(const QString& error) {
    requestTimer_.stop();
    pending_ = {};
    if (!error.isEmpty()) {
        feedback_->setText(error);
    }
    refreshControls();
    runChatRequests();
}

void ChatWindow::runChatRequests() {
    auto chat = chats_.find(activeChat_);
    if (!signedIn_ || pending_.command != Command::none || chat == chats_.end() || chat->room) {
        return;
    }
    if (account_ && !chat->historyLoaded) {
        history_.clear();
        chat->historyLoaded = true;
        request("HISTORY " + chat->name.toLatin1(), {Command::history, activeChat_, {}, 0});
        return;
    }
    if (!isVisible() || isMinimized() || !isActiveWindow() ||
        !transcript_->isVisible() || bodyOffsets_.size() != chat->messages.size()) {
        return;
    }
    for (qsizetype i = 0; i < chat->messages.size(); ++i) {
        const auto& message = chat->messages[i];
        if (message.id != 0 && message.sender != self_ && !message.deleted &&
            (message.status == "SENT" || message.status == "DELIVERED") &&
            messageBodyVisible(bodyOffsets_.at(i))) {
            request("READ " + QByteArray::number(message.id), {Command::read, activeChat_, {}, message.id});
            return;
        }
    }
}

void ChatWindow::refreshControls() {
    const auto chat = chats_.constFind(activeChat_);
    const bool hasChat = chat != chats_.cend();
    const bool reading = conversationTabs_->currentIndex() == 0;
    const bool idle = signedIn_ && pending_.command == Command::none;
    const auto title = !hasChat ? tr("Messages") : chat->room ? QStringLiteral("# ") + chat->name
        : chat->name == self_ ? tr("Notes") : chat->name;
    chatTitle_->setText(title);
    chatTitle_->setToolTip(title);
    conversationTabs_->setVisible(hasChat && !chat->room);
    disconnectAction_->setEnabled(signedIn_);
    findAction_->setEnabled(hasChat && reading);
    findButton_->setVisible(hasChat && reading);
    composerBar_->setVisible(hasChat && reading);
    replyBar_->setVisible(hasChat && reading && chat->replyTo != 0);
    if (hasChat && chat->replyTo != 0) {
        replyPreview_->setText(tr("Reply to #%1").arg(chat->replyTo));
    }
    composer_->setEnabled(hasChat);
    send_->setEnabled(idle && hasChat);
    attach_->setEnabled(signedIn_ && (attachments_.isSending() || (hasChat && connection_.supportsFiles())));
    attach_->setText(attachments_.isSending() ? tr("Cancel file") : tr("Attach file…"));
    attach_->setToolTip(!connection_.supportsFiles() ? tr("This server does not support attachments.")
        : connection_.supportsExtendedFiles() ? tr("Text in the message field becomes a file caption.") : QString{});
    newChat_->setEnabled(idle);
    joinRoom_->setEnabled(idle);
    leaveRoom_->setVisible(hasChat && chat->room);
    leaveRoom_->setEnabled(idle);
}

void ChatWindow::appendMessage(const QString& key, Message message, bool incoming) {
    if (hiddenMessages_.contains(message.id)) {
        return;
    }
    auto& chat = chats_[key];
    if (chat.messages.size() >= maxVisibleMessages) {
        chat.messages.removeFirst();
    }
    chat.messages.append(std::move(message));
    if (key == activeChat_) {
        renderChat();
    }
    if (incoming && (key != activeChat_ || !isVisible() || isMinimized() || !isActiveWindow())) {
        ++chat.unread;
        updateEntry(chat);
        notifyIncoming(chat);
    }
}

ChatWindow::Message* ChatWindow::findMessage(qint64 id) {
    if (id == 0) {
        return nullptr;
    }
    for (auto& chat : chats_) {
        const auto match = std::find_if(chat.messages.begin(), chat.messages.end(),
            [id](const Message& message) { return message.id == id; });
        if (match != chat.messages.end()) {
            return &*match;
        }
    }
    return nullptr;
}

void ChatWindow::handleMessage(const QByteArray& command, const QByteArray& fields) {
    auto rest = fields;
    const bool room = command == "ROOM";
    const auto roomName = room ? QString::fromLatin1(takeField(rest)) : QString{};
    const auto id = command == "MSG2" ? takeField(rest).toLongLong() : 0;
    const auto sender = QString::fromLatin1(takeField(rest));
    const auto reply = command == "MSG2" ? takeField(rest).toLongLong() : 0;
    if (!validName(sender) || (room && !validName(roomName)) || (command == "MSG2" && id == 0)) {
        return;
    }
    if (id != 0 && findMessage(id)) {
        return;
    }
    const auto key = ensureChat(room ? roomName : sender, room);
    appendMessage(key, {id, sender, QString::fromUtf8(rest), "SENT", false, reply}, true);
    if (id != 0 && sender != self_) {
        connection_.send("ACK " + QByteArray::number(id));
    }
    scheduleChatRequests();
}

void ChatWindow::handleState(qint64 id, const QByteArray& status) {
    if (id == 0) {
        return;
    }
    if (pending_.command == Command::send && pending_.chat.startsWith(QLatin1Char('@')) && status == "SENT") {
        completeSend(id);
    } else if (auto* existing = findMessage(id)) {
        existing->status = status;
        renderChat();
    }
}

void ChatWindow::updateMessage(const QByteArray& command, const QByteArray& fields) {
    auto rest = fields;
    if (auto* message = findMessage(takeField(rest).toLongLong())) {
        message->deleted = command == "DELETED";
        message->body = QString::fromUtf8(rest);
        if (message->deleted) {
            message->pinned = false;
            message->senderReaction.clear();
            message->recipientReaction.clear();
            message->forwardedFrom.clear();
            message->forwardedAnonymously = false;
        }
        renderChat();
    }
}

void ChatWindow::loadHistoryRecord(const QByteArray& fields) {
    auto rest = fields;
    const auto id = takeField(rest).toLongLong();
    const auto sender = QString::fromLatin1(takeField(rest));
    const auto recipient = QString::fromLatin1(takeField(rest));
    const auto reply = takeField(rest).toLongLong();
    const auto status = takeField(rest);
    const auto marker = takeField(rest);
    const auto peer = chats_[pending_.chat].name;
    if (id > 0 && !hiddenMessages_.contains(id) &&
        history_.size() < protocol::historyPageSize + protocol::pinnedHistorySize &&
        ((sender == self_ && recipient == peer) || (sender == peer && recipient == self_)) &&
        (marker == "BODY" || marker == "DELETED")) {
        history_.append({id, sender, QString::fromUtf8(rest), status, marker == "DELETED", reply});
    }
}

void ChatWindow::applyMessageDetails(const QByteArray& fields) {
    auto rest = fields;
    const auto id = takeField(rest).toLongLong();
    const auto pin = takeField(rest);
    const auto sender = takeField(rest);
    const auto recipient = takeField(rest);
    const auto source = takeField(rest);
    if (id == 0 || (pin != "0" && pin != "1") || source.isEmpty() || !rest.isEmpty()) {
        return;
    }
    const auto apply = [&](Message& message) {
        message.pinned = pin == "1";
        message.senderReaction = sender;
        message.recipientReaction = recipient;
        message.forwardedAnonymously = std::string_view(source.constData(), static_cast<std::size_t>(source.size()))
            == protocol::anonymousForward;
        message.forwardedFrom = (source == "-" || message.forwardedAnonymously) ?
            QString{} : QString::fromLatin1(source);
    };
    for (auto& saved : history_) {
        if (saved.id == id) {
            apply(saved);
            break;
        }
    }
    if (auto* message = findMessage(id)) {
        apply(*message);
        renderChat();
    }
}

void ChatWindow::handleResponse(const QByteArray& line) {
    if (attachments_.consume(line)) {
        return;
    }
    auto fields = line;
    const auto command = takeField(fields);
    if (command == "ERR") {
        if (pending_.command == Command::read) {
            if (auto* message = findMessage(pending_.messageId)) {
                message->status.clear();
            }
            finishRequest();
        } else if (fields == "UNKNOWN_COMMAND" &&
                   (pending_.command == Command::block || pending_.command == Command::unblock ||
                    pending_.command == Command::blockedList)) {
            finishRequest(tr("This server does not support blocked users."));
        } else {
            finishRequest(chatError(fields));
        }
    } else if (command == "MSG2" || command == "MSG" || command == "ROOM") {
        handleMessage(command, fields);
    } else if (command == "STATE") {
        const auto id = takeField(fields).toLongLong();
        handleState(id, fields);
    } else if (command == "DETAIL") {
        applyMessageDetails(fields);
    } else if (command == "FORWARDED" && pending_.command == Command::forward) {
        const auto id = takeField(fields).toLongLong();
        if (id != 0) {
            pending_.body = QString::fromUtf8(fields);
            completeSend(id);
        }
    } else if (command == "EDITED" || command == "DELETED") {
        updateMessage(command, fields);
    } else if (command == "HISTORY" && pending_.command == Command::history) {
        loadHistoryRecord(fields);
    } else if (line == "OK HISTORY" && pending_.command == Command::history) {
        auto& messages = chats_[pending_.chat].messages;
        for (auto& live : messages) {
            const bool exists = live.id != 0 && std::any_of(history_.cbegin(), history_.cend(),
                [&live](const Message& saved) { return saved.id == live.id; });
            if (!exists) {
                history_.append(std::move(live));
            }
        }
        while (history_.size() > maxVisibleMessages) {
            history_.removeFirst();
        }
        for (const auto& saved : std::as_const(history_)) {
            if (saved.id > 0 && saved.sender != self_ && saved.status == "SENT" && !saved.deleted) {
                connection_.send("ACK " + QByteArray::number(saved.id));
            }
        }
        messages = std::exchange(history_, {});
        if (pending_.chat == activeChat_) {
            renderChat(true);
        }
        finishRequest();
    } else if (line == "OK READ " + QByteArray::number(pending_.messageId) && pending_.command == Command::read) {
        if (auto* message = findMessage(pending_.messageId)) {
            message->status = "READ";
        }
        finishRequest();
    } else if (pending_.command == Command::pin && line == "OK PIN " + QByteArray::number(pending_.messageId)) {
        finishRequest();
    } else if (pending_.command == Command::unpin && line == "OK UNPIN " + QByteArray::number(pending_.messageId)) {
        finishRequest();
    } else if (pending_.command == Command::react && line == "OK REACT " + QByteArray::number(pending_.messageId)) {
        finishRequest();
    } else if (pending_.command == Command::remove && line == "OK DELETE " + QByteArray::number(pending_.messageId)) {
        updateMessage("DELETED", QByteArray::number(pending_.messageId));
        finishRequest();
    } else if (pending_.command == Command::block && line == "OK BLOCK " + pending_.body.toLatin1()) {
        const auto nickname = pending_.body;
        finishRequest();
        feedback_->setText(tr("Blocked %1.").arg(nickname));
    } else if (pending_.command == Command::unblock && line == "OK UNBLOCK " + pending_.body.toLatin1()) {
        const auto nickname = pending_.body;
        finishRequest();
        feedback_->setText(tr("Unblocked %1.").arg(nickname));
    } else if (pending_.command == Command::blockedList) {
        if (command == "BLOCKED" && validName(QString::fromLatin1(fields)) &&
            blockedUsers_.size() < static_cast<qsizetype>(protocol::maxBlockedUsers)) {
            blockedUsers_.append(QString::fromLatin1(fields));
        } else if (line == "OK BLOCKS") {
            finishRequest();
            QTimer::singleShot(0, this, &ChatWindow::showBlockedUsers);
        }
    } else if (line == "OK JOIN " + pending_.chat.mid(1).toLatin1() && pending_.command == Command::join) {
        const auto key = ensureChat(pending_.chat.mid(1), true);
        sidebar_->setCurrentItem(chats_[key].entry);
        composer_->setFocus();
        finishRequest();
    } else if (line == "OK LEAVE " + pending_.chat.mid(1).toLatin1() && pending_.command == Command::leave) {
        const auto key = pending_.chat;
        auto* entry = chats_[key].entry;
        chats_.remove(key);
        delete entry;
        finishRequest();
    } else if (line == "OK POST " + pending_.chat.mid(1).toLatin1() && pending_.command == Command::send) {
        completeSend(0);
    }
}

QString ChatWindow::chatError(const QByteArray& code) const {
    if (code == "CONTACT_BLOCKED") {
        return tr("Unblock this user before sending a message.");
    }
    if (code == "BLOCK_LIST_FULL") {
        return tr("The blocked users list is full.");
    }
    if (code == "INVALID_BLOCK_TARGET") {
        return tr("Enter another user's nickname.");
    }
    if (code == "RECIPIENT_OFFLINE") {
        return tr("The recipient is offline.");
    }
    if (code == "AUTH_REQUIRED") {
        return tr("This action requires an account.");
    }
    if (code == "MESSAGE_NOT_FOUND") {
        return tr("This message is no longer available.");
    }
    if (code == "ROOM_LIMIT") {
        return tr("Leave a room before joining another one.");
    }
    return tr("Server rejected the request (%1).").arg(QString::fromLatin1(code));
}

void ChatWindow::renderChat(bool scrollToEnd) {
    const auto chat = chats_.constFind(activeChat_);
    auto* scrollbar = transcript_->verticalScrollBar();
    const int previousScroll = scrollbar->value();
    const bool follow = scrollToEnd || previousScroll == scrollbar->maximum();
    transcript_->clear();
    bodyOffsets_.clear();
    updatePinnedPreview(chat == chats_.cend() ? nullptr : &*chat);
    if (conversationTabs_->currentIndex() == 1) {
        pinnedBar_->hide();
        renderImportantMessages();
    }
    if (chat == chats_.cend()) {
        transcript_->setPlaceholderText(tr("Open a chat by nickname or join a room."));
        rebuildSearch(false);
        return;
    }
    transcript_->setPlaceholderText(tr("No messages yet."));

    QTextCursor cursor(transcript_->document());
    QTextCharFormat author;
    author.setFontWeight(QFont::Bold);
    QTextCharFormat normal;
    QTextBlockFormat header;
    header.setTopMargin(10);
    for (qsizetype i = 0; i < chat->messages.size(); ++i) {
        const auto& message = chat->messages.at(i);
        if (!cursor.atStart()) {
            cursor.insertBlock();
        }
        header.setProperty(messageIdProperty, message.id);
        header.setProperty(messageRowProperty, static_cast<int>(i));
        cursor.setBlockFormat(header);
        auto label = message.sender == self_ ? tr("You") : message.sender;
        if (message.sender == self_ && !message.status.isEmpty()) {
            const auto state = message.status == "READ" ? tr("Read")
                : message.status == "DELIVERED" ? tr("Delivered") : tr("Sent");
            label += QStringLiteral(" · ") + state;
        }
        if (message.replyTo != 0) {
            label += tr(" · Reply to #%1").arg(message.replyTo);
        }
        if (message.pinned && !message.deleted) {
            label += QStringLiteral(" · ") + tr("Pinned");
        }
        const auto reactions = reactionIcon(message.senderReaction) + reactionIcon(message.recipientReaction);
        cursor.insertText(label, author);
        if (!message.forwardedFrom.isEmpty() && !message.deleted) {
            cursor.insertText(tr(" · Forwarded from "), author);
            auto link = author;
            link.setAnchor(true);
            link.setAnchorHref(QStringLiteral("termess-author:%1").arg(message.forwardedFrom));
            link.setForeground(palette().link());
            link.setFontUnderline(true);
            cursor.insertText(message.forwardedFrom, link);
        }
        if (!reactions.isEmpty() && !message.deleted) {
            cursor.insertText(QStringLiteral(" · "), author);
            auto reaction = normal;
            const auto family = reactionFontFamily();
            if (!family.isEmpty()) {
                reaction.setFontFamilies(QStringList{family});
            }
            cursor.insertText(reactions, reaction);
        }
        QTextBlockFormat body;
        body.setProperty(messageIdProperty, message.id);
        body.setProperty(messageRowProperty, static_cast<int>(i));
        cursor.insertBlock(body, normal);
        bodyOffsets_.append(cursor.position());
        if (message.attachmentId != 0) {
            cursor.insertText(message.body, normal);
            if (!message.attachmentCaption.isEmpty()) {
                cursor.insertText(QStringLiteral(" · ") + message.attachmentCaption, normal);
            }
            cursor.insertText(QStringLiteral(" · "), normal);
            auto link = normal;
            link.setAnchor(true);
            link.setAnchorHref(QStringLiteral("termess-attachment:%1").arg(message.attachmentId));
            link.setForeground(palette().link());
            link.setFontUnderline(true);
            cursor.insertText(savedAttachments_.contains(message.attachmentId) ? tr("View saved file") : tr("Save file"), link);
        } else {
            cursor.insertText(message.deleted ? tr("Message deleted") : message.body, normal);
        }
    }
    rebuildSearch(false);
    scrollbar->setValue(follow ? scrollbar->maximum() : previousScroll);
    scheduleChatRequests();
}
