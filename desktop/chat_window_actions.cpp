#include "chat_window.hpp"

#include "appearance.hpp"
#include "protocol.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>

namespace {

QString messagePreview(const QString& text, qsizetype match = 0) {
    const auto start = qMax<qsizetype>(0, match - 20);
    const auto excerpt = text.mid(start, 72).simplified();
    return (start > 0 ? QStringLiteral("…") : QString{}) + excerpt +
        (start + 72 < text.size() ? QStringLiteral("…") : QString{});
}

}  // namespace

QWidget* ChatWindow::buildSearchBar() {
    auto* bar = new QWidget;
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 0, 0, 0);
    searchInput_ = new QLineEdit;
    searchInput_->setObjectName(QStringLiteral("searchInChat"));
    searchInput_->setPlaceholderText(tr("Search"));
    searchInput_->setToolTip(tr("Search messages in this chat"));
    searchInput_->setAccessibleName(tr("Find in chat"));
    layout->addWidget(searchInput_, 1);

    searchByMessage_ = new QCheckBox(tr("By message"));
    searchByMessage_->setChecked(true);
    searchByMessage_->setObjectName(QStringLiteral("searchByMessage"));
    searchByMessage_->setToolTip(tr("Show each matching message once"));
    layout->addWidget(searchByMessage_);

    auto* previous = new QPushButton(QStringLiteral("↑"));
    previous->setAccessibleName(tr("Previous match"));
    previous->setToolTip(tr("Previous match"));
    auto* next = new QPushButton(QStringLiteral("↓"));
    next->setObjectName(QStringLiteral("nextSearchMatch"));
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

    searchResults_ = new QListWidget;
    searchResults_->setObjectName(QStringLiteral("chatSearchResults"));
    searchResults_->setAccessibleName(tr("Matching messages"));
    searchResults_->setMaximumHeight(132);
    searchResults_->hide();
    connect(searchResults_, &QListWidget::currentRowChanged, this, [this](int row) { selectSearchMatch(row, true); });
    connect(searchInput_, &QLineEdit::textChanged, this, [this] { rebuildSearch(true); });
    connect(searchByMessage_, &QCheckBox::toggled, this, [this] { rebuildSearch(true); });
    connect(searchInput_, &QLineEdit::returnPressed, this, [this] { findInChat(false); });
    connect(next, &QPushButton::clicked, this, [this] { findInChat(false); });
    connect(previous, &QPushButton::clicked, this, [this] { findInChat(true); });
    connect(close, &QPushButton::clicked, this, &ChatWindow::closeSearch);
    for (auto* panel : {bar, static_cast<QWidget*>(searchResults_)}) {
        auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), panel);
        escape->setContext(Qt::WidgetWithChildrenShortcut);
        connect(escape, &QShortcut::activated, this, &ChatWindow::closeSearch);
    }
    bar->hide();
    return bar;
}

void ChatWindow::openSearch() {
    if (activeChat_.isEmpty()) {
        return;
    }
    searchBar_->show();
    rebuildSearch(false);
    searchInput_->setFocus();
    searchInput_->selectAll();
}

void ChatWindow::closeSearch() {
    const auto* focus = focusWidget();
    const bool searchHadFocus = searchBar_->isAncestorOf(focus) || searchResults_->isAncestorOf(focus);
    searchBar_->hide();
    searchResults_->hide();
    searchInput_->clear();
    searchStatus_->clear();
    searchMatches_.clear();
    activeSearchMatch_ = -1;
    auto cursor = transcript_->textCursor();
    cursor.clearSelection();
    transcript_->setTextCursor(cursor);
    if (searchHadFocus && signedIn_ && !activeChat_.isEmpty()) {
        composer_->setFocus();
    }
}

