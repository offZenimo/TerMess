#include "chat_window.hpp"

#include "protocol.hpp"

#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QShortcut>
#include <QTextBlock>
#include <QTextBrowser>

#include <memory>

QWidget* ChatWindow::buildSearchBar() {
    auto* bar = new QWidget;
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 0, 0, 0);
    searchInput_ = new QLineEdit;
    searchInput_->setObjectName(QStringLiteral("searchInChat"));
    searchInput_->setPlaceholderText(tr("Search messages in this chat"));
    searchInput_->setAccessibleName(tr("Find in chat"));
    layout->addWidget(searchInput_, 1);
    auto* previous = new QPushButton(QStringLiteral("↑"));
    previous->setAccessibleName(tr("Previous match"));
    previous->setToolTip(tr("Previous match"));
    auto* next = new QPushButton(QStringLiteral("↓"));
    next->setAccessibleName(tr("Next match"));
    next->setToolTip(tr("Next match"));
    auto* close = new QPushButton(QStringLiteral("×"));
    close->setObjectName(QStringLiteral("closeChatSearch"));
    close->setAccessibleName(tr("Close search"));
    close->setToolTip(tr("Close search"));
    layout->addWidget(previous);
    layout->addWidget(next);
    layout->addWidget(close);
    searchStatus_ = new QLabel;
    searchStatus_->setObjectName(QStringLiteral("searchStatus"));
    layout->addWidget(searchStatus_);

    connect(searchInput_, &QLineEdit::textChanged, this, [this] { findInChat(false, true); });
    connect(searchInput_, &QLineEdit::returnPressed, this, [this] { findInChat(false); });
    connect(next, &QPushButton::clicked, this, [this] { findInChat(false); });
    connect(previous, &QPushButton::clicked, this, [this] { findInChat(true); });
    connect(close, &QPushButton::clicked, this, &ChatWindow::closeSearch);
    auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), bar);
    escape->setContext(Qt::WidgetWithChildrenShortcut);
    connect(escape, &QShortcut::activated, this, &ChatWindow::closeSearch);
    bar->hide();
    return bar;
}

void ChatWindow::openSearch() {
    if (activeChat_.isEmpty()) {
        return;
    }
    searchBar_->show();
    searchInput_->setFocus();
    searchInput_->selectAll();
}

void ChatWindow::closeSearch() {
    const bool searchHadFocus = searchBar_->isAncestorOf(focusWidget());
    searchBar_->hide();
    searchInput_->clear();
    searchStatus_->clear();
    if (searchHadFocus && signedIn_ && !activeChat_.isEmpty()) {
        composer_->setFocus();
    }
}

void ChatWindow::findInChat(bool backwards, bool restart) {
    if (searchBar_->isHidden()) {
        return;
    }
    const auto query = searchInput_->text().trimmed();
    auto cursor = restart ? QTextCursor(transcript_->document()) : transcript_->textCursor();
    if (query.isEmpty()) {
        cursor.clearSelection();
        transcript_->setTextCursor(cursor);
        searchStatus_->clear();
        return;
    }
    const auto direction = backwards ? QTextDocument::FindBackward : QTextDocument::FindFlags{};
    auto found = transcript_->document()->find(query, cursor, direction);
    if (found.isNull()) {
        cursor.movePosition(backwards ? QTextCursor::End : QTextCursor::Start);
        found = transcript_->document()->find(query, cursor, direction);
    }
    searchStatus_->setText(found.isNull() ? tr("No matches") : QString{});
    if (found.isNull()) {
        cursor.clearSelection();
        transcript_->setTextCursor(cursor);
    } else {
        transcript_->setTextCursor(found);
        transcript_->ensureCursorVisible();
    }
}

