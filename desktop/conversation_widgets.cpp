#include "conversation_widgets.hpp"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QPainter>
#include <QPaintEvent>
#include <QPainterPath>
#include <QPalette>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextLayout>

QPixmap conversationAvatar(const QString& name, int size, qreal devicePixelRatio, const QPixmap& photo) {
    const auto words = name.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const auto initials = name.startsWith(QLatin1Char('#')) ? QStringLiteral("#") :
        (words.size() > 1 ? words.first().left(1) + words.last().left(1) : name.left(2)).toUpper();
    QPixmap icon(qRound(size * devicePixelRatio), qRound(size * devicePixelRatio));
    icon.setDevicePixelRatio(devicePixelRatio);
    icon.fill(Qt::transparent);
    QPainter painter(&icon);
    painter.setRenderHint(QPainter::Antialiasing);
    if (!photo.isNull()) {
        QPainterPath circle;
        circle.addEllipse(QRectF(0, 0, size, size));
        painter.setClipPath(circle);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        const auto side = qMin(photo.width(), photo.height());
        painter.drawPixmap(QRectF(0, 0, size, size), photo,
            QRectF((photo.width() - side) / 2.0, (photo.height() - side) / 2.0, side, side));
        return icon;
    }
    const auto hue = qHash(name.toCaseFolded(), std::size_t{0}) % 360;
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor::fromHsl(static_cast<int>(hue), 75, 92));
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
    case ChatIcon::plus:
        painter.drawLine(QPointF(5, 11), QPointF(17, 11));
        painter.drawLine(QPointF(11, 5), QPointF(11, 17));
        break;
    case ChatIcon::settings:
        for (int tooth = 0; tooth < 8; ++tooth) {
            painter.save();
            painter.translate(11, 11);
            painter.rotate(tooth * 45);
            painter.drawLine(QPointF(0, -6.5), QPointF(0, -9));
            painter.restore();
        }
        painter.drawEllipse(QRectF(4.5, 4.5, 13, 13));
        painter.drawEllipse(QRectF(8.5, 8.5, 5, 5));
        break;
    case ChatIcon::more:
        painter.setBrush(color);
        painter.setPen(Qt::NoPen);
        for (const int x : {5, 11, 17}) painter.drawEllipse(QPointF(x, 11), 1.65, 1.65);
        break;
    case ChatIcon::folders:
        path.moveTo(3, 5);
        path.lineTo(9, 5);
        path.lineTo(11, 8);
        path.lineTo(19, 8);
        path.lineTo(19, 17);
        path.lineTo(3, 17);
        path.closeSubpath();
        painter.drawPath(path);
        break;
    case ChatIcon::pinList:
        painter.drawLine(QPointF(5, 3), QPointF(12, 3));
        painter.drawLine(QPointF(6, 3), QPointF(6, 8));
        painter.drawLine(QPointF(11, 3), QPointF(11, 8));
        painter.drawLine(QPointF(4, 9), QPointF(13, 9));
        painter.drawLine(QPointF(8.5, 9), QPointF(8.5, 18));
        for (const int y : {11, 15, 19}) painter.drawLine(QPointF(14, y), QPointF(20, y));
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
    return QSize(140, qMax(76, option.fontMetrics.height() * 2 + 26));
}

void ChatListDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const {
    if (!index.data(ChatListItem::titleRole).isValid()) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    const auto rect = option.rect.adjusted(3, 1, -4, -1);
    const auto palette = option.palette;
    const bool selected = option.state.testFlag(QStyle::State_Selected);
    if (selected || option.state.testFlag(QStyle::State_MouseOver)) {
        const auto color = selected ? palette.highlight().color() : palette.alternateBase().color();
        painter->setPen(Qt::NoPen);
        painter->setBrush(color);
        painter->drawRoundedRect(rect, 9, 9);
        if (selected) {
            painter->setBrush(palette.link());
            painter->drawRoundedRect(QRect(rect.left(), rect.top() + 8, 3, rect.height() - 16), 1.5, 1.5);
        }
    }
    if (option.state.testFlag(QStyle::State_HasFocus) && option.state.testFlag(QStyle::State_KeyboardFocusChange)) {
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(palette.link().color(), 1, Qt::DashLine));
        painter->drawRoundedRect(rect.adjusted(2, 1, -1, -1), 8, 8);
    }

    painter->setPen(QPen(palette.mid().color(), 1));
    if (!selected) painter->drawLine(rect.left() + 16, rect.bottom(), rect.right() - 12, rect.bottom());

    constexpr int avatarSize = 48;
    painter->drawPixmap(rect.left() + 10, rect.center().y() - avatarSize / 2,
        conversationAvatar(index.data(ChatListItem::avatarRole).toString(), avatarSize,
                           painter->device()->devicePixelRatioF(), index.data(ChatListItem::pictureRole).value<QPixmap>()));
    auto font = option.font;
    if (font.pointSizeF() > 1) font.setPointSizeF(font.pointSizeF() - 1);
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
        painter->setBrush(QColor(QStringLiteral("#9ae8cc")));
        painter->drawRoundedRect(badge, badge.height() / 2.0, badge.height() / 2.0);
        painter->setPen(QColor(QStringLiteral("#133129")));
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
        const auto muted = qApp->palette().base().color();
        const auto accent = palette().highlight().color();
        for (auto block = document()->begin(); block.isValid(); block = block.next()) {
            const auto format = block.blockFormat();
            const auto start = layout->blockBoundingRect(block).translated(0, -bars->value());
            if (start.top() > event->rect().bottom() + 8) break;
            if (format.boolProperty(dateDivider) && block.layout()->lineCount() > 0) {
                const auto line = block.layout()->lineAt(0);
                const qreal half = line.naturalTextWidth() / 2.0 + 13;
                const qreal center = viewport()->width() / 2.0;
                const qreal y = start.center().y();
                painter.setPen(palette().mid().color());
                painter.drawLine(QPointF(center * .35, y), QPointF(center - half - 12, y));
                painter.drawLine(QPointF(center + half + 12, y), QPointF(center * 1.65, y));
                painter.setPen(Qt::NoPen);
                painter.setBrush(muted);
                painter.drawRoundedRect(QRectF(center - half, start.top() - 3, 2 * half, start.height() + 6), 11, 11);
            }
            if (format.boolProperty(reactionChip) && block.layout()->lineCount() > 0) {
                const auto line = block.layout()->lineAt(0);
                const qreal left = document()->documentMargin() + line.x() + line.naturalTextRect().left() - line.position().x();
                painter.setPen(Qt::NoPen);
                painter.setBrush(muted);
                painter.drawRoundedRect(QRectF(left - 4, start.top(), line.naturalTextWidth() + 8, start.height()), 8, 8);
            }
            if (!format.boolProperty(bubbleStart)) continue;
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
            const QRectF bubble(x - 12, start.top() - 7, width + 24, bottom - start.top() + 14);
            painter.drawRoundedRect(bubble, 13, 13);
            if (!own && !format.stringProperty(avatar).isEmpty()) {
                QPainterPath tail;
                tail.moveTo(bubble.left() - 5, bubble.bottom());
                tail.quadTo(bubble.left() + 2, bubble.bottom() - 3, bubble.left() + 1, bubble.bottom() - 12);
                tail.lineTo(bubble.left() + 13, bubble.bottom() - 2);
                tail.closeSubpath();
                painter.drawPath(tail);
            }
            for (auto part = block; part.isValid(); part = part.next()) {
                const auto partFormat = part.blockFormat();
                if (part != block && partFormat.boolProperty(bubbleStart)) break;
                if (partFormat.boolProperty(replyCard)) {
                    const auto quote = layout->blockBoundingRect(part).translated(0, -bars->value());
                    const QRectF box(bubble.left() + 5, quote.top() - 3, bubble.width() - 10, quote.height() + 6);
                    painter.setBrush(qApp->palette().alternateBase());
                    painter.drawRoundedRect(box, 6, 6);
                    painter.setBrush(palette().link());
                    painter.drawRoundedRect(QRectF(box.left() + 2, box.top() + 3, 3, box.height() - 6), 1.5, 1.5);
                }
                if (part == last) break;
            }
            const auto name = format.stringProperty(avatar);
            if (!name.isEmpty() && !own) {
                painter.drawPixmap(static_cast<int>(x) - 56, static_cast<int>(bottom) - 29,
                    conversationAvatar(name, 36, devicePixelRatioF(), format.property(picture).value<QPixmap>()));
            }
        }
    }
    QTextBrowser::paintEvent(event);
}

ActionToast::ActionToast(QWidget* parent) : QLabel(parent) {
    setObjectName(QStringLiteral("feedback"));
    setTextFormat(Qt::PlainText);
    setAlignment(Qt::AlignCenter);
    setWordWrap(true);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    expiry_.setSingleShot(true);
    connect(&expiry_, &QTimer::timeout, this, &ActionToast::hide);
    hide();
}

void ActionToast::setText(const QString& text) {
    if (text.isEmpty()) {
        clear();
        return;
    }
    QLabel::setText(text);
    reposition();
    raise();
    show();
    expiry_.start(3800);
}

void ActionToast::clear() {
    expiry_.stop();
    QLabel::clear();
    hide();
}

void ActionToast::reposition() {
    setMaximumWidth(qMax(80, parentWidget()->width() - 38));
    adjustSize();
    move((parentWidget()->width() - width()) / 2, qMax(0, parentWidget()->height() - height() - 86));
}
