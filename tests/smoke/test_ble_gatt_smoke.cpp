/**
 * @file test_ble_gatt_smoke.cpp
 * @brief soul_bluetooth M3 冒烟测试 — GATT 门面生命周期收敛自检
 * @details M3 的 Scanner/Connection/Service 需要真机蓝牙适配器才能做正路径验证
 *          （M5 联调步骤），本冒烟聚焦**无硬件也可判定**的三类目标：
 *          1. 生命周期收敛：扫描启动后必然在限时内以 finished/error 收场并停止；
 *          2. 负路径分类：无效设备地址的连接必然报 errorOccurred 且永不 Ready；
 *          3. 未连接状态查询安全：services()/service() 空态行为、析构无泄漏崩溃。
 *          环境自适应：无蓝牙适配器走错误分类路径，有适配器走真实路径，均须 PASS。
 *          SOUL_ENABLE_BLUETOOTH=OFF 时门面不编译，本测试整体 QSKIP。
 * @author SoulCoreKit Team
 * @date 2026-12-18
 * @version 1.0.0
 * @copyright MIT License
 */
#include <QEventLoop>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <memory>
#include "soul/bluetooth/ble_types.h"

Q_DECLARE_METATYPE(sc::bluetooth::BleError)
Q_DECLARE_METATYPE(sc::bluetooth::BleUuid)
Q_DECLARE_METATYPE(sc::bluetooth::BleDeviceInfo)

#ifdef SOUL_HAS_BLUETOOTH
#include "soul/bluetooth/ble_scanner.h"
#include "soul/bluetooth/ble_connection.h"
#include "soul/bluetooth/ble_gatt_profile.h"
using namespace sc::bluetooth;
#endif

namespace {

} // namespace

class TestBleGattSmoke : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();

    /// 冒烟 1：扫描生命周期收敛 —— start(1.5s) 后限时内必以 finished 或
    /// errorOccurred 收场（有适配器=真扫描，无适配器=错误分类），状态必须停止
    void smokeScannerLifecycleConverges();

    /// 冒烟 2：无效设备连接负路径 —— 全零地址连接限时内报错，永不 Ready
    void smokeConnectionInvalidDeviceNeverReady();

    /// 冒烟 3：未连接状态查询安全 —— services() 为空、service() 返回 nullptr，
    /// disconnectFromDevice() 在未连接时调用不崩溃
    void smokeServiceLookupSafeWhenNotConnected();

    /// 冒烟 4：扫描主动停止收敛 —— start(30s 长超时) 后 stop() 立即停止
    void smokeScannerStopConverges();
};

void TestBleGattSmoke::initTestCase() {
    qRegisterMetaType<sc::bluetooth::BleError>("sc::bluetooth::BleError");
    qRegisterMetaType<sc::bluetooth::BleUuid>("sc::bluetooth::BleUuid");
    qRegisterMetaType<sc::bluetooth::BleDeviceInfo>("sc::bluetooth::BleDeviceInfo");
}

