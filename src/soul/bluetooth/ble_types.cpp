#include "soul/bluetooth/ble_types.h"

namespace sc {
namespace bluetooth {

namespace {

const QString kBluetoothBaseSuffix = QStringLiteral("00001000800000805f9b34fb");

QString normalizeHex(const QString& text) {
    QString s = text.trimmed().toLower();
    s.remove(QLatin1Char('-'));
    s.remove(QLatin1Char('{'));
    s.remove(QLatin1Char('}'));
    s.remove(QLatin1Char(' '));
    if (s.startsWith(QStringLiteral("0x"))) {
        s.remove(0, 2);
    }
    return s;
}

} // namespace

BleUuid::BleUuid(quint16 shortUuid)
    : m_valid(true), m_isShort(true), m_short(shortUuid) {
}

BleUuid::BleUuid(const QString& uuid) {
    const QString hex = normalizeHex(uuid);
    if (hex.size() == 4) {
        bool ok = false;
        const uint value = hex.toUInt(&ok, 16);
        if (ok) {
            m_valid = true;
            m_isShort = true;
            m_short = static_cast<quint16>(value);
        }
        return;
    }
    if (hex.size() == 32) {
        // 蓝牙基础 UUID: 0000xxxx-0000-1000-8000-00805F9B34FB → 归一化为 16 位短 UUID
        if (hex.endsWith(kBluetoothBaseSuffix) && hex.startsWith(QStringLiteral("0000"))) {
            bool ok = false;
            const uint value = hex.mid(4, 4).toUInt(&ok, 16);
            if (ok) {
                m_valid = true;
                m_isShort = true;
                m_short = static_cast<quint16>(value);
            }
            return;
        }
        m_valid = true;
        m_isShort = false;
        m_hex = hex;
    }
}

QString BleUuid::toString() const {
    if (!m_valid) {
        return QString();
    }
    if (m_isShort) {
        return QString::number(m_short, 16).rightJustified(4, QLatin1Char('0'));
    }
    return QStringLiteral("%1-%2-%3-%4-%5")
        .arg(m_hex.mid(0, 8))
        .arg(m_hex.mid(8, 4))
        .arg(m_hex.mid(12, 4))
        .arg(m_hex.mid(16, 4))
        .arg(m_hex.mid(20, 12));
}

bool BleUuid::operator==(const BleUuid& other) const {
    if (m_valid != other.m_valid) {
        return false;
    }
    if (!m_valid) {
        return true;
    }
    if (m_isShort != other.m_isShort) {
        return false;
    }
    return m_isShort ? (m_short == other.m_short) : (m_hex == other.m_hex);
}

} // namespace bluetooth
} // namespace sc
