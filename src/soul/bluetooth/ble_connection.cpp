#include "soul/bluetooth/ble_connection.h"

#include <QBluetoothAddress>
#include <QBluetoothDeviceInfo>
#include <QBluetoothUuid>
#include <QHash>
#include <QLowEnergyController>
#include <QLowEnergyService>

#include "ble_qt_compat.h"
#include "soul/bluetooth/ble_service.h"

namespace sc {
namespace bluetooth {

class BleConnection::Impl {
public:
    Impl(BleConnection* owner, const BleDeviceInfo& info)
        : q(owner)
        , deviceInfo(info) {
    }

    ~Impl() {
        cleanup();
    }

    void connectToDevice() {
        if (currentState == State::Connecting ||
            currentState == State::DiscoveringServices ||
            currentState == State::DiscoveringDetails ||
            currentState == State::Ready) {
            return;
        }

        cleanup();

        const QBluetoothAddress address(deviceInfo.address);
        if (address.isNull()) {
            setState(State::Error);
            emit q->errorOccurred(BleError::InvalidArgument,
                                  QStringLiteral("invalid bluetooth address: %1")
                                      .arg(deviceInfo.address));
            return;
        }

        QBluetoothDeviceInfo qtInfo(address, deviceInfo.name, 0);
        qtInfo.setCoreConfigurations(QBluetoothDeviceInfo::LowEnergyCoreConfiguration);

        controller = QLowEnergyController::createCentral(qtInfo, nullptr);
        if (!controller) {
            setState(State::Error);
            emit q->errorOccurred(BleError::BluetoothUnavailable,
                                  QStringLiteral("failed to create BLE controller"));
            return;
        }

        QObject::connect(controller, &QLowEnergyController::connected, q, [this]() {
            setState(State::DiscoveringServices);
            if (controller) {
                controller->discoverServices();
            }
        });
        QObject::connect(controller, &QLowEnergyController::disconnected, q, [this]() {
            cleanupServices();
            setState(State::Disconnected);
        });
        QObject::connect(controller, &QLowEnergyController::serviceDiscovered, q,
                         [this](const QBluetoothUuid& uuid) {
                             emit q->serviceDiscovered(qt_compat::fromQtUuid(uuid));
                         });
        QObject::connect(controller, &QLowEnergyController::discoveryFinished, q, [this]() {
            onDiscoveryFinished();
        });
        QObject::connect(controller, &QLowEnergyController::mtuChanged, q, [this](int mtu) {
            mtuValue = mtu;
        });
        qt_compat::connectControllerError(controller, q,
                                          [this](QLowEnergyController::Error error) {
                                              onControllerError(error);
                                          });

        setState(State::Connecting);
        controller->connectToDevice();
    }

    void disconnectFromDevice() {
        if (!controller) {
            if (currentState != State::Disconnected) {
                setState(State::Disconnected);
            }
            return;
        }
        if (controller->state() == QLowEnergyController::UnconnectedState) {
            cleanupServices();
            setState(State::Disconnected);
            return;
        }
        controller->disconnectFromDevice();
    }

    BleService* service(const BleUuid& uuid) const {
        return serviceMap.value(uuid.toString(), nullptr);
    }

    QList<BleService*> services() const {
        return serviceList;
    }

    State state() const {
        return currentState;
    }

    int mtu() const {
        return mtuValue;
    }

    void setState(State newState) {
        if (currentState == newState) {
            return;
        }
        currentState = newState;
        emit q->stateChanged(newState);
    }

    void onDiscoveryFinished() {
        if (!controller) {
            return;
        }
        const QList<QBluetoothUuid> uuids = controller->services();
        if (uuids.isEmpty()) {
            setState(State::Ready);
            emit q->ready();
            return;
        }

        setState(State::DiscoveringDetails);
        pendingDetails = 0;
        for (const QBluetoothUuid& uuid : uuids) {
            QLowEnergyService* lowEnergyService = controller->createServiceObject(uuid, nullptr);
            if (!lowEnergyService) {
                continue;
            }
            const BleUuid serviceUuid = qt_compat::fromQtUuid(uuid);
            BleService* bleService = q->createServiceFromBackend(serviceUuid, lowEnergyService);
            if (!bleService) {
                delete lowEnergyService;
                continue;
            }
            serviceList.append(bleService);
            serviceMap.insert(serviceUuid.toString(), bleService);
            ++pendingDetails;

            QObject::connect(bleService, &BleService::ready, q, [this]() {
                onServiceReady();
            });
            QObject::connect(bleService, &BleService::errorOccurred, q,
                             [this](BleError code, const QString& text) {
                                 setState(State::Error);
                                 emit q->errorOccurred(code, text);
                             });
            if (bleService->isReady()) {
                onServiceReady();
            }
        }

        if (pendingDetails == 0) {
            setState(State::Ready);
            emit q->ready();
        }
    }

    void onServiceReady() {
        if (pendingDetails > 0) {
            --pendingDetails;
        }
        if (pendingDetails == 0 && currentState == State::DiscoveringDetails) {
            setState(State::Ready);
            emit q->ready();
        }
    }

    void onControllerError(QLowEnergyController::Error error) {
        if (error == QLowEnergyController::NoError) {
            return;
        }
        setState(State::Error);
        emit q->errorOccurred(qt_compat::mapControllerError(error),
                              controller ? controller->errorString() : QString());
    }

    void cleanupServices() {
        for (BleService* svc : serviceList) {
            delete svc;
        }
        serviceList.clear();
        serviceMap.clear();
        pendingDetails = 0;
    }

    void cleanup() {
        if (controller) {
            QObject::disconnect(controller, nullptr, q, nullptr);
            delete controller;
            controller = nullptr;
        }
        cleanupServices();
        mtuValue = 23;
    }

    BleConnection* q;
    BleDeviceInfo deviceInfo;
    QLowEnergyController* controller = nullptr;
    State currentState = State::Idle;
    QList<BleService*> serviceList;
    QHash<QString, BleService*> serviceMap;
    int pendingDetails = 0;
    int mtuValue = 23;
};

BleConnection::BleConnection(const BleDeviceInfo& info, QObject* parent)
    : QObject(parent)
    , d(new Impl(this, info)) {
}

BleConnection::~BleConnection() = default;

BleService* BleConnection::createServiceFromBackend(const BleUuid& uuid, void* backend) {
    BleService* svc = new BleService(uuid, this);
    svc->attachBackend(backend);
    return svc;
}

void BleConnection::connectToDevice() {
    d->connectToDevice();
}

void BleConnection::disconnectFromDevice() {
    d->disconnectFromDevice();
}

BleService* BleConnection::service(const BleUuid& uuid) const {
    return d->service(uuid);
}

QList<BleService*> BleConnection::services() const {
    return d->services();
}

BleConnection::State BleConnection::state() const {
    return d->state();
}

BleDeviceInfo BleConnection::deviceInfo() const {
    return d->deviceInfo;
}

int BleConnection::mtu() const {
    return d->mtu();
}

} // namespace bluetooth
} // namespace sc
