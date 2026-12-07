#include "appearance.hpp"
#include "protocol.hpp"

#include <QApplication>
#include <QFontDatabase>
#include <QHash>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QStyleFactory>

namespace {

struct Colors {
    QString window;
    QString panel;
    QString surface;
    QString border;
    QString text;
    QString muted;
    QString accent;
    QString actionText;
    QString hover;
    QString selection;
};

}  // namespace

QString reactionFontFamily() {
    static const auto family = [] {
        Q_INIT_RESOURCE(termess_reactions);
        const auto font = QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/TerMessReactions.ttf"));
        return QFontDatabase::applicationFontFamilies(font).value(0);
    }();
    return family;
}

const QPixmap& reactionPixmap(const QByteArray& code) {
    static const auto images = [] {
        Q_INIT_RESOURCE(termess_emoji);
        QHash<QByteArray, QPixmap> result;
        for (const auto& reaction : protocol::reactions) {
            const QByteArray id(reaction.code.data(), reaction.code.size());
            result.insert(id, QPixmap(QStringLiteral(":/reactions/%1.png").arg(QString::fromLatin1(id))));
        }
        return result;
    }();
    static const QPixmap empty;
    const auto image = images.constFind(code);
    return image == images.cend() ? empty : *image;
}

QIcon desktopIcon() {
    QPixmap mark(64, 64);
    mark.fill(Qt::transparent);
    QPainter painter(&mark);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(QStringLiteral("#17654f")));
    painter.drawRoundedRect(QRectF(2, 2, 60, 60), 15, 15);
    painter.setBrush(QColor(QStringLiteral("#d9f9e9")));
    painter.drawRoundedRect(QRectF(15, 17, 34, 8), 3, 3);
    painter.drawRoundedRect(QRectF(28, 22, 8, 24), 3, 3);
    return QIcon(mark);
}

void applyAppearance(const QString& theme, int scale) {
    static const QPalette systemPalette = qApp->palette();
    static const QFont systemFont = qApp->font();
    const bool dark = theme == QStringLiteral("dark") ||
        (theme == QStringLiteral("system") && systemPalette.color(QPalette::Window).lightness() < 128);
    const Colors colors = dark
        ? Colors{"#161d1b", "#1d2824", "#111916", "#3b4e45", "#edf5f0", "#b6c8be",
                 "#8ae3b8", "#0c2e20", "#2c3d34", "#28513f"}
        : Colors{"#f4f7f4", "#e9f1eb", "#ffffff", "#bdcec3", "#1a2e24", "#495e53",
                 "#17654f", "#ffffff", "#e0eae3", "#d0e9da"};
    qApp->setStyle(QStyleFactory::create(QStringLiteral("Fusion")));

    auto palette = systemPalette;
    palette.setColor(QPalette::Window, QColor(colors.window));
    palette.setColor(QPalette::Base, QColor(colors.surface));
    palette.setColor(QPalette::AlternateBase, QColor(colors.panel));
    palette.setColor(QPalette::WindowText, QColor(colors.text));
    palette.setColor(QPalette::Text, QColor(colors.text));
    palette.setColor(QPalette::Button, QColor(colors.surface));
    palette.setColor(QPalette::ButtonText, QColor(colors.text));
    palette.setColor(QPalette::Highlight, QColor(colors.selection));
    palette.setColor(QPalette::HighlightedText, QColor(colors.text));
    palette.setColor(QPalette::PlaceholderText, QColor(colors.muted));
    const QColor disabledText = dark ? QColor("#9baaa1") : QColor("#63726a");
    palette.setColor(QPalette::Disabled, QPalette::Text, disabledText);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, disabledText);
    palette.setColor(QPalette::Disabled, QPalette::WindowText, disabledText);
    qApp->setPalette(palette);

    auto font = systemFont;
    if (font.pointSizeF() > 0) {
        font.setPointSizeF(font.pointSizeF() * scale / 100.0);
    } else {
        font.setPixelSize(qMax(1, font.pixelSize() * scale / 100));
    }
    qApp->setFont(font);

    qApp->setStyleSheet(QStringLiteral(R"(
        QWidget#sidebarPanel { background: %1; }
        QLabel#brand { font-size: %10pt; font-weight: 700; }
        QLabel[heading="true"] { font-size: %11pt; font-weight: 700; }
        QLabel#feedback { color: %2; }
        QMenu, QDialog { background: %1; color: %6; }
        QMenu { border: 1px solid %4; padding: 4px; }
        QMenu::item { padding: 5px 24px; border-radius: 3px; }
        QMenu::item:selected:enabled { background: %5; color: %6; }
        QMenu::separator { height: 1px; background: %4; margin: 4px 8px; }
        QLineEdit, QSpinBox, QTextEdit, QListWidget {
            background: %3; border: 1px solid %4; border-radius: 6px; padding: 6px;
        }
        QListWidget::item { padding: 8px; border-radius: 4px; }
        QListWidget::item:selected { background: %5; color: %6; }
        QPushButton {
            background: %3; border: 1px solid %4; border-radius: 6px; padding: 6px 12px;
        }
        QPushButton:hover:enabled { background: %7; }
        QPushButton[primary="true"]:enabled {
            background: %8; color: %9; font-weight: 600;
        }
        QPushButton[primary="true"]:hover:enabled { background: %8; border-color: %6; }
        QLineEdit:focus, QSpinBox:focus, QTextEdit:focus, QListWidget:focus, QPushButton:focus {
            border: 2px solid %8;
        }
        QPushButton[primary="true"]:focus { border-color: %6; }
        QSplitter::handle { background: %4; width: 3px; }
    )").arg(colors.panel, colors.muted, colors.surface, colors.border, colors.selection,
            colors.text, colors.hover, colors.accent, colors.actionText)
        .arg(25 * scale / 100).arg(13 * scale / 100));
}