void ChatWindow::showMessageMenu(const QPoint& position) {
    std::unique_ptr<QMenu> menu(transcript_->createStandardContextMenu());
    const auto cursor = transcript_->cursorForPosition(position);
    const auto id = cursor.blockFormat().property(messageIdProperty).toLongLong();
    const auto* message = findMessage(id);
    if (signedIn_ && connection_.supportsChatActions() && message && !message->deleted) {
        menu->addSeparator();
        const auto pin = message->pinned ? Command::unpin : Command::pin;
        const bool idle = pending_.command == Command::none;
        auto* pinAction = menu->addAction(message->pinned ? tr("Unpin message") : tr("Pin message"),
            this, [this, id, pin] { sendMessageAction(id, pin); });
        pinAction->setEnabled(idle);
        auto* reactions = menu->addMenu(tr("React"));
        reactions->addAction(tr("👍 Like"), this, [this, id] { sendMessageAction(id, Command::react, "like"); });
        reactions->addAction(tr("❤️ Heart"), this, [this, id] { sendMessageAction(id, Command::react, "heart"); });
        reactions->addAction(tr("😄 Laugh"), this, [this, id] { sendMessageAction(id, Command::react, "laugh"); });
        reactions->addAction(tr("Remove my reaction"), this, [this, id] { sendMessageAction(id, Command::react, "-"); });
        reactions->setEnabled(idle);
        menu->addAction(tr("Forward message…"), this, [this, id] { forwardText(id); })->setEnabled(idle);
    }
    menu->exec(transcript_->viewport()->mapToGlobal(position));
}

void ChatWindow::sendMessageAction(qint64 id, Command command, const QByteArray& reaction) {
    if (!signedIn_ || !connection_.supportsChatActions()) {
        return;
    }
    const auto messageId = QByteArray::number(id);
    auto wire = command == Command::react ? "REACT " + messageId + ' ' + reaction
        : (command == Command::pin ? "PIN " : "UNPIN ") + messageId;
    request(wire, {command, activeChat_, {}, id});
}

void ChatWindow::forwardText(qint64 id) {
    bool accepted = false;
    const auto recipient = QInputDialog::getText(this, tr("Forward message"), tr("Recipient nickname"),
        QLineEdit::Normal, {}, &accepted).trimmed();
    if (!accepted || !signedIn_ || !connection_.supportsChatActions() || pending_.command != Command::none) {
        return;
    }
    if (!protocol::isValidName(recipient.toUtf8().toStdString())) {
        feedback_->setText(tr("Use 1–24 Latin letters, digits or underscores."));
        return;
    }
    const auto target = ensureChat(recipient, false);
    if (request("FORWARD " + recipient.toLatin1() + ' ' + QByteArray::number(id),
                {Command::forward, target, {}, id})) {
        sidebar_->setCurrentItem(chats_[target].entry);
    }
}

void ChatWindow::showPinnedMessages() {
    const auto chat = chats_.constFind(activeChat_);
    if (chat == chats_.cend()) {
        return;
    }
    const auto key = activeChat_;
    QMenu menu(this);
    for (const auto& message : chat->messages) {
        if (message.pinned && !message.deleted) {
            auto preview = message.body.simplified();
            if (preview.size() > 70) {
                preview = preview.left(67) + QStringLiteral("…");
            }
            preview.replace(QStringLiteral("&"), QStringLiteral("&&"));
            menu.addAction(preview, this, [this, key, id = message.id] {
                if (activeChat_ == key) {
                    jumpToMessage(id);
                }
            });
        }
    }
    if (!menu.isEmpty()) {
        menu.exec(pinnedMessages_->mapToGlobal(QPoint(0, pinnedMessages_->height())));
    }
}

void ChatWindow::jumpToMessage(qint64 id) {
    for (auto block = transcript_->document()->begin(); block.isValid(); block = block.next()) {
        if (block.blockFormat().property(messageIdProperty).toLongLong() == id) {
            transcript_->setTextCursor(QTextCursor(block));
            transcript_->ensureCursorVisible();
            transcript_->setFocus();
            return;
        }
    }
}
