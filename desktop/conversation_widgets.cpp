#include "conversation_widgets.hpp"

#include <QAbstractTextDocumentLayout>
#include <QPainter>
#include <QPaintEvent>
#include <QPainterPath>
#include <QPalette>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextLayout>

QPixmap conversationAvatar(const QString& name, int size, qreal devicePixelRatio) {
    const auto initials = name.startsWith(QLatin1Char('#')) ? QStringLiteral("#") : name.left(2).toUpper();
    QPixmap icon(qRound(size * devicePixelRatio), qRound(size * devicePixelRatio));
    icon.setDevicePixelRatio(devicePixelRatio);
    icon.fill(Qt::transparent);
    QPainter painter(&icon);
    painter.setRenderHint(QPainter::Antialiasing);
    const auto hue = qHash(name.toCaseFolded(), std::size_t{0}) % 360;
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor::fromHsl(static_cast<int>(hue), 85, 76));
    painter.drawEllipse(QRectF(0, 0, size, size));
    auto font = painter.font();
    font.setPixelSize(qMax(10, size / 3));
    font.setBold(true);
    painter.setFont(font);
    painter.setPen(Qt::white);
    painter.drawText(QRect(0, 0, size, size), Qt::AlignCenter, initials);
    return icon;
}

QIcon chatIcon(ChatIcon shape, const QColor& color, qreal devicePixelRatio) {
    constexpr int size = 22;
    QPixmap icon(qRound(size * devicePixelRatio), qRound(size * devicePixelRatio));
    icon.setDevicePixelRatio(devicePixelRatio);
    icon.fill(Qt::transparent);
    QPainter painter(&icon);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(color, 1.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    QPainterPath path;
    switch (shape) {
    case ChatIcon::search:
        painter.drawEllipse(QRectF(3, 3, 11, 11));
        painter.drawLine(QPointF(12.5, 12.5), QPointF(18.5, 18.5));
        break;
    case ChatIcon::calendar:
        painter.drawRoundedRect(QRectF(3.5, 5, 15, 14), 2, 2);
        painter.drawLine(QPointF(7.5, 3), QPointF(7.5, 7));
        painter.drawLine(QPointF(14.5, 3), QPointF(14.5, 7));
        painter.drawLine(QPointF(4, 9.5), QPointF(18, 9.5));
        painter.drawPoint(QPointF(9, 14));
        painter.drawPoint(QPointF(13, 14));
        break;
    case ChatIcon::clip:
        path.moveTo(8, 14.5);
        path.lineTo(14.8, 7.7);
        path.cubicTo(16.7, 5.8, 13.9, 3.2, 12, 5.1);
        path.lineTo(4.6, 12.5);
        path.cubicTo(0.7, 16.4, 6.3, 21.3, 10.1, 17.5);
        path.lineTo(17.2, 10.4);
        path.cubicTo(22.4, 4.7, 16.6, -0.5, 11.6, 4.3);
        painter.drawPath(path);
        break;
    case ChatIcon::microphone:
        painter.drawRoundedRect(QRectF(8, 2.5, 6, 11), 3, 3);
        painter.drawArc(QRectF(5, 4, 12, 13), 180 * 16, 180 * 16);
        painter.drawLine(QPointF(11, 17), QPointF(11, 20));
        break;
    case ChatIcon::send:
        path.moveTo(3, 4);
        path.lineTo(19, 11);
        path.lineTo(3, 18);
        path.lineTo(6, 11);
        path.closeSubpath();
        painter.drawPath(path);
        painter.drawLine(QPointF(6, 11), QPointF(12, 11));
        break;
    case ChatIcon::close:
        painter.drawLine(QPointF(6, 6), QPointF(16, 16));
        painter.drawLine(QPointF(16, 6), QPointF(6, 16));
        break;
    }
    return QIcon(icon);
}

bool ChatListItem::operator<(const QListWidgetItem& other) const {
    const bool pinned = data(pinRole).toBool();
    const auto time = data(activityRole).toLongLong();
    if (pinned != other.data(pinRole).toBool()) return pinned;
    if (time != other.data(activityRole).toLongLong()) return time > other.data(activityRole).toLongLong();
    return QString::localeAwareCompare(data(titleRole).toString(), other.data(titleRole).toString()) < 0;
}

QSize ChatListDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const {
    if (!index.data(ChatListItem::titleRole).isValid()) return QStyledItemDelegate::sizeHint(option, index);
    return QSize(140, qMax(66, option.fontMetrics.height() * 2 + 22));
}

void ChatListDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const {
    if (!index.data(ChatListItem::titleRole).isValid()) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    const auto rect = option.rect.adjusted(0, 1, -3, -1);
    const auto palette = option.palette;
    const bool selected = option.state.testFlag(QStyle::State_Selected);
    if (selected || index.parent().isValid() || option.state.testFlag(QStyle::State_MouseOver)) {
        const auto color = selected ? palette.highlight().color() : palette.alternateBase().color();
        painter->setPen(Qt::NoPen);
        painter->setBrush(color);
        painter->drawRoundedRect(rect, 9, 9);
        if (selected) {
            painter->setBrush(palette.link());
            painter->drawRoundedRect(QRect(rect.left(), rect.top() + 8, 3, rect.height() - 16), 1.5, 1.5);
        }
    }
    if (option.state.testFlag(QStyle::State_HasFocus)) {
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(palette.link().color(), 1, Qt::DashLine));
        painter->drawRoundedRect(rect.adjusted(2, 1, -1, -1), 8, 8);
    }

    constexpr int avatarSize = 38;
    painter->drawPixmap(rect.left() + 10, rect.center().y() - avatarSize / 2,
        conversationAvatar(index.data(ChatListItem::avatarRole).toString(), avatarSize,
                           painter->device()->devicePixelRatioF()));
    const auto font = option.font;
    auto titleFont = font;
    titleFont.setWeight(QFont::DemiBold);
    painter->setFont(titleFont);
    const auto left = rect.left() + avatarSize + 21;
    const auto right = rect.right() - 10;
    const auto lineHeight = option.fontMetrics.height();
    const auto top = rect.center().y() - lineHeight;
    const auto time = index.data(ChatListItem::timeRole).toString();
    const int timeWidth = time.isEmpty() ? 0 : option.fontMetrics.horizontalAdvance(time) + 10;
    const auto title = index.data(ChatListItem::titleRole).toString();
    painter->setPen(palette.text().color());
    painter->drawText(QRect(left, top, qMax(0, right - left - timeWidth), lineHeight), Qt::AlignVCenter,
        QFontMetrics(titleFont).elidedText(title, Qt::ElideRight, qMax(0, right - left - timeWidth)));
    painter->setFont(font);
    painter->setPen(palette.placeholderText().color());
    painter->drawText(QRect(right - timeWidth, top, timeWidth, lineHeight), Qt::AlignRight | Qt::AlignVCenter, time);

    const auto unread = index.data(ChatListItem::unreadRole).toString();
    const int badgeWidth = unread.isEmpty() ? 0 : qMax(lineHeight + 3, option.fontMetrics.horizontalAdvance(unread) + 10);
    const int previewWidth = qMax(0, right - left - (badgeWidth ? badgeWidth + 7 : 0));
    painter->drawText(QRect(left, top + lineHeight, previewWidth, lineHeight), Qt::AlignVCenter,
        option.fontMetrics.elidedText(index.data(ChatListItem::previewRole).toString(), Qt::ElideRight, previewWidth));
    if (badgeWidth) {
        const QRect badge(right - badgeWidth, top + lineHeight, badgeWidth, lineHeight + 2);
        painter->setPen(Qt::NoPen);
        painter->setBrush(palette.highlight());
        painter->drawRoundedRect(badge, badge.height() / 2.0, badge.height() / 2.0);
        painter->setPen(palette.text().color());
        painter->drawText(badge, Qt::AlignCenter, unread);
    }
    painter->restore();
}