void ChatWindow::rebuildSearch(bool selectFirst) {
    if (searchBar_->isHidden()) {
        return;
    }
    const QSignalBlocker blocker(searchResults_);
    searchMatches_.clear();
    searchResults_->clear();
    searchResults_->hide();

    const auto query = searchInput_->text().trimmed();
    const auto chat = chats_.constFind(activeChat_);
    if (!query.isEmpty() && chat != chats_.cend() && chat->messages.size() == bodyOffsets_.size()) {
        const bool byMessage = searchByMessage_->isChecked();
        for (qsizetype index = 0; index < chat->messages.size(); ++index) {
            const auto& message = chat->messages[index];
            if (message.deleted) {
                continue;
            }
            qsizetype offset = message.body.indexOf(query, 0, Qt::CaseInsensitive);
            while (offset >= 0) {
                searchMatches_.append({bodyOffsets_[index] + static_cast<int>(offset), static_cast<int>(query.size())});
                if (byMessage) {
                    searchResults_->addItem(message.sender + QStringLiteral(" · ") + messagePreview(message.body, offset));
                    break;
                }
                offset = message.body.indexOf(query, offset + query.size(), Qt::CaseInsensitive);
            }
        }
        searchResults_->setVisible(byMessage && !searchMatches_.isEmpty());
    }

    if (searchMatches_.isEmpty()) {
        activeSearchMatch_ = -1;
        searchStatus_->setText(query.isEmpty() ? QString{} : tr("No matches"));
        auto cursor = transcript_->textCursor();
        cursor.clearSelection();
        transcript_->setTextCursor(cursor);
        return;
    }
    const auto row = selectFirst ? 0 : qBound(0, activeSearchMatch_, static_cast<int>(searchMatches_.size()) - 1);
    selectSearchMatch(row, selectFirst);
}

void ChatWindow::selectSearchMatch(int row, bool reveal) {
    if (row < 0 || row >= searchMatches_.size()) {
        return;
    }
    activeSearchMatch_ = row;
    const auto& match = searchMatches_[row];
    QTextCursor cursor(transcript_->document());
    cursor.setPosition(match.position);
    cursor.setPosition(match.position + match.length, QTextCursor::KeepAnchor);
    transcript_->setTextCursor(cursor);
    if (reveal) {
        transcript_->ensureCursorVisible();
    }
    const QSignalBlocker blocker(searchResults_);
    searchResults_->setCurrentRow(row);
    searchStatus_->setText(QStringLiteral("%1/%2").arg(row + 1).arg(searchMatches_.size()));
}

void ChatWindow::findInChat(bool backwards) {
    const int count = static_cast<int>(searchMatches_.size());
    if (count > 0) {
        const int row = activeSearchMatch_ + (backwards ? -1 : 1);
        selectSearchMatch((row + count) % count, true);
    }
}

QWidget* ChatWindow::buildPinnedBar() {
    auto* bar = new QWidget;
    bar->setObjectName(QStringLiteral("pinnedBar"));
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(new QLabel(tr("Pinned")));
    pinnedPreview_ = new QPushButton;
    pinnedPreview_->setObjectName(QStringLiteral("pinnedPreview"));
    pinnedPreview_->setAccessibleName(tr("Go to pinned message"));
    pinnedPreview_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(pinnedPreview_, 1);
    pinnedMessages_ = new QPushButton(tr("All pinned"));
    pinnedMessages_->setObjectName(QStringLiteral("pinnedMessages"));
    layout->addWidget(pinnedMessages_);
    connect(pinnedPreview_, &QPushButton::clicked, this, [this] { jumpToMessage(pinnedPreviewId_); });
    connect(pinnedMessages_, &QPushButton::clicked, this, &ChatWindow::showPinnedMessages);
    bar->hide();
    return bar;
}

void ChatWindow::updatePinnedPreview(const Conversation* chat) {
    if (chat) {
        const auto latest = std::find_if(chat->messages.crbegin(), chat->messages.crend(),
            [](const Message& message) { return message.pinned && !message.deleted; });
        if (latest != chat->messages.crend()) {
            pinnedPreviewId_ = latest->id;
            pinnedPreview_->setText(messagePreview(latest->body));
            pinnedPreview_->setToolTip(latest->body.toHtmlEscaped());
            pinnedBar_->show();
            return;
        }
    }
    pinnedPreviewId_ = 0;
    pinnedBar_->hide();
}

