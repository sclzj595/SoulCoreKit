# RFC: 蓝牙模块方案 — soul_bluetooth 独立能力库（纯逻辑先行，Serial 顺延）

| | |
|---|---|
| **状态** | M6 收尾完成（M1–M5 代码完成并分批提交；验收清单见 acceptance.md；MSVC 真实 BLE 后端已验证扫描正路径，GATT 连接/订阅待外设联调；SerialPortAdapter 真实现 + QIODevice 注入测试通过） |
| **基于版本** | SoulCoreKit v3.1.0 |
| **日期** | 2026-12-17 |
| **关联决策** | ① 目标通道为 BLE/NUS 透传 → 采用 Qt6Bluetooth；② 接入形态为独立 `soul_bluetooth` target，Adapter 留在 `soul_network_protocol`；③ 迭代顺序：`ble_types` + `ble_frame_codec` + 单测先行，`ble_stream_session` 次之，GATT 门面随后，Serial 顺延 |
| **关联文档** | `docs/01_architecture.md`、`docs/03_module_specification.md`、`docs/specs/scnetwork-integration/spec.md` |

---

## 0. 背景与现状实证

### 0.1 通信矩阵现状

| 适配器 | 所在 target | 状态 |
|---|---|---|
| TcpClientAdapter / WsClientAdapter / HttpClientAdapter | soul_network_protocol / soul_network_http | ✅ 真实现 |
| **SerialPortAdapter** | soul_network_protocol | ✅ 实现（M5：QSerialPort + QIODevice 注入 + delimiter 半包缓存） |
| **NamedPipeAdapter** | soul_network_protocol | ❌ `NotImplemented` 占位 |
| **BluetoothClientAdapter** | soul_network_protocol | ✅ 薄壳实现（M4，映射 BleConnection + BleStreamSession） |
| MqttClientAdapter | soul_network_protocol | ❌ `NotImplemented` 占位（本轮不做） |

- `NetworkFactory` 已注册 `bluetooth://` scheme（`network_factory.cpp:44`），返回占位适配器。
- `docs/specs/scnetwork-integration/spec.md` 明确预留："MQTT/Bluetooth/SerialPort: v1.0 暂不支持，留待后续版本"。**本轮属于补全预留缺口，非新引入能力。**

### 0.2 本机环境事实（2026-12-17 验证）

| 事实 | 结论 |
|---|---|
| Qt 6.5.3 mingw_64 已安装 `Qt6Bluetooth` / `Qt6SerialPort` / `Qt6Nfc` | `find_package(Qt6 COMPONENTS Bluetooth)` 在本机直接命中，无新增三方依赖 |
| Qt ≥ 6.2 已恢复 Windows BLE 后端（GATT Client） | 历史上 "MinGW 无蓝牙后端" 的认知已过时，**不需要** `if(MINGW) 默认 OFF` 的规避逻辑 |
| Qt Windows 蓝牙后端**仅支持 BLE，不支持经典蓝牙 SPP/RFCOMM** | 目标通道确认为 BLE/NUS，走 Qt6Bluetooth 成立；若未来出现 SPP 设备，应走 Qt6SerialPort 而非 QtBluetooth |

---

## 1. 目标与非目标

### 1.1 目标

1. **M1（纯逻辑先行）**：新增 `soul_bluetooth` 静态库 target（骨架 + 类型 + 帧编解码），实现 `ble_types.h`、`ble_gatt_profile.h`、`ble_frame_codec`（SOF+LEN+CRC16 环形缓冲）及粘包/半包/坏 CRC/LEN 越界/SEQ 回绕单测，零硬件可测。
2. **M2（流会话）**：`BleStreamSession`（分片/窗口 ACK/重发/SHA-256/进度/取消）+ fake transport 单测。
3. **M3（GATT 门面）**：接入 Qt6::Bluetooth，提供 `BleScanner / BleConnection / BleService` 与 `ble_qt_compat.h`。
4. **M4（薄壳适配）**：`BluetoothClientAdapter` 降级为对门面的薄壳（留在 `soul_network_protocol`）+ Factory 接线 + `ble_scanner_demo`。
5. **M5（Serial 顺延）**：`SerialPortAdapter` 基于 `QSerialPort` 真实现，可注入 `QIODevice` 无硬件测试。
6. 对外头文件零 `QLowEnergy*` 类型泄漏；无 Qt Bluetooth 环境整库照常编译。

