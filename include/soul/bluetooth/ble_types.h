/**
 * @file ble_types.h
 * @brief 蓝牙模块公共值类型
 * @details 定义 BleUuid / BleDeviceInfo / BleState / BleError
 *          对外头文件不出现任何 QLowEnergy* 类型
 * @author SoulCoreKit Team
 * @date 2026-12-17
 * @version 1.0.0
 * @copyright MIT License
 */
#ifndef SOUL_BLUETOOTH_BLE_TYPES_H
#define SOUL_BLUETOOTH_BLE_TYPES_H

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include "soul/bluetooth/bluetooth_global.h"

namespace sc {
namespace bluetooth {

/// @brief 蓝牙错误分类
enum class BleError {
    None = 0,
    BluetoothUnavailable,   ///< 本机无蓝牙适配器或蓝牙已关闭
    PermissionDenied,       ///< 系统权限不足
    DeviceNotFound,
    ConnectionFailed,
    DiscoveryFailed,
    ServiceNotFound,
    CharacteristicNotFound,
    NotConnected,
    Timeout,
    InvalidArgument,
    ProtocolError,          ///< 帧校验 / 协议错误
    AlreadyInProgress,
    Cancelled,
    Unknown
};

/// @brief 蓝牙连接状态
enum class BleState {
    Idle,
    Scanning,
    Connecting,
    DiscoveringServices,
    DiscoveringDetails,
    EnablingNotify,
    Ready,
    Disconnected,
    Error
};

/// @brief 16 位 / 128 位 BLE UUID 值类型
///
/// 支持短 UUID（如 "180D" / "0x180D"）与 128 位 UUID（带或不带连字符）。
/// 蓝牙基础 UUID 前缀 0000xxxx-0000-1000-8000-00805F9B34FB 会自动归一化为短 UUID。
class BleUuid {
public:
    BleUuid() = default;
    explicit BleUuid(quint16 shortUuid);
    explicit BleUuid(const QString& uuid);

    bool isValid() const { return m_valid; }
    bool isShort() const { return m_isShort; }
    quint16 shortValue() const { return m_short; }

    /// @brief 规范化字符串：短 UUID 为 4 位小写十六进制；128 位为标准 8-4-4-4-12 小写格式
    QString toString() const;

    bool operator==(const BleUuid& other) const;
    bool operator!=(const BleUuid& other) const { return !(*this == other); }

private:
    bool m_valid = false;
    bool m_isShort = true;
    quint16 m_short = 0;
    QString m_hex;  ///< 128 位时保存 32 位小写十六进制（无连字符）
};

/// @brief 扫描到的 BLE 设备信息
struct BleDeviceInfo {
    QString address;         ///< 设备地址（平台相关，典型为 AA:BB:CC:DD:EE:FF）
    QString name;
    int rssi = 0;
    bool connectable = false;
    QStringList serviceUuids;
};

} // namespace bluetooth
} // namespace sc

#endif // SOUL_BLUETOOTH_BLE_TYPES_H
