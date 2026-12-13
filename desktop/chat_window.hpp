#pragma once

#include "attachment_transfer.hpp"
#include "server_connection.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QMainWindow>
#include <QNetworkAccessManager>
#include <QPixmap>
#include <QUrl>
#include <QSet>
#include <QString>
#include <QTextFormat>

class MediaPreview;
class QMediaPlayer;
class QTemporaryFile;
class ActionToast;
class LocalRoom;
class VoiceRecorder;
class QDate;
class QAction;
class QActionGroup;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QSpinBox;
class QSplitter;
class QStackedWidget;
class QSystemTrayIcon;
class QTabBar;
class QTextBrowser;
class QTreeWidget;

class ChatWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit ChatWindow();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct Message {
        qint64 id = 0;
        QString sender;
        QString body;
        QByteArray status;
        bool deleted = false;
        qint64 replyTo = 0;
        quint64 attachmentId = 0;
        bool pinned = false;
        QByteArray senderReaction{};
        QByteArray recipientReaction{};
        QString forwardedFrom{};
        bool forwardedAnonymously = false;
        QString attachmentCaption{};
        qint64 sentAt = 0;
        qint64 expiresAt = 0;
        QList<QByteArray> roomReactions{};
        QStringList pollOptions{};
        QList<int> pollVotes{};
        int ownVote = -1;
        bool system = false;
        quint64 attachmentGroup = 0;
        bool unread = false;
        bool publicPoll = false;
    };

    struct Conversation {
        QString name;
        bool room = false;
        QListWidgetItem* entry = nullptr;
        QList<Message> messages;
        QString draft;
        QStringList attachmentPaths;
        qint64 replyTo = 0;
        bool historyLoaded = false;
        qsizetype unread = 0;
        qint64 lastActivity = 0;
        qsizetype firstUnreadRow = -1;
        QSet<qint64> unreadReactions;
        int sendTimer = -1;
        int sharedTimer = 0;
        bool timerLoaded = false;
    };

    struct SearchMatch {
        int position;
        int length;
    };
    struct ImportantMark {
        int priority = 0;
        qint64 addedAt = 0;
        QString folder;
    };
    struct ChatMark {
        bool pinned = false;
        bool favorite = false;
        bool contact = false;
        QString folder;
    };

    static constexpr int messageIdProperty = QTextFormat::UserProperty + 1;
    static constexpr int messageRowProperty = QTextFormat::UserProperty + 2;

    enum class Command { none, send, join, leave, history, historyDay, read, pin, unpin, react, forward, remove,
                         block, unblock, blockedList, roomMembers, readers, chatTimer, pollCreate, pollVote, edit, profileRead, profileSave, pollVoters };
    struct Request {
        Command command = Command::none;
        QString chat;
        QString body;
        qint64 messageId = 0;
    };

    QWidget* buildLogin();
    QWidget* buildChats();
    QWidget* buildSearchBar();
    QWidget* buildPinnedBar();
    void buildMenus();
    void showSettings();
    void resetSessionPreferences();
    void toggleVoicePlayback(quint64 id);
    void stopVoicePlayback();
    void showLocalRooms(bool host);
    void showProfile(const QString& nickname);
    void openProfileEditor(const QString& nickname);
    void receiveProfile(const QByteArray& fields);
    bool requestProfile(const QString& nickname, const QString& action = {});
    bool sendProfileUpdate();
    void updateProfileWidgets();
    void updateOwnProfileLabel();
    void loadAvatar(const QString& nickname);
    QString displayName(const QString& nickname) const;
    QPixmap avatarPhoto(const QString& nickname) const;
    void showCalendar();
    bool jumpToDate(const QDate& date);
    void finishDayHistory();
    void jumpToRow(qsizetype row);
    void setupTray();
    void syncTray();
    void notifyIncoming(const QString& key, const QString& summary, qint64 reactionId = 0);
    void refreshActivityButtons();
    void updateNetworkMode(ServerConnection::Mode mode);
    void setSidebarVisible(bool visible);
    void updateLayout();
    void positionOverlays();
    void closeActiveChat();
    void scheduleChatRequests();
    bool messageBodyVisible(int position) const;
    void startSession();
    void endSession(const QString& reason);
    void addChat(bool room);
    void leaveRoom();
    void showNames(const QString& title, const QStringList& names);
    void showTimerOptions(bool wholeChat);
    void createPoll();
    void editMessage(qint64 id);
    void chooseChat();
    void selectChat(const QString& key);
    void showChatMenu(const QPoint& point);
    void rebuildChatFilters();
    void filterChats();
    void saveChatMarks();
    void sendMessage();
    void openSearch();
    void closeSearch();
    void findInChat(bool backwards);
    void rebuildSearch(bool selectFirst);
    void selectSearchMatch(int row, bool reveal);
    void showMessageMenu(const QPoint& position);
    void hideMessage(qint64 id);
    void chooseUserToBlock();
    void blockUser(const QString& nickname);
    void showBlockedUsers();
    QStringList priorityLabels() const;
    void setMessagePriority(qint64 id, int priority, const QString& folder = {});
    void saveImportantMarks();
    void renderImportantMessages();
    QStringList savedFolderKeys() const;
    void arrangeSavedFolders();
    void showPinnedMessages();
    QList<const Message*> pinnedByDate(const Conversation& chat) const;
    void updatePinnedPreview(const Conversation* chat);
    QString replySummary(qint64 id) const;
    void jumpToMessage(qint64 id);
    void sendMessageAction(qint64 id, Command command, const QByteArray& reaction = {});
    void forwardMessage(qint64 id, quint64 attachmentId = 0);
    void chooseReaction(qint64 id);
    void openMessageLink(const QUrl& link);
    void applyMessageDetails(const QByteArray& fields);
    void chooseAttachment();
    void stageAttachments(const QString& chat, const QStringList& paths);
    void sendNextAttachment();
    void refreshAttachmentDraft();
    void saveAttachment(const QUrl& link);
    void previewAttachment(quint64 id);
    void showAttachment(const QString& chat, const QString& sender, const QString& name,
                        const QString& caption, qint64 size, quint64 id);
    void handleResponse(const QByteArray& line);
    void handleMessage(const QByteArray& command, const QByteArray& fields);
    void handleState(qint64 id, const QByteArray& status);
    void updateMessage(const QByteArray& command, const QByteArray& fields);
    void loadHistoryRecord(const QByteArray& fields);

    bool request(const QByteArray& wire, Request pending);
    void completeSend(qint64 id);
    void finishRequest(const QString& error = {});
    void runChatRequests();
    void refreshControls();
    void renderChat(bool scrollToEnd = false);
    void updateEntry(Conversation& chat);
    QString ensureChat(const QString& name, bool room);
    void appendMessage(const QString& key, Message message, bool incoming);
    Message* findMessage(qint64 id);
    QString chatError(const QByteArray& code) const;

    struct Profile {
        QString name;
        QString bio;
        QUrl avatar;
        QByteArray image;
        QPixmap photo;
    };
    QNetworkAccessManager avatarNetwork_;
    QHash<QString, Profile> profiles_;
    QSet<QString> profileLookups_;
    QList<QByteArray> profileUpdates_;
    QByteArray profileFields_;
    QByteArray profileImage_;
    bool extendedProfile_ = true;
    quint64 profileSession_ = 0;
    LocalRoom* localRoom_;
    bool joiningLocalRoom_ = false;
    bool localRoomSession_ = false;
    ServerConnection connection_;
    AttachmentTransfer attachments_{connection_};
    QTimer requestTimer_;
    QTimer visibilityTimer_;
    QHash<QString, Conversation> chats_;
    QList<Message> history_;
    QList<int> bodyOffsets_;
    QHash<qint64, int> reactionOffsets_;
    QList<SearchMatch> searchMatches_;
    int activeSearchMatch_ = -1;
    qint64 pinnedPreviewId_ = 0;
    QString activeChat_;
    QString self_;
    QString hiddenMessagesSetting_;
    QString importantMessagesSetting_;
    QString chatMarksSetting_;
    QSet<qint64> hiddenMessages_;
    QHash<qint64, ImportantMark> messagePriorities_;
    QStringList importantFolders_;
    QStringList savedFolderOrder_;
    QStringList hiddenSavedPresets_;
    QHash<QString, ChatMark> chatMarks_;
    QStringList chatFolders_;
    QStringList blockedUsers_;
    QStringList requestedNames_;
    QHash<quint64, QString> savedAttachments_;
    QString attachmentBatchChat_;
    QString attachmentBatchCaption_;
    QStringList attachmentBatch_;
    quint64 attachmentGroup_ = 0;
    bool stopAttachmentBatch_ = false;
    Request pending_;
    bool account_ = false;
    bool blockedListLoaded_ = false;
    bool signedIn_ = false;
    bool compact_ = false;
    bool hiddenInTray_ = false;
    QElapsedTimer lastNotification_;

    QStackedWidget* pages_;
    QLineEdit* host_;
    QSpinBox* port_;
    QLineEdit* nickname_;
    QLineEdit* key_;
    QPushButton* connect_;
    QLabel* loginNotice_;
    QLabel* networkMode_;
    QLabel* accountLabel_;
    QSplitter* splitter_;
    QWidget* sidebarPanel_;
    QWidget* conversationPanel_ = nullptr;
    QWidget* chatHeader_;
    QWidget* emptyChat_;
    QPushButton* emptyNewChat_;
    QLineEdit* chatListSearch_;
    QListWidget* sidebar_;
    QComboBox* chatFilter_;
    QPushButton* folderMenuButton_;
    QAction* searchIcon_;
    QPushButton* toggleChats_;
    QAction* disconnectAction_;
    QActionGroup* themeActions_;
    QActionGroup* scaleActions_;
    QActionGroup* languageActions_;
    QAction* findAction_;
    QAction* minimizeAction_ = nullptr;
    QAction* notificationsAction_;
    QAction* privateNotificationsAction_;
    QAction* newPollAction_;
    QAction* messageTimerAction_;
    QPushButton* composerOptions_;
    QSystemTrayIcon* tray_ = nullptr;
    QString notificationChat_;
    qint64 notificationReaction_ = 0;
    QPushButton* unreadMessagesButton_;
    QPushButton* unreadReactionsButton_;
    QLabel* chatTitle_;
    QLabel* chatAvatar_;
    QPushButton* ownProfile_ = nullptr;
    QPushButton* sidebarSettings_;
    QWidget* chatActivity_;
    QWidget* workspaceToolbar_;
    QPushButton* workspaceMenuButton_;
    QPushButton* sidebarMenuButton_;
    QTabBar* conversationTabs_;
    QStackedWidget* conversationBody_;
    MediaPreview* mediaPreview_;
    quint64 previewedFile_ = 0;
    VoiceRecorder* voiceRecorder_;
    QMediaPlayer* voicePlayer_;
    QTemporaryFile* voiceFile_ = nullptr;
    quint64 playingVoice_ = 0;
    QTimer recordingClock_;
    QElapsedTimer recordingElapsed_;
    QLabel* recordingTime_;
    QString recordingChat_;
    QTreeWidget* importantMessages_;
    QComboBox* importantSort_;
    QPushButton* findButton_;
    QPushButton* calendarButton_;
    QPushButton* chatOptions_;
    QAction* roomMembers_;
    QAction* timerOptions_;
    QWidget* pinnedBar_;
    QPushButton* pinnedPreview_;
    QPushButton* pinnedMessages_;
    QWidget* searchBar_;
    QLineEdit* searchInput_;
    QComboBox* searchMode_;
    QListWidget* searchResults_;
    QLabel* searchStatus_;
    ActionToast* feedback_;
    QTextBrowser* transcript_ = nullptr;
    QWidget* composerBar_;
    QWidget* attachmentBar_;
    QListWidget* attachmentDraft_;
    QPushButton* removeAttachment_;
    QWidget* replyBar_;
    QPushButton* replyPreview_;
    QLineEdit* composer_;
    QPushButton* send_;
    QPushButton* attach_;
    QPushButton* voice_;
    QPushButton* newChat_;
    QAction* joinRoom_;
    QAction* leaveRoom_;
};