void ChatWindow::showMessageMenu(const QPoint& position) {
    std::unique_ptr<QMenu> menu(transcript_->createStandardContextMenu());
    const auto cursor = transcript_->cursorForPosition(position);
    bool validRow = false;
    const auto row = cursor.blockFormat().property(messageRowProperty).toInt(&validRow);
    const auto chat = chats_.constFind(activeChat_);
    const auto* message = validRow && chat != chats_.cend() && row >= 0 && row < chat->messages.size()
        ? &chat->messages.at(row) : nullptr;
    const auto id = message ? message->id : 0;
    if (signedIn_ && message && !message->deleted) {
        menu->addSeparator();
        const auto text = message->attachmentCaption.isEmpty() ? message->body : message->attachmentCaption;
        menu->addAction(tr("Copy message"), this, [body = text] {
            QApplication::clipboard()->setText(body);
        });
        if (message->attachmentId != 0 && connection_.supportsFiles()) {
            menu->addAction(tr("Forward attachment…"), this, [this, attachment = message->attachmentId] {
                forwardMessage(0, attachment);
            })->setEnabled(!attachments_.isSending());
        }
    }
    if (signedIn_ && id != 0 && !message->deleted) {
        auto* importance = menu->addMenu(tr("Importance"));
        const auto priorities = priorityLabels();
        for (int level = 1; level <= priorities.size(); ++level) {
            auto* action = importance->addAction(priorities.at(level - 1), this, [this, id, level] {
                setMessagePriority(id, level);
            });
            action->setCheckable(true);
            action->setChecked(messagePriorities_.value(id) == level);
        }
        importance->addAction(tr("Clear importance"), this, [this, id] { setMessagePriority(id, 0); })
            ->setEnabled(messagePriorities_.contains(id));
        menu->addAction(tr("Reply"), this, [this, id, key = activeChat_] {
            if (key == activeChat_ && findMessage(id)) {
                chats_[key].replyTo = id;
                refreshControls();
                composer_->setFocus();
            }
        });
        menu->addAction(tr("Delete for me"), this, [this, id] { hideMessage(id); });
        if (message->sender == self_) {
            menu->addAction(tr("Delete for everyone"), this, [this, id] {
                request("DELETE " + QByteArray::number(id), {Command::remove, activeChat_, {}, id});
            })->setEnabled(pending_.command == Command::none);
        }
    }
    if (signedIn_ && connection_.supportsChatActions() && id != 0 && !message->deleted) {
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
        if (connection_.supportsExtendedChatActions()) {
            reactions->addAction(tr("More emoji…"), this, [this, id] { chooseReaction(id); });
        }
        reactions->addAction(tr("Remove my reaction"), this, [this, id] { sendMessageAction(id, Command::react, "-"); });
        reactions->setEnabled(idle);
        menu->addAction(tr("Forward message…"), this, [this, id] { forwardMessage(id); })->setEnabled(idle);
    }
    menu->exec(transcript_->viewport()->mapToGlobal(position));
}

void ChatWindow::hideMessage(qint64 id) {
    if (!signedIn_ || !findMessage(id)) {
        return;
    }
    hiddenMessages_.insert(id);
    if (id > 0 && !hiddenMessagesSetting_.isEmpty()) {
        QStringList persisted;
        for (const auto hidden : std::as_const(hiddenMessages_)) {
            if (hidden > 0) {
                persisted.append(QString::number(hidden));
            }
        }
        QSettings().setValue(hiddenMessagesSetting_, persisted);
    }
    for (auto& chat : chats_) {
        chat.messages.removeIf([id](const Message& entry) { return entry.id == id; });
        if (chat.replyTo == id) {
            chat.replyTo = 0;
        }
    }
    history_.removeIf([id](const Message& entry) { return entry.id == id; });
    refreshControls();
    renderChat();
}

