#include "bluetooth_macos.hpp"

#include "bluetooth_conversation.hpp"
#include "bluetooth_nearby.hpp"

#include <QBluetoothAddress>
#include <QBluetoothDeviceDiscoveryAgent>
#include <QBluetoothLocalDevice>
#include <QBluetoothPermission>
#include <QBluetoothServer>
#include <QBluetoothSocket>
#include <QCoreApplication>
#include <QSet>
#include <QSocketNotifier>
#include <QTimer>

#include <unistd.h>

#include <functional>
#include <optional>

namespace {

using bluetooth::Result;
using Service = QBluetoothServiceInfo;
using Socket = QBluetoothSocket;
using Conversation = bluetooth::Conversation<std::function<bool(const std::string&)>>;

void fail(const QString& message) {
    std::cerr << message.toUtf8().constData() << std::endl;
    QCoreApplication::exit(1);
}

class MacBluetooth final : public QObject {
public:
    MacBluetooth(std::string name, QString target) : name_(std::move(name)), target_(std::move(target)) {}

    void start() {
        QBluetoothLocalDevice radio;
        if (!radio.isValid() || radio.hostMode() == QBluetoothLocalDevice::HostPoweredOff) {
            fail(QStringLiteral("Bluetooth is unavailable. Turn on Bluetooth in System Settings."));
        } else if (target_ == QStringLiteral("address")) {
            const auto address = radio.address();
            if (!address.isNull()) std::cout << address.toString().toStdString() << std::endl;
            QCoreApplication::exit(address.isNull() ? 1 : 0);
        } else if (target_ == QStringLiteral("scan")) {
            scan();
        } else if (target_ == QStringLiteral("visible") || target_ == QStringLiteral("listen")) {
            listen(target_ == QStringLiteral("visible"));
        } else {
            const QBluetoothAddress address(target_);
            if (address.isNull()) {
                fail(QStringLiteral("Use a Bluetooth address in AA:BB:CC:DD:EE:FF format."));
                return;
            }
            auto* socket = new Socket(Service::RfcommProtocol, this);
            connect(socket, &Socket::connected, this, [this, socket] { chat(socket, false); });
            connect(socket, &Socket::errorOccurred, this, [socket] { fail(socket->errorString()); });
            socket->connectToService(address, bluetooth::channel);
        }
    }

    ~MacBluetooth() override {
        if (service_.isRegistered()) {
            service_.unregisterService();
        }
    }

private:
    void listen(bool visible) {
        const auto channel = visible ? nearby::presenceChannel : bluetooth::channel;
        if (!server_.listen(QBluetoothAddress(), channel)) {
            fail(QStringLiteral("Could not listen on Bluetooth channel %1 (%2).").arg(channel).arg(server_.error()));
            return;
        }
        const auto uuid = QBluetoothUuid(QUuid(visible
            ? QStringLiteral("{a63cf360-9c4a-4fdc-b782-6da566b87aa1}")
            : QStringLiteral("{a63cf360-9c4a-4fdc-b782-6da566b87aa2}")));
        const auto name = visible ? QStringLiteral("TerMess Nearby") : QStringLiteral("TerMess Chat");
        service_.setServiceName(name);
        service_.setServiceUuid(uuid);
        Service::Sequence classes;
        classes << QVariant::fromValue(uuid)
                << QVariant::fromValue(QBluetoothUuid(QBluetoothUuid::ServiceClassUuid::SerialPort));
        service_.setAttribute(Service::ServiceClassIds, classes);
        Service::Sequence l2cap;
        l2cap << QVariant::fromValue(QBluetoothUuid(QBluetoothUuid::ProtocolUuid::L2cap));
        Service::Sequence rfcomm;
        rfcomm << QVariant::fromValue(QBluetoothUuid(QBluetoothUuid::ProtocolUuid::Rfcomm))
               << QVariant::fromValue(static_cast<quint8>(channel));
        Service::Sequence protocols;
        protocols << QVariant::fromValue(l2cap) << QVariant::fromValue(rfcomm);
        service_.setAttribute(Service::ProtocolDescriptorList, protocols);
        connect(&server_, &QBluetoothServer::newConnection, this, [this, visible] {
            auto* socket = server_.nextPendingConnection();
            if (!socket) {
                return;
            }
            socket->setParent(this);
            if (visible) {
                connect(socket, &Socket::disconnected, socket, &QObject::deleteLater);
                QTimer::singleShot(2000, socket, &QObject::deleteLater);
                socket->write(QByteArray(nearby::signature.data(), nearby::signature.size()) +
                              QByteArray::fromStdString(name_) + '\n');
                socket->disconnectFromService();
            } else if (!conversation_) {
                std::cout << "REQUEST " << socket->peerAddress().toString().toStdString() << std::endl;
                chat(socket, true);
                service_.unregisterService();
                server_.close();
            } else {
                socket->abort();
                socket->deleteLater();
            }
        });
        if (!service_.registerService()) {
            fail(QStringLiteral("Bluetooth could not publish channel %1.").arg(channel));
            return;
        }
        if (visible) {
            std::cout << "Visible as " << name_ << std::endl;
        } else {
            std::cout << "LISTENING" << std::endl;
        }
    }

