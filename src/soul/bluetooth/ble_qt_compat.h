/**
 * @file ble_qt_compat.h
 * @brief Qt Bluetooth 兼容层（内部头）
 * @details 集中收敛 Qt Bluetooth 版本差异：
 *          - BleUuid ↔ QBluetoothUuid 转换
 *          - 发现/控制器/服务错误 → BleError 分类映射
 *          - 服务状态枚举（Qt 6.2 前后命名差异）
 *          - CCCD 写值（启用/禁用、Notify/Indicate）
 *          - 错误信号连接（Qt5/Qt6 信号名差异）
 *          后续扩 Qt5 只需改这一处；本头文件不出现在对外 include 目录。
 * @author SoulCoreKit Team
 * @date 2026-12-18
 * @version 1.0.0
 * @copyright MIT License
 */
#ifndef SOUL_BLUETOOTH_BLE_QT_COMPAT_H
#define SOUL_BLUETOOTH_BLE_QT_COMPAT_H

#include <QBluetoothAddress>
#include <QBluetoothDeviceDiscoveryAgent>
#include <QBluetoothDeviceInfo>
#include <QBluetoothUuid>
#include <QLowEnergyCharacteristic>
#include <QLowEnergyController>
#include <QLowEnergyDescriptor>
#include <QLowEnergyService>
#include <QObject>
#include <utility>

#include "soul/bluetooth/ble_types.h"