QStringList ChatWindow::priorityLabels() const {
    return {tr("Low"), tr("Medium"), tr("High")};
}

void ChatWindow::setMessagePriority(qint64 id, int priority) {
    const auto* message = findMessage(id);
    if (!message || message->deleted) {
        return;
    }
    if (priority == 0) {
        messagePriorities_.remove(id);
    } else {
        messagePriorities_.insert(id, priority);
    }
    if (id > 0 && !importantMessagesSetting_.isEmpty()) {
        QVariantMap stored;
        for (auto entry = messagePriorities_.cbegin(); entry != messagePriorities_.cend(); ++entry) {
            if (entry.key() > 0) {
                stored.insert(QString::number(entry.key()), entry.value());
            }
        }
        QSettings().setValue(importantMessagesSetting_, stored);
    }
    renderImportantMessages();
}

void ChatWindow::renderImportantMessages() {
    importantMessages_->clear();
    const auto chat = chats_.constFind(activeChat_);
    if (chat == chats_.cend()) {
        return;
    }
    const auto labels = priorityLabels();
    for (int priority = labels.size(); priority > 0; --priority) {
        QTreeWidgetItem* group = nullptr;
        for (auto entry = chat->messages.crbegin(); entry != chat->messages.crend(); ++entry) {
            if (entry->deleted || messagePriorities_.value(entry->id) != priority) {
                continue;
            }
            if (!group) {
                group = new QTreeWidgetItem(importantMessages_, QStringList{labels.at(priority - 1)});
                group->setExpanded(true);
            }
            auto* item = new QTreeWidgetItem(group, QStringList{messagePreview(entry->body)});
            item->setData(0, Qt::UserRole, entry->id);
            item->setToolTip(0, entry->body);
        }
    }
    if (importantMessages_->topLevelItemCount() == 0) {
        auto* empty = new QTreeWidgetItem(importantMessages_, QStringList{tr("No important messages in loaded history.")});
        empty->setFlags(Qt::ItemIsEnabled);
    }
}

void ChatWindow::chooseUserToBlock() {
    if (!signedIn_) {
        return;
    }
    const auto chat = chats_.constFind(activeChat_);
    const auto current = chat == chats_.cend() || chat->room || chat->name == self_ ? QString{} : chat->name;
    bool accepted = false;
    const auto nickname = QInputDialog::getText(this, tr("Block user"), tr("Nickname to block"),
        QLineEdit::Normal, current, &accepted).trimmed();
    if (!accepted || !signedIn_) {
        return;
    }
    if (!protocol::isValidName(nickname.toStdString()) || nickname == self_) {
        feedback_->setText(tr("Enter another user's nickname."));
        return;
    }
    if (!request("BLOCK " + nickname.toLatin1(), {Command::block, {}, nickname, 0})) {
        feedback_->setText(tr("Wait for the current request to finish."));
    }
}

