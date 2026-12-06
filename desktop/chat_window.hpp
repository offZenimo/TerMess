#pragma once

#include "attachment_transfer.hpp"
#include "server_connection.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QMainWindow>
#include <QSet>
#include <QString>
#include <QTextFormat>

class QAction;
class QCheckBox;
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
    };

    struct Conversation {
        QString name;
        bool room = false;
        QListWidgetItem* entry = nullptr;
        QList<Message> messages;
        QString draft;
        qint64 replyTo = 0;
        bool historyLoaded = false;
        unsigned unread = 0;
    };

    struct SearchMatch {
        int position;
        int length;
    };

    static constexpr int messageIdProperty = QTextFormat::UserProperty + 1;
    static constexpr int messageRowProperty = QTextFormat::UserProperty + 2;

    enum class Command { none, send, join, leave, history, read, pin, unpin, react, forward, remove,
                         block, unblock, blockedList };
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
    void setupTray();
    void syncTray();
    void notifyIncoming(const Conversation& chat);
    void updateNetworkMode(ServerConnection::Mode mode);
    void setSidebarVisible(bool visible);
    void updateLayout();
    void markActiveChatRead();
    void scheduleChatRequests();
    bool messageBodyVisible(int position) const;
    void startSession();
    void endSession(const QString& reason);
    void addChat(bool room);
    void leaveRoom();
    void chooseChat();
    void sendMessage();
    void openSearch();
    void closeSearch();
    void findInChat(bool backwards);
    void rebuildSearch(bool selectFirst);
    void selectSearchMatch(int row, bool reveal);
    void showMessageMenu(const QPoint& position);
    void hideMessage(qint64 id);
    void chooseUserToBlock();
    void showBlockedUsers();
    QStringList priorityLabels() const;
    void setMessagePriority(qint64 id, int priority);
    void renderImportantMessages();
    void showPinnedMessages();
    void updatePinnedPreview(const Conversation* chat);
    void jumpToMessage(qint64 id);
    void sendMessageAction(qint64 id, Command command, const QByteArray& reaction = {});
    void forwardMessage(qint64 id, quint64 attachmentId = 0);
    void chooseReaction(qint64 id);
    void openMessageLink(const QUrl& link);
    void applyMessageDetails(const QByteArray& fields);
    void chooseAttachment();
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

    ServerConnection connection_;
    AttachmentTransfer attachments_{connection_};
    QTimer requestTimer_;
    QTimer visibilityTimer_;
    QHash<QString, Conversation> chats_;
    QList<Message> history_;
    QList<int> bodyOffsets_;
    QList<SearchMatch> searchMatches_;
    int activeSearchMatch_ = -1;
    qint64 pinnedPreviewId_ = 0;
    QString activeChat_;
    QString self_;
    QString hiddenMessagesSetting_;
    QString importantMessagesSetting_;
    QSet<qint64> hiddenMessages_;
    QHash<qint64, int> messagePriorities_;
    QStringList blockedUsers_;
    QHash<quint64, QString> savedAttachments_;
    Request pending_;
    bool account_ = false;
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
    QListWidget* sidebar_;
    QPushButton* toggleChats_;
    QAction* disconnectAction_;
    QAction* findAction_;
    QAction* minimizeAction_ = nullptr;
    QAction* notificationsAction_;
    QSystemTrayIcon* tray_ = nullptr;
    QLabel* chatTitle_;
    QTabBar* conversationTabs_;
    QStackedWidget* conversationBody_;
    QTreeWidget* importantMessages_;
    QPushButton* findButton_;
    QWidget* pinnedBar_;
    QPushButton* pinnedPreview_;
    QPushButton* pinnedMessages_;
    QWidget* searchBar_;
    QLineEdit* searchInput_;
    QCheckBox* searchByMessage_;
    QListWidget* searchResults_;
    QLabel* searchStatus_;
    QLabel* feedback_;
    QTextBrowser* transcript_ = nullptr;
    QWidget* composerBar_;
    QWidget* replyBar_;
    QPushButton* replyPreview_;
    QLineEdit* composer_;
    QPushButton* send_;
    QPushButton* attach_;
    QPushButton* newChat_;
    QPushButton* joinRoom_;
    QPushButton* leaveRoom_;
};