namespace sc {
namespace bluetooth {
namespace qt_compat {

/// @brief BleUuid → QBluetoothUuid（16 位构造为基础 UUID，128 位直接解析）
inline QBluetoothUuid toQtUuid(const BleUuid& uuid) {
    if (!uuid.isValid()) {
        return QBluetoothUuid();
    }
    if (uuid.isShort()) {
        return QBluetoothUuid(uuid.shortValue());
    }
    return QBluetoothUuid(uuid.toString());
}

/// @brief QBluetoothUuid → BleUuid（基础 UUID 由 BleUuid 自动归一化为短 UUID）
inline BleUuid fromQtUuid(const QBluetoothUuid& uuid) {
    if (uuid.isNull()) {
        return BleUuid();
    }
    bool ok = false;
    const quint16 shortValue = uuid.toUInt16(&ok);
    if (ok) {
        return BleUuid(shortValue);
    }
    return BleUuid(uuid.toString(QUuid::WithoutBraces));
}

/// @brief 是否 BLE 设备（排除仅经典蓝牙设备；平台未上报类型时放行）
inline bool isLowEnergyDevice(const QBluetoothDeviceInfo& info) {
    const QBluetoothDeviceInfo::CoreConfigurations configs = info.coreConfigurations();
    if (configs.testFlag(QBluetoothDeviceInfo::LowEnergyCoreConfiguration) ||
        configs.testFlag(QBluetoothDeviceInfo::BaseRateAndLowEnergyCoreConfiguration)) {
        return true;
    }
    return configs == QBluetoothDeviceInfo::UnknownCoreConfiguration;
}

/// @brief 扫描错误 → BleError
inline BleError mapDiscoveryError(QBluetoothDeviceDiscoveryAgent::Error error) {
    switch (error) {
    case QBluetoothDeviceDiscoveryAgent::NoError:
        return BleError::None;
    case QBluetoothDeviceDiscoveryAgent::PoweredOffError:
    case QBluetoothDeviceDiscoveryAgent::InvalidBluetoothAdapterError:
    case QBluetoothDeviceDiscoveryAgent::UnsupportedPlatformError:
    case QBluetoothDeviceDiscoveryAgent::UnsupportedDiscoveryMethod:
        return BleError::BluetoothUnavailable;
    case QBluetoothDeviceDiscoveryAgent::LocationServiceTurnedOffError:
    case QBluetoothDeviceDiscoveryAgent::MissingPermissionsError:
        return BleError::PermissionDenied;
    case QBluetoothDeviceDiscoveryAgent::InputOutputError:
    case QBluetoothDeviceDiscoveryAgent::UnknownError:
        return BleError::Unknown;
    }
    return BleError::Unknown;
}

/// @brief 控制器错误 → BleError
inline BleError mapControllerError(QLowEnergyController::Error error) {
    switch (error) {
    case QLowEnergyController::NoError:
        return BleError::None;
    case QLowEnergyController::UnknownRemoteDeviceError:
        return BleError::DeviceNotFound;
    case QLowEnergyController::InvalidBluetoothAdapterError:
        return BleError::BluetoothUnavailable;
    case QLowEnergyController::NetworkError:
    case QLowEnergyController::ConnectionError:
    case QLowEnergyController::RemoteHostClosedError:
        return BleError::ConnectionFailed;
    case QLowEnergyController::AuthorizationError:
    case QLowEnergyController::MissingPermissionsError:
        return BleError::PermissionDenied;
    case QLowEnergyController::AdvertisingError:
    case QLowEnergyController::UnknownError:
    case QLowEnergyController::RssiReadError:
        return BleError::Unknown;
    }
    return BleError::Unknown;
}

/// @brief GATT 服务错误 → BleError
inline BleError mapServiceError(QLowEnergyService::ServiceError error) {
    switch (error) {
    case QLowEnergyService::NoError:
        return BleError::None;
    case QLowEnergyService::CharacteristicReadError:
    case QLowEnergyService::CharacteristicWriteError:
    case QLowEnergyService::DescriptorReadError:
    case QLowEnergyService::DescriptorWriteError:
    case QLowEnergyService::OperationError:
        return BleError::ProtocolError;
    case QLowEnergyService::UnknownError:
        return BleError::Unknown;
    }
    return BleError::Unknown;
}

/// @brief 服务详情是否已发现完成
inline bool isServiceDiscovered(QLowEnergyService::ServiceState state) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 2, 0)
    return state == QLowEnergyService::RemoteServiceDiscovered;
#else
    return state == QLowEnergyService::ServiceDiscovered;
#endif
}

/// @brief CCCD 使能值（Notify: 0x0100 / Indicate: 0x0200）
inline QByteArray cccdEnableValue(bool indicate) {
    return indicate ? QLowEnergyCharacteristic::CCCDEnableIndication
                    : QLowEnergyCharacteristic::CCCDEnableNotification;
}

/// @brief CCCD 禁用值（0x0000）
inline QByteArray cccdDisableValue() {
    return QLowEnergyCharacteristic::CCCDDisable;
}

/// @brief 连接发现代理错误信号（Qt6: errorOccurred；Qt5: error）
template <typename Func>
inline void connectDiscoveryError(QBluetoothDeviceDiscoveryAgent* agent, QObject* context, Func&& func) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    QObject::connect(agent, &QBluetoothDeviceDiscoveryAgent::errorOccurred,
                     context, std::forward<Func>(func));
#else
    QObject::connect(agent,
                     QOverload<QBluetoothDeviceDiscoveryAgent::Error>::of(
                         &QBluetoothDeviceDiscoveryAgent::error),
                     context, std::forward<Func>(func));
#endif
}

/// @brief 连接控制器错误信号（Qt6: errorOccurred；Qt5: error）
template <typename Func>
inline void connectControllerError(QLowEnergyController* controller, QObject* context, Func&& func) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QObject::connect(controller, &QLowEnergyController::errorOccurred,
                     context, std::forward<Func>(func));
#else
    QObject::connect(controller,
                     QOverload<QLowEnergyController::Error>::of(&QLowEnergyController::error),
                     context, std::forward<Func>(func));
#endif
}

/// @brief 连接 GATT 服务错误信号（Qt6: errorOccurred；Qt5: error）
template <typename Func>
inline void connectServiceError(QLowEnergyService* service, QObject* context, Func&& func) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QObject::connect(service, &QLowEnergyService::errorOccurred,
                     context, std::forward<Func>(func));
#else
    QObject::connect(service,
                     QOverload<QLowEnergyService::ServiceError>::of(&QLowEnergyService::error),
                     context, std::forward<Func>(func));
#endif
}

} // namespace qt_compat
} // namespace bluetooth
} // namespace sc

#endif // SOUL_BLUETOOTH_BLE_QT_COMPAT_H
