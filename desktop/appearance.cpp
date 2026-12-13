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
        ? Colors{"#11141b", "#151920", "#282d37", "#2c343e", "#f0f3f5", "#abb5c0",
                 "#a1e8cc", "#132c25", "#232c34", "#294944"}
        : Colors{"#fbfaf7", "#f0eee8", "#ffffff", "#899a96", "#192b29", "#526662",
                 "#236760", "#ffffff", "#e7eeea", "#dcece7"};
    qApp->setStyle(QStyleFactory::create(QStringLiteral("Fusion")));

    auto palette = systemPalette;
    palette.setColor(QPalette::Window, QColor(colors.window));
    palette.setColor(QPalette::Base, QColor(colors.surface));
    palette.setColor(QPalette::AlternateBase, QColor(colors.panel));
    palette.setColor(QPalette::WindowText, QColor(colors.text));
    palette.setColor(QPalette::Text, QColor(colors.text));
    palette.setColor(QPalette::Button, QColor(colors.surface));
    palette.setColor(QPalette::ButtonText, QColor(colors.text));
    palette.setColor(QPalette::Mid, QColor(colors.border));
    palette.setColor(QPalette::Highlight, QColor(colors.selection));
    palette.setColor(QPalette::HighlightedText, QColor(colors.text));
    palette.setColor(QPalette::PlaceholderText, QColor(colors.muted));
    palette.setColor(QPalette::Link, QColor(colors.accent));
    const QColor disabledText = dark ? QColor("#9baaa1") : QColor("#63726a");
    palette.setColor(QPalette::Disabled, QPalette::Text, disabledText);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, disabledText);
    palette.setColor(QPalette::Disabled, QPalette::WindowText, disabledText);
    qApp->setPalette(palette);

    auto font = systemFont;
    if (font.pointSizeF() > 0) {
        font.setPointSizeF(qMax(11.0, font.pointSizeF()) * scale / 100.0);
    } else {
        font.setPixelSize(qMax(1, font.pixelSize() * scale / 100));
    }
    qApp->setFont(font);

    qApp->setStyleSheet(QStringLiteral(R"(
        QWidget#sidebarPanel { background: %1; }
        QWidget#conversationPanel { background: %12; }
        QWidget#conversationComposer { background: %3; border: 1px solid %4; border-radius: 14px; }
        QWidget#chatHeader { background: %1; border-bottom: 1px solid %4; }
        QWidget#sidebarFooter { border-top: 1px solid %4; }
        QLabel#sidebarTitle, QLabel#chatTitle { font-size: %13pt; font-weight: 700; }
        QLineEdit#chatListSearch { background: %12; border: 1px solid %4; border-radius: 10px; padding: 8px; }
        QPushButton#newChat { background: %5; border-radius: 10px; }
        QPushButton#newChat:hover:enabled { background: %7; }
        QPushButton#ownProfile { text-align: left; }
        QStatusBar { background: %1; color: %2; }
        QStatusBar::item { border: 0; }
        QLineEdit#composer { border: 0; background: transparent; padding: 8px; }
        QLineEdit#composer:focus { border: 0; }
        QPushButton[iconButton="true"] { border-color: transparent; background: transparent; padding: 4px; }
        QPushButton[iconButton="true"]:hover:enabled { background: %7; }
        QPushButton[iconButton="true"]:focus { border: 1px solid transparent; }
        QPushButton[iconButton="true"]::menu-indicator { image: none; }
        QPushButton#sendButton:enabled { background: #a1e8cc; }
        QPushButton#sendButton:disabled { background: %5; }
        QPushButton#sendButton:hover:enabled { background: #c1f3df; }
        QWidget#workspaceToolbar { background: %1; border-bottom: 1px solid %4; }
        QWidget#signInCard { background: %3; border: 1px solid %4; border-radius: 12px; }
        QLabel#emptyChatTitle { color: %6; font-size: %11pt; font-weight: 650; padding: 6px; }
        QListWidget#chatList { background: transparent; border: 0; padding: 2px 0; }
        QTextBrowser#transcript { background: transparent; border: 0; padding: 4px; }
        QPushButton#replyPreview, QPushButton#pinnedPreview {
            text-align: left; background: %5; border-color: %5; border-left: 3px solid %8;
        }
        QPushButton#replyPreview:focus, QPushButton#pinnedPreview:focus { border-color: %8; }
        QLabel#brand { font-size: %10pt; font-weight: 700; }
        QLabel[heading="true"] { font-size: %11pt; font-weight: 700; }
        QLabel#feedback { color: white; background: rgba(31, 40, 50, 230); border-radius: 12px; padding: 9px 16px; }
        QMenu, QDialog { background: %1; color: %6; }
        QMenu { border: 1px solid %4; padding: 4px; }
        QMenu::item { padding: 7px 26px; border-radius: 6px; }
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
            border: 1px solid %8;
        }
        QPushButton[primary="true"]:focus { border-color: %6; }
        QSplitter::handle { background: %4; width: 2px; }
        QTabBar::tab { background: transparent; color: %2; padding: 6px 12px; }
        QTabBar::tab:selected { color: %6; border-bottom: 2px solid %8; }
        QTabBar::tab:focus { background: %5; }
        QListWidget#chatList:focus, QTextBrowser#transcript:focus { border: 0; outline: 0; }
        QScrollBar:vertical { width: 7px; background: transparent; }
        QScrollBar::handle:vertical { background: %4; min-height: 24px; border-radius: 3px; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
    )").arg(colors.panel, colors.muted, colors.surface, colors.border, colors.selection,
            colors.text, colors.hover, colors.accent, colors.actionText)
        .arg(25 * scale / 100).arg(13 * scale / 100).arg(colors.window).arg(16 * scale / 100));
}