void TestBleGattSmoke::smokeScannerLifecycleConverges() {
#ifdef SOUL_HAS_BLUETOOTH
    BleScanner scanner;
    scanner.setServiceFilter({BleUuid(static_cast<quint16>(0x180D))}); // 心率服务过滤（空过滤亦可）

    QSignalSpy finishedSpy(&scanner, &BleScanner::finished);
    QSignalSpy errorSpy(&scanner, &BleScanner::errorOccurred);
    QSignalSpy foundSpy(&scanner, &BleScanner::deviceFound);

    const bool started = [&scanner]() {
        scanner.start(1500);
        return scanner.isScanning();
    }();
    qWarning().noquote() << QStringLiteral("扫描启动状态: %1 (环境自适应: true=有适配器, false=无后端)").arg(started);

    // 限时等待任一收场信号（finished 或 error 互斥收场）
    QElapsedTimer waitClock;
    waitClock.start();
    bool converged = false;
    while (waitClock.elapsed() < 15000) {
        if (finishedSpy.count() >= 1 || errorSpy.count() >= 1) {
            converged = true;
            break;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    QVERIFY2(converged,
             "扫描未在 15s 内以 finished/error 收场 —— 生命周期挂死");

    const bool sawFinished = finishedSpy.count() >= 1;
    const bool sawError = errorSpy.count() >= 1;
    qWarning().noquote() << QStringLiteral("收场方式: finished=%1, error=%2 (无适配器时应为 error/BluetoothUnavailable)")
                                .arg(sawFinished)
                                .arg(sawError);
    QVERIFY2(sawFinished || sawError, "扫描收场信号缺失");

    // 收场后扫描必然停止（有适配器自然超时; 无适配器错误终止）
    QVERIFY2(!scanner.isScanning(), "收场信号后扫描状态未停止");
#else
    QSKIP("Qt Bluetooth backend disabled (SOUL_ENABLE_BLUETOOTH=OFF)");
#endif
}

void TestBleGattSmoke::smokeConnectionInvalidDeviceNeverReady() {
#ifdef SOUL_HAS_BLUETOOTH
    BleDeviceInfo info;
    info.address = QStringLiteral("00:00:00:00:00:00"); // 无效地址
    info.name = QStringLiteral("smoke-invalid-target");

    BleConnection connection(info);
    QSignalSpy errorSpy(&connection, &BleConnection::errorOccurred);
    QSignalSpy stateSpy(&connection, &BleConnection::stateChanged);
    QSignalSpy readySpy(&connection, &BleConnection::ready);

    connection.connectToDevice();

    // 限时等待错误或状态离开 Connecting（无适配器/无效地址必然报错）
    QElapsedTimer waitClock;
    waitClock.start();
    bool errored = false;
    while (waitClock.elapsed() < 20000) {
        if (errorSpy.count() >= 1) {
            errored = true;
            break;
        }
        const auto s = connection.state();
        if (s == BleConnection::State::Error || s == BleConnection::State::Disconnected) {
            errored = true;
            break;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    QVERIFY2(errored || connection.state() != BleConnection::State::Connecting,
             "无效地址连接 20s 内既无错误信号也未离开 Connecting —— 挂死");

    // 永不 Ready 是硬约束
    QVERIFY2(connection.state() != BleConnection::State::Ready,
             "无效地址连接不应进入 Ready");
    QCOMPARE(readySpy.count(), 0);
    qWarning().noquote() << QStringLiteral("负路径终态: state=%1, error信号=%2")
                                .arg(static_cast<int>(connection.state()))
                                .arg(errorSpy.count());

    // 清理：未就绪时断开必须安全
    connection.disconnectFromDevice();
#else
    QSKIP("Qt Bluetooth backend disabled (SOUL_ENABLE_BLUETOOTH=OFF)");
#endif
}

void TestBleGattSmoke::smokeServiceLookupSafeWhenNotConnected() {
#ifdef SOUL_HAS_BLUETOOTH
    BleDeviceInfo info;
    info.address = QStringLiteral("00:00:00:00:00:00");

    BleConnection connection(info);
    QVERIFY(connection.services().isEmpty());
    QVERIFY(connection.service(BleUuid(static_cast<quint16>(0x180D))) == nullptr);
    QVERIFY(connection.mtu() >= 23); // 未连接时返回 BLE 最小 ATT MTU(23) 作为默认值

    // 未连接时断开不崩溃（幂等/空操作）
    connection.disconnectFromDevice();
    QCOMPARE(connection.state() != BleConnection::State::Ready, true);
#else
    QSKIP("Qt Bluetooth backend disabled (SOUL_ENABLE_BLUETOOTH=OFF)");
#endif
}

void TestBleGattSmoke::smokeScannerStopConverges() {
#ifdef SOUL_HAS_BLUETOOTH
    BleScanner scanner;
    scanner.start(30000); // 长超时，验证主动 stop
    // 无适配器时可能立即错误终止 → 不强断 isScanning；stop 后必须停止
    scanner.stop();
    QVERIFY2(!scanner.isScanning(), "stop() 后扫描状态未停止");

    // stop 后再 start 再 stop 的复用收敛
    scanner.start(30000);
    scanner.stop();
    QVERIFY2(!scanner.isScanning(), "复用 stop() 后扫描状态未停止");
#else
    QSKIP("Qt Bluetooth backend disabled (SOUL_ENABLE_BLUETOOTH=OFF)");
#endif
}

QTEST_MAIN(TestBleGattSmoke)
#include "test_ble_gatt_smoke.moc"