    void chat(Socket* socket, bool host) {
        if (conversation_) {
            return;
        }
        conversation_.emplace(name_, host, [socket](const std::string& line) {
            const auto frame = QByteArray::fromStdString(line) + '\n';
            return socket->write(frame) == frame.size();
        }, true);
        auto* input = new QSocketNotifier(STDIN_FILENO, QSocketNotifier::Read, this);
        connect(input, &QSocketNotifier::activated, this, [this] {
            char bytes[1024];
            const auto count = ::read(STDIN_FILENO, bytes, sizeof(bytes));
            if (count < 1) {
                QCoreApplication::exit(0);
                return;
            }
            for (ssize_t i = 0; i < count; ++i) {
                const auto c = static_cast<unsigned char>(bytes[i]);
                if (c == '\n') {
                    const auto result = conversation_->input(input_);
                    input_.clear();
                    if (result != Result::running) {
                        QCoreApplication::exit(result == Result::closed ? 0 : 1);
                        return;
                    }
                } else if (input_.size() == bluetooth::messageLimit + 5 || c < 32 || c == 127) {
                    fail(QStringLiteral("Invalid Bluetooth command."));
                    return;
                } else {
                    input_.push_back(static_cast<char>(c));
                }
            }
        });
        const auto receive = [this, socket] {
            while (socket->bytesAvailable() > 0) {
                const auto bytes = socket->read(1024);
                if (bytes.isEmpty()) {
                    break;
                }
                if (conversation_->receive({bytes.constData(), static_cast<std::size_t>(bytes.size())}) != Result::running) {
                    fail(QStringLiteral("The peer sent an invalid Bluetooth message."));
                    return;
                }
            }
        };
        connect(socket, &Socket::readyRead, this, receive);
        connect(socket, &Socket::readChannelFinished, this, [] { QCoreApplication::exit(0); });
        receive();
    }

    void scan() {
        connect(&discovery_, &QBluetoothDeviceDiscoveryAgent::deviceDiscovered, this,
            [this](const QBluetoothDeviceInfo& device) {
                if (!device.address().isNull()) {
                    candidates_.insert(device.address());
                }
            });
        connect(&discovery_, &QBluetoothDeviceDiscoveryAgent::finished, this, [this] { probe(); });
        connect(&discovery_, &QBluetoothDeviceDiscoveryAgent::errorOccurred, this, [this] {
            fail(discovery_.errorString());
        });
        discovery_.start(QBluetoothDeviceDiscoveryAgent::ClassicMethod);
    }

    void probe() {
        if (candidates_.isEmpty()) {
            QCoreApplication::exit(0);
            return;
        }
        const auto address = *candidates_.cbegin();
        candidates_.remove(address);
        auto* socket = new Socket(Service::RfcommProtocol, this);
        auto* timer = new QTimer(socket);
        const auto complete = [this, socket, timer] {
            timer->stop();
            socket->disconnect(this);
            socket->deleteLater();
            QTimer::singleShot(0, this, [this] { probe(); });
        };
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, this, complete);
        connect(socket, &Socket::errorOccurred, this, [complete] { complete(); });
        connect(socket, &Socket::readyRead, this, [socket, address, complete, frame = QByteArray{}]() mutable {
            const auto signature = QByteArray(nearby::signature.data(), nearby::signature.size());
            const auto maxSize = signature.size() + static_cast<qsizetype>(protocol::maxNameLength) + 1;
            frame += socket->read(maxSize + 1);
            if (frame.size() > maxSize || socket->bytesAvailable() > 0) {
                complete();
                return;
            }
            if (frame.endsWith('\n')) {
                const auto nickname = frame.mid(signature.size(), frame.size() - signature.size() - 1).toStdString();
                if (frame.startsWith(signature) && protocol::isValidName(nickname)) {
                    std::cout << nickname << "  " << address.toString().toStdString() << std::endl;
                }
                complete();
            }
        });
        timer->start(3000);
        socket->connectToService(address, nearby::presenceChannel);
    }

    std::string name_;
    QString target_;
    QBluetoothServer server_{Service::RfcommProtocol};
    Service service_;
    QBluetoothDeviceDiscoveryAgent discovery_;
    QSet<QBluetoothAddress> candidates_;
    std::optional<Conversation> conversation_;
    std::string input_;
};

}  // namespace

int runMacBluetooth(int argc, char** argv) {
    // Classic Bluetooth uses the Core Foundation run loop in this console helper.
    qputenv("QT_EVENT_DISPATCHER_CORE_FOUNDATION", "1");
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() != 4 || !protocol::isValidName(args.at(1).toStdString())) {
        return 1;
    }
    MacBluetooth bluetooth(args.at(1).toStdString(), args.at(3));
    const auto begin = [&app, &bluetooth] {
        const QBluetoothPermission permission;
        if (app.checkPermission(permission) == Qt::PermissionStatus::Undetermined) {
            app.requestPermission(permission, &bluetooth, [&bluetooth](const QPermission& result) {
                if (result.status() == Qt::PermissionStatus::Granted) {
                    bluetooth.start();
                } else {
                    fail(QStringLiteral("Allow TerMess to use Bluetooth in System Settings."));
                }
            });
        } else if (app.checkPermission(permission) == Qt::PermissionStatus::Granted) {
            bluetooth.start();
        } else {
            fail(QStringLiteral("Allow TerMess to use Bluetooth in System Settings."));
        }
    };
    QTimer::singleShot(0, &bluetooth, begin);
    return app.exec();
}