void ChatWindow::showBlockedUsers() {
    if (!signedIn_) {
        return;
    }
    if (blockedUsers_.isEmpty()) {
        feedback_->setText(tr("No blocked users."));
        return;
    }
    QInputDialog dialog(this);
    dialog.setWindowTitle(tr("Blocked users"));
    dialog.setLabelText(tr("Select a user to unblock"));
    dialog.setComboBoxItems(blockedUsers_);
    dialog.setOkButtonText(tr("Unblock"));
    if (dialog.exec() == QDialog::Accepted && signedIn_) {
        const auto nickname = dialog.textValue();
        if (!request("UNBLOCK " + nickname.toLatin1(), {Command::unblock, {}, nickname, 0})) {
            feedback_->setText(tr("Wait for the current request to finish."));
        }
    }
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

void ChatWindow::chooseReaction(qint64 id) {
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Choose an emoji"));
    dialog.setObjectName(QStringLiteral("emojiReactionDialog"));
    auto* layout = new QGridLayout(&dialog);
    QByteArray code;
    const auto family = reactionFontFamily();
    int index = 0;
    for (const auto& reaction : protocol::reactions) {
        auto* button = new QPushButton(QString::fromUtf8(reaction.emoji.data(), reaction.emoji.size()), &dialog);
        const QByteArray value(reaction.code.data(), reaction.code.size());
        if (!family.isEmpty()) {
            auto font = button->font();
            font.setFamily(family);
            button->setFont(font);
        }
        button->setAccessibleName(button->text());
        button->setMinimumSize(44, 34);
        layout->addWidget(button, index / 6, index % 6);
        ++index;
        connect(button, &QPushButton::clicked, &dialog, [&dialog, &code, value] {
            code = value;
            dialog.accept();
        });
    }
    if (dialog.exec() == QDialog::Accepted) {
        sendMessageAction(id, Command::react, code);
    }
}

void ChatWindow::forwardMessage(qint64 id, quint64 attachmentId) {
    const auto* original = findMessage(id);
    if (attachmentId == 0 && (!original || original->deleted)) {
        return;
    }

    QDialog dialog(this);
    dialog.setWindowTitle(attachmentId == 0 ? tr("Forward message") : tr("Forward attachment"));
    dialog.setObjectName(QStringLiteral("forwardMessageDialog"));
    auto* form = new QFormLayout(&dialog);
    auto* recipientInput = new QLineEdit(&dialog);
    recipientInput->setObjectName(QStringLiteral("forwardRecipient"));
    recipientInput->setMaxLength(protocol::maxNameLength);
    form->addRow(tr("Recipient nickname"), recipientInput);
    auto* attribution = new QCheckBox(tr("Show original author"), &dialog);
    attribution->setObjectName(QStringLiteral("forwardAttribution"));
    const bool anonymous = original && original->forwardedAnonymously;
    attribution->setChecked(!anonymous);
    attribution->setEnabled(!anonymous);
    if (attachmentId == 0 && connection_.supportsExtendedChatActions()) {
        form->addRow(attribution);
    } else {
        attribution->hide();
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    recipientInput->setFocus();

    if (dialog.exec() != QDialog::Accepted || !signedIn_) {
        return;
    }
    const auto recipient = recipientInput->text().trimmed();
    if (!protocol::isValidName(recipient.toUtf8().toStdString())) {
        feedback_->setText(tr("Use 1–24 Latin letters, digits or underscores."));
        return;
    }
    const auto target = ensureChat(recipient, false);
    if (attachmentId != 0) {
        sidebar_->setCurrentItem(chats_[target].entry);
        attachments_.forwardFile(attachmentId, target);
        return;
    }
    if (!connection_.supportsChatActions() || pending_.command != Command::none) {
        return;
    }
    auto wire = "FORWARD " + recipient.toLatin1() + ' ' + QByteArray::number(id);
    if (!attribution->isChecked() && connection_.supportsExtendedChatActions()) {
        wire += " anonymous";
    }
    if (request(wire, {Command::forward, target, {}, id})) {
        sidebar_->setCurrentItem(chats_[target].entry);
    }
}

void ChatWindow::openMessageLink(const QUrl& link) {
    if (link.scheme() != QStringLiteral("termess-author")) {
        saveAttachment(link);
        return;
    }
    const auto name = link.path();
    if (signedIn_ && protocol::isValidName(name.toUtf8().toStdString())) {
        const auto chat = ensureChat(name, false);
        sidebar_->setCurrentItem(chats_[chat].entry);
    }
}

void ChatWindow::showPinnedMessages() {
    const auto chat = chats_.constFind(activeChat_);
    if (chat == chats_.cend()) {
        return;
    }
    const auto key = activeChat_;
    QMenu menu(this);
    for (auto it = chat->messages.crbegin(); it != chat->messages.crend(); ++it) {
        const auto& message = *it;
        if (message.pinned && !message.deleted) {
            auto preview = messagePreview(message.body);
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
