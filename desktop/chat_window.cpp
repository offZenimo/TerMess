#include "chat_window.hpp"
#include "conversation_widgets.hpp"
#include "local_room.hpp"
#include "media_preview.hpp"
#include "voice_recorder.hpp"

#include "appearance.hpp"
#include "protocol.hpp"

#ifdef TERMESS_DESKTOP_BLUETOOTH
#include "bluetooth_dialog.hpp"
#endif

#include <QActionGroup>
#include <QApplication>
#include <QAudioOutput>
#include <QMediaPlayer>
#include <QComboBox>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFontDatabase>
#include <QGridLayout>
#include <QHostAddress>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QNetworkReply>
#include <QMenuBar>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QRandomGenerator>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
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
#include <QTextImageFormat>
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

void insertMessageText(QTextCursor& cursor, const QString& text, const QTextCharFormat& plain) {
    static const QRegularExpression notation(QStringLiteral(
        R"rx(\*\*([^*]+)\*\*|~~([^~]+)~~|`([^`]+)`|\*([^*]+)\*|\[([^\]]+)\]\((https?://[^\s)]+)\))rx"));
    qsizetype start = 0;
    auto matches = notation.globalMatch(text);
    while (matches.hasNext()) {
        const auto match = matches.next();
        cursor.insertText(text.mid(start, match.capturedStart() - start), plain);
        auto format = plain;
        QString label;
        if (match.capturedStart(1) >= 0) {
            format.setFontWeight(QFont::Bold);
            label = match.captured(1);
        } else if (match.capturedStart(2) >= 0) {
            format.setFontStrikeOut(true);
            label = match.captured(2);
        } else if (match.capturedStart(3) >= 0) {
            format.setFontFamilies({QFontDatabase::systemFont(QFontDatabase::FixedFont).family()});
            label = match.captured(3);
        } else if (match.capturedStart(4) >= 0) {
            format.setFontItalic(true);
            label = match.captured(4);
        } else {
            const QUrl target(match.captured(6), QUrl::StrictMode);
            if (target.isValid() && !target.host().isEmpty() && target.userInfo().isEmpty()) {
                format.setAnchor(true);
                format.setAnchorHref(target.toString());
                format.setToolTip(target.toDisplayString());
                format.setForeground(qApp->palette().link());
                format.setFontUnderline(true);
                label = match.captured(5);
            } else {
                label = match.captured(0);
            }
        }
        cursor.insertText(label, format);
        start = match.capturedEnd();
    }
    cursor.insertText(text.mid(start), plain);
}

int receiptRank(const QByteArray& status) {
    return status == "READ" ? 2 : status == "DELIVERED" ? 1 : 0;
}

QString chatKey(const QString& name, bool room) {
    return (room ? QStringLiteral("#") : QStringLiteral("@")) + name;
}

constexpr qsizetype maxVisibleMessages = 250;

}  // namespace

