#include "chat_window.hpp"
#include "conversation_widgets.hpp"
#include "media_preview.hpp"

#include "appearance.hpp"
#include "protocol.hpp"

#include <QActionGroup>
#include <QApplication>
#include <QCalendarWidget>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMediaPlayer>
#include <QTemporaryFile>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>

#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabWidget>
#include <QStackedWidget>
#include <QTabBar>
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
    auto* layout = new QGridLayout(bar);
    layout->setContentsMargins(0, 0, 0, 0);
    searchInput_ = new QLineEdit;
    searchInput_->setObjectName(QStringLiteral("searchInChat"));
    searchInput_->setPlaceholderText(tr("Search"));
    searchInput_->setToolTip(tr("Search messages in this chat"));
    searchInput_->setAccessibleName(tr("Find in chat"));
    layout->addWidget(searchInput_, 0, 0, 1, 3);

    searchMode_ = new QComboBox;
    searchMode_->addItems({tr("By message"), tr("By word")});
    searchMode_->setObjectName(QStringLiteral("searchMode"));
    searchMode_->setAccessibleName(tr("Search mode"));
    layout->addWidget(searchMode_, 1, 0);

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
    layout->addWidget(previous, 1, 1);
    layout->addWidget(next, 1, 2);
    layout->addWidget(close, 0, 3);
    searchStatus_ = new QLabel;
    searchStatus_->setObjectName(QStringLiteral("searchStatus"));
    layout->addWidget(searchStatus_, 1, 3);
    layout->setColumnStretch(0, 1);

    searchResults_ = new QListWidget;
    searchResults_->setObjectName(QStringLiteral("chatSearchResults"));
    searchResults_->setAccessibleName(tr("Matching messages"));
    searchResults_->setMaximumHeight(132);
    searchResults_->hide();
    connect(searchResults_, &QListWidget::currentRowChanged, this, [this](int row) { selectSearchMatch(row, true); });
    connect(searchInput_, &QLineEdit::textChanged, this, [this] { rebuildSearch(true); });
    connect(searchMode_, &QComboBox::currentIndexChanged, this, [this] { rebuildSearch(true); });
    connect(searchInput_, &QLineEdit::returnPressed, this, [this] { findInChat(false); });
    connect(next, &QPushButton::clicked, this, [this] { findInChat(false); });
    connect(previous, &QPushButton::clicked, this, [this] { findInChat(true); });
    connect(close, &QPushButton::clicked, this, &ChatWindow::closeSearch);
    bar->hide();
    return bar;
}

void ChatWindow::showCalendar() {
    const auto key = activeChat_;
    if (!signedIn_ || !chats_.contains(key) || pending_.command != Command::none) return;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Jump to date"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* calendar = new QCalendarWidget;
    calendar->setObjectName(QStringLiteral("messageCalendar"));
    calendar->setGridVisible(false);
    calendar->setVerticalHeaderFormat(QCalendarWidget::NoVerticalHeader);
    calendar->setMinimumDate(QDate(1970, 1, 2));
    layout->addWidget(calendar);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto* go = buttons->addButton(tr("Go to date"), QDialogButtonBox::AcceptRole);
    go->setDefault(true);
    layout->addWidget(buttons);
    connect(calendar, &QCalendarWidget::clicked, &dialog, &QDialog::accept);
    connect(calendar, &QCalendarWidget::activated, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted || activeChat_ != key || !chats_.contains(key)) return;
    const auto date = calendar->selectedDate();
    const auto& chat = chats_[key];
    if (account_ && !chat.room && connection_.supportsRoomActions()) {
        const auto start = date.startOfDay();
        const auto end = date.addDays(1).startOfDay();
        if (start.isValid() && end.isValid()) {
            history_.clear();
            auto wire = "HISTORY_DAY " + chat.name.toLatin1() + ' ' + QByteArray::number(start.toSecsSinceEpoch()) +
                        ' ' + QByteArray::number(end.toSecsSinceEpoch());
            if (request(wire, {Command::historyDay, key, date.toString(Qt::ISODate)})) return;
        }
    }
    if (!jumpToDate(date)) feedback_->setText(tr("No messages on this date."));
}

bool ChatWindow::jumpToDate(const QDate& date) {
    const auto chat = chats_.constFind(activeChat_);
    if (chat == chats_.cend()) return false;
    qsizetype first = -1;
    qint64 sentAt = 0;
    for (qsizetype i = 0; i < chat->messages.size(); ++i) {
        const auto& message = chat->messages.at(i);
        if (!message.deleted && message.sentAt > 0 && (first < 0 || message.sentAt < sentAt) &&
            QDateTime::fromSecsSinceEpoch(message.sentAt).date() == date) {
            first = i;
            sentAt = message.sentAt;
        }
    }
    if (first < 0) return false;
    if (conversationBody_->currentWidget() == mediaPreview_) {
        previewedFile_ = 0;
        mediaPreview_->reset();
    }
    conversationTabs_->setCurrentIndex(0);
    conversationBody_->setCurrentWidget(transcript_);
    jumpToRow(first);
    return true;
}

void ChatWindow::jumpToRow(qsizetype row) {
    if (row < 0 || row >= bodyOffsets_.size()) return;
    auto cursor = transcript_->textCursor();
    cursor.setPosition(bodyOffsets_.at(row));
    transcript_->setTextCursor(cursor);
    transcript_->ensureCursorVisible();
    auto* scroll = transcript_->verticalScrollBar();
    scroll->setValue(scroll->value() + transcript_->cursorRect(cursor).top() - 12);
    transcript_->setFocus();
}

