/**
 * @file bluetooth/bluetooth_client_adapter.h
 * @brief 蓝牙客户端适配器（INetwork 薄壳）
 * @details 将 INetwork 的 connect/send 映射到 soul_bluetooth 的
 *          BleConnection + BleStreamSession；对外头文件不暴露 QtBluetooth 类型。
 *          URL 格式: ble:///<address>/<service>/<writeChar>[/<notifyChar>]
 *          或 ble://AA-BB-CC-DD-EE-FF/<service>/<writeChar>[/<notifyChar>]
 *          （QUrl 不接受未加方括号的冒号 host，MAC 推荐放在 path 中或使用连字符 host）
 *          缺省段回落到 NUS Service/RX/TX。
 * @author SoulCoreKit Team
 * @date 2026-07-20
 * @version 1.1.0
 * @copyright MIT License
 */
#ifndef SOUL_NETWORK_BLUETOOTH_BLUETOOTH_CLIENT_ADAPTER_H
#define SOUL_NETWORK_BLUETOOTH_BLUETOOTH_CLIENT_ADAPTER_H

#include <memory>
#include "soul/network/core/network_adapter_base.h"

namespace sc {
namespace network {

class SC_NETWORK_EXPORT BluetoothClientAdapter : public NetworkAdapterBase {
    Q_OBJECT
public:
    explicit BluetoothClientAdapter(QObject* parent = nullptr);
    ~BluetoothClientAdapter() override;

protected:
    Result<NetworkMessage> doSend(const NetworkMessage& message) override;
    void doSendAsync(const NetworkMessage& message, ResponseCallback callback) override;
    void doConnect(const QUrl& url) override;
    void doDisconnect() override;
    bool doIsConnected() const override;

private:
    class Impl;
    std::unique_ptr<Impl> d;
};

} // namespace network
} // namespace sc

#endif