ChatWindow::ChatWindow() : localRoom_(new LocalRoom(this)) {
    connect(localRoom_, &LocalRoom::started, this, [this] {
        const auto room = localRoom_->invitation();
        connection_.open(room.address, room.port, self_.toLatin1(), {}, room.fingerprint, room.secret);
    });
    connect(localRoom_, &LocalRoom::problem, this, [this](const QString& message) {
        if (connection_.mode() != ServerConnection::Mode::offline) connection_.close();
        endSession(message);
    });
    setWindowTitle(QStringLiteral("TerMess"));
    setWindowIcon(desktopIcon());
    reactionPixmap("like");
    setAcceptDrops(true);

    pages_ = new QStackedWidget;
    pages_->addWidget(buildLogin());
    pages_->addWidget(buildChats());
    auto* workspace = new QWidget;
    auto* workspaceLayout = new QVBoxLayout(workspace);
    workspaceLayout->setContentsMargins(0, 0, 0, 0);
    workspaceLayout->setSpacing(0);
    auto* toolbar = new QWidget;
    workspaceToolbar_ = toolbar;
    toolbar->setObjectName(QStringLiteral("workspaceToolbar"));
    auto* toolbarLayout = new QHBoxLayout(toolbar);
    toolbarLayout->setContentsMargins(12, 6, 12, 6);
    toolbarLayout->addWidget(toggleChats_);
    toolbarLayout->addStretch();
    auto* settings = new QPushButton(tr("Settings"));
    settings->setObjectName(QStringLiteral("settingsButton"));
    toolbarLayout->addWidget(settings);
    workspaceMenuButton_ = new QPushButton;
    workspaceMenuButton_->setAccessibleName(tr("Application menu"));
    workspaceMenuButton_->setToolTip(tr("Application menu"));
    toolbarLayout->addWidget(workspaceMenuButton_);
    connect(settings, &QPushButton::clicked, this, &ChatWindow::showSettings);
    workspaceLayout->addWidget(toolbar);
    workspaceLayout->addWidget(pages_, 1);
    setCentralWidget(workspace);
    networkMode_ = new QLabel;
    networkMode_->setObjectName(QStringLiteral("networkMode"));
    networkMode_->setAccessibleName(tr("Network mode"));
    accountLabel_ = new QLabel;
    accountLabel_->setObjectName(QStringLiteral("activeAccount"));
    accountLabel_->setTextFormat(Qt::PlainText);
    accountLabel_->hide();
    statusBar()->addWidget(accountLabel_);
    statusBar()->addPermanentWidget(networkMode_, 1);
    statusBar()->setSizeGripEnabled(false);
    updateNetworkMode(connection_.mode());
    statusBar()->hide();
    connect(&connection_, &ServerConnection::modeChanged, this, &ChatWindow::updateNetworkMode);
    buildMenus();
    setupTray();
    setMinimumSize(420, 400);
    resize(1080, 700);
    toggleChats_->hide();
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
            endSession(signedIn_ && localRoomSession_ ? tr("Disconnected from the Wi-Fi room.") : reason);
        }
    });
    connect(&connection_, &ServerConnection::signedIn, this, [this] {
        signedIn_ = true;
        lastNotification_.invalidate();
        syncTray();
        pages_->setCurrentIndex(1);
        rebuildChatFilters();
        for (auto mark = chatMarks_.cbegin(); mark != chatMarks_.cend(); ++mark) {
            if (mark.key().startsWith(QLatin1Char('@'))) ensureChat(mark.key().mid(1), false);
        }
        setSidebarVisible(true);
        toggleChats_->show();
        workspaceToolbar_->setVisible(compact_);
        updateOwnProfileLabel();
        ownProfile_->setIcon(QIcon(conversationAvatar(self_, 40, devicePixelRatioF())));
        const auto accountLabel = account_ ? tr("Account: %1") : tr("Guest: %1");
        accountLabel_->setText(accountLabel.arg(self_));
        accountLabel_->show();
        feedback_->clear();
        if (account_ && pending_.command == Command::none) {
            profileLookups_.insert(self_);
            requestProfile(self_);
        }
        if (joiningLocalRoom_) request("JOIN local", {Command::join, QStringLiteral("#local")});
        newChat_->setFocus(Qt::OtherFocusReason);
        refreshControls();
    });
    connect(&connection_, &ServerConnection::response, this, &ChatWindow::handleResponse);
    connect(&connection_, &ServerConnection::fileSupportChanged, this, &ChatWindow::refreshControls);
    connect(&attachments_, &AttachmentTransfer::sendingChanged, this, &ChatWindow::refreshControls);
    connect(&attachments_, &AttachmentTransfer::problem, this, [this](const QString& error) {
        attachmentBatchChat_.clear();
        attachmentBatch_.clear();
        feedback_->setText(error);
        refreshControls();
    });
    connect(&attachments_, &AttachmentTransfer::sent, this,
        [this](const QString& chat, const QString& name, const QString& caption, qint64 size, quint64 id, bool forwarded) {
            if (chat != chatKey(self_, false)) {
                showAttachment(chat, self_, name, caption, size, id);
            }
            if (forwarded || chat != attachmentBatchChat_ || attachmentBatch_.isEmpty()) return;
            const auto sent = attachmentBatch_.takeFirst();
            if (auto target = chats_.find(chat); target != chats_.end()) {
                target->attachmentPaths.removeOne(sent);
                if (target->attachmentPaths.isEmpty() && target->draft == caption) {
                    target->draft.clear();
                    if (chat == activeChat_) composer_->clear();
                }
            }
            if (attachmentBatch_.isEmpty() || stopAttachmentBatch_) {
                attachmentBatch_.clear();
                attachmentBatchChat_.clear();
            }
            refreshAttachmentDraft();
            refreshControls();
            QTimer::singleShot(0, this, &ChatWindow::sendNextAttachment);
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
    auto* scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    auto* page = new QWidget(scroll);
    scroll->setWidget(page);
    auto* outer = new QGridLayout(page);
    auto* card = new QWidget;
    card->setObjectName(QStringLiteral("signInCard"));
    card->setMaximumWidth(460);
    card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    outer->addWidget(card, 0, 0, Qt::AlignCenter);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(20, 20, 20, 20);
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
    const auto keyHint = tr("Use the same device key to sign in to your account again. Leave it empty to enter as a guest.");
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
    auto* local = new QHBoxLayout;
    auto* create = new QPushButton(tr("Create a Wi-Fi room"));
    auto* find = new QPushButton(tr("Find a Wi-Fi room"));
    local->addWidget(create);
    local->addWidget(find);
    layout->addLayout(local);
    connect(create, &QPushButton::clicked, this, [this] { showLocalRooms(true); });
    connect(find, &QPushButton::clicked, this, [this] { showLocalRooms(false); });
    loginNotice_ = new QLabel;
    loginNotice_->setTextFormat(Qt::PlainText);
    loginNotice_->setWordWrap(true);
    layout->addWidget(loginNotice_);
    connect(connect_, &QPushButton::clicked, this, &ChatWindow::startSession);
    for (auto* field : {nickname_, host_, key_}) {
        connect(field, &QLineEdit::returnPressed, this, &ChatWindow::startSession);
    }
    return scroll;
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
    listLayout->setContentsMargins(0, 0, 0, 0);
    listLayout->setSpacing(0);
    auto* listTools = new QWidget;
    auto* tools = new QVBoxLayout(listTools);
    tools->setContentsMargins(18, 15, 18, 12);
    tools->setSpacing(9);
    listLayout->addWidget(listTools);
    auto* listHeader = new QHBoxLayout;
    auto* listTitle = new QLabel(tr("Chats"));
    listTitle->setObjectName(QStringLiteral("sidebarTitle"));
    listHeader->addWidget(listTitle, 1);
    newChat_ = new QPushButton;
    newChat_->setAccessibleName(tr("New chat"));
    newChat_->setToolTip(tr("New chat"));
    newChat_->setProperty("iconButton", true);
    newChat_->setFixedSize(38, 36);
    newChat_->setObjectName(QStringLiteral("newChat"));
    listHeader->addWidget(newChat_);
    tools->addLayout(listHeader);

    chatListSearch_ = new QLineEdit;
    chatListSearch_->setObjectName(QStringLiteral("chatListSearch"));
    chatListSearch_->setPlaceholderText(tr("Search chats"));
    chatListSearch_->setAccessibleName(tr("Search chats"));
    chatListSearch_->setClearButtonEnabled(true);
    chatListSearch_->setMinimumHeight(40);
    searchIcon_ = chatListSearch_->addAction(QIcon{}, QLineEdit::LeadingPosition);
    auto* listSearch = new QHBoxLayout;
    listSearch->addWidget(chatListSearch_, 1);
    folderMenuButton_ = new QPushButton;
    folderMenuButton_->setProperty("iconButton", true);
    folderMenuButton_->setAccessibleName(tr("Filter chats"));
    folderMenuButton_->setToolTip(tr("Filter chats"));
    folderMenuButton_->setFixedSize(34, 36);
    listSearch->addWidget(folderMenuButton_);
    tools->addLayout(listSearch);
    connect(chatListSearch_, &QLineEdit::textChanged, this, &ChatWindow::filterChats);

    chatFilter_ = new QComboBox(sidebarPanel_);
    chatFilter_->setObjectName(QStringLiteral("chatFilter"));
    chatFilter_->setAccessibleName(tr("Filter chats"));
    chatFilter_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    chatFilter_->setMinimumContentsLength(8);
    chatFilter_->hide();
    auto* folders = new QMenu(folderMenuButton_);
    folderMenuButton_->setMenu(folders);
    connect(folders, &QMenu::aboutToShow, this, [this, folders] {
        folders->clear();
        for (int i = 0; i < chatFilter_->count(); ++i) {
            auto* action = folders->addAction(chatFilter_->itemText(i), this, [this, i] { chatFilter_->setCurrentIndex(i); });
            action->setCheckable(true);
            action->setChecked(i == chatFilter_->currentIndex());
        }
    });
    connect(chatFilter_, &QComboBox::currentIndexChanged, this, &ChatWindow::filterChats);
    sidebar_ = new QListWidget;
    sidebar_->setObjectName(QStringLiteral("chatList"));
    sidebar_->setAccessibleName(tr("Chat list"));
    sidebar_->setItemDelegate(new ChatListDelegate(sidebar_));
    sidebar_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    sidebar_->setMouseTracking(true);
    sidebar_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(sidebar_, &QListWidget::customContextMenuRequested, this, &ChatWindow::showChatMenu);
    listLayout->addWidget(sidebar_, 1);
    auto* footer = new QWidget;
    footer->setObjectName(QStringLiteral("sidebarFooter"));
    auto* sidebarFooter = new QHBoxLayout(footer);
    sidebarFooter->setContentsMargins(14, 9, 10, 9);
    ownProfile_ = new QPushButton;
    ownProfile_->setObjectName(QStringLiteral("ownProfile"));
    ownProfile_->setProperty("iconButton", true);
    ownProfile_->setAccessibleName(tr("My profile"));
    ownProfile_->setToolTip(tr("My profile"));
    ownProfile_->setIconSize(QSize(40, 40));
    ownProfile_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    ownProfile_->installEventFilter(this);
    sidebarFooter->addWidget(ownProfile_, 1);
    connect(ownProfile_, &QPushButton::clicked, this, [this] { showProfile(self_); });
    sidebarSettings_ = new QPushButton(tr("Settings"));
    sidebarSettings_->setProperty("iconButton", true);
    sidebarSettings_->setObjectName(QStringLiteral("sidebarSettingsButton"));
    connect(sidebarSettings_, &QPushButton::clicked, this, &ChatWindow::showSettings);
    sidebarFooter->addWidget(sidebarSettings_);
    sidebarMenuButton_ = new QPushButton;
    sidebarMenuButton_->setAccessibleName(tr("Application menu"));
    sidebarMenuButton_->setToolTip(tr("Application menu"));
    sidebarFooter->addWidget(sidebarMenuButton_);
    listLayout->addWidget(footer);
    sidebarMenuButton_->setProperty("iconButton", true);

    conversationPanel_ = new QWidget;
    conversationPanel_->setObjectName(QStringLiteral("conversationPanel"));
    auto* conversationLayout = new QVBoxLayout(conversationPanel_);
    conversationLayout->setContentsMargins(0, 0, 0, 0);
    conversationLayout->setSpacing(0);
    toggleChats_ = new QPushButton(tr("Hide chats"));
    toggleChats_->setObjectName(QStringLiteral("toggleChats"));
    toggleChats_->setAccessibleName(tr("Show or hide the chat list"));
    chatHeader_ = new QWidget;
    chatHeader_->setObjectName(QStringLiteral("chatHeader"));
    auto* header = new QHBoxLayout(chatHeader_);
    header->setContentsMargins(18, 9, 14, 9);
    header->setSpacing(10);
    chatAvatar_ = new QLabel;
    chatAvatar_->setObjectName(QStringLiteral("chatAvatar"));

    header->addWidget(chatAvatar_);
    chatTitle_ = new QLabel;
    chatTitle_->setTextFormat(Qt::PlainText);
    chatTitle_->setObjectName(QStringLiteral("chatTitle"));
    chatTitle_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    header->addWidget(chatTitle_, 1);
    findButton_ = new QPushButton;
    findButton_->setAccessibleName(tr("Find in chat"));
    findButton_->setToolTip(tr("Find in chat"));
    findButton_->setObjectName(QStringLiteral("findInChat"));
    header->addWidget(findButton_);
    calendarButton_ = new QPushButton;
    calendarButton_->setAccessibleName(tr("Calendar"));
    calendarButton_->setObjectName(QStringLiteral("chatCalendar"));
    calendarButton_->setToolTip(tr("Jump to date"));
    header->addWidget(calendarButton_);
    connect(calendarButton_, &QPushButton::clicked, this, &ChatWindow::showCalendar);

    chatOptions_ = new QPushButton;
    chatOptions_->setAccessibleName(tr("Chat options"));
    chatOptions_->setToolTip(tr("Chat options"));
    auto* options = new QMenu(chatOptions_);
    auto* peerProfile = options->addAction(tr("Profile"), this, [this] {
        const auto chat = chats_.constFind(activeChat_);
        if (chat != chats_.cend() && !chat->room) showProfile(chat->name);
    });
    connect(options, &QMenu::aboutToShow, this, [this, peerProfile] {
        const auto chat = chats_.constFind(activeChat_);
        peerProfile->setVisible(chat != chats_.cend() && !chat->room);
    });
    roomMembers_ = options->addAction(tr("Members"));
    timerOptions_ = options->addAction(tr("Timer"));
    leaveRoom_ = options->addAction(tr("Leave room"));
    chatOptions_->setMenu(options);
    options->addSeparator();
    options->addAction(tr("Saved"), this, [this] {
        conversationTabs_->setCurrentIndex(conversationTabs_->currentIndex() == 0 ? 1 : 0);
    });
    header->addWidget(chatOptions_);
    connect(timerOptions_, &QAction::triggered, this, [this] { showTimerOptions(true); });
    connect(roomMembers_, &QAction::triggered, this, [this] {
        const auto chat = chats_.constFind(activeChat_);
        if (chat != chats_.cend() && chat->room && connection_.supportsRoomActions()) {
            requestedNames_.clear();
            request("MEMBERS " + chat->name.toLatin1(), {Command::roomMembers, activeChat_, {}, 0});
        }
    });
    conversationLayout->addWidget(chatHeader_);
    conversationTabs_ = new QTabBar;
    conversationTabs_->setObjectName(QStringLiteral("conversationTabs"));
    conversationTabs_->addTab(tr("Messages"));
    conversationTabs_->addTab(tr("Saved"));
    conversationTabs_->hide();
    conversationLayout->addWidget(conversationTabs_);
    pinnedBar_ = buildPinnedBar();
    conversationLayout->addWidget(pinnedBar_);
    searchBar_ = buildSearchBar();
    conversationLayout->addWidget(searchBar_);
    conversationLayout->addWidget(searchResults_);
    chatActivity_ = new QWidget(conversationPanel_);
    chatActivity_->hide();
    auto* activity = new QVBoxLayout(chatActivity_);
    activity->setContentsMargins(0, 0, 0, 0);
    activity->setSpacing(5);
    unreadMessagesButton_ = new QPushButton(tr("New messages"));
    unreadMessagesButton_->setObjectName(QStringLiteral("newMessages"));
    unreadReactionsButton_ = new QPushButton(tr("New reactions"));
    unreadReactionsButton_->setObjectName(QStringLiteral("newReactions"));
    activity->addWidget(unreadMessagesButton_);
    activity->addWidget(unreadReactionsButton_);
    unreadMessagesButton_->setAccessibleName(tr("New messages"));
    unreadReactionsButton_->setAccessibleName(tr("New reactions"));

    unreadMessagesButton_->hide();
    unreadReactionsButton_->hide();
    connect(unreadMessagesButton_, &QPushButton::clicked, this, [this] {
        auto chat = chats_.find(activeChat_);
        if (chat == chats_.end() || chat->firstUnreadRow < 0 ||
            chat->firstUnreadRow >= bodyOffsets_.size()) return;
        if (conversationTabs_->currentIndex() != 0) conversationTabs_->setCurrentIndex(0);
        mediaPreview_->reset();
        conversationBody_->setCurrentIndex(0);
        auto cursor = transcript_->textCursor();
        cursor.setPosition(bodyOffsets_.at(chat->firstUnreadRow));
        transcript_->setTextCursor(cursor);
        transcript_->ensureCursorVisible();
        scheduleChatRequests();
    });
    connect(unreadReactionsButton_, &QPushButton::clicked, this, [this] {
        auto chat = chats_.find(activeChat_);
        if (chat == chats_.end()) return;
        for (const auto& message : chat->messages) {
            if (chat->unreadReactions.remove(message.id)) {
                if (conversationTabs_->currentIndex() != 0) conversationTabs_->setCurrentIndex(0);
                mediaPreview_->reset();
                conversationBody_->setCurrentIndex(0);
                jumpToMessage(message.id);
                updateEntry(*chat);
                break;
            }
        }
        refreshActivityButtons();
    });

    transcript_ = new ConversationView;
    transcript_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    transcript_->setOpenLinks(false);
    transcript_->setOpenExternalLinks(false);
    transcript_->setObjectName(QStringLiteral("transcript"));
    transcript_->setAccessibleName(tr("Conversation messages"));
    transcript_->setReadOnly(true);
    transcript_->document()->setDocumentMargin(7);
    transcript_->setAcceptDrops(false);
    transcript_->viewport()->setAcceptDrops(false);
    transcript_->setContextMenuPolicy(Qt::CustomContextMenu);
    transcript_->viewport()->installEventFilter(this);
    connect(transcript_->verticalScrollBar(), &QScrollBar::valueChanged, this, &ChatWindow::scheduleChatRequests);
    conversationBody_ = new QStackedWidget;
    conversationBody_->addWidget(transcript_);
    importantMessages_ = new QTreeWidget;
    importantMessages_->setObjectName(QStringLiteral("importantMessages"));
    importantMessages_->setAccessibleName(tr("Important messages"));
    importantMessages_->setHeaderHidden(true);
    importantMessages_->setItemDelegate(new ChatListDelegate(importantMessages_));
    auto* importantPage = new QWidget;
    auto* importantLayout = new QVBoxLayout(importantPage);
    importantLayout->setContentsMargins(0, 0, 0, 0);
    importantSort_ = new QComboBox;
    importantSort_->setAccessibleName(tr("Sort important messages"));
    importantSort_->addItems({tr("Newest messages first"), tr("Recently marked first")});
    importantSort_->setCurrentIndex(QSettings().value(QStringLiteral("importantSort"), 0).toInt() == 1 ? 1 : 0);
    auto* savedToolbar = new QHBoxLayout;
    savedToolbar->addWidget(importantSort_, 1);
    auto* arrange = new QPushButton(tr("Arrange folders…"));
    savedToolbar->addWidget(arrange);
    importantLayout->addLayout(savedToolbar);
    connect(arrange, &QPushButton::clicked, this, &ChatWindow::arrangeSavedFolders);
    importantLayout->addWidget(importantMessages_, 1);
    conversationBody_->addWidget(importantPage);
    connect(importantSort_, &QComboBox::currentIndexChanged, this, [this](int index) {
        QSettings().setValue(QStringLiteral("importantSort"), index);
        renderImportantMessages();
    });
    importantMessages_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(importantMessages_, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint& point) {
        const auto* item = importantMessages_->itemAt(point);
        const auto id = item ? item->data(0, Qt::UserRole).toLongLong() : 0;
        if (id == 0) return;
        QMenu menu(this);
        menu.addAction(tr("Go to message"), this, [this, id] {
            conversationTabs_->setCurrentIndex(0);
            jumpToMessage(id);
        });
        menu.addAction(tr("Clear importance"), this, [this, id] { setMessagePriority(id, 0); });
        menu.exec(importantMessages_->viewport()->mapToGlobal(point));
    });
    mediaPreview_ = new MediaPreview;
    conversationBody_->addWidget(mediaPreview_);
    connect(mediaPreview_, &MediaPreview::closed, this, [this] {
        previewedFile_ = 0;
        mediaPreview_->reset();
        conversationBody_->setCurrentIndex(conversationTabs_->currentIndex());
    });
    conversationLayout->addWidget(conversationBody_, 1);

    emptyChat_ = new QWidget;
    emptyChat_->setObjectName(QStringLiteral("emptyChat"));
    auto* emptyLayout = new QVBoxLayout(emptyChat_);
    emptyLayout->addStretch();
    auto* emptyTitle = new QLabel(tr("Select a chat"));
    emptyTitle->setObjectName(QStringLiteral("emptyChatTitle"));
    emptyTitle->setWordWrap(true);
    emptyTitle->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(emptyTitle);
    emptyNewChat_ = new QPushButton(tr("New chat"));
    emptyNewChat_->setProperty("primary", true);
    emptyLayout->addWidget(emptyNewChat_, 0, Qt::AlignHCenter);
    emptyLayout->addStretch();
    conversationLayout->addWidget(emptyChat_, 1);
    connect(emptyNewChat_, &QPushButton::clicked, this, [this] { addChat(false); });
    connect(conversationTabs_, &QTabBar::currentChanged, this, [this](int index) {
        previewedFile_ = 0;
        mediaPreview_->reset();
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

    attachmentBar_ = new QWidget;
    auto* attachmentLayout = new QHBoxLayout(attachmentBar_);
    attachmentLayout->setContentsMargins(0, 0, 0, 0);
    attachmentDraft_ = new QListWidget;
    attachmentDraft_->setObjectName(QStringLiteral("attachmentDraft"));
    attachmentDraft_->setAccessibleName(tr("Selected files"));
    attachmentDraft_->setMaximumHeight(100);
    attachmentLayout->addWidget(attachmentDraft_, 1);
    removeAttachment_ = new QPushButton(tr("Remove selected file"));
    attachmentLayout->addWidget(removeAttachment_);
    connect(attachmentDraft_, &QListWidget::currentRowChanged, this, [this](int row) {
        removeAttachment_->setEnabled(row >= 0 && activeChat_ != attachmentBatchChat_);
    });
    connect(removeAttachment_, &QPushButton::clicked, this, [this] {
        auto chat = chats_.find(activeChat_);
        const auto row = attachmentDraft_->currentRow();
        if (chat != chats_.end() && row >= 0 && row < chat->attachmentPaths.size() && activeChat_ != attachmentBatchChat_) {
            chat->attachmentPaths.removeAt(row);
            refreshAttachmentDraft();
            refreshControls();
        }
    });
    attachmentBar_->hide();
    conversationLayout->addWidget(attachmentBar_);
    composerBar_ = new QWidget;
    composerOptions_ = new QPushButton;
    composerOptions_->setAccessibleName(tr("Message options"));
    composerOptions_->setToolTip(tr("Message options"));
    auto* composeLayout = new QGridLayout(composerBar_);
    composeLayout->setContentsMargins(7, 5, 7, 5);
    composeLayout->setSpacing(3);
    replyBar_ = new QWidget;
    auto* replyLayout = new QHBoxLayout(replyBar_);
    replyLayout->setContentsMargins(0, 0, 0, 0);
    replyPreview_ = new QPushButton(tr("Go to message"));
    replyPreview_->setObjectName(QStringLiteral("replyPreview"));
    replyPreview_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* cancelReply = new QPushButton;
    cancelReply->setAccessibleName(tr("Cancel reply"));
    cancelReply->setToolTip(tr("Cancel reply"));
    cancelReply->setProperty("iconButton", true);
    cancelReply->setIcon(chatIcon(ChatIcon::close, palette().text().color(), devicePixelRatioF()));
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
    voice_ = new QPushButton(tr("Record voice"));
    voice_->setObjectName(QStringLiteral("recordVoice"));
    voiceRecorder_ = new VoiceRecorder(this);
    voicePlayer_ = new QMediaPlayer(this);
    auto* audio = new QAudioOutput(voicePlayer_);
    audio->setVolume(1.0f);
    voicePlayer_->setAudioOutput(audio);
    connect(voicePlayer_, &QMediaPlayer::errorOccurred, this, [this] {
        stopVoicePlayback();
        feedback_->setText(tr("Could not play this voice message. Check the audio output."));
        renderChat();
    });
    connect(voicePlayer_, &QMediaPlayer::playbackStateChanged, this, [this] {
        if (playingVoice_) renderChat();
    });
    recordingTime_ = new QLabel;
    recordingTime_->setAccessibleName(tr("Recording duration"));
    recordingTime_->setObjectName(QStringLiteral("recordingTime"));
    recordingTime_->hide();
    composeLayout->addWidget(recordingTime_, 0, 2);
    recordingClock_.setInterval(200);
    connect(&recordingClock_, &QTimer::timeout, this, [this] {
        const auto elapsed = recordingElapsed_.elapsed() / 1000;
        recordingTime_->setText(QStringLiteral("%1:%2").arg(elapsed / 60).arg(elapsed % 60, 2, 10, QLatin1Char('0')));
    });
    connect(voiceRecorder_, &VoiceRecorder::activeChanged, this, [this] {
        const bool recording = voiceRecorder_->recording();
        if (recording && !recordingClock_.isActive()) {
            recordingElapsed_.start();
            recordingTime_->setText(QStringLiteral("0:00"));
            recordingClock_.start();
        } else if (!recording) {
            recordingClock_.stop();
        }
        recordingTime_->setVisible(recording);
    });
    connect(voice_, &QPushButton::clicked, this, [this] {
        if (voiceRecorder_->active()) {
            voiceRecorder_->stop(true);
        } else if (signedIn_ && !activeChat_.isEmpty()) {
            recordingChat_ = activeChat_;
            voiceRecorder_->start();
        }
    });
    connect(voiceRecorder_, &VoiceRecorder::recorded, this, [this](const QString& path) {
        stageAttachments(recordingChat_, {path});
    });
    connect(voiceRecorder_, &VoiceRecorder::activeChanged, this, &ChatWindow::refreshControls);
    attach_->setObjectName(QStringLiteral("attachButton"));
    composeLayout->addWidget(attach_, 0, 0);
    composeLayout->addWidget(composer_, 0, 1);
    composeLayout->addWidget(voice_, 0, 3);
    composeLayout->addWidget(composerOptions_, 0, 4);
    composeLayout->setColumnStretch(1, 1);
    send_ = new QPushButton;
    send_->setAccessibleName(tr("Send"));
    send_->setToolTip(tr("Send"));
    send_->setObjectName(QStringLiteral("sendButton"));
    send_->setFocusPolicy(Qt::TabFocus);
    send_->setProperty("primary", true);
    composeLayout->addWidget(send_, 0, 5);
    composerBar_->setObjectName(QStringLiteral("conversationComposer"));
    auto* composeArea = new QWidget;
    auto* composeAreaLayout = new QVBoxLayout(composeArea);
    composeAreaLayout->setContentsMargins(16, 6, 16, 16);
    composeAreaLayout->addWidget(composerBar_);
    conversationLayout->addWidget(composeArea);
    for (auto* control : {findButton_, calendarButton_, chatOptions_, composerOptions_, attach_, voice_, send_}) {
        control->setProperty("iconButton", true);
        control->setIconSize(QSize(22, 22));
        control->setMinimumSize(36, 36);
    }
    feedback_ = new ActionToast(conversationPanel_);
    conversationPanel_->installEventFilter(this);
    connect(voiceRecorder_, &VoiceRecorder::problem, feedback_, &ActionToast::setText);

    splitter_->addWidget(sidebarPanel_);
    splitter_->addWidget(conversationPanel_);
    splitter_->setSizes({322, 758});
    splitter_->setStretchFactor(1, 1);
    splitter_->setChildrenCollapsible(false);
    layout->addWidget(splitter_);

    connect(newChat_, &QPushButton::clicked, this, [this] { addChat(false); });
    connect(leaveRoom_, &QAction::triggered, this, &ChatWindow::leaveRoom);
    connect(findButton_, &QPushButton::clicked, this, &ChatWindow::openSearch);
    connect(transcript_, &QTextBrowser::customContextMenuRequested, this, &ChatWindow::showMessageMenu);
    connect(toggleChats_, &QPushButton::clicked, this, [this] {
        setSidebarVisible(sidebarPanel_->isHidden());
        if (!sidebarPanel_->isHidden()) {
            chatListSearch_->setFocus();
        }
    });
    connect(sidebar_, &QListWidget::itemClicked, this, [this] {
        if (compact_ && !activeChat_.isEmpty()) setSidebarVisible(false);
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
    joinRoom_ = chat->addAction(tr("Join room"), this, [this] { addChat(true); });
    joinRoom_->setObjectName(QStringLiteral("joinRoom"));
    auto* formatting = chat->addMenu(tr("Format message"));
    const auto format = [this, formatting](const QString& name, const QString& marker, QKeySequence shortcut) {
        auto* action = formatting->addAction(name, this, [this, marker] {
            auto start = composer_->selectionStart();
            if (start < 0) start = composer_->cursorPosition();
            const auto selected = composer_->selectedText();
            composer_->insert(marker + selected + marker);
            if (selected.isEmpty()) composer_->setCursorPosition(start + marker.size());
            else composer_->setSelection(start + marker.size(), selected.size());
            composer_->setFocus();
        });
        action->setShortcut(shortcut);
        action->setShortcutContext(Qt::WidgetShortcut);
        composer_->addAction(action);
    };
    format(tr("Bold"), QStringLiteral("**"), QKeySequence::Bold);
    format(tr("Italic"), QStringLiteral("*"), QKeySequence::Italic);
    format(tr("Strikethrough"), QStringLiteral("~~"), {});
    format(tr("Inline code"), QStringLiteral("`"), {});
    connect(formatting, &QMenu::aboutToShow, this, [this, formatting] {
        for (auto* action : formatting->actions()) action->setEnabled(composer_->isEnabled() && composer_->isVisible());
    });
    auto* connectionMenu = new QMenu(tr("&Connection"), this);
    auto* transportStatus = connectionMenu->addAction(networkMode_->text());
    auto* copyInvite = connectionMenu->addAction(tr("Copy Wi-Fi invitation"), this, [this] {
        if (!localRoom_->isHosting()) return;
        QApplication::clipboard()->setText(localRoom_->invitation().encode());
        feedback_->setText(tr("Wi-Fi invitation copied."));
    });
    transportStatus->setEnabled(false);
    connectionMenu->addSeparator();
    connect(connectionMenu, &QMenu::aboutToShow, this, [this, transportStatus, copyInvite] {
        copyInvite->setVisible(localRoom_->isHosting());
        transportStatus->setText(networkMode_->text());
    });
    connectionMenu->addAction(tr("Server sign-in"), this, [this] {
        if (signedIn_) {
            feedback_->setText(tr("Disconnect to change the server."));
        } else {
            host_->setFocus();
            host_->selectAll();
        }
    });
    newPollAction_ = chat->addAction(tr("New poll…"), this, &ChatWindow::createPoll);
    auto* composerMenu = new QMenu(composerOptions_);
    composerMenu->addAction(newPollAction_);
    messageTimerAction_ = composerMenu->addAction(tr("Timer for next message…"), this,
        [this] { showTimerOptions(false); });
    composerOptions_->setMenu(composerMenu);
    auto* newChat = chat->addAction(tr("New chat"), QKeySequence::New, this, [this] {
        if (newChat_->isEnabled() && signedIn_) {
            addChat(false);
        }
    });
    newChat->setToolTip(tr("New chat by nickname"));
    chat->addAction(tr("Notes"), this, [this] {
        if (signedIn_) {
            const auto key = ensureChat(self_, false);
            selectChat(key);
            composer_->setFocus();
        }
    });
    auto* blockUser = chat->addAction(tr("Block user…"), this, &ChatWindow::chooseUserToBlock);
    auto* blockedUsers = chat->addAction(tr("Blocked users…"), this, [this] {
        requestedNames_.clear();
        request("BLOCKS", {Command::blockedList, {}, QStringLiteral("show"), 0});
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
    auto* bluetooth = chat->addAction(tr("Bluetooth chat…"), this, [this] {
        auto* dialog = findChild<BluetoothDialog*>();
        if (!dialog) {
            dialog = new BluetoothDialog(signedIn_ ? self_ : nickname_->text(), this);
        }
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
    });
    connectionMenu->addAction(bluetooth);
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
    connectionMenu->addAction(disconnectAction_);
    menuBar()->addMenu(connectionMenu);

    auto* view = menuBar()->addMenu(tr("&View"));
    auto* settings = view->addAction(tr("Settings"), this, &ChatWindow::showSettings);
    settings->setMenuRole(QAction::PreferencesRole);
    settings->setShortcut(QKeySequence(QKeySequence::Preferences).isEmpty()
        ? QKeySequence(QStringLiteral("Ctrl+,")) : QKeySequence(QKeySequence::Preferences));
    view->addSeparator();
    auto* theme = view->addMenu(tr("Theme"));
    themeActions_ = new QActionGroup(theme);
    const auto addTheme = [this, theme](const QString& label, const QString& value) {
        auto* action = theme->addAction(label);
        action->setCheckable(true);
        action->setChecked(QSettings().value(QStringLiteral("theme"), QStringLiteral("dark")) == value);
        themeActions_->addAction(action);
        connect(action, &QAction::triggered, this, [this, value] {
            QSettings settings;
            settings.setValue(QStringLiteral("theme"), value);
            applyAppearance(value, settings.value(QStringLiteral("scale"), 100).toInt());
            refreshControls();
            renderChat();
        });
    };
    addTheme(tr("System"), QStringLiteral("system"));
    addTheme(tr("Light"), QStringLiteral("light"));
    addTheme(tr("Dark"), QStringLiteral("dark"));

    auto* scaleMenu = view->addMenu(tr("Text size"));
    scaleActions_ = new QActionGroup(scaleMenu);
    for (int scale : {100, 115, 130, 150}) {
        auto* action = scaleMenu->addAction(QStringLiteral("%1%").arg(scale));
        action->setCheckable(true);
        action->setChecked(QSettings().value(QStringLiteral("scale"), 100).toInt() == scale);
        scaleActions_->addAction(action);
        connect(action, &QAction::triggered, this, [this, scale] {
            QSettings settings;
            settings.setValue(QStringLiteral("scale"), scale);
            applyAppearance(settings.value(QStringLiteral("theme"), QStringLiteral("dark")).toString(), scale);
            updateLayout();
            renderChat();
        });
    }

    auto* languages = view->addMenu(tr("Language on next launch"));
    languageActions_ = new QActionGroup(languages);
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
        languageActions_->addAction(action);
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
    privateNotificationsAction_ = view->addAction(tr("Hide message content in notifications"));
    privateNotificationsAction_->setObjectName(QStringLiteral("privateNotifications"));
    privateNotificationsAction_->setCheckable(true);
    privateNotificationsAction_->setChecked(QSettings().value(QStringLiteral("privateNotifications"), true).toBool());
    connect(privateNotificationsAction_, &QAction::toggled, this, [](bool enabled) {
        QSettings().setValue(QStringLiteral("privateNotifications"), enabled);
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
    help->addAction(tr("Keyboard shortcuts"), this, [this] {
        showNames(tr("Keyboard shortcuts"), {
            tr("%1 — New chat").arg(QKeySequence(QKeySequence::New).toString(QKeySequence::NativeText)),
            tr("%1 — Find in chat").arg(QKeySequence(QKeySequence::Find).toString(QKeySequence::NativeText)),
            tr("Ctrl+L — Chat list"), tr("Ctrl+M — Message field"), tr("Esc — Close chat")
        });
    });
    help->addAction(tr("Quick start"), this, [this] {
        QDialog dialog(this);
        dialog.setWindowTitle(tr("Quick start"));
        auto* layout = new QVBoxLayout(&dialog);
        auto* guide = new QTextBrowser;
        guide->setPlainText(tr("Enter the server address, port and your nickname. Leave the device key empty to join as a guest. "
            "For a local account, use the same private 64-digit lowercase hexadecimal key each time.\n\n"
            "Open a chat by nickname, or join a room by name. To send a file, choose it, add a caption and press Send.\n\n"
            "For direct Bluetooth chat, pair the devices in your system settings. In TerMess, one person accepts nearby "
            "requests and the other searches.\n\n"
            "In View, you can hide the text of messages in system notifications."));
        layout->addWidget(guide);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        dialog.resize(500, 365);
        dialog.exec();
    });
    auto* about = help->addAction(tr("About TerMess"), this, [this] {
        QDialog dialog(this);
        dialog.setWindowTitle(tr("About TerMess"));
        dialog.setWindowIcon(windowIcon());
        auto* layout = new QVBoxLayout(&dialog);
        layout->setContentsMargins(26, 22, 26, 16);
        const auto center = [&dialog, layout](const QString& text) {
            auto* label = new QLabel(text, &dialog);
            label->setAlignment(Qt::AlignCenter);
            label->setWordWrap(true);
            layout->addWidget(label);
            return label;
        };
        auto* logo = center({});
        const auto pixelRatio = dialog.devicePixelRatioF();
        logo->setPixmap(windowIcon().pixmap(QSize(96, 96), pixelRatio));
        logo->setAccessibleName(tr("TerMess logo"));
        auto* title = center(QStringLiteral("TerMess"));
        title->setObjectName(QStringLiteral("brand"));
        auto* subtitle = center(QStringLiteral("Terra Messaging System"));
        auto subtitleFont = subtitle->font();
        subtitleFont.setItalic(true);
        subtitle->setFont(subtitleFont);
        center(QStringLiteral("Communication beyond boundaries"));
        center(tr("Version %1").arg(QCoreApplication::applicationVersion()));
        layout->addSpacing(8);
        center(tr("Authors"));
        auto* authors = center(QStringLiteral(
            "<a href=\"https://github.com/offZenimo\">offZenimo</a><br>"
            "<a href=\"https://github.com/mishaniader-png\">mishaniader-png</a><br>"
            "<a href=\"https://github.com/VadimKurlenia\">VadimKurlenia</a>"));
        authors->setOpenExternalLinks(true);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        QString notices;
        for (const auto* path : {":/reactions/NOTICE.txt", ":/reactions/LICENSE.txt", ":/fonts/OFL.txt"}) {
            QFile license(QString::fromLatin1(path));
            if (license.open(QIODevice::ReadOnly)) {
                notices += QString::fromUtf8(license.readAll()) + QStringLiteral("\n\n");
            }
        }
        if (!notices.isEmpty()) {
            auto* licenseButton = buttons->addButton(tr("Third-party licenses…"), QDialogButtonBox::ActionRole);
            const auto text = notices;
            connect(licenseButton, &QPushButton::clicked, &dialog, [&dialog, text] {
                QDialog licenseDialog(&dialog);
                licenseDialog.setWindowTitle(tr("Third-party licenses"));
                auto* licenseLayout = new QVBoxLayout(&licenseDialog);
                auto* contents = new QPlainTextEdit(text, &licenseDialog);
                contents->setReadOnly(true);
                licenseLayout->addWidget(contents);
                auto* close = new QDialogButtonBox(QDialogButtonBox::Close, &licenseDialog);
                licenseLayout->addWidget(close);
                connect(close, &QDialogButtonBox::rejected, &licenseDialog, &QDialog::reject);
                licenseDialog.resize(560, 420);
                licenseDialog.exec();
            });
        }
        dialog.resize(390, dialog.sizeHint().height());
        dialog.exec();
    });
    about->setMenuRole(QAction::AboutRole);

    auto* appMenu = new QMenu(this);
    for (auto* action : view->actions()) {
        if (!action->shortcut().isEmpty()) addAction(action);
    }
    appMenu->addAction(minimizeAction_);
    for (auto* category : {chat, connectionMenu, help}) {
        appMenu->addMenu(category);
        for (auto* action : category->actions()) {
            if (!action->shortcut().isEmpty()) addAction(action);
        }
    }
    connect(appMenu, &QMenu::aboutToShow, this, [this, chat] {
        chat->menuAction()->setVisible(signedIn_);
        minimizeAction_->setEnabled(QSystemTrayIcon::isSystemTrayAvailable());
    });
    auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    connect(escape, &QShortcut::activated, this, &ChatWindow::closeActiveChat);
    workspaceMenuButton_->setProperty("iconButton", true);
    workspaceMenuButton_->setIcon(chatIcon(ChatIcon::more, palette().text().color(), devicePixelRatioF()));
    workspaceMenuButton_->setMenu(appMenu);
    sidebarMenuButton_->setMenu(appMenu);
    menuBar()->setNativeMenuBar(false);
    menuBar()->hide();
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
    connect(tray_, &QSystemTrayIcon::messageClicked, this, [this, restore] {
        restore();
        auto chat = chats_.find(notificationChat_);
        if (chat != chats_.end()) {
            selectChat(notificationChat_);
            if (notificationReaction_ != 0) {
                chat->unreadReactions.remove(notificationReaction_);
                conversationTabs_->setCurrentIndex(0);
                mediaPreview_->reset();
                conversationBody_->setCurrentIndex(0);
                jumpToMessage(notificationReaction_);
                refreshActivityButtons();
            } else if (unreadMessagesButton_->isVisible()) {
                unreadMessagesButton_->click();
            }
        }
    });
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

void ChatWindow::notifyIncoming(const QString& key, const QString& summary, qint64 reactionId) {
    if (!notificationsAction_->isChecked() || (isVisible() && !isMinimized() && isActiveWindow())) return;
    QApplication::alert(this, 2500);
    if (!QSystemTrayIcon::isSystemTrayAvailable() || !QSystemTrayIcon::supportsMessages() ||
        (lastNotification_.isValid() && lastNotification_.elapsed() < 1000)) {
        return;
    }
    const auto chat = chats_.constFind(key);
    if (chat == chats_.cend()) return;
    syncTray();
    lastNotification_.start();
    notificationChat_ = key;
    notificationReaction_ = reactionId;
    const auto title = chat->room ? QStringLiteral("# ") + chat->name : chat->name;
    const auto notice = reactionId == 0 ? tr("New message in %1").arg(title) : tr("New reaction in %1").arg(title);
    const bool privateNotice = privateNotificationsAction_->isChecked() || summary.isEmpty();
    tray_->showMessage(privateNotice ? windowTitle() : notice, privateNotice ? notice : summary.left(180),
                       QSystemTrayIcon::Information);
}

void ChatWindow::refreshActivityButtons() {
    const auto chat = chats_.constFind(activeChat_);
    const bool reading = chat != chats_.cend() && transcript_->isVisible();
    const auto messages = reading ? chat->unread : 0;
    const auto reactions = reading ? chat->unreadReactions.size() : 0;
    unreadMessagesButton_->setText(QStringLiteral("↓  %1").arg(messages));
    unreadReactionsButton_->setText(QStringLiteral("♡  %1").arg(reactions));
    unreadMessagesButton_->setVisible(messages > 0);
    unreadReactionsButton_->setVisible(reactions > 0);
    chatActivity_->setVisible(messages > 0 || reactions > 0);
    positionOverlays();
}

void ChatWindow::updateNetworkMode(ServerConnection::Mode mode) {
    using Mode = ServerConnection::Mode;
    if (localRoomSession_ && mode != Mode::offline && mode != Mode::connecting) {
        networkMode_->setText(tr("Wi-Fi · Local room"));
        return;
    }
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
    conversationPanel_->setVisible(!compact_ || !visible);
    toggleChats_->setText(visible && !compact_ ? tr("Hide chats") :
        visible ? tr("Conversation") : tr("Chats"));
    toggleChats_->setEnabled(!visible || !compact_ || !activeChat_.isEmpty());
    if (visible && !compact_ && splitter_->sizes().value(0) == 0) {
        splitter_->setSizes({288, qMax(240, width() - 288)});
    }
}

void ChatWindow::updateLayout() {
    const bool narrow = width() < qMax(720, fontMetrics().averageCharWidth() * 110);
    if (compact_ != narrow) {
        compact_ = narrow;
        workspaceToolbar_->setVisible(!signedIn_ || compact_);
        setSidebarVisible(!compact_ || activeChat_.isEmpty());
        if (signedIn_) refreshControls();
    }
}

void ChatWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    updateLayout();
    if (signedIn_ && !activeChat_.isEmpty()) {
        QTimer::singleShot(0, this, [this] { if (signedIn_) renderChat(); });
    }
}

void ChatWindow::positionOverlays() {
    if (feedback_) feedback_->reposition();
    chatActivity_->adjustSize();
    chatActivity_->move(conversationPanel_->width() - chatActivity_->width() - 24,
        qMax(0, conversationPanel_->height() - chatActivity_->height() - 87));
    chatActivity_->raise();
    feedback_->raise();
}

void ChatWindow::closeActiveChat() {
    if (activeChat_.isEmpty()) return;
    if (!searchBar_->isHidden()) {
        closeSearch();
        return;
    }
    if (conversationBody_->currentWidget() == mediaPreview_) {
        mediaPreview_->reset();
        conversationBody_->setCurrentIndex(conversationTabs_->currentIndex());
        return;
    }
    const QSignalBlocker blocker(sidebar_);
    sidebar_->setCurrentItem(nullptr);
    chooseChat();
}

bool ChatWindow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == ownProfile_ && signedIn_ && (event->type() == QEvent::Resize || event->type() == QEvent::FontChange))
        updateOwnProfileLabel();
    if (watched == conversationPanel_ && event->type() == QEvent::Resize) positionOverlays();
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
                scheduleChatRequests();
            }
        });
    }
}

void ChatWindow::resetSessionPreferences() {
    hiddenMessages_.clear();
    messagePriorities_.clear();
    importantFolders_.clear();
    savedFolderOrder_.clear();
    hiddenSavedPresets_.clear();
    chatMarks_.clear();
    chatFolders_.clear();
    hiddenMessagesSetting_.clear();
    importantMessagesSetting_.clear();
    chatMarksSetting_.clear();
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
    resetSessionPreferences();
    if (account_) {
        const auto scope = QStringLiteral("%1/%2/%3").arg(address.toString()).arg(port_->value()).arg(self_);
        hiddenMessagesSetting_ = QStringLiteral("hiddenMessages/") + scope;
        importantMessagesSetting_ = QStringLiteral("importantMessages/") + scope;
        chatMarksSetting_ = QStringLiteral("chatMarks/") + scope;
        const auto saved = QSettings().value(hiddenMessagesSetting_).toStringList();
        for (const auto& id : saved) {
            if (const auto value = id.toLongLong(); value > 0) {
                hiddenMessages_.insert(value);
            }
        }
        const QSettings settings;
        chatFolders_ = settings.value(chatMarksSetting_ + QStringLiteral("/folders")).toStringList();
        const auto marks = settings.value(chatMarksSetting_).toMap();
        for (auto mark = marks.cbegin(); mark != marks.cend(); ++mark) {
            if (mark.key().size() < 2 || !validName(mark.key().mid(1))) continue;
            const auto savedMark = mark.value().toMap();
            chatMarks_.insert(mark.key(), {savedMark.value(QStringLiteral("pinned")).toBool(),
                savedMark.value(QStringLiteral("favorite")).toBool(), savedMark.value(QStringLiteral("contact")).toBool(),
                savedMark.value(QStringLiteral("folder")).toString()});
        }
        importantFolders_ = settings.value(importantMessagesSetting_ + QStringLiteral("/folders")).toStringList();
        savedFolderOrder_ = settings.value(importantMessagesSetting_ + QStringLiteral("/order")).toStringList();
        hiddenSavedPresets_ = settings.value(importantMessagesSetting_ + QStringLiteral("/hiddenPresets")).toStringList();
        const auto priorities = settings.value(importantMessagesSetting_).toMap();
        for (auto item = priorities.cbegin(); item != priorities.cend(); ++item) {
            const auto id = item.key().toLongLong();
            const auto savedMark = item.value().toMap();
            const auto level = savedMark.isEmpty() ? item.value().toInt() : savedMark.value(QStringLiteral("priority")).toInt();
            const auto folder = savedMark.value(QStringLiteral("folder")).toString();
            if (id > 0 && ((level > 0 && level <= 3) || (!folder.isEmpty() && importantFolders_.contains(folder)))) {
                messagePriorities_.insert(id, {level, savedMark.value(QStringLiteral("addedAt")).toLongLong(), folder});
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
    joiningLocalRoom_ = false;
    localRoomSession_ = false;
    localRoom_->stop();
    ++profileSession_;
    profiles_.clear();
    profileLookups_.clear();
    profileUpdates_.clear();
    profileFields_.clear();
    profileImage_.clear();
    extendedProfile_ = true;
    for (auto* reply : avatarNetwork_.findChildren<QNetworkReply*>()) reply->abort();
    accountLabel_->clear();
    accountLabel_->hide();
    syncTray();
    attachmentBatchChat_.clear();
    attachmentBatch_.clear();
    attachments_.reset();
    voiceRecorder_->stop(false);
    voiceRecorder_->clearFiles();
    blockedUsers_.clear();
    blockedListLoaded_ = false;
    stopVoicePlayback();
    savedAttachments_.clear();
    mediaPreview_->reset();
    conversationBody_->setCurrentIndex(0);
    requestTimer_.stop();
    pending_ = {};
    history_.clear();
    activeChat_.clear();
    notificationChat_.clear();
    notificationReaction_ = 0;
    refreshActivityButtons();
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
    toggleChats_->hide();
    workspaceToolbar_->show();
    chatListSearch_->clear();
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
        selectChat(chat);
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
    chat.entry = new ChatListItem;
    chat.entry->setData(Qt::UserRole, key);
    updateEntry(chat);
    chats_.insert(key, chat);
    qsizetype insertion = sidebar_->count();
    if (chatMarks_.value(key).pinned) {
        insertion = 0;
        while (insertion < sidebar_->count() &&
            chatMarks_.value(sidebar_->item(insertion)->data(Qt::UserRole).toString()).pinned) ++insertion;
    }
    sidebar_->insertItem(insertion, chat.entry);
    filterChats();
    scheduleChatRequests();
    return key;
}

void ChatWindow::updateEntry(Conversation& chat) {
    chat.unread = 0;
    chat.firstUnreadRow = -1;
    for (qsizetype row = 0; row < chat.messages.size(); ++row) {
        if (!chat.messages.at(row).unread) continue;
        if (chat.firstUnreadRow < 0) chat.firstUnreadRow = row;
        ++chat.unread;
    }
    const auto title = chat.room ? QStringLiteral("# ") + chat.name : chat.name == self_ ? tr("Notes") : displayName(chat.name);
    const auto mark = chatMarks_.value(chat.entry->data(Qt::UserRole).toString());
    auto text = title;
    if (mark.favorite) text.prepend(QStringLiteral("★ "));
    if (mark.pinned) text.prepend(QStringLiteral("◆ "));
    if (chat.unread) text += tr(" (%1 unread)").arg(chat.unread);
    if (!chat.unreadReactions.isEmpty()) text += tr(" (%1 reactions)").arg(chat.unreadReactions.size());
    chat.entry->setText(text);
    chat.entry->setData(ChatListItem::titleRole, mark.favorite ? QStringLiteral("★ ") + title : title);
    chat.entry->setData(ChatListItem::avatarRole, chat.room ? QStringLiteral("#") + chat.name : displayName(chat.name));
    chat.entry->setData(ChatListItem::pictureRole, chat.room ? QPixmap{} : avatarPhoto(chat.name));
    chat.entry->setData(ChatListItem::activityRole, chat.lastActivity);
    chat.entry->setData(ChatListItem::pinRole, mark.pinned);
    const auto last = std::find_if(chat.messages.crbegin(), chat.messages.crend(),
                                  [](const Message& entry) { return !entry.system; });
    if (last != chat.messages.crend()) {
        auto preview = last->deleted ? tr("Message deleted") :
            last->attachmentCaption.isEmpty() ? last->body : last->attachmentCaption;
        chat.entry->setData(ChatListItem::previewRole, preview.simplified());
    }
    if (chat.lastActivity > 0) {
        const auto activity = QDateTime::fromMSecsSinceEpoch(chat.lastActivity);
        chat.entry->setData(ChatListItem::timeRole, activity.date() == QDate::currentDate()
            ? QLocale().toString(activity.time(), QStringLiteral("HH:mm"))
            : QLocale().toString(activity.date(), QStringLiteral("dd MMM")));
    }
    chat.entry->setData(ChatListItem::unreadRole, chat.unread ? QString::number(chat.unread) :
        chat.unreadReactions.isEmpty() ? QString{} : QStringLiteral("♡"));
}

void ChatWindow::selectChat(const QString& key) {
    const auto chat = chats_.constFind(key);
    if (chat == chats_.cend()) return;
    if (chat->entry->isHidden()) {
        chatListSearch_->clear();
        chatFilter_->setCurrentIndex(0);
    }
    if (sidebar_->currentItem() != chat->entry) sidebar_->setCurrentItem(chat->entry);
    else if (activeChat_ != key) chooseChat();
}

void ChatWindow::chooseChat() {
    stopVoicePlayback();
    previewedFile_ = 0;
    mediaPreview_->reset();
    conversationBody_->setCurrentIndex(0);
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
        composer_->setText(chat->draft);
    } else {
        composer_->clear();
    }
    if (compact_) {
        setSidebarVisible(activeChat_.isEmpty());
        if (!activeChat_.isEmpty()) composer_->setFocus();
    }
    refreshAttachmentDraft();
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
    if (std::any_of(encoded.begin(), encoded.end(), [](unsigned char ch) { return ch < 32 || ch == 127; })) {
        feedback_->setText(tr("Send a single line of text."));
        return;
    }
    if (!chat->attachmentPaths.isEmpty()) {
        if (attachments_.isSending() || !attachmentBatchChat_.isEmpty() || !connection_.supportsFiles()) return;
        if ((!connection_.supportsExtendedFiles() && !body.trimmed().isEmpty()) ||
            encoded.size() > static_cast<qsizetype>(protocol::maxFileCaptionBytes)) {
            feedback_->setText(connection_.supportsExtendedFiles() ? tr("The file caption exceeds 256 UTF-8 bytes.")
                : tr("This server does not support file captions."));
            return;
        }
        attachmentBatchChat_ = activeChat_;
        attachmentBatchCaption_ = body;
        attachmentBatch_ = chat->attachmentPaths;
        attachmentGroup_ = attachmentBatch_.size() > 1 && connection_.supportsFileBatches()
            ? (QRandomGenerator::system()->generate64() | quint64{1}) : 0;
        stopAttachmentBatch_ = false;
        feedback_->clear();
        sendNextAttachment();
        return;
    }
    if (body.trimmed().isEmpty()) return;
    QByteArray wire;
    if (chat->sendTimer >= 0 && connection_.supportsRoomActions()) {
        wire = QByteArray(chat->room ? "POST_TTL " : "SEND_TTL ") + chat->name.toLatin1() + ' ' +
            QByteArray::number(chat->sendTimer) + ' ' + QByteArray::number(chat->replyTo) + ' ' + encoded;
    } else if (chat->room && connection_.supportsRoomActions()) {
        wire = "POST2 " + chat->name.toLatin1() + ' ' + QByteArray::number(chat->replyTo) + ' ' + encoded;
    } else if (chat->replyTo != 0) {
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
        stopAttachmentBatch_ = true;
        attachments_.cancelSend();
        return;
    }
    const auto chat = activeChat_;
    if (!signedIn_ || !connection_.supportsFiles() || !chats_.contains(chat)) {
        return;
    }
    const auto paths = QFileDialog::getOpenFileNames(this, tr("Choose files to send"),
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
    stageAttachments(chat, paths);
}

void ChatWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (signedIn_ && chats_.contains(activeChat_) && activeChat_ != attachmentBatchChat_ &&
        connection_.supportsFiles() && event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
}

void ChatWindow::dropEvent(QDropEvent* event) {
    QStringList files;
    for (const auto& url : event->mimeData()->urls()) {
        if (url.isLocalFile()) files.append(url.toLocalFile());
    }
    if (!files.isEmpty()) {
        stageAttachments(activeChat_, files);
        event->acceptProposedAction();
    }
}

void ChatWindow::stageAttachments(const QString& key, const QStringList& paths) {
    constexpr qsizetype maxFilesInDraft = 12;
    auto chat = chats_.find(key);
    if (!signedIn_ || !connection_.supportsFiles() || chat == chats_.end() || key == attachmentBatchChat_) return;
    const auto limit = connection_.supportsExtendedFiles() ? protocol::maxExtendedFileBytes : protocol::maxFileBytes;
    for (const auto& path : paths) {
        if (chat->attachmentPaths.contains(path)) continue;
        const QFileInfo file(path);
        if (!file.isFile()) {
            feedback_->setText(tr("Only local files can be attached."));
        } else if (file.size() > static_cast<qint64>(limit)) {
            feedback_->setText(tr("%1 exceeds the %2 MiB file limit.").arg(file.fileName()).arg(limit / (1024 * 1024)));
        } else if (chat->attachmentPaths.size() == maxFilesInDraft) {
            feedback_->setText(tr("Select up to %1 files at once.").arg(maxFilesInDraft));
            break;
        } else {
            chat->attachmentPaths.append(path);
        }
    }
    refreshAttachmentDraft();
    refreshControls();
}

void ChatWindow::refreshAttachmentDraft() {
    const auto chat = chats_.constFind(activeChat_);
    attachmentDraft_->clear();
    if (chat != chats_.cend()) {
        for (const auto& path : chat->attachmentPaths) {
            auto* item = new QListWidgetItem(QFileInfo(path).fileName(), attachmentDraft_);
            item->setToolTip(path.toHtmlEscaped());
        }
        if (attachmentDraft_->count() == 1) attachmentDraft_->setCurrentRow(0);
    }
}

void ChatWindow::sendNextAttachment() {
    if (signedIn_ && !attachments_.isSending() && !attachmentBatch_.isEmpty()) {
        attachments_.sendFile(attachmentBatch_.first(), attachmentBatchChat_, attachmentBatchCaption_, attachmentGroup_);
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
    QDir downloads(QSettings().value(QStringLiteral("downloadFolder"),
        QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)).toString());
    if (!downloads.exists()) downloads.setPath(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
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
    if (!savedAttachments_.contains(id)) {
        const auto attachment = attachments_.cachedFile(id);
        if (attachment && mediaPreview_->openCached(attachment->name, attachment->contents)) {
            previewedFile_ = id;
            conversationBody_->setCurrentWidget(mediaPreview_);
        } else {
            feedback_->setText(tr("Could not preview the attachment."));
        }
        return;
    }
    const QFileInfo file(savedAttachments_.value(id));
    if (!file.isFile()) {
        savedAttachments_.remove(id);
        renderChat();
        feedback_->setText(tr("The saved file is no longer available."));
        return;
    }
    if (mediaPreview_->openFile(file.absoluteFilePath())) {
        previewedFile_ = id;
        conversationBody_->setCurrentWidget(mediaPreview_);
    } else {
        QDesktopServices::openUrl(QUrl::fromLocalFile(file.absoluteFilePath()));
    }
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
    if (pending_.command == Command::send) chats_[pending_.chat].sendTimer = -1;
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
    const bool visible = signedIn_ && chat != chats_.end() && isVisible() && !isMinimized() &&
        isActiveWindow() && transcript_->isVisible();
    if (visible && !chat->unreadReactions.isEmpty()) {
        const auto removed = chat->unreadReactions.removeIf([this](qint64 id) {
            const auto offset = reactionOffsets_.constFind(id);
            return offset != reactionOffsets_.cend() && messageBodyVisible(*offset);
        });
        if (removed > 0) {
            updateEntry(*chat);
            refreshActivityButtons();
        }
    }
    if (visible && chat->firstUnreadRow >= 0 && bodyOffsets_.size() == chat->messages.size()) {
        bool changed = false;
        for (auto row = chat->firstUnreadRow; row < bodyOffsets_.size(); ++row) {
            if (chat->messages.at(row).unread && messageBodyVisible(bodyOffsets_.at(row))) {
                chat->messages[row].unread = false;
                changed = true;
            }
        }
        if (changed) {
            updateEntry(*chat);
            refreshActivityButtons();
        }
    }
    if (signedIn_ && account_ && pending_.command == Command::none && !profileLookups_.contains(self_)) {
        profileLookups_.insert(self_);
        if (requestProfile(self_)) return;
    }
    if (signedIn_ && account_ && pending_.command == Command::none &&
        connection_.supportsChatActions() && !blockedListLoaded_) {
        requestedNames_.clear();
        blockedListLoaded_ = request("BLOCKS", {Command::blockedList});
        if (blockedListLoaded_) return;
    }
    if (!signedIn_ || pending_.command != Command::none || chat == chats_.end() ||
        (chat->room && !connection_.supportsRoomActions())) {
        return;
    }
    if (connection_.supportsRoomActions() && !chat->timerLoaded) {
        const auto kind = chat->room ? "ROOM " : "USER ";
        chat->timerLoaded = request(QByteArray("CHAT_TTL ") + kind + chat->name.toLatin1(),
            {Command::chatTimer, activeChat_, {}, 0});
        if (chat->timerLoaded) return;
    }
    if (account_ && !chat->room && !profileLookups_.contains(chat->name)) {
        profileLookups_.insert(chat->name);
        if (requestProfile(chat->name)) return;
    }
    if (account_ && !chat->room && !chat->historyLoaded) {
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
    chatHeader_->setVisible(hasChat);
    emptyChat_->setVisible(!hasChat);
    emptyNewChat_->setEnabled(idle);
    conversationBody_->setVisible(hasChat);
    const auto title = !hasChat ? tr("Messages") : chat->room ? QStringLiteral("# ") + chat->name
        : chat->name == self_ ? tr("Notes") : displayName(chat->name);
    chatTitle_->setText(title);
    chatTitle_->setToolTip(title);
    if (hasChat) chatAvatar_->setPixmap(conversationAvatar(chat->room ? QStringLiteral("#") + chat->name : displayName(chat->name),
                                                          47, devicePixelRatioF(), chat->room ? QPixmap{} : avatarPhoto(chat->name)));
    conversationTabs_->setVisible(hasChat && !reading);
    disconnectAction_->setEnabled(signedIn_);
    findAction_->setEnabled(hasChat && reading);
    findButton_->setVisible(hasChat && reading);
    calendarButton_->setEnabled(idle && hasChat);
    composerBar_->parentWidget()->setVisible(hasChat && reading);
    const bool staged = hasChat && !chat->attachmentPaths.isEmpty();
    attachmentBar_->setVisible(reading && staged);
    replyBar_->setVisible(hasChat && reading && chat->replyTo != 0);
    if (hasChat && chat->replyTo != 0) {
        replyPreview_->setText(replySummary(chat->replyTo));
    }
    composer_->setEnabled(hasChat);
    composer_->setPlaceholderText(staged ? tr("Add a caption to the selected files") : tr("Write a message"));
    send_->setEnabled(idle && hasChat && (!staged || (attachmentBatchChat_.isEmpty() && !attachments_.isSending())));
    removeAttachment_->setEnabled(staged && attachmentDraft_->currentRow() >= 0 && activeChat_ != attachmentBatchChat_);
    attach_->setEnabled(signedIn_ && (attachments_.isSending() || (hasChat && connection_.supportsFiles())));
    attach_->setText({});
    voice_->setText({});
    voice_->setEnabled(voiceRecorder_->active() || (hasChat && connection_.supportsFiles() &&
        activeChat_ != attachmentBatchChat_));
    attach_->setAccessibleName(attachments_.isSending() ? tr("Cancel file") : tr("Attach file…"));
    voice_->setAccessibleName(voiceRecorder_->active() ? tr("Stop recording") : tr("Record voice"));
    attach_->setToolTip(!connection_.supportsFiles() ? tr("This server does not support attachments.") :
        attachments_.isSending() ? tr("Cancel file") : tr("Select files, add a caption, then send."));
    voice_->setToolTip(voice_->accessibleName());
    const auto ink = palette().text().color();
    const auto ratio = devicePixelRatioF();
    newChat_->setIcon(chatIcon(ChatIcon::plus, ink, ratio));
    searchIcon_->setIcon(chatIcon(ChatIcon::search, palette().placeholderText().color(), ratio));
    folderMenuButton_->setIcon(chatIcon(ChatIcon::folders, ink, ratio));
    sidebarSettings_->setIcon(chatIcon(ChatIcon::settings, ink, ratio));
    sidebarMenuButton_->setIcon(chatIcon(ChatIcon::more, ink, ratio));
    workspaceMenuButton_->setIcon(chatIcon(ChatIcon::more, ink, ratio));
    chatOptions_->setIcon(chatIcon(ChatIcon::more, ink, ratio));
    composerOptions_->setIcon(chatIcon(ChatIcon::more, ink, ratio));
    pinnedMessages_->setText({});
    pinnedMessages_->setAccessibleName(tr("Pinned messages"));
    pinnedMessages_->setToolTip(tr("Pinned messages"));
    pinnedMessages_->setIcon(chatIcon(ChatIcon::pinList, ink, ratio));
    findButton_->setIcon(chatIcon(ChatIcon::search, ink, ratio));
    calendarButton_->setIcon(chatIcon(ChatIcon::calendar, ink, ratio));
    attach_->setIcon(chatIcon(attachments_.isSending() ? ChatIcon::close : ChatIcon::clip, ink, ratio));
    voice_->setIcon(chatIcon(voiceRecorder_->active() ? ChatIcon::close : ChatIcon::microphone, ink, ratio));
    send_->setIcon(chatIcon(ChatIcon::send, send_->isEnabled() ? QColor("#15342b") : ink, ratio));
    newChat_->setEnabled(idle);
    joinRoom_->setEnabled(idle);
    leaveRoom_->setVisible(hasChat && chat->room);
    leaveRoom_->setEnabled(idle);
    roomMembers_->setVisible(hasChat && chat->room && connection_.supportsRoomActions());
    roomMembers_->setEnabled(idle);
    timerOptions_->setVisible(hasChat && connection_.supportsRoomActions());
    timerOptions_->setEnabled(idle);
    chatOptions_->setVisible(hasChat);
    refreshActivityButtons();
    newPollAction_->setEnabled(idle && hasChat && connection_.supportsRoomActions());
    messageTimerAction_->setVisible(hasChat && connection_.supportsRoomActions());
    messageTimerAction_->setEnabled(idle && !staged);
    composerOptions_->setVisible(connection_.supportsRoomActions());
    if (hasChat) {
        const auto seconds = chat->sharedTimer;
        timerOptions_->setText(seconds > 0 ? tr("Chat timer · %1 s").arg(seconds) : tr("Chat timer"));
        const auto next = chat->sendTimer;
        messageTimerAction_->setText(next > 0 ? tr("Next message · %1 s").arg(next) : tr("Timer for next message…"));
    }
}

void ChatWindow::appendMessage(const QString& key, Message message, bool incoming) {
    if (hiddenMessages_.contains(message.id)) {
        return;
    }
    auto& chat = chats_[key];
    message.unread = incoming;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    if (chat.messages.size() >= maxVisibleMessages) {
        chat.unreadReactions.remove(chat.messages.first().id);
        chat.messages.removeFirst();
    }
    if (!message.system) chat.lastActivity = qMax(chat.lastActivity, message.sentAt > 0
        ? message.sentAt * 1000 : now);
    if (!message.system && message.sentAt <= 0) message.sentAt = now / 1000;
    chat.messages.append(std::move(message));
    if (key == activeChat_) {
        renderChat();
    }
    if (incoming) {
        const auto& received = chat.messages.last();
        notifyIncoming(key, received.attachmentCaption.isEmpty() ? received.body : received.attachmentCaption);
    }
    updateEntry(chat);
    {
        const QSignalBlocker blocker(sidebar_);
        sidebar_->sortItems();
    }
    if (key == activeChat_) refreshActivityButtons();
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
    const bool room = command == "ROOM" || command == "ROOM2";
    const bool identified = command == "MSG2" || command == "ROOM2";
    const auto roomName = room ? QString::fromLatin1(takeField(rest)) : QString{};
    const auto id = identified ? takeField(rest).toLongLong() : 0;
    const auto sender = QString::fromLatin1(takeField(rest));
    const auto reply = identified ? takeField(rest).toLongLong() : 0;
    const auto sentAt = command == "ROOM2" ? takeField(rest).toLongLong() : 0;
    if (!validName(sender) || (room && !validName(roomName)) || (identified && id == 0)) {
        return;
    }
    if (id != 0 && findMessage(id)) {
        return;
    }
    const auto key = ensureChat(room ? roomName : sender, room);
    Message message{id, sender, QString::fromUtf8(rest), "SENT", false, reply};
    message.sentAt = sentAt;
    appendMessage(key, std::move(message), sender != self_);
    if (!room && id != 0 && sender != self_) {
        connection_.send("ACK " + QByteArray::number(id));
    }
    scheduleChatRequests();
}

void ChatWindow::handleState(qint64 id, const QByteArray& status) {
    if (id == 0) {
        return;
    }
    if ((pending_.command == Command::send || pending_.command == Command::pollCreate) &&
        pending_.chat.startsWith(QLatin1Char('@')) && status == "SENT") {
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
            if (message->attachmentId != 0) {
                attachments_.forgetFile(message->attachmentId);
                savedAttachments_.remove(message->attachmentId);
                if (previewedFile_ == message->attachmentId) {
                    previewedFile_ = 0;
                    mediaPreview_->reset();
                    conversationBody_->setCurrentIndex(conversationTabs_->currentIndex());
                }
            }
            message->pinned = false;
            message->unread = false;
            for (auto& chat : chats_) updateEntry(chat);
            message->senderReaction.clear();
            message->recipientReaction.clear();
            message->roomReactions.clear();
            message->pollOptions.clear();
            message->pollVotes.clear();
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
        Message saved{id, sender, QString::fromUtf8(rest), status, marker == "DELETED", reply};
        saved.unread = sender != self_ && !saved.deleted && saved.status != "READ";
        history_.append(std::move(saved));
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
    bool fromHistory = false;
    for (auto& saved : history_) {
        if (saved.id == id) {
            apply(saved);
            fromHistory = true;
            break;
        }
    }
    if (auto* message = findMessage(id)) {
        const bool changed = !fromHistory && message->sender == self_ && recipient != "-" && !recipient.isEmpty() &&
            recipient != message->recipientReaction;
        apply(*message);
        if (changed) {
            for (auto chat = chats_.begin(); chat != chats_.end(); ++chat) {
                if (std::any_of(chat->messages.cbegin(), chat->messages.cend(),
                    [id](const Message& entry) { return entry.id == id; })) {
                    if (chat.key() != chatKey(self_, false)) {
                        chat->unreadReactions.insert(id);
                        updateEntry(*chat);
                        notifyIncoming(chat.key(), reactionIcon(recipient) + QStringLiteral(" ") + message->body, id);
                    }
                    break;
                }
            }
        }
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
        if (pending_.command == Command::profileRead) {
            if (pending_.messageId == 1 && fields == "UNKNOWN_COMMAND") {
                const auto previous = std::exchange(pending_, {});
                requestTimer_.stop();
                extendedProfile_ = false;
                if (!requestProfile(previous.chat, previous.body)) finishRequest();
                return;
            }
            const auto open = pending_.body == QStringLiteral("open");
            const auto nickname = pending_.chat;
            finishRequest();
            if (open) QTimer::singleShot(0, this, [this, nickname] { if (signedIn_) openProfileEditor(nickname); });
            return;
        }
        if (pending_.command == Command::profileSave) {
            profileUpdates_.clear();
            const auto nickname = pending_.chat;
            finishRequest(tr("Could not save all profile fields."));
            profileLookups_.remove(nickname);
            return;
        }
        if (pending_.command == Command::read) {
            if (auto* message = findMessage(pending_.messageId)) {
                message->status.clear();
            }
            finishRequest();
        } else if (pending_.command == Command::historyDay) {
            const auto key = pending_.chat;
            const auto date = QDate::fromString(pending_.body, Qt::ISODate);
            history_.clear();
            finishRequest();
            if (activeChat_ == key && !jumpToDate(date)) {
                feedback_->setText(fields == "UNKNOWN_COMMAND"
                    ? tr("This server cannot load history by date.") : chatError(fields));
            }
        } else if (pending_.command == Command::blockedList && pending_.body.isEmpty()) {
            finishRequest();
        } else if (fields == "UNKNOWN_COMMAND" &&
                   (pending_.command == Command::block || pending_.command == Command::unblock ||
                    pending_.command == Command::blockedList)) {
            finishRequest(tr("This server does not support blocked users."));
        } else {
            finishRequest(chatError(fields));
        }
    } else if (command == "MSG2" || command == "MSG" || command == "ROOM" || command == "ROOM2") {
        handleMessage(command, fields);
    } else if (command == "ROOM_MEMBER") {
        const auto room = QString::fromLatin1(takeField(fields));
        const auto change = takeField(fields);
        const auto name = QString::fromLatin1(fields);
        const auto key = chatKey(room, true);
        if (chats_.contains(key) && validName(name) && (change == "JOIN" || change == "LEAVE")) {
            Message notice;
            notice.system = true;
            notice.body = change == "JOIN" ? tr("%1 joined the room.").arg(name) : tr("%1 left the room.").arg(name);
            appendMessage(key, std::move(notice), false);
        }
    } else if (command == "ROOM_DETAIL") {
        const auto id = takeField(fields).toLongLong();
        const auto pin = takeField(fields);
        const auto own = takeField(fields);
        if (auto* message = findMessage(id); message && (pin == "0" || pin == "1")) {
            const auto prior = message->roomReactions;
            message->pinned = pin == "1";
            message->senderReaction = own;
            message->roomReactions = fields.isEmpty() ? QList<QByteArray>{} : fields.split(' ');
            if (message->sender == self_ && std::any_of(message->roomReactions.cbegin(), message->roomReactions.cend(),
                [&prior, &own](const QByteArray& code) { return code != own && !prior.contains(code); })) {
                for (auto chat = chats_.begin(); chat != chats_.end(); ++chat) {
                    if (chat->room && std::any_of(chat->messages.cbegin(), chat->messages.cend(),
                        [id](const Message& entry) { return entry.id == id; })) {
                        chat->unreadReactions.insert(id);
                        updateEntry(*chat);
                        notifyIncoming(chat.key(), message->body, id);
                        break;
                    }
                }
            }
            renderChat();
        }
    } else if (command == "STATE") {
        const auto id = takeField(fields).toLongLong();
        handleState(id, fields);
    } else if (command == "FILE_MESSAGE") {
        const auto upload = takeField(fields).toULongLong();
        const auto id = takeField(fields).toLongLong();
        const auto sentAt = takeField(fields).toLongLong();
        const auto group = fields.toULongLong();
        if (upload == 0 || id >= 0 || sentAt <= 0) return;
        for (auto& chat : chats_) {
            const auto file = std::find_if(chat.messages.begin(), chat.messages.end(), [upload](const Message& entry) {
                return entry.attachmentId == upload;
            });
            if (file != chat.messages.end() && file->id == 0) {
                file->id = id;
                file->sentAt = sentAt;
                file->attachmentGroup = group;
                file->status = "SENT";
                if (!chat.room && file->sender != self_) connection_.send("ACK " + QByteArray::number(id));
                if (group > 0) {
                    const auto from = file - chat.messages.begin();
                    auto to = from;
                    for (auto row = from - 1; row >= 0; --row) {
                        const auto& previous = chat.messages.at(row);
                        if (previous.attachmentGroup == group && previous.sender == file->sender &&
                            QDateTime::fromSecsSinceEpoch(previous.sentAt).date() ==
                            QDateTime::fromSecsSinceEpoch(sentAt).date()) {
                            to = row + 1;
                            break;
                        }
                    }
                    if (to < from) {
                        chat.messages.move(from, to);
                        updateEntry(chat);
                    }
                }
                renderChat();
                scheduleChatRequests();
                break;
            }
        }
    } else if (command == "PROFILE" && pending_.command == Command::profileRead) {
        if (pending_.messageId == 1) profileFields_ = fields;
        else receiveProfile(fields);
    } else if (pending_.command == Command::profileRead && pending_.messageId == 1 &&
               command == "PROFILE_IMAGE" &&
               profileImage_.size() + fields.size() <= qsizetype(protocol::maxAvatarBase64Bytes)) {
        profileImage_.append(fields);
    } else if (pending_.command == Command::profileRead && line == "OK PROFILE2") {
        receiveProfile(std::exchange(profileFields_, {}));
    } else if (line == "OK SETPROFILE" && pending_.command == Command::profileSave) {
        requestTimer_.stop();
        pending_ = {};
        if (!sendProfileUpdate()) {
            requestProfile(self_, QStringLiteral("saved"));
        }
    } else if (command == "TIMER") {
        const auto kind = takeField(fields);
        const auto name = QString::fromLatin1(takeField(fields));
        bool valid = false;
        const auto seconds = fields.toInt(&valid);
        if (valid && seconds >= 0 && seconds <= 86400 && (kind == "ROOM" || kind == "USER")) {
            if (auto chat = chats_.find(chatKey(name, kind == "ROOM")); chat != chats_.end()) {
                const auto key = chat.key();
                const bool initial = pending_.command == Command::chatTimer && pending_.chat == key &&
                                     pending_.body.isEmpty();
                if (!initial && chat->sharedTimer != seconds) {
                    Message notice;
                    notice.system = true;
                    notice.body = seconds > 0 ? tr("Chat timer enabled · %1 s").arg(seconds) : tr("Chat timer disabled");
                    appendMessage(key, std::move(notice), false);
                }
                chat->sharedTimer = seconds;
                chat->timerLoaded = true;
                refreshControls();
            }
        }
    } else if (line == "OK CHAT_TTL" && pending_.command == Command::chatTimer) {
        finishRequest();
    } else if (command == "SENT_AT" || command == "EXPIRES_AT") {
        const auto id = takeField(fields).toLongLong();
        const auto when = fields.toLongLong();
        if (id != 0 && when > 0) {
            for (auto& saved : history_) {
                if (saved.id == id) {
                    (command == "SENT_AT" ? saved.sentAt : saved.expiresAt) = when;
                    break;
                }
            }
            if (auto* message = findMessage(id)) {
                (command == "SENT_AT" ? message->sentAt : message->expiresAt) = when;
                renderChat();
            }
        }
    } else if (command == "POLL_STATE") {
        const auto id = takeField(fields).toLongLong();
        bool validOwn = false;
        const auto own = takeField(fields).toInt(&validOwn);
        const auto separator = fields.indexOf('|');
        if (id == 0 || !validOwn || separator < 0) return;
        const auto options = QString::fromUtf8(fields.mid(separator + 1)).split(QLatin1Char('|'));
        const auto counts = fields.left(separator).trimmed().split(' ');
        if (options.size() < 2 || options.size() > 6 || counts.size() != options.size() ||
            own < -1 || own >= options.size()) return;
        QList<int> votes;
        for (const auto& count : counts) {
            bool validCount = false;
            const auto value = count.toInt(&validCount);
            if (!validCount || value < 0) return;
            votes.append(value);
        }
        const auto assign = [&, own](Message& entry) {
            entry.pollOptions = options;
            entry.pollVotes = votes;
            entry.ownVote = own;
        };
        for (auto& saved : history_) {
            if (saved.id == id) { assign(saved); break; }
        }
        if (auto* message = findMessage(id)) {
            assign(*message);
            renderChat();
        }
    } else if (command == "POLL_PUBLIC") {
        const auto id = fields.toLongLong();
        if (id == 0) return;
        for (auto& saved : history_) if (saved.id == id) saved.publicPoll = true;
        if (auto* message = findMessage(id)) {
            message->publicPoll = true;
            renderChat();
        }
    } else if (command == "POLL_VOTER" && pending_.command == Command::pollVoters) {
        if (takeField(fields).toLongLong() == pending_.messageId && requestedNames_.size() < 1024 &&
            validName(QString::fromLatin1(fields))) requestedNames_.append(QString::fromLatin1(fields));
    } else if (line == "OK POLL_VOTERS " + QByteArray::number(pending_.messageId) && pending_.command == Command::pollVoters) {
        const auto names = std::exchange(requestedNames_, {});
        const auto title = tr("Voters · %1").arg(pending_.body);
        finishRequest();
        if (names.isEmpty()) feedback_->setText(tr("No votes for this option yet."));
        else QTimer::singleShot(0, this, [this, names, title] { if (signedIn_) showNames(title, names); });
    } else if (line == "OK VOTE " + QByteArray::number(pending_.messageId) && pending_.command == Command::pollVote) {
        finishRequest();
    } else if (line == "OK POST_POLL " + pending_.chat.mid(1).toLatin1() && pending_.command == Command::pollCreate) {
        finishRequest();
    } else if (command == "DETAIL") {
        applyMessageDetails(fields);
    } else if (command == "ROOM_FORWARD") {
        const auto id = takeField(fields).toLongLong();
        if (auto* message = findMessage(id)) {
            const auto source = QString::fromLatin1(fields);
            message->forwardedAnonymously = fields == QByteArrayView(protocol::anonymousForward.data(),
                protocol::anonymousForward.size());
            if (!message->forwardedAnonymously && validName(source)) message->forwardedFrom = source;
            renderChat();
        }
    } else if (line == "OK POST_FORWARD " + pending_.chat.mid(1).toLatin1() && pending_.command == Command::forward) {
        finishRequest();
    } else if (command == "FORWARDED" && pending_.command == Command::forward) {
        const auto id = takeField(fields).toLongLong();
        if (id != 0) {
            pending_.body = QString::fromUtf8(fields);
            completeSend(id);
        }
    } else if (command == "EDITED" || command == "DELETED") {
        updateMessage(command, fields);
    } else if (command == "HISTORY" &&
               (pending_.command == Command::history || pending_.command == Command::historyDay)) {
        loadHistoryRecord(fields);
    } else if (line == "OK HISTORY_DAY" && pending_.command == Command::historyDay) {
        finishDayHistory();
    } else if (line == "OK HISTORY" && pending_.command == Command::history) {
        auto& chat = chats_[pending_.chat];
        auto& messages = chat.messages;
        for (auto& live : messages) {
            const auto existing = std::find_if(history_.begin(), history_.end(),
                [&live](const Message& saved) { return saved.id == live.id; });
            if (existing == history_.end()) history_.append(std::move(live));
            else existing->unread = existing->unread && live.unread;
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
        updateEntry(chat);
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
    } else if (pending_.command == Command::edit && line == "OK EDIT " + QByteArray::number(pending_.messageId)) {
        updateMessage("EDITED", QByteArray::number(pending_.messageId) + ' ' + pending_.body.toUtf8());
        finishRequest();
    } else if (pending_.command == Command::remove && line == "OK DELETE " + QByteArray::number(pending_.messageId)) {
        updateMessage("DELETED", QByteArray::number(pending_.messageId));
        finishRequest();
    } else if (pending_.command == Command::block && line == "OK BLOCK " + pending_.body.toLatin1()) {
        const auto nickname = pending_.body;
        if (!blockedUsers_.contains(nickname)) blockedUsers_.append(nickname);
        finishRequest();
        feedback_->setText(tr("Blocked %1.").arg(nickname));
    } else if (pending_.command == Command::unblock && line == "OK UNBLOCK " + pending_.body.toLatin1()) {
        const auto nickname = pending_.body;
        blockedUsers_.removeAll(nickname);
        finishRequest();
        feedback_->setText(tr("Unblocked %1.").arg(nickname));
    } else if (pending_.command == Command::blockedList) {
        if (command == "BLOCKED" && validName(QString::fromLatin1(fields)) &&
            requestedNames_.size() < static_cast<qsizetype>(protocol::maxBlockedUsers)) {
            requestedNames_.append(QString::fromLatin1(fields));
        } else if (line == "OK BLOCKS") {
            const bool show = !pending_.body.isEmpty();
            blockedUsers_ = std::exchange(requestedNames_, {});
            finishRequest();
            if (show) QTimer::singleShot(0, this, &ChatWindow::showBlockedUsers);
        }
    } else if (pending_.command == Command::roomMembers || pending_.command == Command::readers) {
        const bool members = pending_.command == Command::roomMembers;
        const auto id = members ? pending_.chat.mid(1).toLatin1() : QByteArray::number(pending_.messageId);
        if (command == (members ? "MEMBER" : "READER") && takeField(fields) == id &&
            requestedNames_.size() < 500 && validName(QString::fromLatin1(fields))) {
            requestedNames_.append(QString::fromLatin1(fields));
        } else if (line == (members ? "OK MEMBERS " : "OK READERS ") + id) {
            auto names = std::exchange(requestedNames_, {});
            names.sort(Qt::CaseInsensitive);
            const auto title = members ? tr("Room members") : tr("Read by");
            finishRequest();
            QTimer::singleShot(0, this, [this, names, title] { if (signedIn_) showNames(title, names); });
        }
    } else if (line == "OK JOIN " + pending_.chat.mid(1).toLatin1() && pending_.command == Command::join) {
        const auto key = ensureChat(pending_.chat.mid(1), true);
        selectChat(key);
        composer_->setFocus();
        finishRequest();
        if (joiningLocalRoom_ && localRoom_->isHosting()) {
            feedback_->setText(tr("Room created. Copy the invitation from the Connection menu."));
        }
        joiningLocalRoom_ = false;
    } else if (line == "OK LEAVE " + pending_.chat.mid(1).toLatin1() && pending_.command == Command::leave) {
        const auto key = pending_.chat;
        auto* entry = chats_[key].entry;
        chats_.remove(key);
        delete entry;
        finishRequest();
    } else if (line == "OK POST " + pending_.chat.mid(1).toLatin1() && pending_.command == Command::send) {
        completeSend(0);
    } else if ((line == "OK POST2 " + pending_.chat.mid(1).toLatin1() ||
                line == "OK POST_TTL " + pending_.chat.mid(1).toLatin1()) && pending_.command == Command::send) {
        auto& chat = chats_[pending_.chat];
        if (chat.draft == pending_.body) {
            chat.draft.clear();
            if (activeChat_ == pending_.chat) composer_->clear();
        }
        chat.replyTo = 0;
        chat.sendTimer = -1;
        finishRequest();
    }
}

QString ChatWindow::chatError(const QByteArray& code) const {
    if (code == "INVALID_TIMER" || code == "TIMER_LIMIT") return tr("The server could not set the timer.");
    if (code == "INVALID_POLL") return tr("The server rejected the poll or vote.");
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

void ChatWindow::finishDayHistory() {
    const auto key = pending_.chat;
    const auto date = QDate::fromString(pending_.body, Qt::ISODate);
    auto& chat = chats_[key];
    auto& messages = chat.messages;
    const bool found = !history_.isEmpty();
    if (found) {
        const auto firstId = history_.first().id;
        for (auto& archived : history_) {
            const auto existing = std::find_if(messages.cbegin(), messages.cend(),
                [&archived](const Message& entry) { return entry.id == archived.id; });
            if (existing == messages.cend()) messages.append(std::move(archived));
        }
        std::stable_sort(messages.begin(), messages.end(), [](const Message& a, const Message& b) {
            if (a.sentAt != b.sentAt) return a.sentAt < b.sentAt;
            if (a.id > 0 && b.id > 0) return a.id < b.id;
            return a.id > 0 && b.id <= 0;
        });
        while (messages.size() > maxVisibleMessages) {
            const auto remove = messages.first().id == firstId ? 1 : 0;
            chat.unreadReactions.remove(messages.at(remove).id);
            messages.removeAt(remove);
        }
        updateEntry(chat);
    }
    history_.clear();
    if (activeChat_ == key && found) renderChat();
    finishRequest();
    if (activeChat_ == key && !jumpToDate(date)) feedback_->setText(tr("No messages on this date."));
}

void ChatWindow::renderChat(bool scrollToEnd) {
    const auto chat = chats_.constFind(activeChat_);
    refreshActivityButtons();
    auto* scrollbar = transcript_->verticalScrollBar();
    const int previousScroll = scrollbar->value();
    const bool follow = scrollToEnd || previousScroll == scrollbar->maximum();
    transcript_->clear();
    bodyOffsets_.clear();
    reactionOffsets_.clear();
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
    author.setFontWeight(QFont::DemiBold);
    author.setForeground(palette().link());
    QTextCharFormat normal;
    QTextCharFormat muted;
    muted.setForeground(palette().placeholderText());
    muted.setFontPointSize(qMax(8.0, font().pointSizeF() - 1.5));
    QTextBlockFormat header;
    header.setTopMargin(20);
    const auto gutter = qMin(310, qMax(60, transcript_->viewport()->width() / 3));
    QDate previousDay;
    for (qsizetype i = 0; i < chat->messages.size(); ++i) {
        const auto& message = chat->messages.at(i);
        if (!cursor.atStart()) {
            cursor.insertBlock();
        }
        const auto groupedWith = [&](qsizetype other) {
            if (other < 0 || other >= chat->messages.size() || message.attachmentGroup == 0 || message.deleted) return false;
            const auto& file = chat->messages.at(other);
            return file.attachmentGroup == message.attachmentGroup && file.sender == message.sender &&
                !file.deleted && QDateTime::fromSecsSinceEpoch(file.sentAt).date() ==
                                 QDateTime::fromSecsSinceEpoch(message.sentAt).date();
        };
        const bool groupedAfter = groupedWith(i - 1);
        const bool groupedBefore = groupedWith(i + 1);
        const bool own = message.sender == self_;
        const auto timestamp = QDateTime::fromSecsSinceEpoch(message.sentAt);
        if (message.sentAt > 0 && timestamp.date() != previousDay) {
            previousDay = timestamp.date();
            QTextBlockFormat divider;
            divider.setAlignment(Qt::AlignCenter);
            divider.setTopMargin(20);
            divider.setProperty(ConversationView::dateDivider, true);
            cursor.setBlockFormat(divider);
            cursor.insertText(previousDay == QDate::currentDate() ? tr("Today") :
                QLocale().toString(previousDay, QLocale::LongFormat), muted);
            cursor.insertBlock();
        }
        const bool hasHeader = !message.system && !groupedAfter &&
            ((chat->room && !own) || (!message.deleted && (message.replyTo != 0 || !message.forwardedFrom.isEmpty())));
        if (!groupedAfter) {
            header.setProperty(ConversationView::bubbleStart, !message.system);
            header.setProperty(ConversationView::outgoing, own);
            header.setProperty(ConversationView::avatar, own ? QString{} : displayName(message.sender));
            header.clearProperty(ConversationView::replyCard);
            header.setProperty(ConversationView::picture, own ? QPixmap{} : avatarPhoto(message.sender));
            header.setAlignment(message.system ? Qt::AlignHCenter : own ? Qt::AlignRight : Qt::AlignLeft);
            header.setProperty(messageIdProperty, message.id);
            header.setProperty(messageRowProperty, static_cast<int>(i));
            header.setLeftMargin(message.system ? 16 : own ? gutter : 79);
            header.setRightMargin(message.system || own ? 24 : gutter);
            cursor.setBlockFormat(header);
            if (chat->room && !own && !message.system) cursor.insertText(displayName(message.sender), author);
            if (message.replyTo != 0 && !message.deleted) {
                auto quote = header;
                quote.setProperty(ConversationView::replyCard, true);
                if (!cursor.atBlockStart()) {
                    quote.setProperty(ConversationView::bubbleStart, false);
                    quote.setTopMargin(8);
                    cursor.insertBlock(quote, normal);
                } else {
                    cursor.setBlockFormat(quote);
                }
                auto link = muted;
                link.setAnchor(true);
                link.setAnchorHref(QStringLiteral("termess-reply:%1").arg(message.replyTo));
                link.setForeground(palette().link());
                link.setToolTip(tr("Go to message"));
                cursor.insertText(replySummary(message.replyTo), link);
            }
            if (!message.forwardedFrom.isEmpty() && !message.deleted) {
                if (!cursor.atBlockStart()) {
                    auto attribution = header;
                    attribution.setProperty(ConversationView::bubbleStart, false);
                    attribution.setTopMargin(7);
                    cursor.insertBlock(attribution, normal);
                }
                cursor.insertText(tr(" ↪ Forwarded from "), muted);
                auto link = author;
                link.setAnchor(true);
                link.setAnchorHref(QStringLiteral("termess-author:%1").arg(message.forwardedFrom));
                link.setForeground(palette().link());
                link.setFontUnderline(true);
                cursor.insertText(message.forwardedFrom, link);
            }
        }
        QTextBlockFormat body;
        body.setLeftMargin(header.leftMargin());
        body.setRightMargin(header.rightMargin());
        body.setAlignment(header.alignment());
        body.setProperty(ConversationView::bubbleEnd, !groupedBefore);
        body.setTopMargin(3);
        body.setProperty(messageIdProperty, message.id);
        body.setProperty(messageRowProperty, static_cast<int>(i));
        if (hasHeader) {
            cursor.insertBlock(body, normal);
        } else if (groupedAfter) {
            cursor.setBlockFormat(body);
        } else {
            auto bubble = header;
            bubble.setProperty(ConversationView::bubbleEnd, !groupedBefore);
            cursor.setBlockFormat(bubble);
        }
        bodyOffsets_.append(cursor.position());
        if (message.attachmentId != 0 && !message.deleted) {
            const auto id = message.attachmentId;
            const auto attachment = attachments_.cachedFile(id);
            const auto saved = savedAttachments_.value(id);
            const auto name = !saved.isEmpty() ? QFileInfo(saved).fileName() : attachment ? attachment->name : QString{};
            const auto sourceName = attachment ? attachment->name : name;
            const bool voice = sourceName.startsWith(QLatin1String("voice-")) && sourceName.endsWith(QLatin1String(".wav"));
            auto link = normal;
            link.setAnchor(true);
            if (voice) {
                link.setAnchorHref(QStringLiteral("termess-voice:%1").arg(id));
                link.setForeground(palette().link());
                link.setFontWeight(QFont::DemiBold);
                const bool playing = playingVoice_ == id && voicePlayer_->playbackState() == QMediaPlayer::PlayingState;
                cursor.insertText(playing ? tr("Ⅱ  Pause voice message") : tr("▶  Voice message"), link);
                link.setFontWeight(QFont::Normal);
            } else {
                cursor.insertText(message.body, normal);
            }
            if (!groupedAfter && !message.attachmentCaption.isEmpty())
                cursor.insertText(QStringLiteral("  ·  ") + message.attachmentCaption, normal);
            cursor.insertText(QStringLiteral("  ·  "), normal);
            link.setForeground(palette().link());
            link.setFontUnderline(true);
            if (saved.isEmpty()) {
                link.setAnchorHref(QStringLiteral("termess-attachment:%1").arg(id));
                cursor.insertText(tr("Save file"), link);
            } else {
                link.setAnchorHref(QStringLiteral("termess-folder:%1").arg(id));
                cursor.insertText(tr("Show in folder"), link);
            }
            if (!voice && !name.isEmpty() && (MediaPreview::canPreviewName(name) || !saved.isEmpty())) {
                cursor.insertText(QStringLiteral("  ·  "), normal);
                link.setAnchorHref(QStringLiteral("termess-media:%1").arg(id));
                cursor.insertText(saved.isEmpty() ? tr("Preview") : tr("Open file"), link);
            }
        } else {
            if (message.deleted) cursor.insertText(tr("Message deleted"), muted);
            else if (message.system) cursor.insertText(message.body, muted);
            else insertMessageText(cursor, message.body, normal);
            if (!message.deleted && !message.pollOptions.isEmpty()) {
                auto optionBlock = body;
                optionBlock.setProperty(ConversationView::bubbleEnd, false);
                optionBlock.setTopMargin(8);
                for (qsizetype option = 0; option < message.pollOptions.size(); ++option) {
                    cursor.insertBlock(optionBlock, normal);
                    auto link = author;
                    link.setAnchor(true);
                    link.setAnchorHref(QStringLiteral("termess-poll:%1/%2").arg(message.id).arg(option));
                    link.setToolTip(tr("Vote for this option"));
                    cursor.insertText(QStringLiteral("%1  %2    %3")
                        .arg(option == message.ownVote ? QStringLiteral("●") : QStringLiteral("○"),
                             message.pollOptions.at(option)).arg(message.pollVotes.value(option)), link);
                    if (message.publicPoll && message.pollVotes.value(option) > 0) {
                        auto voters = muted;
                        voters.setAnchor(true);
                        voters.setAnchorHref(QStringLiteral("termess-voters:%1/%2").arg(message.id).arg(option));
                        voters.setForeground(palette().link());
                        cursor.insertText(QStringLiteral("  ") + tr("Voters"), voters);
                    }
                }
                optionBlock.setProperty(ConversationView::bubbleEnd, true);
                cursor.setBlockFormat(optionBlock);
            }
        }
        if (!message.system && !groupedBefore) {
            auto metadata = muted;
            QStringList details;
            if (message.pinned && !message.deleted) details.append(tr("Pinned"));
            if (message.expiresAt > 0 && !message.deleted) {
                details.append(tr("Deletes at %1").arg(QLocale().toString(
                    QDateTime::fromSecsSinceEpoch(message.expiresAt), QLocale::ShortFormat)));
            }
            if (timestamp.isValid() && message.sentAt > 0)
                details.append(QLocale().toString(timestamp.time(), QStringLiteral("HH:mm")));
            if (own && !chat->room && !message.status.isEmpty()) {
                auto rank = receiptRank(message.status);
                for (auto previous = i - 1; groupedWith(previous); --previous)
                    rank = qMin(rank, receiptRank(chat->messages.at(previous).status));
                details.append(rank == 2 ? QStringLiteral("✓✓") : rank == 1 ? QStringLiteral("✓") : QStringLiteral("◷"));
                metadata.setToolTip(rank == 2 ? tr("Read") : rank == 1 ? tr("Delivered") : tr("Sent"));
                if (rank == 2) metadata.setForeground(palette().link());
            }
            if (!details.isEmpty()) cursor.insertText(QStringLiteral("  ") + details.join(QStringLiteral("  ")), metadata);
        }
        if (!message.deleted) {
            const auto reactions = chat->room ? message.roomReactions :
                QList<QByteArray>{message.senderReaction, message.recipientReaction};
            bool hasReactions = false;
            for (const auto& code : reactions) {
                const auto emoji = reactionIcon(code);
                if (emoji.isEmpty()) continue;
                if (!hasReactions) {
                    auto line = body;
                    line.setProperty(ConversationView::bubbleEnd, false);
                    line.setProperty(ConversationView::reactionChip, true);
                    line.setTopMargin(9);
                    cursor.insertBlock(line, normal);
                    reactionOffsets_.insert(message.id, cursor.position());
                    hasReactions = true;
                }
                cursor.insertText(QStringLiteral(" "), normal);
                const auto& pixmap = reactionPixmap(code);
                if (pixmap.isNull()) {
                    cursor.insertText(emoji, normal);
                    continue;
                }
                QTextImageFormat reaction;
                reaction.setName(QStringLiteral("termess-emoji:/%1.png").arg(QString::fromLatin1(code)));
                reaction.setProperty(QTextFormat::ImageAltText, emoji);
                if (message.id != 0 && connection_.supportsExtendedChatActions()) {
                    reaction.setAnchor(true);
                    reaction.setAnchorHref(QStringLiteral("termess-react:%1").arg(message.id));
                    reaction.setToolTip(tr("Choose an emoji"));
                }
                reaction.setWidth(fontMetrics().height());
                reaction.setHeight(fontMetrics().height());
                transcript_->document()->addResource(QTextDocument::ImageResource, QUrl(reaction.name()), pixmap);
                cursor.insertImage(reaction);
            }
        }
    }
    rebuildSearch(false);
    scrollbar->setValue(follow ? scrollbar->maximum() : previousScroll);
    scheduleChatRequests();
}
