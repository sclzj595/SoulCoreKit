#include <QTest>
#include "soul/bluetooth/ble_types.h"
#include "soul/bluetooth/ble_gatt_profile.h"
#include "../../src/soul/bluetooth/ble_qt_compat.h"

using namespace sc::bluetooth;

class TestBleQtCompat : public QObject {
    Q_OBJECT

private slots:
    void testShortUuidConversion();
    void testLongUuidConversion();
    void testBaseUuidNormalization();
    void testInvalidUuidConversion();
    void testCccdValues();
    void testErrorMappings();
    void testServiceState();
};

void TestBleQtCompat::testShortUuidConversion() {
    const BleUuid shortUuid(quint16(0x180D));
    const QBluetoothUuid qtUuid = qt_compat::toQtUuid(shortUuid);
    QVERIFY(!qtUuid.isNull());

    bool ok = false;
    QCOMPARE(qtUuid.toUInt16(&ok), quint16(0x180D));
    QVERIFY(ok);
    QCOMPARE(qt_compat::fromQtUuid(qtUuid), shortUuid);
}

void TestBleQtCompat::testLongUuidConversion() {
    const BleUuid nusUuid(QString::fromLatin1(profile::kNusServiceUuid));
    QVERIFY(nusUuid.isValid());
    QVERIFY(!nusUuid.isShort());

    const QBluetoothUuid qtUuid = qt_compat::toQtUuid(nusUuid);
    QVERIFY(!qtUuid.isNull());
    const BleUuid roundTrip = qt_compat::fromQtUuid(qtUuid);
    QVERIFY(roundTrip.isValid());
    QVERIFY(!roundTrip.isShort());
    QCOMPARE(roundTrip, nusUuid);
    QCOMPARE(roundTrip.toString(), nusUuid.toString());
}

void TestBleQtCompat::testBaseUuidNormalization() {
    const QBluetoothUuid qtUuid(quint16(0x180F));
    const BleUuid converted = qt_compat::fromQtUuid(qtUuid);
    QVERIFY(converted.isValid());
    QVERIFY(converted.isShort());
    QCOMPARE(converted.shortValue(), quint16(0x180F));
}

void TestBleQtCompat::testInvalidUuidConversion() {
    const BleUuid invalid;
    QVERIFY(qt_compat::toQtUuid(invalid).isNull());
    QVERIFY(!qt_compat::fromQtUuid(QBluetoothUuid()).isValid());
}

void TestBleQtCompat::testCccdValues() {
    QCOMPARE(qt_compat::cccdEnableValue(false), QByteArray::fromHex("0100"));
    QCOMPARE(qt_compat::cccdEnableValue(true), QByteArray::fromHex("0200"));
    QCOMPARE(qt_compat::cccdDisableValue(), QByteArray::fromHex("0000"));
}

void TestBleQtCompat::testErrorMappings() {
    QVERIFY(qt_compat::mapDiscoveryError(QBluetoothDeviceDiscoveryAgent::NoError) == BleError::None);
    QVERIFY(qt_compat::mapDiscoveryError(QBluetoothDeviceDiscoveryAgent::PoweredOffError) ==
            BleError::BluetoothUnavailable);
    QVERIFY(qt_compat::mapDiscoveryError(QBluetoothDeviceDiscoveryAgent::InvalidBluetoothAdapterError) ==
            BleError::BluetoothUnavailable);
    QVERIFY(qt_compat::mapDiscoveryError(QBluetoothDeviceDiscoveryAgent::MissingPermissionsError) ==
            BleError::PermissionDenied);
    QVERIFY(qt_compat::mapDiscoveryError(QBluetoothDeviceDiscoveryAgent::LocationServiceTurnedOffError) ==
            BleError::PermissionDenied);

    QVERIFY(qt_compat::mapControllerError(QLowEnergyController::NoError) == BleError::None);
    QVERIFY(qt_compat::mapControllerError(QLowEnergyController::UnknownRemoteDeviceError) ==
            BleError::DeviceNotFound);
    QVERIFY(qt_compat::mapControllerError(QLowEnergyController::ConnectionError) ==
            BleError::ConnectionFailed);
    QVERIFY(qt_compat::mapControllerError(QLowEnergyController::InvalidBluetoothAdapterError) ==
            BleError::BluetoothUnavailable);
    QVERIFY(qt_compat::mapControllerError(QLowEnergyController::AuthorizationError) ==
            BleError::PermissionDenied);
    QVERIFY(qt_compat::mapControllerError(QLowEnergyController::MissingPermissionsError) ==
            BleError::PermissionDenied);

    QVERIFY(qt_compat::mapServiceError(QLowEnergyService::NoError) == BleError::None);
    QVERIFY(qt_compat::mapServiceError(QLowEnergyService::CharacteristicWriteError) ==
            BleError::ProtocolError);
    QVERIFY(qt_compat::mapServiceError(QLowEnergyService::UnknownError) == BleError::Unknown);
}

void TestBleQtCompat::testServiceState() {
    QVERIFY(qt_compat::isServiceDiscovered(QLowEnergyService::RemoteServiceDiscovered));
    QVERIFY(!qt_compat::isServiceDiscovered(QLowEnergyService::RemoteService));
    QVERIFY(!qt_compat::isServiceDiscovered(QLowEnergyService::RemoteServiceDiscovering));
    QVERIFY(!qt_compat::isServiceDiscovered(QLowEnergyService::InvalidService));
}

QTEST_MAIN(TestBleQtCompat)
#include "test_ble_qt_compat.moc"
