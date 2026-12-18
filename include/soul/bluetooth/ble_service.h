/**
 * @file ble_service.h
 * @brief BLE GATT 服务门面
 * @details 封装单服务特征读写与通知订阅（含 CCCD 写 0x2902）。
 *          对外头文件不依赖任何 QtBluetooth 类型（PIMPL 隐藏后端）。
 * @author SoulCoreKit Team
 * @date 2026-12-18
 * @version 1.0.0
 * @copyright MIT License
 */
#ifndef SOUL_BLUETOOTH_BLE_SERVICE_H
#define SOUL_BLUETOOTH_BLE_SERVICE_H

#include <QByteArray>
#include <QObject>
#include <memory>
#include "soul/bluetooth/bluetooth_global.h"
#include "soul/bluetooth/ble_types.h"

namespace sc {
namespace bluetooth {

class BleConnection;

class SC_BLUETOOTH_EXPORT BleService : public QObject {
    Q_OBJECT
public:
    enum class WriteMode { WithResponse, WithoutResponse };

    ~BleService() override;

    BleUuid uuid() const;
    bool isReady() const;
    bool hasCharacteristic(const BleUuid& charUuid) const;

    void write(const BleUuid& charUuid, const QByteArray& value,
               WriteMode mode = WriteMode::WithResponse);
    void read(const BleUuid& charUuid);
    void subscribe(const BleUuid& charUuid, bool indicate = false);
    void unsubscribe(const BleUuid& charUuid);

signals:
    void notification(const BleUuid& charUuid, const QByteArray& value);
    void readFinished(const BleUuid& charUuid, const QByteArray& value);
    void writeFinished(const BleUuid& charUuid, bool ok);
    void subscribeFinished(const BleUuid& charUuid, bool ok);
    void ready();
    void errorOccurred(BleError code, const QString& text);

private:
    class Impl;
    explicit BleService(const BleUuid& serviceUuid, QObject* parent = nullptr);
    void attachBackend(void* backend);

    std::unique_ptr<Impl> d;
    friend class BleConnection;
};

} // namespace bluetooth
} // namespace sc

#endif // SOUL_BLUETOOTH_BLE_SERVICE_H
