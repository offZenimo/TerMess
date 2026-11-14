#include "chat_window.hpp"

#include <QApplication>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("TerMess"));
    app.setApplicationName(QStringLiteral("TerMess"));
    ChatWindow window;
    window.show();
    return app.exec();
}
