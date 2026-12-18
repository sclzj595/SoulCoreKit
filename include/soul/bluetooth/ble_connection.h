/**
 * @file ble_connection.h
 * @brief BLE 连接门面
 * @details 封装 GATT 连接状态机：
 *          Idle → Connecting → DiscoveringServices → DiscoveringDetails → Ready；
 *          对外头文件不依赖任何 QtBluetooth 类型（PIMPL 隐藏后端）。
 * @author SoulCoreKit Team
 * @date 2026-12-18
 * @version 1.0.0
 * @copyright MIT License
 */
#ifndef SOUL_BLUETOOTH_BLE_CONNECTION_H
#define SOUL_BLUETOOTH_BLE_CONNECTION_H

#include <QList>
#include <QObject>
#include <memory>
#include "soul/bluetooth/bluetooth_global.h"
#include "soul/bluetooth/ble_types.h"

namespace sc {
namespace bluetooth {

class BleService;

class SC_BLUETOOTH_EXPORT BleConnection : public QObject {
    Q_OBJECT
public:
    enum class State {
        Idle,
        Connecting,
        DiscoveringServices,
        DiscoveringDetails,
        EnablingNotify,   ///< 预留：CCCD 使能过渡态
        Ready,
        Disconnected,
        Error
    };

    explicit BleConnection(const BleDeviceInfo& info, QObject* parent = nullptr);
    ~BleConnection() override;

    void connectToDevice();
    void disconnectFromDevice();

    /// @brief 查找已发现的服务（未连接或不存在返回 nullptr）
    BleService* service(const BleUuid& uuid) const;
    QList<BleService*> services() const;
    State state() const;
    BleDeviceInfo deviceInfo() const;
    int mtu() const;

signals:
    void stateChanged(State state);
    void serviceDiscovered(const BleUuid& uuid);
    void ready();
    void errorOccurred(BleError code, const QString& text);

private:
    class Impl;
    BleService* createServiceFromBackend(const BleUuid& uuid, void* backend);
    std::unique_ptr<Impl> d;
};

} // namespace bluetooth
} // namespace sc

#endif // SOUL_BLUETOOTH_BLE_CONNECTION_H
