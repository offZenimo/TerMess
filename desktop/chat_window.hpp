#pragma once

#include "attachment_transfer.hpp"
#include "server_connection.hpp"

#include <QHash>
#include <QList>
#include <QMainWindow>
#include <QString>
#include <QTextFormat>

class QAction;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QSpinBox;
class QSplitter;
class QStackedWidget;
class QSystemTrayIcon;
class QTextBrowser;

class ChatWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit ChatWindow();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;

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
    };

    struct Conversation {
        QString name;
        bool room = false;
        QListWidgetItem* entry = nullptr;
        QList<Message> messages;
        QString draft;
        bool historyLoaded = false;
        unsigned unread = 0;
    };

    static constexpr int messageIdProperty = QTextFormat::UserProperty + 1;

    enum class Command { none, send, join, leave, history, read, pin, unpin, react, forward };
    struct Request {
        Command command = Command::none;
        QString chat;
        QString body;
        qint64 messageId = 0;
    };

    QWidget* buildLogin();
    QWidget* buildChats();
    QWidget* buildSearchBar();
    void buildMenus();
    void setupTray();
    void updateNetworkMode(ServerConnection::Mode mode);
    void setSidebarVisible(bool visible);
    void updateLayout();
    void markActiveChatRead();
    void startSession();
    void endSession(const QString& reason);
    void addChat(bool room);
    void leaveRoom();
    void chooseChat();
    void sendMessage();
    void openSearch();
    void closeSearch();
    void findInChat(bool backwards, bool restart = false);
    void showMessageMenu(const QPoint& position);
    void showPinnedMessages();
    void jumpToMessage(qint64 id);
    void sendMessageAction(qint64 id, Command command, const QByteArray& reaction = {});
    void forwardText(qint64 id);
    void applyMessageDetails(const QByteArray& fields);
    void chooseAttachment();
    void saveAttachment(const QUrl& link);
    void showAttachment(const QString& chat, const QString& sender, const QString& name,
                        qint64 size, quint64 id);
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
    QHash<QString, Conversation> chats_;
    QList<Message> history_;
    QString activeChat_;
    QString self_;
    Request pending_;
    bool account_ = false;
    bool signedIn_ = false;
    bool compact_ = false;

    QStackedWidget* pages_;
    QLineEdit* host_;
    QSpinBox* port_;
    QLineEdit* nickname_;
    QLineEdit* key_;
    QPushButton* connect_;
    QLabel* loginNotice_;
    QLabel* networkMode_;
    QSplitter* splitter_;
    QWidget* sidebarPanel_;
    QListWidget* sidebar_;
    QPushButton* toggleChats_;
    QAction* disconnectAction_;
    QAction* findAction_;
    QAction* minimizeAction_ = nullptr;
    QSystemTrayIcon* tray_ = nullptr;
    QLabel* chatTitle_;
    QPushButton* findButton_;
    QPushButton* pinnedMessages_;
    QWidget* searchBar_;
    QLineEdit* searchInput_;
    QLabel* searchStatus_;
    QLabel* feedback_;
    QTextBrowser* transcript_;
    QWidget* composerBar_;
    QLineEdit* composer_;
    QPushButton* send_;
    QPushButton* attach_;
    QPushButton* newChat_;
    QPushButton* joinRoom_;
    QPushButton* leaveRoom_;
};