void ChatWindow::showSettings() {
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Settings"));
    dialog.setObjectName(QStringLiteral("settingsDialog"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* sections = new QTabWidget;
    layout->addWidget(sections, 1);
    const auto section = [sections](const QString& name) {
        auto* scroll = new QScrollArea;
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        auto* content = new QWidget;
        auto* form = new QFormLayout(content);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setSpacing(12);
        scroll->setWidget(content);
        sections->addTab(scroll, name);
        return form;
    };
    auto* form = section(tr("Appearance"));
    const auto addChoice = [form](const QString& name, const QString& id, QActionGroup* group) {
        auto* choices = new QComboBox;
        choices->setObjectName(id);
        const auto actions = group->actions();
        for (auto* action : actions) {
            choices->addItem(action->text());
            if (action->isChecked()) choices->setCurrentIndex(choices->count() - 1);
        }
        QObject::connect(choices, &QComboBox::activated, choices, [actions](int selection) {
            actions.at(selection)->trigger();
        });
        form->addRow(name, choices);
    };
    addChoice(tr("Theme"), QStringLiteral("settingsTheme"), themeActions_);
    addChoice(tr("Text size"), QStringLiteral("settingsTextSize"), scaleActions_);
    addChoice(tr("Language on next launch"), QStringLiteral("settingsLanguage"), languageActions_);
    if (signedIn_) {
        form = section(tr("Notifications"));
        const auto addCheck = [form](QAction* action) {
            auto* check = new QCheckBox;
            check->setAccessibleName(action->text());
            check->setChecked(action->isChecked());
            QObject::connect(check, &QCheckBox::toggled, action, &QAction::setChecked);
            auto* label = new QLabel(action->text());
            label->setWordWrap(true);
            label->setBuddy(check);
            form->addRow(label, check);
            return check;
        };
        auto* notifications = addCheck(notificationsAction_);
        auto* privacy = addCheck(privateNotificationsAction_);
        privacy->setEnabled(notifications->isChecked());
        connect(notifications, &QCheckBox::toggled, privacy, &QWidget::setEnabled);

        form = section(tr("Files"));
        auto* folder = new QPushButton(tr("Choose folder…"));
        folder->setObjectName(QStringLiteral("settingsDownloadFolder"));
        auto* path = new QLabel;
        path->setTextFormat(Qt::PlainText);
        path->setWordWrap(true);
        path->setTextInteractionFlags(Qt::TextSelectableByMouse);
        const auto defaultFolder = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        path->setText(QSettings().value(QStringLiteral("downloadFolder"), defaultFolder).toString());
        form->addRow(tr("Save attachments in"), folder);
        form->addRow(path);
        auto* fileHelp = new QLabel(tr("Incoming files are held temporarily. You choose which files to save."));
        fileHelp->setWordWrap(true);
        form->addRow(fileHelp);
        connect(folder, &QPushButton::clicked, &dialog, [&dialog, path] {
            const auto selected = QFileDialog::getExistingDirectory(&dialog, tr("Save attachments in"), path->text());
            if (!selected.isEmpty()) {
                QSettings().setValue(QStringLiteral("downloadFolder"), selected);
                path->setText(selected);
            }
        });
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.resize(qMin(width(), 540), qMin(height(), 470));
    dialog.exec();
}

void ChatWindow::rebuildChatFilters() {
    const auto selected = chatFilter_->currentData().toString();
    const QSignalBlocker blocker(chatFilter_);
    chatFilter_->clear();
    chatFilter_->addItem(tr("All chats"), QStringLiteral("all"));
    chatFilter_->addItem(tr("Contacts"), QStringLiteral("contacts"));
    chatFilter_->addItem(tr("Favorites"), QStringLiteral("favorites"));
    chatFilter_->addItem(tr("Pinned chats"), QStringLiteral("pinned"));
    for (const auto& folder : std::as_const(chatFolders_)) {
        chatFilter_->addItem(folder, QStringLiteral("folder/") + folder);
    }
    chatFilter_->setCurrentIndex(qMax(0, chatFilter_->findData(selected)));
    filterChats();
}

void ChatWindow::filterChats() {
    const QSignalBlocker preserveConversation(sidebar_);
    const auto filter = chatFilter_->currentData().toString();
    folderMenuButton_->setToolTip(chatFilter_->currentText());
    const auto query = chatListSearch_->text().trimmed();
    for (auto chat = chats_.begin(); chat != chats_.end(); ++chat) {
        const auto mark = chatMarks_.value(chat.key());
        const bool shown = filter.isEmpty() || filter == QStringLiteral("all") ||
            (filter == QStringLiteral("contacts") && mark.contact) ||
            (filter == QStringLiteral("favorites") && mark.favorite) ||
            (filter == QStringLiteral("pinned") && mark.pinned) ||
            (filter.startsWith(QLatin1String("folder/")) && mark.folder == filter.mid(7));
        const bool matches = query.isEmpty() || chat->name.contains(query, Qt::CaseInsensitive) ||
            (!chat->room && displayName(chat->name).contains(query, Qt::CaseInsensitive)) ||
            (!chat->room && chat->name == self_ && tr("Notes").contains(query, Qt::CaseInsensitive));
        chat->entry->setHidden(!shown || !matches);
    }
    const auto active = chats_.constFind(activeChat_);
    sidebar_->setCurrentItem(active != chats_.cend() && !active->entry->isHidden() ? active->entry : nullptr);
}

void ChatWindow::saveChatMarks() {
    if (chatMarksSetting_.isEmpty()) return;
    QVariantMap saved;
    for (auto entry = chatMarks_.cbegin(); entry != chatMarks_.cend(); ++entry) {
        if (!entry->pinned && !entry->favorite && !entry->contact && entry->folder.isEmpty()) continue;
        saved.insert(entry.key(), QVariantMap{{QStringLiteral("pinned"), entry->pinned},
            {QStringLiteral("favorite"), entry->favorite}, {QStringLiteral("contact"), entry->contact},
            {QStringLiteral("folder"), entry->folder}});
    }
    QSettings settings;
    settings.setValue(chatMarksSetting_, saved);
    settings.setValue(chatMarksSetting_ + QStringLiteral("/folders"), chatFolders_);
}

void ChatWindow::showChatMenu(const QPoint& point) {
    const auto* entry = sidebar_->itemAt(point);
    if (!entry) return;
    const auto key = entry->data(Qt::UserRole).toString();
    auto chat = chats_.find(key);
    if (!signedIn_ || chat == chats_.end()) return;
    auto mark = chatMarks_.value(key);
    QMenu menu(this);
    auto* pin = menu.addAction(mark.pinned ? tr("Unpin chat") : tr("Pin chat"));
    auto* favorite = menu.addAction(mark.favorite ? tr("Remove from favorites") : tr("Add to favorites"));
    QAction* contact = nullptr;
    QAction* block = nullptr;
    if (!chat->room && chat->name != self_) {
        contact = menu.addAction(mark.contact ? tr("Remove contact") : tr("Add contact"));
        if (pending_.command == Command::none) {
            block = menu.addAction(blockedUsers_.contains(chat->name) ?
                tr("Unblock %1").arg(chat->name) : tr("Block %1…").arg(chat->name));
        }
    }
    auto* folders = menu.addMenu(tr("Folders"));
    for (const auto& folder : std::as_const(chatFolders_)) {
        auto* action = folders->addAction(folder);
        action->setData(folder);
        action->setCheckable(true);
        action->setChecked(mark.folder == folder);
    }
    auto* clearFolder = mark.folder.isEmpty() ? nullptr : folders->addAction(tr("Remove from folder"));
    auto* newFolder = chatFolders_.size() < 30 ? folders->addAction(tr("New folder…")) : nullptr;
    auto* selected = menu.exec(sidebar_->viewport()->mapToGlobal(point));
    if (!selected || !signedIn_ || !chats_.contains(key)) return;
    chat = chats_.find(key);
    if (selected == block) {
        if (blockedUsers_.contains(chat->name)) {
            request("UNBLOCK " + chat->name.toLatin1(), {Command::unblock, {}, chat->name});
        } else {
            blockUser(chat->name);
        }
        return;
    }
    if (selected == pin) {
        mark.pinned = !mark.pinned;
    } else if (selected == favorite) {
        mark.favorite = !mark.favorite;
    } else if (selected == contact) {
        mark.contact = !mark.contact;
    } else if (selected == clearFolder) {
        mark.folder.clear();
    } else if (selected == newFolder) {
        bool accepted = false;
        const auto folder = QInputDialog::getText(this, tr("New folder"), tr("Folder name"),
            QLineEdit::Normal, {}, &accepted).simplified();
        if (!accepted || folder.isEmpty() || folder.size() > 48 || !chats_.contains(key)) return;
        if (!chatFolders_.contains(folder)) chatFolders_.append(folder);
        mark.folder = folder;
        chat = chats_.find(key);
    } else {
        mark.folder = selected->data().toString();
    }
    chatMarks_.insert(key, mark);
    updateEntry(*chat);
    if (selected == pin) {
        const QSignalBlocker blocker(sidebar_);
        sidebar_->sortItems();
    }
    rebuildChatFilters();
    saveChatMarks();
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
        const bool byMessage = searchMode_->currentIndex() == 0;
        for (qsizetype index = 0; index < chat->messages.size(); ++index) {
            const auto& message = chat->messages[index];
            if (message.deleted) {
                continue;
            }
            const auto body = message.attachmentId != 0 ? message.body :
                transcript_->document()->findBlock(bodyOffsets_.at(index)).text();
            qsizetype offset = body.indexOf(query, 0, Qt::CaseInsensitive);
            while (offset >= 0) {
                searchMatches_.append({bodyOffsets_[index] + static_cast<int>(offset), static_cast<int>(query.size())});
                if (byMessage) {
                    searchResults_->addItem(message.sender + QStringLiteral(" · ") + messagePreview(body, offset));
                    break;
                }
                offset = body.indexOf(query, offset + query.size(), Qt::CaseInsensitive);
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
        const auto pinned = pinnedByDate(*chat);
        if (!pinned.isEmpty()) {
            const auto* latest = pinned.first();
            pinnedPreviewId_ = latest->id;
            const auto& text = latest->attachmentCaption.isEmpty() ? latest->body : latest->attachmentCaption;
            pinnedPreview_->setText(messagePreview(text));
            pinnedPreview_->setToolTip(text.toHtmlEscaped());
            pinnedBar_->show();
            return;
        }
    }
    pinnedPreviewId_ = 0;
    pinnedBar_->hide();
}

void ChatWindow::showMessageMenu(const QPoint& position) {
    QMenu menu(this);
    const bool selecting = transcript_->textCursor().hasSelection();
    const auto cursor = transcript_->cursorForPosition(position);
    bool validRow = false;
    const auto row = cursor.blockFormat().property(messageRowProperty).toInt(&validRow);
    const auto chat = chats_.constFind(activeChat_);
    const auto* message = validRow && chat != chats_.cend() && row >= 0 && row < chat->messages.size() &&
        !chat->messages.at(row).system
        ? &chat->messages.at(row) : nullptr;
    const auto id = message ? message->id : 0;
    if (selecting) {
        menu.addAction(tr("Copy selection"), transcript_, &QTextBrowser::copy);
    } else if (signedIn_ && message && !message->deleted) {
        const auto text = message->attachmentCaption.isEmpty() ? message->body : message->attachmentCaption;
        menu.addAction(tr("Copy message"), this, [body = text] {
            QApplication::clipboard()->setText(body);
        });
        if (message->sender != self_ && pending_.command == Command::none &&
            protocol::isValidName(message->sender.toStdString())) {
            const auto name = message->sender;
            const bool blocked = blockedUsers_.contains(name);
            menu.addAction(blocked ? tr("Unblock %1").arg(name) : tr("Block %1…").arg(name), this, [this, name, blocked] {
                if (blocked) request("UNBLOCK " + name.toLatin1(), {Command::unblock, {}, name});
                else blockUser(name);
            });
        }
    }
    if (signedIn_ && message && !message->deleted) {
        if (message->attachmentId != 0 && connection_.supportsFiles() &&
            !attachments_.isSending() && attachmentBatchChat_.isEmpty()) {
            menu.addAction(tr("Forward attachment…"), this, [this, attachment = message->attachmentId] {
                forwardMessage(0, attachment);
            });
        }
    }
    if (signedIn_ && id != 0 && !message->deleted) {
        if (chat->room && connection_.supportsRoomActions() && pending_.command == Command::none) {
            menu.addAction(tr("Read by…"), this, [this, id, key = activeChat_] {
                requestedNames_.clear();
                request("READERS " + QByteArray::number(id), {Command::readers, key, {}, id});
            });
        }
        auto* importance = menu.addMenu(tr("Organize message"));
        const auto priorities = priorityLabels();
        for (int level = 1; level <= priorities.size(); ++level) {
            if (hiddenSavedPresets_.contains(QStringLiteral("p:") + QString::number(level))) continue;
            auto* action = importance->addAction(priorities.at(level - 1), this, [this, id, level] {
                setMessagePriority(id, level);
            });
            action->setCheckable(true);
            action->setChecked(messagePriorities_.value(id).priority == level);
        }
        auto* folders = importance->addMenu(tr("Folders"));
        for (const auto& name : std::as_const(importantFolders_)) {
            auto* action = folders->addAction(name, this, [this, id, name] { setMessagePriority(id, 0, name); });
            action->setCheckable(true);
            action->setChecked(messagePriorities_.value(id).folder == name);
        }
        if (importantFolders_.size() < 30) {
            folders->addAction(tr("New folder…"), this, [this, id] {
                bool accepted = false;
                const auto name = QInputDialog::getText(this, tr("New folder"), tr("Folder name"),
                    QLineEdit::Normal, {}, &accepted).simplified();
                if (!accepted || name.isEmpty() || name.size() > 48 || !findMessage(id)) return;
                if (!importantFolders_.contains(name)) importantFolders_.append(name);
                setMessagePriority(id, 0, name);
            });
        }
        if (messagePriorities_.contains(id)) {
            importance->addAction(tr("Clear importance"), this, [this, id] { setMessagePriority(id, 0); });
        }
        menu.addAction(tr("Reply"), this, [this, id, key = activeChat_] {
            if (key == activeChat_ && findMessage(id)) {
                chats_[key].replyTo = id;
                refreshControls();
                composer_->setFocus();
            }
        });
        menu.addAction(tr("Delete for me"), this, [this, id] { hideMessage(id); });
        if (message->sender == self_ && pending_.command == Command::none) {
            if (!message->attachmentId && message->pollOptions.isEmpty()) {
                menu.addAction(tr("Edit message…"), this, [this, id] { editMessage(id); });
            }
            menu.addAction(tr("Delete for everyone"), this, [this, id] {
                request("DELETE " + QByteArray::number(id), {Command::remove, activeChat_, {}, id});
            });
        }
    }
    if (signedIn_ && connection_.supportsChatActions() && id != 0 && !message->deleted &&
        pending_.command == Command::none) {
        menu.addSeparator();
        const auto pin = message->pinned ? Command::unpin : Command::pin;
        menu.addAction(message->pinned ? tr("Unpin message") : tr("Pin message"),
            this, [this, id, pin] { sendMessageAction(id, pin); });
        auto* reactions = menu.addMenu(tr("React"));
        reactions->addAction(QIcon(reactionPixmap("like")), tr("Like"), this, [this, id] { sendMessageAction(id, Command::react, "like"); });
        reactions->addAction(QIcon(reactionPixmap("heart")), tr("Heart"), this, [this, id] { sendMessageAction(id, Command::react, "heart"); });
        reactions->addAction(QIcon(reactionPixmap("laugh")), tr("Laugh"), this, [this, id] { sendMessageAction(id, Command::react, "laugh"); });
        if (connection_.supportsExtendedChatActions()) {
            reactions->addAction(tr("More emoji…"), this, [this, id] { chooseReaction(id); });
        }
        const auto& myReaction = chat->room || message->sender == self_ ? message->senderReaction : message->recipientReaction;
        if (!myReaction.isEmpty() && myReaction != "-") {
            reactions->addAction(tr("Remove my reaction"), this, [this, id] { sendMessageAction(id, Command::react, "-"); });
        }
        if (message->attachmentId == 0) {
            menu.addAction(tr("Forward message…"), this, [this, id] { forwardMessage(id); });
        }
    }
    if (!menu.isEmpty()) {
        menu.exec(transcript_->viewport()->mapToGlobal(position));
    }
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
        const auto message = std::find_if(chat.messages.begin(), chat.messages.end(),
            [id](const Message& entry) { return entry.id == id; });
        if (message != chat.messages.end()) {
            chat.messages.erase(message);
            chat.unreadReactions.remove(id);
            updateEntry(chat);
        }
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

void ChatWindow::setMessagePriority(qint64 id, int priority, const QString& folder) {
    const auto* message = findMessage(id);
    if (!message || message->deleted) {
        return;
    }
    if (priority == 0 && folder.isEmpty()) {
        messagePriorities_.remove(id);
    } else {
        const auto mark = messagePriorities_.value(id);
        if (mark.priority == priority && mark.folder == folder) return;
        messagePriorities_.insert(id, {priority, QDateTime::currentMSecsSinceEpoch(), folder});
    }
    saveImportantMarks();
    renderImportantMessages();
}

void ChatWindow::saveImportantMarks() {
    if (importantMessagesSetting_.isEmpty()) return;
    QVariantMap stored;
    for (auto entry = messagePriorities_.cbegin(); entry != messagePriorities_.cend(); ++entry) {
        if (entry.key() <= 0) continue;
        stored.insert(QString::number(entry.key()), QVariantMap{
            {QStringLiteral("priority"), entry->priority}, {QStringLiteral("addedAt"), entry->addedAt},
            {QStringLiteral("folder"), entry->folder}});
    }
    QSettings settings;
    settings.setValue(importantMessagesSetting_, stored);
    settings.setValue(importantMessagesSetting_ + QStringLiteral("/folders"), importantFolders_);
    settings.setValue(importantMessagesSetting_ + QStringLiteral("/order"), savedFolderOrder_);
    settings.setValue(importantMessagesSetting_ + QStringLiteral("/hiddenPresets"), hiddenSavedPresets_);
}

void ChatWindow::renderImportantMessages() {
    importantMessages_->clear();
    const auto chat = chats_.constFind(activeChat_);
    if (chat == chats_.cend()) {
        return;
    }
    QList<const Message*> marked;
    for (auto entry = chat->messages.crbegin(); entry != chat->messages.crend(); ++entry) {
        if (!entry->deleted && messagePriorities_.contains(entry->id)) marked.append(&*entry);
    }
    if (importantSort_->currentIndex() == 1) {
        std::stable_sort(marked.begin(), marked.end(), [this](const Message* a, const Message* b) {
            return messagePriorities_.value(a->id).addedAt > messagePriorities_.value(b->id).addedAt;
        });
    } else {
        std::stable_sort(marked.begin(), marked.end(), [](const Message* a, const Message* b) {
            return a->sentAt > b->sentAt;
        });
    }
    const auto addGroup = [&](const QString& name, int priority, const QString& folder) {
        QTreeWidgetItem* group = nullptr;
        for (const auto* entry : std::as_const(marked)) {
            const auto mark = messagePriorities_.value(entry->id);
            if (mark.priority != priority || mark.folder != folder) continue;
            if (!group) {
                group = new QTreeWidgetItem(importantMessages_, QStringList{name});
                group->setExpanded(true);
            }
            auto* item = new QTreeWidgetItem(group, QStringList{messagePreview(entry->body)});
            item->setData(0, Qt::UserRole, entry->id);
            item->setToolTip(0, entry->body.toHtmlEscaped());
            item->setData(0, ChatListItem::titleRole, entry->sender == self_ ? tr("You") : entry->sender);
            item->setData(0, ChatListItem::avatarRole, entry->sender);
            item->setData(0, ChatListItem::previewRole, messagePreview(
                entry->attachmentCaption.isEmpty() ? entry->body : entry->attachmentCaption));
            if (entry->sentAt > 0) item->setData(0, ChatListItem::timeRole,
                QLocale().toString(QDateTime::fromSecsSinceEpoch(entry->sentAt), QLocale::ShortFormat));
        }
    };
    const auto labels = priorityLabels();
    for (const auto& key : savedFolderKeys()) {
        const auto prefix = key.first(2);
        if (prefix == QStringLiteral("p:")) {
            const int level = key.mid(2).toInt();
            addGroup(labels.at(level - 1), level, {});
        } else {
            addGroup(key.mid(2), 0, key.mid(2));
        }
    }
    if (importantMessages_->topLevelItemCount() == 0) {
        auto* empty = new QTreeWidgetItem(importantMessages_, QStringList{tr("No important messages in loaded history.")});
        empty->setFlags(Qt::ItemIsEnabled);
    }
}

QStringList ChatWindow::savedFolderKeys() const {
    QStringList available;
    for (int level = priorityLabels().size(); level > 0; --level) {
        const auto key = QStringLiteral("p:") + QString::number(level);
        if (!hiddenSavedPresets_.contains(key)) available.append(key);
    }
    for (const auto& folder : importantFolders_) available.append(QStringLiteral("f:") + folder);
    QStringList ordered;
    for (const auto& key : savedFolderOrder_) {
        if (available.removeOne(key)) ordered.append(key);
    }
    ordered.append(available);
    return ordered;
}

void ChatWindow::arrangeSavedFolders() {
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Arrange folders"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* list = new QListWidget;
    layout->addWidget(list, 1);
    const auto append = [this, list](const QString& key) {
        const auto name = key.startsWith(QLatin1String("p:"))
            ? priorityLabels().at(key.mid(2).toInt() - 1) : key.mid(2);
        auto* item = new QListWidgetItem(name, list);
        item->setData(Qt::UserRole, key);
    };
    for (const auto& key : savedFolderKeys()) append(key);

    auto* tools = new QHBoxLayout;
    auto* up = new QPushButton(tr("Move up"));
    auto* down = new QPushButton(tr("Move down"));
    auto* remove = new QPushButton(tr("Remove folder"));
    auto* restore = new QPushButton(tr("Restore default folders"));
    tools->addWidget(up);
    tools->addWidget(down);
    tools->addWidget(remove);
    layout->addLayout(tools);
    layout->addWidget(restore);
    const auto move = [list](int direction) {
        const auto from = list->currentRow();
        const auto to = from + direction;
        if (from < 0 || to < 0 || to >= list->count()) return;
        auto* item = list->takeItem(from);
        list->insertItem(to, item);
        list->setCurrentRow(to);
    };
    connect(up, &QPushButton::clicked, &dialog, [move] { move(-1); });
    connect(down, &QPushButton::clicked, &dialog, [move] { move(1); });
    connect(remove, &QPushButton::clicked, &dialog, [list] {
        if (list->currentRow() >= 0) delete list->takeItem(list->currentRow());
    });
    connect(restore, &QPushButton::clicked, &dialog, [this, list, append] {
        for (int level = priorityLabels().size(); level > 0; --level) {
            const auto key = QStringLiteral("p:") + QString::number(level);
            bool exists = false;
            for (int i = 0; i < list->count(); ++i) exists |= list->item(i)->data(Qt::UserRole).toString() == key;
            if (!exists) append(key);
        }
    });
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.resize(420, 350);
    if (dialog.exec() != QDialog::Accepted || !signedIn_) return;
    savedFolderOrder_.clear();
    for (int i = 0; i < list->count(); ++i) savedFolderOrder_.append(list->item(i)->data(Qt::UserRole).toString());
    hiddenSavedPresets_.clear();
    for (int level = 1; level <= priorityLabels().size(); ++level) {
        const auto key = QStringLiteral("p:") + QString::number(level);
        if (!savedFolderOrder_.contains(key)) hiddenSavedPresets_.append(key);
    }
    importantFolders_.removeIf([this](const QString& name) {
        return !savedFolderOrder_.contains(QStringLiteral("f:") + name);
    });
    messagePriorities_.removeIf([this](QHash<qint64, ImportantMark>::iterator mark) {
        return !mark.value().folder.isEmpty() && !importantFolders_.contains(mark.value().folder);
    });
    saveImportantMarks();
    renderImportantMessages();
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
    if (accepted) blockUser(nickname);
}

void ChatWindow::blockUser(const QString& nickname) {
    if (!signedIn_) return;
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

void ChatWindow::showNames(const QString& title, const QStringList& names) {
    QDialog dialog(this);
    dialog.setWindowTitle(title);
    auto* layout = new QVBoxLayout(&dialog);
    if (names.isEmpty()) {
        layout->addWidget(new QLabel(tr("No names to show.")));
    } else {
        auto* list = new QListWidget;
        list->addItems(names);
        layout->addWidget(list, 1);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.resize(300, 240);
    dialog.exec();
}

void ChatWindow::showTimerOptions(bool wholeChat) {
    const auto key = activeChat_;
    const auto chat = chats_.constFind(key);
    if (chat == chats_.cend() || !connection_.supportsRoomActions()) return;
    QDialog dialog(this);
    dialog.setWindowTitle(wholeChat ? tr("Chat timer") : tr("Timer for next message…"));
    auto* layout = new QFormLayout(&dialog);
    auto* duration = new QComboBox;
    duration->addItem(wholeChat ? tr("Off") : tr("Use chat timer"), wholeChat ? 0 : -1);
    if (!wholeChat) duration->addItem(tr("Off"), 0);
    for (int seconds : {10, 30, 60, 300, 3600, 86400}) {
        duration->addItem(tr("%1 seconds").arg(seconds), seconds);
    }
    duration->addItem(tr("Custom…"), -2);
    layout->addRow(tr("Delete after sending"), duration);
    auto* seconds = new QSpinBox;
    seconds->setRange(1, 86400);
    seconds->setSuffix(tr(" s"));
    layout->addRow(tr("Seconds"), seconds);
    const int current = wholeChat ? chat->sharedTimer : chat->sendTimer;
    const auto preset = duration->findData(current);
    duration->setCurrentIndex(preset >= 0 ? preset : duration->count() - 1);
    seconds->setValue(qMax(1, current));
    const auto toggle = [layout, duration, seconds] { layout->setRowVisible(seconds, duration->currentData().toInt() == -2); };
    connect(duration, &QComboBox::currentIndexChanged, &dialog, toggle);
    toggle();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted || !signedIn_ || !chats_.contains(key)) return;
    auto& target = chats_[key];
    const int selected = duration->currentData().toInt();
    const int value = selected == -2 ? seconds->value() : selected;
    if (!wholeChat) {
        target.sendTimer = value;
        refreshControls();
    } else {
        const auto command = QByteArray(target.room ? "CHAT_TTL ROOM " : "CHAT_TTL USER ") +
            target.name.toLatin1() + ' ' + QByteArray::number(value);
        request(command, {Command::chatTimer, key, QStringLiteral("set"), 0});
    }
}

void ChatWindow::createPoll() {
    const auto key = activeChat_;
    if (!signedIn_ || !chats_.contains(key) || !connection_.supportsRoomActions()) return;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("New poll"));
    auto* layout = new QFormLayout(&dialog);
    auto* question = new QLineEdit;
    question->setMaxLength(200);
    layout->addRow(tr("Question"), question);
    auto* choices = new QPlainTextEdit;
    choices->setPlaceholderText(tr("Enter 2–6 options, one per line."));
    layout->addRow(tr("Options"), choices);
    auto* anonymous = new QCheckBox(tr("Anonymous voting"));
    anonymous->setChecked(true);
    layout->addRow(anonymous);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addRow(buttons);
    auto* hint = new QLabel;
    hint->setWordWrap(true);
    layout->addRow(hint);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        QStringList options;
        for (const auto& line : choices->toPlainText().split(QLatin1Char('\n'))) {
            const auto value = line.simplified();
            if (!value.isEmpty()) options.append(value);
        }
        const auto title = question->text().simplified();
        const auto definition = title + QLatin1Char('|') + options.join(QLatin1Char('|'));
        const QSet<QString> unique(options.cbegin(), options.cend());
        if (title.isEmpty() || title.contains(QLatin1Char('|')) || title.toUtf8().size() > 200 ||
            options.size() < 2 || options.size() > 6 || unique.size() != options.size() ||
            definition.toUtf8().size() > 720 || std::any_of(options.cbegin(), options.cend(), [](const QString& text) {
                return text.contains(QLatin1Char('|')) || text.toUtf8().size() > 100;
            })) {
            hint->setText(tr("Use a question and 2–6 distinct options. Keep each option short and omit vertical bars."));
            return;
        }
        if (signedIn_ && chats_.contains(key)) {
            const auto& chat = chats_[key];
            auto wire = QByteArray(chat.room ? "POLL_CREATE ROOM" : "POLL_CREATE USER");
            if (!anonymous->isChecked()) wire += "_PUBLIC";
            wire += ' ' + chat.name.toLatin1() + ' ' + definition.toUtf8();
            if (request(wire, {Command::pollCreate, key, title, 0})) dialog.accept();
            else hint->setText(tr("Wait for the current request to finish."));
        }
    });
    dialog.resize(380, 260);
    dialog.exec();
}

void ChatWindow::editMessage(qint64 id) {
    const auto* message = findMessage(id);
    if (!message || message->deleted || message->sender != self_ || pending_.command != Command::none) return;
    const auto original = message->body;
    bool accepted = false;
    const auto updated = QInputDialog::getText(this, tr("Edit message"), tr("Message"),
        QLineEdit::Normal, original, &accepted).trimmed();
    if (!accepted || updated.isEmpty() || updated == original) return;
    const auto body = updated.toUtf8();
    const auto wire = "EDIT " + QByteArray::number(id) + ' ' + body;
    if (wire.size() > static_cast<qsizetype>(protocol::maxLineLength) ||
        std::any_of(body.begin(), body.end(), [](unsigned char ch) { return ch < 32 || ch == 127; })) {
        feedback_->setText(tr("This text cannot be sent to the server."));
        return;
    }
    request(wire, {Command::edit, activeChat_, updated, id});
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
    int index = 0;
    for (const auto& reaction : protocol::reactions) {
        const auto label = QString::fromUtf8(reaction.emoji.data(), reaction.emoji.size());
        const QByteArray value(reaction.code.data(), reaction.code.size());
        auto* button = new QPushButton(&dialog);
        const auto& pixmap = reactionPixmap(value);
        if (pixmap.isNull()) {
            button->setText(label);
        } else {
            button->setIcon(QIcon(pixmap));
            button->setIconSize(QSize(24, 24));
        }
        button->setAccessibleName(label);
        button->setToolTip(label);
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
    auto* recipients = new QComboBox;
    recipients->addItem(tr("Choose an existing chat"));
    QStringList targets;
    for (auto chat = chats_.cbegin(); chat != chats_.cend(); ++chat) {
        if (!chat->room || connection_.supportsRoomActions()) targets.append(chat.key());
    }
    targets.sort(Qt::CaseInsensitive);
    for (const auto& target : targets) {
        const auto name = target.mid(1);
        const auto display = displayName(name);
        recipients->addItem(target.startsWith(QLatin1Char('#')) ? QStringLiteral("# ") + name :
            display == name ? name : tr("%1 (@%2)").arg(display, name), target);
    }
    if (!targets.isEmpty()) form->addRow(tr("Existing chat"), recipients);
    connect(recipients, &QComboBox::activated, recipientInput, [recipients, recipientInput](int index) {
        recipientInput->setEnabled(index == 0);
        if (index > 0) recipientInput->setText(recipients->itemData(index).toString().mid(1));
    });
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
    const auto selected = recipients->currentData().toString();
    const auto recipient = selected.isEmpty() ? recipientInput->text().trimmed() : selected.mid(1);
    const bool room = selected.startsWith(QLatin1Char('#'));
    if (!protocol::isValidName(recipient.toUtf8().toStdString())) {
        feedback_->setText(tr("Use 1–24 Latin letters, digits or underscores."));
        return;
    }
    if (room && !chats_.contains(selected)) return;
    const auto target = room ? selected : ensureChat(recipient, false);
    if (attachmentId != 0) {
        selectChat(target);
        attachments_.forwardFile(attachmentId, target);
        return;
    }
    if (!connection_.supportsChatActions() || pending_.command != Command::none) {
        return;
    }
    auto wire = QByteArray(room ? "FORWARD_ROOM " : "FORWARD ") + recipient.toLatin1() + ' ' + QByteArray::number(id);
    if (!attribution->isChecked() && connection_.supportsExtendedChatActions()) {
        wire += " anonymous";
    }
    if (request(wire, {Command::forward, target, {}, id})) {
        selectChat(target);
    }
}

void ChatWindow::stopVoicePlayback() {
    playingVoice_ = 0;
    voicePlayer_->stop();
    voicePlayer_->setSource({});
    delete voiceFile_;
    voiceFile_ = nullptr;
}

void ChatWindow::toggleVoicePlayback(quint64 id) {
    if (!signedIn_ || id == 0) return;
    if (playingVoice_ == id) {
        if (voicePlayer_->playbackState() == QMediaPlayer::PlayingState) voicePlayer_->pause();
        else voicePlayer_->play();
        return;
    }
    stopVoicePlayback();
    QString path = savedAttachments_.value(id);
    if (!QFileInfo(path).isFile()) {
        const auto attachment = attachments_.cachedFile(id);
        if (!attachment) {
            feedback_->setText(tr("This attachment is no longer available."));
            return;
        }
        voiceFile_ = new QTemporaryFile(QDir::temp().filePath(QStringLiteral("termess-playback-XXXXXX.wav")), this);
        if (!voiceFile_->open() || voiceFile_->write(attachment->contents) != attachment->contents.size() ||
            !voiceFile_->flush()) {
            stopVoicePlayback();
            feedback_->setText(tr("Could not open this voice message."));
            return;
        }
        voiceFile_->close();
        path = voiceFile_->fileName();
    }
    playingVoice_ = id;
    voicePlayer_->setSource(QUrl::fromLocalFile(path));
    voicePlayer_->play();
}

void ChatWindow::openMessageLink(const QUrl& link) {
    if ((link.scheme() == QStringLiteral("https") || link.scheme() == QStringLiteral("http")) &&
        link.isValid() && !link.host().isEmpty() && link.userInfo().isEmpty()) {
        QDesktopServices::openUrl(link);
        return;
    }
    if (link.scheme() == QStringLiteral("termess-react")) {
        const auto id = link.path().toLongLong();
        if (id != 0 && connection_.supportsExtendedChatActions() && pending_.command == Command::none &&
            findMessage(id)) chooseReaction(id);
        return;
    }
    if (link.scheme() == QStringLiteral("termess-poll") || link.scheme() == QStringLiteral("termess-voters")) {
        const auto parts = link.path().split(QLatin1Char('/'));
        if (parts.size() != 2 || pending_.command != Command::none) return;
        const auto id = parts.first().toLongLong();
        bool valid = false;
        const auto option = parts.last().toInt(&valid);
        const auto* message = findMessage(id);
        if (valid && message && !message->deleted && option >= 0 && option < message->pollOptions.size()) {
            if (link.scheme() == QStringLiteral("termess-voters") && message->publicPoll) {
                requestedNames_.clear();
                request("POLL_VOTERS " + QByteArray::number(id) + ' ' + QByteArray::number(option),
                    {Command::pollVoters, activeChat_, message->pollOptions.at(option), id});
            } else if (link.scheme() == QStringLiteral("termess-poll")) {
                request("VOTE " + QByteArray::number(id) + ' ' + QByteArray::number(option),
                    {Command::pollVote, activeChat_, {}, id});
            }
        }
        return;
    }
    if (link.scheme() == QStringLiteral("termess-folder")) {
        const QFileInfo file(savedAttachments_.value(link.path().toULongLong()));
        if (file.isFile()) QDesktopServices::openUrl(QUrl::fromLocalFile(file.absolutePath()));
        else feedback_->setText(tr("The saved file is no longer available."));
        return;
    }
    if (link.scheme() == QStringLiteral("termess-voice")) {
        toggleVoicePlayback(link.path().toULongLong());
        return;
    }
    if (link.scheme() == QStringLiteral("termess-media")) {
        const auto id = link.path().toULongLong();
        if (id > 0) previewAttachment(id);
        return;
    }
    if (link.scheme() == QStringLiteral("termess-reply")) {
        const auto id = link.path().toLongLong();
        if (id != 0) jumpToMessage(id);
        return;
    }
    if (link.scheme() != QStringLiteral("termess-author")) {
        saveAttachment(link);
        return;
    }
    const auto name = link.path();
    if (signedIn_ && protocol::isValidName(name.toUtf8().toStdString())) {
        const auto chat = ensureChat(name, false);
        selectChat(chat);
    }
}

QString ChatWindow::replySummary(qint64 id) const {
    const auto chat = chats_.constFind(activeChat_);
    if (chat != chats_.cend()) {
        const auto found = std::find_if(chat->messages.cbegin(), chat->messages.cend(),
            [id](const Message& message) { return message.id == id; });
        if (found != chat->messages.cend() && !found->deleted) {
            const auto text = found->attachmentCaption.isEmpty() ? found->body : found->attachmentCaption;
            return tr("Reply to %1: %2").arg(displayName(found->sender), messagePreview(text));
        }
    }
    return tr("Original message unavailable");
}

void ChatWindow::showPinnedMessages() {
    const auto chat = chats_.constFind(activeChat_);
    if (chat == chats_.cend()) {
        return;
    }
    const auto key = activeChat_;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Pinned messages"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* list = new QListWidget;
    list->setWordWrap(true);
    layout->addWidget(list, 1);
    for (const auto* message : pinnedByDate(*chat)) {
        const auto& text = message->attachmentCaption.isEmpty() ? message->body : message->attachmentCaption;
        auto* item = new QListWidgetItem(message->sender + QStringLiteral(" · ") + messagePreview(text), list);
        item->setData(Qt::UserRole, message->id);
    }
    if (list->count() == 0) return;
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto* jump = buttons->addButton(tr("Go to message"), QDialogButtonBox::AcceptRole);
    auto* unpin = buttons->addButton(tr("Unpin message"), QDialogButtonBox::ActionRole);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(list, &QListWidget::itemActivated, &dialog, &QDialog::accept);
    connect(unpin, &QPushButton::clicked, &dialog, [&dialog] { dialog.done(2); });
    unpin->setEnabled(pending_.command == Command::none);
    jump->setDefault(true);
    list->setCurrentRow(0);
    dialog.resize(430, 340);
    const auto result = dialog.exec();
    if (activeChat_ == key && list->currentItem()) {
        const auto id = list->currentItem()->data(Qt::UserRole).toLongLong();
        if (result == QDialog::Accepted) jumpToMessage(id);
        else if (result == 2) sendMessageAction(id, Command::unpin);
    }
}

QList<const ChatWindow::Message*> ChatWindow::pinnedByDate(const Conversation& chat) const {
    QList<const Message*> pinned;
    for (auto message = chat.messages.crbegin(); message != chat.messages.crend(); ++message) {
        if (message->pinned && !message->deleted) pinned.append(&*message);
    }
    std::stable_sort(pinned.begin(), pinned.end(), [](const Message* a, const Message* b) {
        return a->sentAt > b->sentAt;
    });
    return pinned;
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
