#include "soul/bluetooth/ble_service.h"

#include <QLowEnergyCharacteristic>
#include <QLowEnergyDescriptor>
#include <QLowEnergyService>

#include "ble_qt_compat.h"

namespace sc {
namespace bluetooth {

class BleService::Impl {
public:
    explicit Impl(BleService* owner, const BleUuid& serviceUuid)
        : q(owner)
        , uuid(serviceUuid) {
    }

    ~Impl() {
        if (backend) {
            QObject::disconnect(backend, nullptr, q, nullptr);
            delete backend;
            backend = nullptr;
        }
    }

    void attachBackend(void* opaque) {
        backend = static_cast<QLowEnergyService*>(opaque);
        if (!backend) {
            return;
        }

        QObject::connect(backend, &QLowEnergyService::stateChanged, q,
                         [this](QLowEnergyService::ServiceState newState) {
                             onStateChanged(newState);
                         });
        QObject::connect(backend, &QLowEnergyService::characteristicChanged, q,
                         [this](const QLowEnergyCharacteristic& info, const QByteArray& value) {
                             emit q->notification(qt_compat::fromQtUuid(info.uuid()), value);
                         });
        QObject::connect(backend, &QLowEnergyService::characteristicRead, q,
                         [this](const QLowEnergyCharacteristic& info, const QByteArray& value) {
                             onCharacteristicRead(info, value);
                         });
        QObject::connect(backend, &QLowEnergyService::characteristicWritten, q,
                         [this](const QLowEnergyCharacteristic& info, const QByteArray&) {
                             onCharacteristicWritten(info);
                         });
        QObject::connect(backend, &QLowEnergyService::descriptorWritten, q,
                         [this](const QLowEnergyDescriptor&, const QByteArray&) {
                             if (pendingSubscribeActive) {
                                 pendingSubscribeActive = false;
                                 emit q->subscribeFinished(pendingSubscribeUuid, true);
                             }
                         });
        qt_compat::connectServiceError(backend, q,
                                       [this](QLowEnergyService::ServiceError error) {
                                           onServiceError(error);
                                       });

        if (qt_compat::isServiceDiscovered(backend->state())) {
            markReady();
        } else {
            backend->discoverDetails(QLowEnergyService::FullDiscovery);
        }
    }

    void onStateChanged(QLowEnergyService::ServiceState newState) {
        if (qt_compat::isServiceDiscovered(newState)) {
            markReady();
        }
    }

    void markReady() {
        if (readyEmitted) {
            return;
        }
        readyEmitted = true;
        emit q->ready();
    }

    void onCharacteristicRead(const QLowEnergyCharacteristic& info, const QByteArray& value) {
        pendingReadActive = false;
        emit q->readFinished(qt_compat::fromQtUuid(info.uuid()), value);
    }

    void onCharacteristicWritten(const QLowEnergyCharacteristic& info) {
        if (!pendingWriteActive) {
            // WithoutResponse 已在调用处即时回报，这里忽略重复信号
            return;
        }
        const BleUuid written = qt_compat::fromQtUuid(info.uuid());
        if (written != pendingWriteUuid) {
            return;
        }
        pendingWriteActive = false;
        emit q->writeFinished(written, true);
    }

    void onServiceError(QLowEnergyService::ServiceError error) {
        const BleError code = qt_compat::mapServiceError(error);
        emit q->errorOccurred(code,
                              QStringLiteral("GATT service error %1").arg(static_cast<int>(error)));
        if (pendingWriteActive) {
            pendingWriteActive = false;
            emit q->writeFinished(pendingWriteUuid, false);
        }
        if (pendingReadActive) {
            pendingReadActive = false;
            emit q->readFinished(pendingReadUuid, QByteArray());
        }
        if (pendingSubscribeActive) {
            pendingSubscribeActive = false;
            emit q->subscribeFinished(pendingSubscribeUuid, false);
        }
    }

