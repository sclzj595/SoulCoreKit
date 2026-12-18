#include "soul/bluetooth/ble_scanner.h"

#include <QBluetoothDeviceDiscoveryAgent>
#include <QBluetoothDeviceInfo>
#include <QHash>
#include <QTimer>

#include "ble_qt_compat.h"

namespace sc {
namespace bluetooth {

class BleScanner::Impl {
public:
    explicit Impl(BleScanner* owner)
        : q(owner) {
        m_timeoutTimer.setSingleShot(true);
        QObject::connect(&m_timeoutTimer, &QTimer::timeout, q, [this]() {
            onTimeout();
        });
    }

    ~Impl() {
        if (agent) {
            QObject::disconnect(agent, nullptr, q, nullptr);
            if (agent->isActive()) {
                agent->stop();
            }
            delete agent;
            agent = nullptr;
        }
    }

    void start(int timeoutMs) {
        if (m_scanning) {
            return;
        }
        if (timeoutMs <= 0) {
            timeoutMs = 8000;
        }
        m_devices.clear();
        ensureAgent();

        agent->setLowEnergyDiscoveryTimeout(timeoutMs);
        m_scanning = true;
        m_timeoutTimer.start(timeoutMs);

        if (QBluetoothDeviceDiscoveryAgent::supportedDiscoveryMethods().testFlag(
                QBluetoothDeviceDiscoveryAgent::LowEnergyMethod)) {
            agent->start(QBluetoothDeviceDiscoveryAgent::LowEnergyMethod);
        } else {
            agent->start();
        }
    }

    void stop() {
        if (!m_scanning) {
            return;
        }
        m_scanning = false;
        m_timeoutTimer.stop();
        if (agent && agent->isActive()) {
            agent->stop();
        }
        emit q->finished();
    }

    bool isScanning() const {
        return m_scanning;
    }

    void setServiceFilter(const QList<BleUuid>& uuids) {
        m_filter = uuids;
        m_filterKeys.clear();
        for (const BleUuid& uuid : uuids) {
            if (uuid.isValid()) {
                m_filterKeys.append(uuid.toString());
            }
        }
    }

    QList<BleUuid> serviceFilter() const {
        return m_filter;
    }

private:
    void ensureAgent() {
        if (agent) {
            return;
        }
        agent = new QBluetoothDeviceDiscoveryAgent(q);
        QObject::connect(agent, &QBluetoothDeviceDiscoveryAgent::deviceDiscovered, q,
                         [this](const QBluetoothDeviceInfo& info) {
                             onDeviceDiscovered(info);
                         });
        QObject::connect(agent, &QBluetoothDeviceDiscoveryAgent::finished, q, [this]() {
            onFinished();
        });
        qt_compat::connectDiscoveryError(agent, q,
                                         [this](QBluetoothDeviceDiscoveryAgent::Error error) {
                                             onError(error);
                                         });
    }

    bool matchesFilter(const BleDeviceInfo& device) const {
        if (m_filterKeys.isEmpty()) {
            return true;
        }
        for (const QString& key : m_filterKeys) {
            if (device.serviceUuids.contains(key)) {
                return true;
            }
        }
        return false;
    }

    void onDeviceDiscovered(const QBluetoothDeviceInfo& info) {
        if (!m_scanning || !qt_compat::isLowEnergyDevice(info)) {
            return;
        }
        const QString address = info.address().toString();
        if (address.isEmpty()) {
            return;
        }

        const BleDeviceInfo existing = m_devices.value(address);
        BleDeviceInfo device;
        device.address = address;
        device.name = info.name().isEmpty() ? existing.name : info.name();
        device.rssi = info.rssi();
        device.connectable = true;

        const QList<QBluetoothUuid> qtServiceUuids = info.serviceUuids();
        if (qtServiceUuids.isEmpty()) {
            device.serviceUuids = existing.serviceUuids;
        } else {
            for (const QBluetoothUuid& uuid : qtServiceUuids) {
                const BleUuid converted = qt_compat::fromQtUuid(uuid);
                if (converted.isValid()) {
                    const QString text = converted.toString();
                    if (!device.serviceUuids.contains(text)) {
                        device.serviceUuids.append(text);
                    }
                }
            }
        }

        if (!matchesFilter(device)) {
            return;
        }
        m_devices.insert(address, device);
        emit q->deviceFound(device);
    }

    void onFinished() {
        if (!m_scanning) {
            return;
        }
        m_scanning = false;
        m_timeoutTimer.stop();
        emit q->finished();
    }

    void onError(QBluetoothDeviceDiscoveryAgent::Error error) {
        if (!m_scanning) {
            return;
        }
        m_scanning = false;
        m_timeoutTimer.stop();
        const QString text = agent ? agent->errorString() : QString();
        emit q->errorOccurred(qt_compat::mapDiscoveryError(error), text);
        emit q->finished();
    }

    void onTimeout() {
        if (!m_scanning) {
            return;
        }
        m_scanning = false;
        if (agent && agent->isActive()) {
            agent->stop();
        }
        emit q->finished();
    }

    BleScanner* q;
    QBluetoothDeviceDiscoveryAgent* agent = nullptr;
    QTimer m_timeoutTimer;
    bool m_scanning = false;
    QHash<QString, BleDeviceInfo> m_devices;
    QList<BleUuid> m_filter;
    QList<QString> m_filterKeys;
};

BleScanner::BleScanner(QObject* parent)
    : QObject(parent)
    , d(new Impl(this)) {
}

BleScanner::~BleScanner() = default;

void BleScanner::start(int timeoutMs) {
    d->start(timeoutMs);
}

void BleScanner::stop() {
    d->stop();
}

bool BleScanner::isScanning() const {
    return d->isScanning();
}

void BleScanner::setServiceFilter(const QList<BleUuid>& serviceUuids) {
    d->setServiceFilter(serviceUuids);
}

QList<BleUuid> BleScanner::serviceFilter() const {
    return d->serviceFilter();
}

} // namespace bluetooth
} // namespace sc