### 1.2 非目标

- 经典蓝牙（SPP/RFCOMM）、蓝牙 Mesh、GATT Server/Peripheral 角色。
- MqttClientAdapter（Qt6 Mqtt 不在标准安装，需三方库，另行立项）。
- NamedPipeAdapter（可复用 M5 Serial 的 `QIODevice` 注入模式，随后续小版本独立补全）。
- Qt5 兼容层（项目 Qt6-only；`ble_qt_compat.h` 仅收敛 Qt 次版本间的枚举/信号差异，为将来扩 Qt5 预留单点）。

---

## 2. 架构设计（形态 B：独立 soul_bluetooth）

### 2.1 分层与依赖方向（强制单向）

```
                         ┌─────────────────────────────┐
                         │ soul_bluetooth (新增, Infra) │
                         │  sc::bluetooth 门面          │
                         │  → soul_core + Qt6::Core     │
                         │    + Qt6::Bluetooth          │
                         └──────────────▲──────────────┘
                                        │ 同层依赖（架构检查允许）
┌───────────────────────────────────────┴──────────────────┐
│ soul_network_protocol                                     │
│  BluetoothClientAdapter (INetwork 薄壳) → 门面             │
│  SerialPortAdapter → Qt6::SerialPort（M5, 顺延直接实现）    │
└───────────────────────────────────────────────────────────┘
```

- **门面不依赖任何 network 模块**（含 soul_network_core），保证换后端/mock 单测不动上层。
- **Adapter 留在 `soul_network_protocol`** 并依赖 `soul_bluetooth`：`NetworkAdapterBase`/`INetwork` 定义在 soul_network_core，Adapter 实现必须依赖它；protocol → bluetooth 为 Infrastructure 同层依赖，`sc_check_architecture()` 允许，无循环。
- `soul_network` 聚合层依赖面不变（仍不直接链接 Qt6::Bluetooth）。

> 与原方案二的差异：原文 `soul_bluetooth → soul_core` 漏掉了 Adapter 对 `soul_network_core` 的必然依赖，依赖图按上述闭环修正。

### 2.2 为什么必须"门面 + 薄壳"双层

`INetwork` 是 request/response 模型（`send() → Result<NetworkMessage>`），而 BLE 的核心数据流是 **Notify 异步推送 + 分帧粘包 + 流式会话**，两者语义不匹配。因此：

- `BleScanner / BleConnection / BleService / BleFrameCodec / BleStreamSession` 承载全部 BLE 能力（原生 API）。
- `BluetoothClientAdapter` 仅映射 INetwork 能覆盖的子集：`ble:///`→连接、`send()`→经 BleStreamSession 分片发送、`received` 信号→对端数据还原；流式会话走门面原生 API。
- URL 格式：`ble:///<address>/<service>/<writeChar>[/<notifyChar>]` 或 `ble://AA-BB-CC-DD-EE-FF/<service>/...`（QUrl 不接受未加方括号的冒号 host，MAC 地址放 path 或使用连字符 host）；缺省段回落到 NUS Service/RX/TX。

### 2.3 模块内部分层

| 层 | 类 | 职责 |
|---|---|---|
| 类型 | `BleUuid / BleDeviceInfo / BleState / BleError` | 值类型；错误经 `sc::Result<T>` 传递 |
| 扫描 | `BleScanner` | LE 过滤、按地址去重、RSSI 更新、超时、错误分类（蓝牙关闭/无权限/适配器不可用） |
| 连接 | `BleConnection` | 封装 `QLowEnergyController` 状态机：connect → discoverServices → discoverDetails → enableNotify → Ready；失败退避重试 |
| 服务 | `BleService` | 封装 `QLowEnergyService`：write(With/WithoutResponse)、read、subscribe(Notify/Indicate，写 CCCD 0x2902)、notification 信号 |
| 帧 | `BleFrameEncoder / BleFrameDecoder` | 环形缓冲 + SOF + LEN + SEQ + CRC16；纯逻辑零 QtBluetooth 依赖 |
| 会话 | `BleStreamSession` | 文本/小文件分片、滑动窗口 ACK、超时重发、SHA-256 校验、进度、取消 |
| 适配 | `BluetoothClientAdapter` | `INetwork.connect/send` → `BleConnection` + `BleStreamSession` 薄壳 |

