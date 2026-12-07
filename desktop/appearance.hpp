#pragma once

#include <QIcon>
#include <QString>

void applyAppearance(const QString& theme, int scale);
QIcon desktopIcon();
QString reactionFontFamily();
const QPixmap& reactionPixmap(const QByteArray& code);
