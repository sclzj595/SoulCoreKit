/**
 * @file bluetooth_global.h
 * @brief 蓝牙模块全局导出宏定义
 * @details 定义 SC_BLUETOOTH_EXPORT 宏，用于 DLL 导出/导入控制
 * @author SoulCoreKit Team
 * @date 2026-12-17
 * @version 1.0.0
 * @copyright MIT License
 */
#ifndef SOUL_BLUETOOTH_GLOBAL_H
#define SOUL_BLUETOOTH_GLOBAL_H

#include <QtGlobal>

#if defined(SC_BLUETOOTH_STATIC_LIB)
#  define SC_BLUETOOTH_EXPORT
#elif defined(SC_BLUETOOTH_LIBRARY)
#  define SC_BLUETOOTH_EXPORT Q_DECL_EXPORT
#else
#  define SC_BLUETOOTH_EXPORT Q_DECL_IMPORT
#endif

#endif // SOUL_BLUETOOTH_GLOBAL_H
