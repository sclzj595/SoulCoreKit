#include "soul/bluetooth/ble_stream_session.h"

#include <QCryptographicHash>
#include <algorithm>

namespace sc {
namespace bluetooth {

namespace {

constexpr int kMetaPayloadSize = 1 + 8 + 2 + 32;

void appendU64LE(QByteArray& out, quint64 value) {
    for (int i = 0; i < 8; ++i) {
        out.append(static_cast<char>((value >> (8 * i)) & 0xFF));
    }
}

quint64 readU64LE(const QByteArray& data, int offset) {
    quint64 value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<quint64>(static_cast<quint8>(data.at(offset + i))) << (8 * i);
    }
    return value;
}

} // namespace

BleStreamSession::BleStreamSession(std::shared_ptr<IBleStreamTransport> transport,
                                   QObject* parent)
    : QObject(parent)
    , m_transport(std::move(transport)) {
    m_progressClock.start();
    m_retryTimer.setSingleShot(true);
    connect(&m_retryTimer, &QTimer::timeout, this, &BleStreamSession::onRetryTimeout);
    if (m_transport) {
        m_transport->setReceiveHandler([this](const BleFrame& frame) {
            onFrame(frame);
        });
    }
}

BleStreamSession::~BleStreamSession() {
    m_retryTimer.stop();
    if (m_transport) {
        m_transport->setReceiveHandler(nullptr);
    }
}

void BleStreamSession::setChunkSize(int bytes) {
    if (bytes > 0 && bytes <= 0xFFFF) {
        m_chunkSize = bytes;
    }
}

void BleStreamSession::setWindowSize(int frames) {
    if (frames > 0 && frames <= 255) {
        m_windowSize = frames;
    }
}

void BleStreamSession::setAckTimeoutMs(int ms) {
    if (ms > 0) {
        m_ackTimeoutMs = ms;
    }
}

void BleStreamSession::setMaxRetries(int retries) {
    if (retries >= 0) {
        m_maxRetries = retries;
    }
}

void BleStreamSession::setProgressIntervalMs(int ms) {
    if (ms >= 0) {
        m_progressIntervalMs = ms;
    }
}

void BleStreamSession::sendText(const QByteArray& text) {
    startSend(Kind::Text, text);
}

void BleStreamSession::sendFile(const QByteArray& data) {
    startSend(Kind::FileChunked, data);
}

void BleStreamSession::startSend(Kind kind, const QByteArray& data) {
    if (m_send.active) {
        return;
    }

    m_send = SendContext();
    m_send.active = true;
    m_send.kind = kind;
    m_send.data = data;
    m_send.totalSize = static_cast<int>(data.size());
    m_send.chunkSize = m_chunkSize;
    m_send.totalChunks = m_send.totalSize == 0
        ? 0
        : (m_send.totalSize + m_send.chunkSize - 1) / m_send.chunkSize;
    m_send.chunks.assign(static_cast<size_t>(m_send.totalChunks), ChunkState());
    if (kind == Kind::FileChunked) {
        m_send.sha256 = QCryptographicHash::hash(data, QCryptographicHash::Sha256);
    } else {
        m_send.sha256 = QByteArray(32, '\0');
    }
    m_send.retryAttempt = 0;
    m_send.currentTimeoutMs = m_ackTimeoutMs;
    m_state = State::Sending;

    reportSendProgress(true);
    sendMetaFrame();
    sendMoreChunks();

    if (m_send.totalChunks == 0) {
        finishSend(true, QString());
        return;
    }
    m_retryTimer.start(m_send.currentTimeoutMs);
}

QByteArray BleStreamSession::buildMetaPayload() const {
    QByteArray payload;
    payload.reserve(kMetaPayloadSize);
    payload.append(static_cast<char>(m_send.kind == Kind::FileChunked ? 1 : 0));
    appendU64LE(payload, static_cast<quint64>(m_send.totalSize));
    payload.append(static_cast<char>(m_send.chunkSize & 0xFF));
    payload.append(static_cast<char>((m_send.chunkSize >> 8) & 0xFF));
    payload.append(m_send.sha256);
    return payload;
}

void BleStreamSession::sendMetaFrame() {
    if (!m_transport) {
        return;
    }
    BleFrame frame;
    frame.type = FrameType::FileMeta;
    frame.seq = 0;
    frame.payload = buildMetaPayload();
    m_transport->writeFrame(frame);
}

int BleStreamSession::chunkLength(int logicalIndex) const {
    const int start = logicalIndex * m_send.chunkSize;
    return std::min(m_send.chunkSize, m_send.totalSize - start);
}

void BleStreamSession::sendChunk(int logicalIndex) {
    if (!m_transport || logicalIndex < 0 || logicalIndex >= m_send.totalChunks) {
        return;
    }
    BleFrame frame;
    frame.type = FrameType::Data;
    frame.seq = static_cast<quint8>(logicalIndex & 0xFF);
    frame.payload = m_send.data.mid(logicalIndex * m_send.chunkSize, m_send.chunkSize);
    m_send.chunks[static_cast<size_t>(logicalIndex)].sent = true;
    m_transport->writeFrame(frame);
}

void BleStreamSession::sendMoreChunks() {
    if (!m_send.active || !m_transport) {
        return;
    }
    bool sentAny = false;
    while (m_send.nextIndexToSend < m_send.totalChunks &&
           (m_send.nextIndexToSend - m_send.baseIndex) < m_windowSize) {
        sendChunk(m_send.nextIndexToSend);
        ++m_send.nextIndexToSend;
        sentAny = true;
    }
    if (sentAny && m_retryTimer.isActive()) {
        m_retryTimer.start(m_send.currentTimeoutMs);
    }
}

void BleStreamSession::sendAck() {
    if (!m_transport) {
        return;
    }
    quint8 mask = 0;
    for (int bit = 0; bit < 8; ++bit) {
        const int logical = m_recv.expectedIndex + 1 + bit;
        if (m_recv.pending.find(logical) != m_recv.pending.end()) {
            mask |= static_cast<quint8>(1u << bit);
        }
    }
    BleFrame frame;
    frame.type = FrameType::Ack;
    frame.seq = static_cast<quint8>(m_recv.expectedIndex & 0xFF);
    frame.payload.append(static_cast<char>(m_recv.expectedIndex & 0xFF));
    frame.payload.append(static_cast<char>(mask));
    m_transport->writeFrame(frame);
}

void BleStreamSession::reportSendProgress(bool force) {
    if (!force && m_lastProgressEmitMs >= 0 &&
        (m_progressClock.elapsed() - m_lastProgressEmitMs) < m_progressIntervalMs) {
        return;
    }
    m_lastProgressEmitMs = m_progressClock.elapsed();
    emit progress(m_send.ackedBytes, m_send.totalSize);
}

void BleStreamSession::reportReceiveProgress(bool force) {
    if (!force && m_lastProgressEmitMs >= 0 &&
        (m_progressClock.elapsed() - m_lastProgressEmitMs) < m_progressIntervalMs) {
        return;
    }
    m_lastProgressEmitMs = m_progressClock.elapsed();
    emit progress(static_cast<qint64>(m_recv.data.size()), m_recv.totalSize);
}

void BleStreamSession::finishSend(bool ok, const QString& errorText) {
    m_retryTimer.stop();
    m_send.active = false;
    if (ok) {
        m_state = State::Completed;
        reportSendProgress(true);
        emit completed(true, QString());
    } else {
        m_state = State::Failed;
        emit completed(false, errorText);
    }
}

void BleStreamSession::onRetryTimeout() {
    if (!m_send.active || !m_transport) {
        return;
    }
    std::vector<int> unacked;
    const int upper = std::min(m_send.nextIndexToSend, m_send.totalChunks);
    for (int i = m_send.baseIndex; i < upper; ++i) {
        if (m_send.chunks[static_cast<size_t>(i)].sent &&
            !m_send.chunks[static_cast<size_t>(i)].acked) {
            unacked.push_back(i);
        }
    }
    if (unacked.empty()) {
        if (m_send.totalChunks > 0 && m_send.baseIndex >= m_send.totalChunks) {
            finishSend(true, QString());
        }
        return;
    }
    if (m_send.retryAttempt >= m_maxRetries) {
        finishSend(false, QStringLiteral("retransmission limit exceeded"));
        return;
    }
    ++m_send.retryAttempt;
    for (int index : unacked) {
        ++m_send.chunks[static_cast<size_t>(index)].retries;
        sendChunk(index);
    }
    // 指数退避 ×1.5（至少 +1ms）
    const int doubled = m_send.currentTimeoutMs / 2;
    m_send.currentTimeoutMs += std::max(doubled, 1);
    m_retryTimer.start(m_send.currentTimeoutMs);
}

int BleStreamSession::applyAck(quint8 ackSeq, quint8 mask) {
    if (m_send.totalChunks == 0) {
        return 0;
    }
    const int baseSeq = m_send.baseIndex & 0xFF;
    const int delta = (static_cast<int>(ackSeq) - baseSeq + 256) & 0xFF;
    int ackLogical = m_send.baseIndex + delta;
    if (ackLogical > m_send.nextIndexToSend) {
        ackLogical = m_send.nextIndexToSend;
    }

    int newlyAcked = 0;
    for (int i = m_send.baseIndex; i < ackLogical; ++i) {
        if (i < 0 || i >= m_send.totalChunks) {
            continue;
        }
        ChunkState& chunk = m_send.chunks[static_cast<size_t>(i)];
        if (chunk.sent && !chunk.acked) {
            chunk.acked = true;
            m_send.ackedBytes += chunkLength(i);
            ++newlyAcked;
        }
    }
    for (int bit = 0; bit < 8; ++bit) {
        if ((mask & (1u << bit)) == 0) {
            continue;
        }
        const int logical = ackLogical + 1 + bit;
        if (logical >= m_send.nextIndexToSend || logical >= m_send.totalChunks) {
            continue;
        }
        ChunkState& chunk = m_send.chunks[static_cast<size_t>(logical)];
        if (chunk.sent && !chunk.acked) {
            chunk.acked = true;
            m_send.ackedBytes += chunkLength(logical);
            ++newlyAcked;
        }
    }
    while (m_send.baseIndex < m_send.totalChunks &&
           m_send.chunks[static_cast<size_t>(m_send.baseIndex)].acked) {
        ++m_send.baseIndex;
    }
    return newlyAcked;
}

void BleStreamSession::handleAck(const BleFrame& frame) {
    if (!m_send.active || frame.payload.size() < 2) {
        return;
    }
    const quint8 ackSeq = static_cast<quint8>(frame.payload.at(0));
    const quint8 mask = static_cast<quint8>(frame.payload.at(1));
    const int applied = applyAck(ackSeq, mask);
    if (applied > 0) {
        m_send.retryAttempt = 0;
        m_send.currentTimeoutMs = m_ackTimeoutMs;
        reportSendProgress(false);
        sendMoreChunks();
    }
    if (m_send.totalChunks > 0 && m_send.baseIndex >= m_send.totalChunks) {
        finishSend(true, QString());
        return;
    }
    if (m_send.active) {
        m_retryTimer.start(m_send.currentTimeoutMs);
    }
}

void BleStreamSession::handleMeta(const BleFrame& frame) {
    const QByteArray& payload = frame.payload;
    if (payload.size() < kMetaPayloadSize) {
        return;
    }
    const quint8 kindByte = static_cast<quint8>(payload.at(0));
    if (kindByte > 1) {
        return;
    }
    const quint64 total64 = readU64LE(payload, 1);
    if (total64 > static_cast<quint64>(0x7FFFFFFF)) {
        return;
    }
    const int chunkSize = static_cast<int>(
        static_cast<quint16>(static_cast<quint8>(payload.at(9))) |
        (static_cast<quint16>(static_cast<quint8>(payload.at(10))) << 8));
    if (chunkSize <= 0) {
        return;
    }

    m_recv = ReceiveContext();
    m_recv.active = true;
    m_recv.kind = kindByte == 1 ? Kind::FileChunked : Kind::Text;
    m_recv.totalSize = static_cast<int>(total64);
    m_recv.chunkSize = chunkSize;
    m_recv.totalChunks = m_recv.totalSize == 0
        ? 0
        : (m_recv.totalSize + m_recv.chunkSize - 1) / m_recv.chunkSize;
    m_recv.sha256 = payload.mid(11, 32);
    m_recv.expectedIndex = 0;
    m_state = State::Receiving;
    reportReceiveProgress(true);

    if (m_recv.totalChunks == 0) {
        finalizeReceive();
    }
}

void BleStreamSession::handleData(const BleFrame& frame) {
    if (!m_recv.active || m_recv.totalChunks == 0) {
        // 会话未开始或已收完：重复/迟到 DATA 帧仍需回当前累计 ACK。
        // 若静默丢弃，发送端尾部 ACK 一旦丢失将重传到重试耗尽也无法收敛（死锁）。
        sendAck();
        return;
    }
    const int delta = (static_cast<int>(frame.seq) - (m_recv.expectedIndex & 0xFF) + 256) & 0xFF;
    const int logical = m_recv.expectedIndex + delta;

    if (logical >= m_recv.totalChunks) {
        // 已超出本次传输范围的重复/迟到帧：仍回 ACK 便于对端收敛
        sendAck();
        return;
    }

    if (logical == m_recv.expectedIndex) {
        m_recv.data.append(frame.payload);
        ++m_recv.expectedIndex;
        while (true) {
            const auto it = m_recv.pending.find(m_recv.expectedIndex);
            if (it == m_recv.pending.end()) {
                break;
            }
            m_recv.data.append(it->second);
            m_recv.pending.erase(it);
            ++m_recv.expectedIndex;
        }
    } else if (m_recv.pending.find(logical) == m_recv.pending.end()) {
        m_recv.pending.emplace(logical, frame.payload);
    }

    sendAck();
    reportReceiveProgress(false);

    if (m_recv.expectedIndex >= m_recv.totalChunks) {
        finalizeReceive();
    }
}

void BleStreamSession::finalizeReceive() {
    const bool sizeOk = (m_recv.data.size() == m_recv.totalSize);
    bool hashOk = true;
    if (m_recv.kind == Kind::FileChunked) {
        hashOk = (QCryptographicHash::hash(m_recv.data, QCryptographicHash::Sha256) == m_recv.sha256);
    }

    m_recv.checksumVerified = sizeOk && hashOk;
    m_recv.active = false;

    if (m_recv.checksumVerified) {
        m_state = State::Completed;
        emit dataReceived(m_recv.data, true);
        reportReceiveProgress(true);
        emit completed(true, QString());
    } else {
        m_state = State::Failed;
        emit dataReceived(m_recv.data, false);
        emit completed(false, sizeOk ? QStringLiteral("sha256 mismatch")
                                     : QStringLiteral("size mismatch"));
    }
}

void BleStreamSession::handleCancel(const BleFrame& frame) {
    Q_UNUSED(frame);
    m_retryTimer.stop();
    bool wasActive = false;
    if (m_send.active) {
        m_send.active = false;
        wasActive = true;
    }
    if (m_recv.active) {
        m_recv.active = false;
        m_recv.pending.clear();
        wasActive = true;
    }
    if (wasActive) {
        m_state = State::Cancelled;
        emit completed(false, QStringLiteral("cancelled by peer"));
    }
}

void BleStreamSession::onFrame(const BleFrame& frame) {
    switch (frame.type) {
    case FrameType::FileMeta:
        handleMeta(frame);
        break;
    case FrameType::Data:
        handleData(frame);
        break;
    case FrameType::Ack:
        handleAck(frame);
        break;
    case FrameType::Cancel:
        handleCancel(frame);
        break;
    case FrameType::Ctrl:
        break;
    }
}

void BleStreamSession::cancel() {
    if (m_send.active) {
        m_retryTimer.stop();
        m_send.active = false;
        m_state = State::Cancelled;
        if (m_transport) {
            BleFrame frame;
            frame.type = FrameType::Cancel;
            frame.seq = static_cast<quint8>(m_send.baseIndex & 0xFF);
            m_transport->writeFrame(frame);
        }
        emit completed(false, QStringLiteral("cancelled"));
        return;
    }
    if (m_recv.active) {
        m_recv.active = false;
        m_recv.pending.clear();
        m_state = State::Cancelled;
        if (m_transport) {
            BleFrame frame;
            frame.type = FrameType::Cancel;
            m_transport->writeFrame(frame);
        }
        emit completed(false, QStringLiteral("cancelled"));
    }
}

} // namespace bluetooth
} // namespace sc