### 2.4 目录布局

```
include/soul/bluetooth/
  bluetooth_global.h        # SC_BLUETOOTH_EXPORT（仿 network_global.h 三态宏）
  ble_types.h               # BleUuid / BleDeviceInfo / BleState / BleError
  ble_scanner.h
  ble_connection.h
  ble_service.h
  ble_gatt_profile.h        # NUS UUID + 帧类型/操作码常量
  ble_frame_codec.h         # 纯逻辑，不依赖 QtBluetooth
  ble_stream_session.h
src/soul/bluetooth/
  ble_types.cpp  ble_scanner.cpp  ble_connection.cpp  ble_service.cpp
  ble_frame_codec.cpp  ble_stream_session.cpp
  ble_qt_compat.h           # 内部兼容层（QtBluetooth 类型收敛单点，不对外暴露）
include/soul/network/bluetooth/
  bluetooth_client_adapter.h  # INetwork 薄壳，留在 soul_network_protocol
src/soul/network/bluetooth/
  bluetooth_client_adapter.cpp
tests/unit/
  test_ble_frame_codec.cpp        # 注入字节流，无硬件
  test_ble_stream_session.cpp     # 注入 fake transport，无硬件
  test_ble_qt_compat.cpp          # UUID/错误/CCCD/状态映射，无硬件
  test_bluetooth_client_adapter.cpp # Factory 选路/URL 解析/未连接负路径，无硬件
  test_serial_port_adapter.cpp     # QIODevice 注入：connect/send/收流/delimiter 半包缓存/重连，无硬件
examples/
  ble_scanner_demo.cpp
```

> 定稿说明：`bluetooth_client_adapter.h/.cpp` **保留在 `soul_network_protocol` 现有路径**（`include/soul/network/bluetooth/` 与 `src/soul/network/bluetooth/`），由 protocol 目标链接 `soul_bluetooth` 实现薄壳映射；`soul_bluetooth` 自身不依赖任何 network 模块（含 `soul_network_core`），保持零 network 依赖、可独立测试。`NetworkFactory` 的 bluetooth 分支已有 `#ifdef SOUL_HAS_PROTOCOL_BLUETOOTH` 保护，无需新保护宏。

---

## 3. 关键接口骨架