void ConversationView::paintEvent(QPaintEvent* event) {
    {
        QPainter painter(viewport());
        painter.setClipRegion(event->region());
        painter.setRenderHint(QPainter::Antialiasing);
        const auto* bars = verticalScrollBar();
        const auto* layout = document()->documentLayout();
        const auto muted = palette().alternateBase().color();
        const auto accent = palette().highlight().color();
        for (auto block = document()->begin(); block.isValid(); block = block.next()) {
            const auto format = block.blockFormat();
            if (!format.boolProperty(bubbleStart)) continue;
            const auto start = layout->blockBoundingRect(block).translated(0, -bars->value());
            if (start.top() > event->rect().bottom()) break;
            auto last = block;
            qreal width = 0;
            for (auto part = block; part.isValid(); part = part.next()) {
                const auto* text = part.layout();
                if (text) {
                    for (int i = 0; i < text->lineCount(); ++i)
                        width = qMax(width, text->lineAt(i).naturalTextWidth());
                }
                last = part;
                if (part.blockFormat().boolProperty(bubbleEnd) || !part.next().isValid() ||
                    part.next().blockFormat().boolProperty(bubbleStart)) break;
            }
            const auto bottom = layout->blockBoundingRect(last).bottom() - bars->value();
            if (bottom < event->rect().top()) continue;
            const bool own = format.boolProperty(outgoing);
            const auto x = own ? viewport()->width() - document()->documentMargin() - format.rightMargin() - width
                               : document()->documentMargin() + format.leftMargin();
            painter.setBrush(own ? accent : muted);
            painter.setPen(Qt::NoPen);
            painter.drawRoundedRect(QRectF(x - 9, start.top() - 4, width + 18, bottom - start.top() + 8), 11, 11);
            const auto name = format.stringProperty(avatar);
            if (!name.isEmpty() && !own) {
                painter.drawPixmap(static_cast<int>(x) - 46, static_cast<int>(bottom) - 25,
                    conversationAvatar(name, 29, devicePixelRatioF()));
            }
        }
    }
    QTextBrowser::paintEvent(event);
}
