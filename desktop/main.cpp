#include "appearance.hpp"
#include "chat_window.hpp"

#include <QApplication>
#include <QLocale>
#include <QSettings>
#include <QTranslator>

#ifdef Q_OS_MACOS
#include "bluetooth_macos.hpp"

#include <string_view>
#endif

int main(int argc, char* argv[]) {
#ifdef Q_OS_MACOS
    if (argc == 4 && std::string_view(argv[2]) == "--bluetooth-control") {
        return runMacBluetooth(argc, argv);
    }
#endif
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("TerMess"));
    app.setApplicationName(QStringLiteral("TerMess"));
    app.setApplicationVersion(QStringLiteral(TERMESS_BUILD_VERSION));

    QSettings settings;
    const auto language = settings.value(QStringLiteral("language"), QStringLiteral("system")).toString();
    QTranslator translator;
    const bool russian = language == QStringLiteral("ru") ||
        (language == QStringLiteral("system") && QLocale::system().language() == QLocale::Russian);
    if (russian && translator.load(QStringLiteral(":/i18n/termess_ru.qm"))) {
        app.installTranslator(&translator);
    }
    applyAppearance(settings.value(QStringLiteral("theme"), QStringLiteral("system")).toString(),
                    settings.value(QStringLiteral("scale"), 100).toInt());
    ChatWindow window;
    window.show();
    return app.exec();
}