    BleService* q;
    BleUuid uuid;
    QLowEnergyService* backend = nullptr;
    bool readyEmitted = false;
    bool pendingWriteActive = false;
    BleUuid pendingWriteUuid;
    bool pendingReadActive = false;
    BleUuid pendingReadUuid;
    bool pendingSubscribeActive = false;
    BleUuid pendingSubscribeUuid;
};

BleService::BleService(const BleUuid& serviceUuid, QObject* parent)
    : QObject(parent)
    , d(new Impl(this, serviceUuid)) {
}

BleService::~BleService() = default;

void BleService::attachBackend(void* backend) {
    d->attachBackend(backend);
}

BleUuid BleService::uuid() const {
    return d->uuid;
}

bool BleService::isReady() const {
    return d->readyEmitted;
}

bool BleService::hasCharacteristic(const BleUuid& charUuid) const {
    if (!d->backend) {
        return false;
    }
    return d->backend->characteristic(qt_compat::toQtUuid(charUuid)).isValid();
}

void BleService::write(const BleUuid& charUuid, const QByteArray& value, WriteMode mode) {
    if (!d->backend) {
        emit errorOccurred(BleError::NotConnected, QStringLiteral("service not attached"));
        emit writeFinished(charUuid, false);
        return;
    }
    const QLowEnergyCharacteristic characteristic =
        d->backend->characteristic(qt_compat::toQtUuid(charUuid));
    if (!characteristic.isValid()) {
        emit errorOccurred(BleError::CharacteristicNotFound,
                           QStringLiteral("characteristic not found: %1").arg(charUuid.toString()));
        emit writeFinished(charUuid, false);
        return;
    }

    d->pendingWriteUuid = charUuid;
    d->pendingWriteActive = true;
    const QLowEnergyService::WriteMode qtMode =
        (mode == WriteMode::WithResponse) ? QLowEnergyService::WriteWithResponse
                                          : QLowEnergyService::WriteWithoutResponse;
    d->backend->writeCharacteristic(characteristic, value, qtMode);

    if (mode == WriteMode::WithoutResponse) {
        d->pendingWriteActive = false;
        emit writeFinished(charUuid, true);
    }
}

void BleService::read(const BleUuid& charUuid) {
    if (!d->backend) {
        emit errorOccurred(BleError::NotConnected, QStringLiteral("service not attached"));
        emit readFinished(charUuid, QByteArray());
        return;
    }
    const QLowEnergyCharacteristic characteristic =
        d->backend->characteristic(qt_compat::toQtUuid(charUuid));
    if (!characteristic.isValid()) {
        emit errorOccurred(BleError::CharacteristicNotFound,
                           QStringLiteral("characteristic not found: %1").arg(charUuid.toString()));
        emit readFinished(charUuid, QByteArray());
        return;
    }
    d->pendingReadUuid = charUuid;
    d->pendingReadActive = true;
    d->backend->readCharacteristic(characteristic);
}

void BleService::subscribe(const BleUuid& charUuid, bool indicate) {
    if (!d->backend) {
        emit errorOccurred(BleError::NotConnected, QStringLiteral("service not attached"));
        return;
    }
    const QLowEnergyCharacteristic characteristic =
        d->backend->characteristic(qt_compat::toQtUuid(charUuid));
    if (!characteristic.isValid()) {
        emit errorOccurred(BleError::CharacteristicNotFound,
                           QStringLiteral("characteristic not found: %1").arg(charUuid.toString()));
        return;
    }
    const QLowEnergyDescriptor cccd = characteristic.clientCharacteristicConfiguration();
    if (!cccd.isValid()) {
        emit errorOccurred(BleError::CharacteristicNotFound,
                           QStringLiteral("CCCD descriptor not available: %1").arg(charUuid.toString()));
        return;
    }
    d->pendingSubscribeUuid = charUuid;
    d->pendingSubscribeActive = true;
    d->backend->writeDescriptor(cccd, qt_compat::cccdEnableValue(indicate));
}

void BleService::unsubscribe(const BleUuid& charUuid) {
    if (!d->backend) {
        emit errorOccurred(BleError::NotConnected, QStringLiteral("service not attached"));
        return;
    }
    const QLowEnergyCharacteristic characteristic =
        d->backend->characteristic(qt_compat::toQtUuid(charUuid));
    if (!characteristic.isValid()) {
        emit errorOccurred(BleError::CharacteristicNotFound,
                           QStringLiteral("characteristic not found: %1").arg(charUuid.toString()));
        return;
    }
    const QLowEnergyDescriptor cccd = characteristic.clientCharacteristicConfiguration();
    if (!cccd.isValid()) {
        emit errorOccurred(BleError::CharacteristicNotFound,
                           QStringLiteral("CCCD descriptor not available: %1").arg(charUuid.toString()));
        return;
    }
    d->pendingSubscribeUuid = charUuid;
    d->pendingSubscribeActive = true;
    d->backend->writeDescriptor(cccd, qt_compat::cccdDisableValue());
}

} // namespace bluetooth
} // namespace sc
