/**
 * @file ble_gatt_profile.h
 * @brief BLE GATT Profile 常量定义
 * @details Nordic UART Service (NUS) UUID、CCCD 及帧类型常量
 * @author SoulCoreKit Team
 * @date 2026-12-17
 * @version 1.0.0
 * @copyright MIT License
 */
#ifndef SOUL_BLUETOOTH_BLE_GATT_PROFILE_H
#define SOUL_BLUETOOTH_BLE_GATT_PROFILE_H

#include <QtGlobal>

namespace sc {
namespace bluetooth {
namespace profile {

/// @brief NUS (Nordic UART Service) 相关 UUID
inline constexpr const char* kNusServiceUuid = "6E400001-B5A3-F393-E0A9-E50E24DCCA9E";
inline constexpr const char* kNusRxCharacteristicUuid = "6E400002-B5A3-F393-E0A9-E50E24DCCA9E";  ///< 写特征
inline constexpr const char* kNusTxCharacteristicUuid = "6E400003-B5A3-F393-E0A9-E50E24DCCA9E";  ///< Notify 特征

/// @brief CCCD (Client Characteristic Configuration Descriptor) UUID
inline constexpr quint16 kCccdUuid = 0x2902;

} // namespace profile
} // namespace bluetooth
} // namespace sc

#endif // SOUL_BLUETOOTH_BLE_GATT_PROFILE_H
