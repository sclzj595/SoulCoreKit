# M6 验收清单 — soul_bluetooth 蓝牙框架 + SerialPortAdapter (v3.1.0)

> 依据 `docs/specs/soul-bluetooth/spec.md` 里程碑出口条件逐项核对。
> 验收基线: MinGW (build_apps) + MSVC Release (build_msvc_ninja) 双工具链。
> 验收日期: 2026-12-21

## 里程碑验收

| 里程碑 | 交付物 | 出口条件 | 验证结果 | 状态 |
|---|---|---|---|---|
| M1 | `soul_bluetooth` target 骨架 + `ble_types` + `ble_gatt_profile` + `BleFrameCodec` + 单测 + CMake/架构清单/聚合库/install 接入 | 边界用例全绿、架构检查通过 | 16 用例全绿; `all layer dependencies verified OK`; 双开关 (ON/OFF) 构建均绿 | ✅ |
| M2 | `BleStreamSession` + `IBleStreamTransport` + fake transport 单测 | 窗口/重发/取消/校验全绿 | 12 用例全绿 (文本往返/窗口限制/丢包重传/重试上限/取消/校验通过/篡改失败/SEQ 回绕 300 帧/进度节流/空传输) | ✅ |
| M3 | Scanner/Connection/Service GATT 门面 + `ble_qt_compat.h` | 兼容层单测全绿; 编译验证 | 7 用例全绿; 对外头零 `QLowEnergy*`/`QBluetooth*` (grep 验证); 双配置编译通过 | ✅ |
| M4 | `BluetoothClientAdapter` 薄壳 + Factory 接入 + `ble_scanner_demo` | Factory `bluetooth://` 分支生效 | Factory 选路用例通过; demo MSVC 真实后端扫描验证通过 (发现多台 BLE 设备) | ✅ |
| M5 | `SerialPortAdapter` 真实现 (QSerialPort + QIODevice 注入) | 9 用例全绿 (无硬件) | Factory 选路/注入收发/异步/未连接/分块收流/delimiter 半包/非法参数/断开重连/不存在串口, 9/9 | ✅ |
| M6 | CHANGELOG/README/验收清单 | 文档同步完成 | 本文档 + CHANGELOG 3.1.0 增补块 + README 模块清单 | ✅ |

## 测试矩阵

| 配置 | 命令 | 结果 |
|---|---|---|
| MinGW (build_apps, BT ON) | `ctest -R "ble\|serial"` | 7/7 通过 |
| MinGW (build_apps_nobt, BT OFF) | `ctest -R ble` | 纯逻辑通过, 门面 QSKIP, 编译通过 |
| MSVC Release (build_msvc_ninja) | `ctest -R "ble\|bluetooth\|serial"` | 8/8 通过, `/W4 /WX` 零告警 |
| 架构检查 | configure 输出 | `all layer dependencies verified OK` |

## 真实环境验证记录

| 项 | 结果 | 说明 |
|---|---|---|
| MSVC 真实 Windows BLE 后端 | ✅ 扫描正路径 | `ble_scanner_demo --timeout 4000` 发现多台真机 BLE 设备 (含名称/RSSI) |
| BLE GATT 连接/订阅/notify | ⏳ 待外设 | 需 nRF Connect NUS 外设, `ble_scanner_demo --connect <地址> --send hello` |
| 串口真实硬件 | ⏳ 待硬件 | 注入式测试已覆盖协议逻辑; 真实 COM 口待物理设备 |

## 已知遗留与风险

| # | 项 | 类别 | 说明 |
|---|---|---|---|
| 1 | BLE GATT 真机联调 | 功能缺口 | M3/M4 门面仅编译 + 负路径验证; 正路径需 NUS 外设, 重点盯 MTU 20B 写上限与 CCCD 时序 |
| 2 | NamedPipeAdapter / MqttClientAdapter | 占位 | NamedPipeAdapter 已实现（QLocalSocket，pipe://name 或 pipe:///path，QLocalServer 回环测试 6/6，MinGW + MSVC Release 通过）；通信矩阵仅余 MqttClientAdapter 占位 |
| 3 | MSVC 构建脚本未入库 | 工程 | `build_msvc_ninja/*.bat` 被 `build_*` gitignore 规则忽略, 建议迁移至 `scripts/msvc/` 并入库 |
| 4 | MinGW 运行时 Dummy 蓝牙后端 | 环境 | MinGW 构建运行时 Qt 报 "Dummy backend"; 真机验证须走 MSVC 或补齐插件部署 |
| 5 | Redis/RESP 工作区改动未提交 | 工程 | 3.1.0 R1 第一片的 resp_client/redis_cache 代码仍在工作区, 与本验收无关 |

## 提交清单 (master)

| 提交 | 内容 |
|---|---|
| `5bfccd5` | feat(v3.1.0): M1 soul_bluetooth 模块骨架 + BLE 帧编解码 |
| `a575d81` | feat(v3.1.0): M2 BleStreamSession 滑动窗口流会话 |
| `f91afee` | feat(v3.1.0): M3 GATT 门面 Scanner/Connection/Service + Qt 兼容层 |
| `df9de7c` | feat(v3.1.0): M4 BluetoothClientAdapter 薄壳接入 NetworkFactory + ble_scanner_demo |
| `f6d9712` | build(v3.1.0): Qt 工具链探测路径迁移至本机实际安装位置 |
| `5918def` | docs(v3.1.0): soul_bluetooth RFC spec 与 CHANGELOG/README 同步 |
| `4390fb1` | feat(v3.1.0): M5 SerialPortAdapter 真实现 (QSerialPort + QIODevice 注入) |
| `7989bc7` | feat(v3.1.0): ble_scanner_demo 诊断增强 |
| `fbc4ca5` | docs(v3.1.0): spec 同步 M5 — M1-M5 代码完成 |
