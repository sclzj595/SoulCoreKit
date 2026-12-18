# bluetooth.cmake — 蓝牙模块 [v3.1.x]
# Layer: Infrastructure (I04b) — 通信基础设施
# 依赖: core + Qt6::Core (+ Qt6::Bluetooth 可选)
# 职责: sc::bluetooth 独立能力库 (帧编解码 / 流会话 / GATT 门面)
# 约束: 本模块不依赖任何 network 模块; Adapter 薄壳留在 soul_network_protocol

option(SOUL_ENABLE_BLUETOOTH "Enable Qt Bluetooth backend for soul_bluetooth" ON)
if(SOUL_ENABLE_BLUETOOTH)
    find_package(Qt6 COMPONENTS Bluetooth QUIET)
endif()

set(SOUL_BLUETOOTH_SOURCES
    src/soul/bluetooth/ble_types.cpp
    src/soul/bluetooth/ble_frame_codec.cpp
    src/soul/bluetooth/ble_stream_session.cpp
    include/soul/bluetooth/bluetooth_global.h
    include/soul/bluetooth/ble_types.h
    include/soul/bluetooth/ble_gatt_profile.h
    include/soul/bluetooth/ble_frame_codec.h
    include/soul/bluetooth/ble_stream_session.h
)

if(SOUL_ENABLE_BLUETOOTH AND TARGET Qt6::Bluetooth)
    list(APPEND SOUL_BLUETOOTH_SOURCES
        src/soul/bluetooth/ble_qt_compat.h
        src/soul/bluetooth/ble_scanner.cpp
        src/soul/bluetooth/ble_service.cpp
        src/soul/bluetooth/ble_connection.cpp
        include/soul/bluetooth/ble_scanner.h
        include/soul/bluetooth/ble_connection.h
        include/soul/bluetooth/ble_service.h
    )
endif()

add_library(soul_bluetooth STATIC ${SOUL_BLUETOOTH_SOURCES})

target_include_directories(soul_bluetooth PUBLIC
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/include>
)

target_compile_definitions(soul_bluetooth PUBLIC SC_BLUETOOTH_STATIC_LIB)
target_link_libraries(soul_bluetooth PUBLIC soul_core Qt6::Core)

if(SOUL_ENABLE_BLUETOOTH AND TARGET Qt6::Bluetooth)
    target_link_libraries(soul_bluetooth PUBLIC Qt6::Bluetooth)
    target_compile_definitions(soul_bluetooth PUBLIC SOUL_HAS_BLUETOOTH=1)
else()
    message(STATUS "Qt6 Bluetooth not found -> soul_bluetooth Bluetooth backend disabled")
endif()
