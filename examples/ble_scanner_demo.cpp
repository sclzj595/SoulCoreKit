/**
 * @file ble_scanner_demo.cpp
 * @brief soul_bluetooth BLE 扫描 / GATT 门面示例
 * @details 用法:
 *          ble_scanner_demo [--timeout <ms>] [--connect <address>] [--send <text>]
 *          默认扫描 8000ms 打印发现的 LE 设备；
 *          --connect 指定地址时在扫描结束后连接，并尝试 NUS 服务（订阅 TX / 写 RX）。
 * @author SoulCoreKit Team
 * @date 2026-12-18
 * @version 1.0.0
 * @copyright MIT License
 */
#include <QCoreApplication>
#include <QTextStream>
#include <QTimer>
#include <memory>
#include "soul/bluetooth/ble_types.h"

#ifdef SOUL_HAS_BLUETOOTH
#include "soul/bluetooth/ble_connection.h"
#include "soul/bluetooth/ble_gatt_profile.h"
#include "soul/bluetooth/ble_scanner.h"
#include "soul/bluetooth/ble_service.h"
#endif

using namespace sc::bluetooth;

namespace {

struct Options {
    int timeoutMs = 8000;
    QString connectAddress;
    QByteArray sendText = QByteArrayLiteral("hello");  ///< 默认 ≤20B，兼容未协商 MTU 的 23
};

Options parseOptions(const QStringList& args) {
    Options options;
    for (int i = 0; i < args.size(); ++i) {
        if (args.at(i) == QStringLiteral("--timeout") && i + 1 < args.size()) {
            bool ok = false;
            const int value = args.at(++i).toInt(&ok);
            if (ok && value > 0) {
                options.timeoutMs = value;
            }
        } else if (args.at(i) == QStringLiteral("--connect") && i + 1 < args.size()) {
            options.connectAddress = args.at(++i);
        } else if (args.at(i) == QStringLiteral("--send") && i + 1 < args.size()) {
            options.sendText = args.at(++i).toUtf8();
        }
    }
    return options;
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    const Options options = parseOptions(app.arguments());

#ifndef SOUL_HAS_BLUETOOTH
    Q_UNUSED(options);
    out << "soul_bluetooth: Qt Bluetooth backend disabled (SOUL_ENABLE_BLUETOOTH=OFF)" << Qt::endl;
    return 0;
#else
    BleScanner scanner;
    QObject::connect(&scanner, &BleScanner::deviceFound, &app,
                     [&out](const BleDeviceInfo& info) {
                         out << "FOUND " << info.address << "  " << info.name
                             << "  RSSI=" << info.rssi;
                         if (!info.serviceUuids.isEmpty()) {
                             out << "  services=[" << info.serviceUuids.join(QStringLiteral(",")) << "]";
                         }
                         out << Qt::endl;
                     });
    QObject::connect(&scanner, &BleScanner::errorOccurred, &app,
                     [&out](BleError code, const QString& text) {
                         out << "SCAN_ERROR code=" << static_cast<int>(code)
                             << " " << text << Qt::endl;
                     });

    QObject::connect(&scanner, &BleScanner::finished, &app, [&]() {
        out << "SCAN_FINISHED" << Qt::endl;
        if (options.connectAddress.isEmpty()) {
            app.quit();
            return;
        }

        BleDeviceInfo target;
        target.address = options.connectAddress;
        target.connectable = true;
        auto* connection = new BleConnection(target, &app);
        QObject::connect(connection, &BleConnection::stateChanged, &app,
                         [&out](BleConnection::State state) {
                             out << "CONN_STATE " << static_cast<int>(state) << Qt::endl;
                         });
        QObject::connect(connection, &BleConnection::errorOccurred, &app,
                         [&out](BleError code, const QString& text) {
                             out << "CONN_ERROR code=" << static_cast<int>(code)
                                 << " " << text << Qt::endl;
                             QCoreApplication::quit();
                         });
        QObject::connect(connection, &BleConnection::ready, &app, [&, connection]() {
            const BleUuid nusService(QString::fromLatin1(profile::kNusServiceUuid));
            const BleUuid nusRx(QString::fromLatin1(profile::kNusRxCharacteristicUuid));
            const BleUuid nusTx(QString::fromLatin1(profile::kNusTxCharacteristicUuid));
            BleService* service = connection->service(nusService);
            if (!service) {
                out << "NUS service not found on device" << Qt::endl;
                QCoreApplication::quit();
                return;
            }
            QObject::connect(service, &BleService::notification, &app,
                             [&out](const BleUuid& uuid, const QByteArray& value) {
                                 out << "NOTIFY " << uuid.toString() << " "
                                     << value.size() << "B hex=" << value.toHex()
                                     << " text=" << QString::fromUtf8(value) << Qt::endl;
                             });
            QObject::connect(service, &BleService::errorOccurred, &app,
                             [&out](BleError code, const QString& text) {
                                 out << "SERVICE_ERROR code=" << static_cast<int>(code)
                                     << " " << text << Qt::endl;
                             });
            QObject::connect(service, &BleService::writeFinished, &app,
                             [&out](const BleUuid& uuid, bool ok) {
                                 out << "WRITE_FINISHED " << uuid.toString()
                                     << " ok=" << ok << Qt::endl;
                             });
            QObject::connect(service, &BleService::subscribeFinished, &app,
                             [&out, service, nusRx, &options, connection](const BleUuid&, bool ok) {
                                 out << "SUBSCRIBE " << (ok ? "ok" : "failed") << Qt::endl;
                                 if (!ok) {
                                     return;
                                 }
                                 const int mtu = qMax(23, connection->mtu());
                                 const int maxWrite = qMax(1, mtu - 3);
                                 const QByteArray payload = options.sendText;
                                 out << "WRITE " << payload.size()
                                     << "B in chunks of " << maxWrite << "B" << Qt::endl;

                                 auto* writeTimer = new QTimer(service);
                                 auto offset = std::make_shared<int>(0);
                                 QObject::connect(writeTimer, &QTimer::timeout, service,
                                                  [&out, service, nusRx, payload, maxWrite, offset, writeTimer]() {
                                                      if (*offset >= payload.size()) {
                                                          writeTimer->stop();
                                                          writeTimer->deleteLater();
                                                          return;
                                                      }
                                                      const QByteArray chunk =
                                                          payload.mid(*offset, maxWrite);
                                                      *offset += chunk.size();
                                                      out << "WRITE_CHUNK " << chunk.size()
                                                          << "B total=" << *offset << "/"
                                                          << payload.size() << Qt::endl;
                                                      service->write(
                                                          nusRx, chunk,
                                                          BleService::WriteMode::WithoutResponse);
                                                  });
                                 writeTimer->start(20);
                             });
            out << "CONNECTED " << connection->deviceInfo().address
                << " MTU=" << connection->mtu()
                << " ATT_PAYLOAD=" << qMax(1, connection->mtu() - 3) << Qt::endl;
            out << "SUBSCRIBING NUS TX..." << Qt::endl;
            service->subscribe(nusTx, false);
        });
        connection->connectToDevice();

        QTimer::singleShot(10000, &app, []() {
            QCoreApplication::quit();
        });
    });

    out << "SCANNING for " << options.timeoutMs << "ms..." << Qt::endl;
    scanner.start(options.timeoutMs);
    QTimer::singleShot(options.timeoutMs + 5000, &app, []() {
        QCoreApplication::quit();
    });
    return app.exec();
#endif
}
