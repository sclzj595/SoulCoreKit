/**
 * @file ble_stream_session.h
 * @brief BLE 流会话（文本 + 小文件分片传输）
 * @details 基于 BleFrameEncoder/BleFrameDecoder 的帧协议实现：
 *          分片、滑动窗口 ACK（累计 ACK + 位图选择确认）、超时指数退避重发、
 *          SHA-256 完整性校验、进度节流、取消。
 *          传输通道通过 IBleStreamTransport 注入，测试可替换为 fake transport。
 * @author SoulCoreKit Team
 * @date 2026-12-17
 * @version 1.0.0
 * @copyright MIT License
 */
#ifndef SOUL_BLUETOOTH_BLE_STREAM_SESSION_H
#define SOUL_BLUETOOTH_BLE_STREAM_SESSION_H

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>
#include <functional>
#include <map>
#include <memory>
#include <vector>
#include "soul/bluetooth/bluetooth_global.h"
#include "soul/bluetooth/ble_frame_codec.h"

namespace sc {
namespace bluetooth {

inline constexpr int kDefaultChunkSize = 180;
inline constexpr int kFallbackChunkSize = 20;          ///< MTU 未协商成功时的保守降级值
inline constexpr int kDefaultWindowSize = 4;
inline constexpr int kDefaultAckTimeoutMs = 500;
inline constexpr int kDefaultMaxRetries = 3;
inline constexpr int kDefaultProgressIntervalMs = 100;

/// @brief 流会话传输抽象（生产环境由 GATT 写/Notify 实现，测试注入 fake）
class IBleStreamTransport {
public:
    virtual ~IBleStreamTransport() = default;

    /// @brief 发送一帧
    virtual void writeFrame(const BleFrame& frame) = 0;

    /// @brief 注册接收回调（传 nullptr 解除）
    virtual void setReceiveHandler(std::function<void(const BleFrame&)> handler) = 0;
};

/// @brief BLE 流会话
///
/// 支持文本与小文件的分片发送与接收：
/// - 发送：FileMeta 帧 → 滑动窗口 DATA 帧 → 等待 ACK；超时重发；完成后发出 completed(true)
/// - 接收：按 FileMeta 记录总长度/分片大小/SHA-256 → 乱序缓存重排 → 逐帧 ACK →
///         收齐后校验 SHA-256 并发出 dataReceived / completed
class SC_BLUETOOTH_EXPORT BleStreamSession : public QObject {
    Q_OBJECT
public:
    enum class Kind { Text, FileChunked };
    enum class State { Idle, Sending, Receiving, Completed, Failed, Cancelled };

    explicit BleStreamSession(std::shared_ptr<IBleStreamTransport> transport,
                              QObject* parent = nullptr);
    ~BleStreamSession() override;

    // --- 参数配置 ---
    void setChunkSize(int bytes);
    void setWindowSize(int frames);
    void setAckTimeoutMs(int ms);
    void setMaxRetries(int retries);
    void setProgressIntervalMs(int ms);

    int chunkSize() const { return m_chunkSize; }
    int windowSize() const { return m_windowSize; }
    State state() const { return m_state; }

    // --- 接收结果 ---
    Kind receivedKind() const { return m_recv.kind; }
    QByteArray receivedData() const { return m_recv.data; }
    bool checksumVerified() const { return m_recv.checksumVerified; }

    // --- 发送操作 ---
    /// @brief 发送文本；会先发送 FileMeta 帧再分片 Data
    void sendText(const QByteArray& text);
    /// @brief 发送小文件；内部计算 SHA-256 并随 FileMeta 下发，接收端全量校验
    void sendFile(const QByteArray& data);
    /// @brief 取消当前会话：立即清空窗口/重发队列并通知对端
    void cancel();

signals:
    void progress(qint64 sent, qint64 total);
    void completed(bool ok, const QString& errorText);
    void dataReceived(const QByteArray& data, bool checksumOk);

private slots:
    void onRetryTimeout();

private:
    struct ChunkState {
        bool sent = false;
        bool acked = false;
        int retries = 0;
    };

    struct SendContext {
        bool active = false;
        Kind kind = Kind::Text;
        QByteArray data;
        QByteArray sha256;
        int totalSize = 0;
        int chunkSize = kDefaultChunkSize;
        int totalChunks = 0;
        int baseIndex = 0;
        int nextIndexToSend = 0;
        qint64 ackedBytes = 0;
        int retryAttempt = 0;
        int currentTimeoutMs = kDefaultAckTimeoutMs;
        std::vector<ChunkState> chunks;
    };

    struct ReceiveContext {
        bool active = false;
        Kind kind = Kind::Text;
        int totalSize = 0;
        int chunkSize = kDefaultChunkSize;
        int totalChunks = 0;
        QByteArray sha256;
        int expectedIndex = 0;
        QByteArray data;
        std::map<int, QByteArray> pending;
        bool checksumVerified = false;
    };

    void onFrame(const BleFrame& frame);
    void handleMeta(const BleFrame& frame);
    void handleData(const BleFrame& frame);
    void handleAck(const BleFrame& frame);
    void handleCancel(const BleFrame& frame);

    void startSend(Kind kind, const QByteArray& data);
    QByteArray buildMetaPayload() const;
    void sendMetaFrame();
    void sendMoreChunks();
    void sendChunk(int logicalIndex);
    void sendAck();
    void finishSend(bool ok, const QString& errorText);
    void finalizeReceive();
    void reportSendProgress(bool force);
    void reportReceiveProgress(bool force);
    int chunkLength(int logicalIndex) const;
    int applyAck(quint8 ackSeq, quint8 mask);

    std::shared_ptr<IBleStreamTransport> m_transport;
    QTimer m_retryTimer;
    QElapsedTimer m_progressClock;
    qint64 m_lastProgressEmitMs = -1;

    int m_chunkSize = kDefaultChunkSize;
    int m_windowSize = kDefaultWindowSize;
    int m_ackTimeoutMs = kDefaultAckTimeoutMs;
    int m_maxRetries = kDefaultMaxRetries;
    int m_progressIntervalMs = kDefaultProgressIntervalMs;

    State m_state = State::Idle;
    SendContext m_send;
    ReceiveContext m_recv;
};

} // namespace bluetooth
} // namespace sc

#endif // SOUL_BLUETOOTH_BLE_STREAM_SESSION_H