```cpp
namespace sc::bluetooth {

class BleScanner : public QObject {
    Q_OBJECT
public:
    explicit BleScanner(QObject* parent = nullptr);
    void start(int timeoutMs = 8000);          // 按名称/UUID 过滤条件由 setFilter() 注入
    void stop();
    bool isScanning() const;
signals:
    void deviceFound(const BleDeviceInfo& info);   // 同地址去重后仅 RSSI 更新
    void finished();
    void errorOccurred(BleError code, const QString& text);
};

class BleConnection : public QObject {
    Q_OBJECT
public:
    enum class State { Idle, Connecting, DiscoveringServices, DiscoveringDetails,
                       EnablingNotify, Ready, Disconnected, Error };
    explicit BleConnection(const BleDeviceInfo& info, QObject* parent = nullptr);
    void connectToDevice();
    void disconnectFromDevice();
    BleService* service(const BleUuid& uuid) const;
    State state() const;
signals:
    void stateChanged(State state);
    void serviceDiscovered(const BleUuid& uuid);
    void ready();
    void errorOccurred(BleError code, const QString& text);
};

class BleService : public QObject {
    Q_OBJECT
public:
    enum class WriteMode { WithResponse, WithoutResponse };
    void write(const BleUuid& charUuid, const QByteArray& value, WriteMode mode);
    void read(const BleUuid& charUuid);
    void subscribe(const BleUuid& charUuid, bool indicate = false);
    void unsubscribe(const BleUuid& charUuid);
signals:
    void notification(const BleUuid& charUuid, const QByteArray& value);
    void readFinished(const BleUuid& charUuid, const QByteArray& value);
    void writeFinished(const BleUuid& charUuid, bool ok);
};

class BleFrameEncoder {          // 纯逻辑，无 QObject
public:
    QByteArray encode(FrameType type, uint8_t seq, const QByteArray& payload);
};

class BleFrameDecoder {          // 环形缓冲，处理粘包/半包/错包
public:
    void feed(const QByteArray& raw);
    std::vector<BleFrame> takeFrames();        // 完整帧弹出；坏帧计入 errorCount
    uint32_t errorCount() const;
};

class IBleStreamTransport {                    // 生产由 GATT 写/Notify 实现，测试注入 fake
public:
    virtual ~IBleStreamTransport() = default;
    virtual void writeFrame(const BleFrame& frame) = 0;
    virtual void setReceiveHandler(std::function<void(const BleFrame&)>) = 0;
};

class BleStreamSession : public QObject {      // transport 由构造注入（测试用 fake）
public:
    enum class Kind { Text, FileChunked };
    enum class State { Idle, Sending, Receiving, Completed, Failed, Cancelled };
    explicit BleStreamSession(std::shared_ptr<IBleStreamTransport> transport, QObject* parent = nullptr);
    void setChunkSize(int bytes); void setWindowSize(int frames);
    void setAckTimeoutMs(int ms); void setMaxRetries(int retries); void setProgressIntervalMs(int ms);
    void sendText(const QByteArray& text);
    void sendFile(const QByteArray& data);     // 内部计算 SHA-256 随 FileMeta 下发
    void cancel();
signals:
    void progress(qint64 sent, qint64 total);
    void completed(bool ok, const QString& errorText);
    void dataReceived(const QByteArray& data, bool checksumOk);
};
}
```

### 3.1 帧协议（Frame Codec）

```
偏移  长度  字段
0     2     SOF  = 0xAA 0x55
2     2     LEN  (payload 长度, ≤ MTU 上限)
4     1     SEQ  (uint8, 会话内递增, 回绕取模)
5     1     TYPE (FrameType: DATA/ACK/CTRL/FILE_META/CANCEL)
6     LEN   PAYLOAD
6+LEN 2     CRC16-CCITT-FALSE (poly 0x1021, init 0xFFFF, 校验范围 LEN..PAYLOAD)
```

### 3.2 流会话协议（Stream Session）

- 分片大小：`min(MTU-3-帧头, 244)`，默认保守 180B（MTU 未协商成功时降级 20B）。
- 滑动窗口：默认 4 片在途；接收端累计 ACK + 位图 NACK。
- 重发：单片超时 500ms，指数退避 ×1.5，上限 3 次后整会话失败。
- 完整性：发送端预计算 SHA-256 随 FILE_META 下发，接收端全量校验。
- 进度：节流 100ms 发射一次 `progress`，避免信号风暴。
- 取消：`CANCEL` 操作码立即清空窗口与重发队列。

### 3.3 GATT Profile 常量（ble_gatt_profile.h）

```
NUS Service UUID  : 6E400001-B5A3-F393-E0A9-E50E24DCCA9E
NUS RX (写特征)   : 6E400002-B5A3-F393-E0A9-E50E24DCCA9E
NUS TX (Notify)   : 6E400003-B5A3-F393-E0A9-E50E24DCCA9E
CCCD              : 0x2902
```

---

## 4. CMake 接入（含架构清单同步）

