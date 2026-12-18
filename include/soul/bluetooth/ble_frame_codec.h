/**
 * @file ble_frame_codec.h
 * @brief BLE 帧编解码器
 * @details 帧格式: SOF(0xAA 0x55) + LEN(u16 LE) + SEQ(u8) + TYPE(u8) + PAYLOAD + CRC16(u16 LE)
 *          CRC16-CCITT-FALSE (poly 0x1021, init 0xFFFF)，校验范围从 LEN 字段到 PAYLOAD 末尾。
 *          纯逻辑实现，不依赖 QtBluetooth，可无硬件单测。
 * @author SoulCoreKit Team
 * @date 2026-12-17
 * @version 1.0.0
 * @copyright MIT License
 */
#ifndef SOUL_BLUETOOTH_BLE_FRAME_CODEC_H
#define SOUL_BLUETOOTH_BLE_FRAME_CODEC_H

#include <QByteArray>
#include <QtGlobal>
#include <vector>
#include "soul/bluetooth/bluetooth_global.h"

namespace sc {
namespace bluetooth {

inline constexpr quint8 kFrameSof0 = 0xAA;
inline constexpr quint8 kFrameSof1 = 0x55;
inline constexpr int kFrameHeaderSize = 6;    ///< SOF(2) + LEN(2) + SEQ(1) + TYPE(1)
inline constexpr int kFrameOverhead = 8;      ///< 帧头 + CRC(2)
inline constexpr int kDefaultMaxPayloadSize = 4096;

/// @brief 帧类型
enum class FrameType : quint8 {
    Data = 0x01,
    Ack = 0x02,
    Ctrl = 0x03,
    FileMeta = 0x04,
    Cancel = 0x05
};

/// @brief 解码后的完整帧
struct BleFrame {
    FrameType type = FrameType::Data;
    quint8 seq = 0;
    QByteArray payload;

    bool operator==(const BleFrame& other) const {
        return type == other.type && seq == other.seq && payload == other.payload;
    }
    bool operator!=(const BleFrame& other) const { return !(*this == other); }
};

/// @brief BLE 帧编码器
class SC_BLUETOOTH_EXPORT BleFrameEncoder {
public:
    explicit BleFrameEncoder(int maxPayloadSize = kDefaultMaxPayloadSize);

    /// @brief 编码一帧；payload 超过上限时返回空 QByteArray
    QByteArray encode(FrameType type, quint8 seq, const QByteArray& payload) const;

    int maxPayloadSize() const { return m_maxPayloadSize; }

    /// @brief CRC16-CCITT-FALSE
    static quint16 crc16(const QByteArray& data, int offset = 0, int length = -1);

private:
    int m_maxPayloadSize;
};

/// @brief BLE 帧解码器
///
/// 内部维护待处理缓冲与读偏移，支持粘包 / 半包 / 坏帧重同步。
class SC_BLUETOOTH_EXPORT BleFrameDecoder {
public:
    explicit BleFrameDecoder(int maxPayloadSize = kDefaultMaxPayloadSize);

    /// @brief 追加原始字节流
    void feed(const QByteArray& raw);

    /// @brief 取出当前可解析的全部完整帧；坏帧计入 errorCount 并自动重同步
    std::vector<BleFrame> takeFrames();

    quint32 errorCount() const { return m_errorCount; }
    int bufferedBytes() const;
    void reset();

private:
    QByteArray m_buffer;
    int m_readOffset = 0;
    int m_maxPayloadSize;
    quint32 m_errorCount = 0;
};

} // namespace bluetooth
} // namespace sc

#endif // SOUL_BLUETOOTH_BLE_FRAME_CODEC_H
