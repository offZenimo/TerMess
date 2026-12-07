#pragma once

#include <QLabel>
#include <QListWidgetItem>
#include <QTimer>
#include <QStyledItemDelegate>
#include <QTextBrowser>

QPixmap conversationAvatar(const QString& name, int size, qreal devicePixelRatio = 1.0, const QPixmap& photo = {});

enum class ChatIcon { search, calendar, clip, microphone, send, close, plus, settings, more, pinList, folders };
QIcon chatIcon(ChatIcon shape, const QColor& color, qreal devicePixelRatio);

class ChatListItem final : public QListWidgetItem {
public:
    enum Role { titleRole = Qt::UserRole + 1, previewRole, avatarRole, timeRole, unreadRole, pinRole, activityRole, pictureRole };
    bool operator<(const QListWidgetItem& other) const override;
};

class ChatListDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
};

class ConversationView final : public QTextBrowser {
public:
    using QTextBrowser::QTextBrowser;
    enum Property { bubbleStart = QTextFormat::UserProperty + 20, bubbleEnd, outgoing, avatar, picture, dateDivider, reactionChip, replyCard };

protected:
    void paintEvent(QPaintEvent* event) override;
};

class ActionToast final : public QLabel {
public:
    explicit ActionToast(QWidget* parent);
    void setText(const QString& text);
    void clear();
    void reposition();

private:
    QTimer expiry_;
};