```cmake
# cmake/modules/bluetooth.cmake（顶层 include，位于 network_protocol 之后）
add_library(soul_bluetooth STATIC ${SOUL_BLUETOOTH_SOURCES})
target_include_directories(soul_bluetooth PUBLIC
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/include>)
target_compile_definitions(soul_bluetooth PUBLIC SC_BLUETOOTH_STATIC_LIB)
target_link_libraries(soul_bluetooth PUBLIC soul_core Qt6::Core)

option(SOUL_ENABLE_BLUETOOTH "Enable Qt Bluetooth backend for soul_bluetooth" ON)
if(SOUL_ENABLE_BLUETOOTH)
    find_package(Qt6 COMPONENTS Bluetooth QUIET)
    if(TARGET Qt6::Bluetooth)
        target_link_libraries(soul_bluetooth PUBLIC Qt6::Bluetooth)
        target_compile_definitions(soul_bluetooth PUBLIC SOUL_HAS_BLUETOOTH=1)
    else()
        message(STATUS "Qt6 Bluetooth not found -> soul_bluetooth Bluetooth backend disabled")
    endif()
endif()

# network_protocol.cmake（M4 时追加，M1 不动）
# target_link_libraries(soul_network_protocol PUBLIC soul_bluetooth)
# if(TARGET Qt6::SerialPort)
#     target_link_libraries(soul_network_protocol PUBLIC Qt6::SerialPort)
#     target_compile_definitions(soul_network_protocol PUBLIC SOUL_HAS_SERIALPORT=1)
# endif()
```

必须同步的清单（全部为声明式改动）：

| 位置 | 改动 |
|---|---|
| `cmake/SoulCoreKitArchitecture.cmake` | `SC_LAYER_INFRASTRUCTURE` 增加 `soul_bluetooth` |
| 顶层 CMakeLists `include(cmake/modules/bluetooth.cmake)` | 在 `network_protocol.cmake` 之后追加 |
| 顶层聚合 `SoulCoreKit` INTERFACE | 链接列表增加 `soul_bluetooth` |
| `install(TARGETS ... EXPORT SoulCoreKitTargets)` | 增加 `soul_bluetooth` |
| `network_protocol.cmake` | 保留 bluetooth adapter 源文件；M4 阶段链接 `soul_bluetooth`（`soul_bluetooth` 保持零 network 依赖） |
| `docs/01_architecture.md` 模块表 / `docs/03_module_specification.md` | 补 soul_bluetooth 条目（M6） |
| `network_factory.cpp` | 已有 `#ifdef SOUL_HAS_PROTOCOL_BLUETOOTH` 保护，**无需改动** |

条件编译矩阵：

| 环境 | soul_bluetooth | SerialPortAdapter | BluetoothClientAdapter |
|---|---|---|---|
| 本机 Win/Qt6.5.3 MinGW | ✅ 编译 | ✅ 真实现 | ✅ 薄壳 |
| CI 无 Bluetooth 组件 | 不编译 | 视 SerialPort 而定 | 占位（NotSupported，不返回 NotImplemented） |
| Linux/BlueZ | ✅（行为差异见 §6 风险） | ✅ | ✅ |

---

## 5. 测试与验证策略

| 里程碑 | 测试 | 硬件需求 |
|---|---|---|
| M1 骨架 + FrameCodec | `test_ble_frame_codec`：粘包/拆包/半包/坏 CRC/LEN 越界/SEQ 回绕/SOF 丢步；构建 + 架构检查通过 | 无 |
| M2 StreamSession | `test_ble_stream_session`：fake transport 注入，窗口流控、ACK 超时重发、取消、SHA-256 校验、进度节流 | 无 |
| M3 GATT 门面 | `test_ble_gatt_smoke`（生命周期收敛/负路径/空态安全，环境自适应 QSKIP）+ nRF Connect 模拟 NUS 外设联调 | 无（冒烟）；一台真机蓝牙适配器 + MSVC 运行时（联调） |
| M4 Adapter/Factory | `test_bluetooth_client_adapter`（Factory 选路/解析/负路径）+ `ble:///` 真机端到端 + `ble_scanner_demo` | 单测无；端到端同 M3（真机 + MSVC 运行时） |
| M5 Serial | 注入 `QBuffer`（Adapter 构造接受 `QIODevice*`，默认 `QSerialPort`）验证 connect/send/收流/半包缓存 | 无 |
| M6 收尾 | `ctest -L unit` 全绿 + windeployqt 冒烟 + docs 更新 | — |

## 6. 风险评估

