/**
 * @file serial/serial_port_adapter.h
 * @brief 串口适配器
 * @details 将 INetwork 映射到 QSerialPort；支持注入 QIODevice（测试用 QBuffer/FakeDevice）。
 *          URL: serial://COM3?baud=115200&dataBits=8&parity=none&stopBits=1&flow=none
 *               或 serial:///dev/ttyUSB0?...；可选 delimiter=<分帧分隔符>，启用半包缓存。
 * @author SoulCoreKit Team
 * @date 2026-07-20
 * @version 2.0.0
 * @copyright MIT License
 */
#ifndef SOUL_NETWORK_SERIAL_SERIAL_PORT_ADAPTER_H
#define SOUL_NETWORK_SERIAL_SERIAL_PORT_ADAPTER_H

#include <memory>
#include "soul/network/core/network_adapter_base.h"

class QIODevice;

namespace sc {
namespace network {

class SC_NETWORK_EXPORT SerialPortAdapter : public NetworkAdapterBase {
    Q_OBJECT
public:
    explicit SerialPortAdapter(QObject* parent = nullptr);
    /// @brief 注入已存在/可打开的 QIODevice（测试或无 QSerialPort 环境的传输）
    explicit SerialPortAdapter(QIODevice* device, QObject* parent = nullptr);
    ~SerialPortAdapter() override;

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
