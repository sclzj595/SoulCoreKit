/**
 * @file ble_scanner.h
 * @brief BLE 扫描器门面
 * @details LE 过滤、按地址去重、RSSI 更新、扫描超时与错误分类。
 *          对外头文件不依赖任何 QtBluetooth 类型（PIMPL 隐藏后端）。
 * @author SoulCoreKit Team
 * @date 2026-12-18
 * @version 1.0.0
 * @copyright MIT License
 */
#ifndef SOUL_BLUETOOTH_BLE_SCANNER_H
#define SOUL_BLUETOOTH_BLE_SCANNER_H

#include <QList>
#include <QObject>
#include <memory>
#include "soul/bluetooth/bluetooth_global.h"
#include "soul/bluetooth/ble_types.h"

namespace sc {
namespace bluetooth {

class SC_BLUETOOTH_EXPORT BleScanner : public QObject {
    Q_OBJECT
public:
    explicit BleScanner(QObject* parent = nullptr);
    ~BleScanner() override;

    /// @brief 启动 LE 扫描；timeoutMs 后自动停止并发出 finished
    void start(int timeoutMs = 8000);
    void stop();
    bool isScanning() const;

    /// @brief 按服务 UUID 过滤（空列表不过滤）
    void setServiceFilter(const QList<BleUuid>& serviceUuids);
    QList<BleUuid> serviceFilter() const;

signals:
    void deviceFound(const BleDeviceInfo& info);
    void finished();
    void errorOccurred(BleError code, const QString& text);

private:
    class Impl;
    std::unique_ptr<Impl> d;
};

} // namespace bluetooth
} // namespace sc

#endif // SOUL_BLUETOOTH_BLE_SCANNER_H