| # | 风险 | 等级 | 缓解 |
|---|---|---|---|
| R1 | Windows BLE 后端 MTU 未协商时写上限 20B，大分片直接失败 | 高 | 编码层强制保守分片（默认 180B / 降级 20B），连接 Ready 时探测 MTU 再升级 |
| R2 | `QLowEnergyService` 全异步：CCCD 写未完成即发数据导致订阅丢失 | 高 | 状态机 `EnablingNotify` 态等待 `descriptorWritten` 信号才转 Ready |
| R3 | Qt Bluetooth 对象全部要求单线程亲和；会话 SHA-256 计算阻塞主线程 | 中 | 门面对象固定主线程；SHA-256/进度聚合派发 ThreadPool（复用 soul_async） |
| R4 | 控制器异步操作进行中销毁对象 → 悬空回调 | 中 | 全部回调用 `QPointer` 自检；禁止 `DeleteWhenStopped` 与手动 delete 叠加（项目既有铁律） |
| R5 | Linux BlueZ 与 Windows 后端扫描/枚丧行为差异（RSSI 粒度、缓存） | 中 | Scanner 去重与超时逻辑收敛在门面；平台差异集中进 `ble_qt_compat.h` |
| R6 | **MinGW 版 Qt6Bluetooth 无 Windows BLE 后端**：`F:/Apps/QT/6.5.3/mingw_64/bin/Qt6Bluetooth.dll` 仅导入 KERNEL32/msvcrt/libstdc++/Qt6Core，运行期回落到 Dummy 后端；无 `plugins/bluetooth/`，`windeployqt --bluetooth` 在 6.5.3 不可用，部署无法解决 | 高（仅影响 MinGW 真机联调；纯逻辑/负路径测试不受影响） | **已缓解**：改用 MSVC 套件 `F:/Apps/QT/6.5.3/msvc2019_64` + VS2019 Professional（`E:/IDE_FOR_ALL/visual studio 2019 professional`，cl 14.29.30133，vcvars64.bat，SDK 10.0.19041）；Ninja + vcvars64 构建 `build_msvc_ninja` 已验证：7/7 蓝牙测试通过，`ble_scanner_demo` 扫描到真实 BLE 设备（含名称/RSSI），真实 WinRT 后端生效；GATT connect/subscribe 待 NUS 外设 |
| R7 | 无 Qt Bluetooth 环境下 protocol/factory 条件编译遗漏导致 CI 失败 | 低 | 占位分支保留（返回 NotSupported 而非删除符号），CI 增加 `-DSOUL_ENABLE_BLUETOOTH=OFF` 矩阵项 |

## 7. 性能优化点

1. **吞吐上限客观约束**：BLE 单连接每连接事件约 1 包 notify（7.5–50ms 间隔），NUS 实际 2–10 KB/s；任何"提速"手段应作用于窗口与重发参数调优，而非突破链路速率。
2. **零拷贝解码**：Decoder 环形缓冲避免逐字节 `QByteArray` 深拷贝；完整帧以 `std::vector<BleFrame>` 批量弹出。
3. **信号节流**：notify→帧→进度三层信号合并（进度 100ms 节流），避免高频 notify 打满事件循环。
4. **写批量**：Encoder 支持把多个小 payload 合并进单 MTU 写。
5. **重发策略**：累计 ACK + 位图 NACK，减少 ACK 帧占用空口带宽。

## 8. 迭代路线图

| 里程碑 | 交付物 | 出口条件 |
|---|---|---|
| M1 | soul_bluetooth target 骨架 + `ble_types` + `ble_gatt_profile` + `BleFrameCodec` + 单测 + CMake/架构清单/聚合库/install 接入 | 边界用例全绿、架构检查通过 |
| M2 | `BleStreamSession` + fake transport 单测 | 窗口/重发/取消/校验全绿 |
| M3 | Scanner/Connection/Service GATT 门面 + `ble_qt_compat.h`（接入 Qt6::Bluetooth） | nRF Connect NUS 联调通过 |
| M4 | `BluetoothClientAdapter` 薄壳（留 protocol）+ Factory 接线 + `ble_scanner_demo` | `ble://` 端到端通 |
| M5 | `SerialPortAdapter` 真实现（QIODevice 注入式） + 单测 | 冒烟 + `ctest` 绿 |
| M6 | docs（01/03）更新 + 版本号 + release notes | 文档与代码一致 |

**提交纪律**：每里程碑独立提交、独立冒烟验证，全部通过后合并推送（项目既有硬约束）。
