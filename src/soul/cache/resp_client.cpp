// ============================================================================
// resp_client.cpp — RESP v2 客户端实现 [v3.1.0]
// ============================================================================
//
// 实现要点:
//   - QTcpSocket 阻塞模式: waitForConnected / waitForReadyRead /
//     waitForBytesWritten, 不依赖事件循环
//   - 解析器带内部缓冲 (m_buffer), 支持响应分片到达
//   - IO 失败后立即关闭 socket, 下次命令触发重连 (受冷却窗口约束)

#include "soul/cache/resp_client.h"

#include <QTcpSocket>
#include <QElapsedTimer>
#include <chrono>
#include <mutex>

namespace sc {
namespace cache {

// ============================================================================
// Impl
// ============================================================================

class RespClient::Impl {
public:
    explicit Impl(Options options) : m_options(std::move(options)) {}

    ~Impl() { closeSocket(); }

    Result<RespValue> command(const std::vector<std::string>& args) {
        std::lock_guard lock(m_mutex);
        if (args.empty()) {
            return Result<RespValue>::err(
                Error(ErrorCode::InvalidArgument, "RESP command requires at least one argument"));
        }
        auto connected = ensureConnected();
        if (connected.isErr()) return Result<RespValue>::err(connected.unwrapErr());

        const QByteArray encoded = encodeCommand(args);
        if (!writeAll(encoded)) return ioError("write command");

        auto reply = readReply();
        if (reply.isErr()) return Result<RespValue>::err(reply.unwrapErr());
        return Result<RespValue>::ok(reply.unwrap());
    }

    Result<std::vector<RespValue>>
    commandPipeline(const std::vector<std::vector<std::string>>& commands) {
        std::lock_guard lock(m_mutex);
        if (commands.empty()) {
            return Result<std::vector<RespValue>>::ok({});
        }
        auto connected = ensureConnected();
        if (connected.isErr()) {
            return Result<std::vector<RespValue>>::err(connected.unwrapErr());
        }

        // 编码全部命令 (校验空命令)
        QByteArray payload;
        for (const auto& args : commands) {
            if (args.empty()) {
                return Result<std::vector<RespValue>>::err(
                    Error(ErrorCode::InvalidArgument,
                          "RESP pipeline contains empty command"));
            }
            payload += encodeCommand(args);
        }
        if (!writeAll(payload)) {
            return Result<std::vector<RespValue>>::err(lastIoError());
        }

        // 逐条读取响应
        std::vector<RespValue> replies;
        replies.reserve(commands.size());
        for (std::size_t i = 0; i < commands.size(); ++i) {
            auto reply = readReply();
            if (reply.isErr()) {
                return Result<std::vector<RespValue>>::err(reply.unwrapErr());
            }
            replies.push_back(reply.unwrap());
        }
        return Result<std::vector<RespValue>>::ok(std::move(replies));
    }

    Result<void> ping() {
        auto reply = command({"PING"});
        if (reply.isErr()) return Result<void>::err(reply.unwrapErr());
        const RespValue& v = reply.unwrap();
        if (v.isError()) {
            return Result<void>::err(
                Error(ErrorCode::DatabaseError, "Redis PING failed: " + v.str));
        }
        return Result<void>::ok();
    }

    void setTimeouts(int connectMs, int ioMs) {
        std::lock_guard lock(m_mutex);
        m_options.connectTimeoutMs = connectMs;
        m_options.ioTimeoutMs = ioMs;
    }

    void disconnect() {
        std::lock_guard lock(m_mutex);
        closeSocket();
    }

    bool isConnected() const {
        std::lock_guard lock(m_mutex);
        return m_socket && m_socket->state() == QAbstractSocket::ConnectedState;
    }

private:
    // === 连接管理 ===

    Result<void> ensureConnected() {
        if (m_socket && m_socket->state() == QAbstractSocket::ConnectedState) {
            return Result<void>::ok();
        }
        closeSocket();

        // 失败冷却: 避免后端宕机时每次调用都等待完整连接超时
        if (m_lastFailure.isValid()) {
            const qint64 elapsed = m_lastFailure.elapsed();
            if (elapsed < m_options.reconnectCooldownMs) {
                return Result<void>::err(
                    Error(ErrorCode::NotConnected,
                          "Redis backend unavailable (cooldown " +
                              std::to_string(m_options.reconnectCooldownMs - elapsed) + "ms): " +
                              m_options.host + ":" + std::to_string(m_options.port)));
            }
        }

        m_socket = std::make_unique<QTcpSocket>();
        m_socket->connectToHost(QString::fromStdString(m_options.host),
                                m_options.port);
        if (!m_socket->waitForConnected(m_options.connectTimeoutMs)) {
            m_lastFailure.start();
            const QString errStr = m_socket->errorString();
            closeSocket();
            return Result<void>::err(
                Error(ErrorCode::ConnectionRefused,
                      "Redis connect failed (" + m_options.host + ":" +
                          std::to_string(m_options.port) + "): " + errStr.toStdString()));
        }
        m_buffer.clear();
        m_lastFailure.invalidate();

        // 认证 / 选库 (协议顺序: AUTH → SELECT, 与 redis-cli 一致)
        if (!m_options.password.empty()) {
            auto authReply = roundTrip({"AUTH", m_options.password});
            if (authReply.isErr()) return Result<void>::err(authReply.unwrapErr());
            const RespValue& v = authReply.unwrap();
            if (v.isError() || !v.isSimpleString()) {
                closeSocket();
                return Result<void>::err(
                    Error(ErrorCode::AuthError, "Redis AUTH failed: " + v.str));
            }
        }
        if (m_options.database != 0) {
            auto selectReply = roundTrip(
                {"SELECT", std::to_string(m_options.database)});
            if (selectReply.isErr()) return Result<void>::err(selectReply.unwrapErr());
            const RespValue& v = selectReply.unwrap();
            if (v.isError()) {
                closeSocket();
                return Result<void>::err(
                    Error(ErrorCode::InvalidArgument, "Redis SELECT failed: " + v.str));
            }
        }
        return Result<void>::ok();
    }

    /// 连接已建立前提下的单命令往返 (用于 AUTH/SELECT 握手)
    Result<RespValue> roundTrip(const std::vector<std::string>& args) {
        if (!writeAll(encodeCommand(args))) return ioError("write handshake");
        auto reply = readReply();
        if (reply.isErr()) return reply;
        return reply;
    }

    void closeSocket() {
        if (m_socket) {
            m_socket->abort();
            m_socket.reset();
        }
        m_buffer.clear();
    }

    // === 编码 ===

    static QByteArray encodeCommand(const std::vector<std::string>& args) {
        QByteArray out;
        out += '*' + QByteArray::number(static_cast<qint64>(args.size())) + "\r\n";
        for (const auto& arg : args) {
            out += '$' + QByteArray::number(static_cast<qint64>(arg.size())) + "\r\n";
            out += QByteArray::fromRawData(arg.data(), static_cast<int>(arg.size()));
            out += "\r\n";
        }
        return out;
    }

    // === IO ===

    Error lastIoError() const {
        const QString errStr = m_socket ? m_socket->errorString() : QStringLiteral("socket closed");
        return Error(ErrorCode::NetworkError, "Redis IO failure: " + errStr.toStdString());
    }

    /// 失败时由调用方统一通过 ioError() 取错误; 此处返回 bool
    bool writeAll(const QByteArray& payload) {
        if (!m_socket) return false;
        qint64 written = 0;
        while (written < payload.size()) {
            const qint64 n = m_socket->write(payload.constData() + written,
                                             payload.size() - written);
            if (n < 0) { markIoFailure(); return false; }
            written += n;
        }
        if (!m_socket->waitForBytesWritten(m_options.ioTimeoutMs)) {
            markIoFailure();
            return false;
        }
        return true;
    }

    /// IO 失败: 记录失败时间并关闭连接 (下次命令重连)
    void markIoFailure() {
        m_lastFailure.start();
        closeSocket();
    }

    /// 统一的 IO 失败错误 (调用前 markIoFailure 已执行)
    Error ioError(const char* what) {
        return Error(ErrorCode::NetworkError,
                     std::string("Redis ") + what + " failed (connection reset): " +
                         m_options.host + ":" + std::to_string(m_options.port));
    }

    // === 解析 ===

    /// 从 socket 读取完整一行 (\r\n 结尾), 去除行尾符
    Result<std::string> readLine() {
        forever {
            const int idx = m_buffer.indexOf("\r\n");
            if (idx >= 0) {
                const std::string line(m_buffer.constData(), static_cast<std::size_t>(idx));
                m_buffer.remove(0, idx + 2);
                return Result<std::string>::ok(line);
            }
            if (!fillBuffer()) {
                return Result<std::string>::err(
                    Error(ErrorCode::Timeout, "Redis read timeout waiting for line"));
            }
        }
    }

    /// 从 socket 精确读取 n 字节 (bulk payload, 不含尾部 \r\n)
    Result<std::string> readBytes(std::size_t n) {
        while (static_cast<std::size_t>(m_buffer.size()) < n) {
            if (!fillBuffer()) {
                return Result<std::string>::err(
                    Error(ErrorCode::Timeout, "Redis read timeout waiting for bulk payload"));
            }
        }
        const std::string data(m_buffer.constData(), n);
        m_buffer.remove(0, static_cast<int>(n));
        return Result<std::string>::ok(data);
    }

    /// 消费 bulk 尾部的 \r\n
    Result<void> consumeCRLF() {
        while (m_buffer.size() < 2) {
            if (!fillBuffer()) {
                return Result<void>::err(
                    Error(ErrorCode::Timeout, "Redis read timeout waiting for CRLF"));
            }
        }
        if (m_buffer.at(0) != '\r' || m_buffer.at(1) != '\n') {
            markIoFailure();
            return Result<void>::err(
                Error(ErrorCode::ParseError, "RESP protocol error: expected CRLF after bulk"));
        }
        m_buffer.remove(0, 2);
        return Result<void>::ok();
    }

    /// 阻塞等待至少 1 字节新数据到达 (超时返回 false 并 markIoFailure)
    bool fillBuffer() {
        if (!m_socket) return false;
        if (m_socket->state() != QAbstractSocket::ConnectedState) {
            markIoFailure();
            return false;
        }
        if (!m_socket->waitForReadyRead(m_options.ioTimeoutMs)) {
            if (m_socket->state() != QAbstractSocket::ConnectedState ||
                m_socket->error() != QAbstractSocket::SocketTimeoutError) {
                markIoFailure();
            }
            return false;
        }
        m_buffer += m_socket->readAll();
        return !m_buffer.isEmpty();
    }

    /// 解析一个完整 RESP 响应 (递归)
    Result<RespValue> readReply() {
        auto lineResult = readLine();
        if (lineResult.isErr()) return Result<RespValue>::err(lineResult.unwrapErr());
        const std::string& line = lineResult.unwrap();
        if (line.empty()) {
            markIoFailure();
            return Result<RespValue>::err(
                Error(ErrorCode::ParseError, "RESP protocol error: empty line"));
        }

        RespValue value;
        switch (line[0]) {
        case '+':  // 简单字符串
            value.type = RespValue::Type::SimpleString;
            value.str = line.substr(1);
            break;
        case '-':  // 错误
            value.type = RespValue::Type::Error;
            value.str = line.substr(1);
            break;
        case ':':  // 整数
            value.type = RespValue::Type::Integer;
            value.integer = parseInteger(line.substr(1));
            break;
        case '$': {  // bulk string / nil
            const long long len = parseInteger(line.substr(1));
            if (len < 0) {
                value.type = RespValue::Type::Nil;
                break;
            }
            value.type = RespValue::Type::Bulk;
            auto data = readBytes(static_cast<std::size_t>(len));
            if (data.isErr()) return Result<RespValue>::err(data.unwrapErr());
            value.str = data.unwrap();
            auto crlf = consumeCRLF();
            if (crlf.isErr()) return Result<RespValue>::err(crlf.unwrapErr());
            break;
        }
        case '*': {  // 数组 / nil 数组
            const long long count = parseInteger(line.substr(1));
            if (count < 0) {
                value.type = RespValue::Type::Nil;
                break;
            }
            value.type = RespValue::Type::Array;
            value.items.reserve(static_cast<std::size_t>(count));
            for (long long i = 0; i < count; ++i) {
                auto item = readReply();
                if (item.isErr()) return Result<RespValue>::err(item.unwrapErr());
                value.items.push_back(item.unwrap());
            }
            break;
        }
        default:
            markIoFailure();
            return Result<RespValue>::err(
                Error(ErrorCode::ParseError,
                      std::string("RESP protocol error: unknown reply type '") +
                          line[0] + "'"));
        }
        return Result<RespValue>::ok(std::move(value));
    }

    static long long parseInteger(const std::string& s) {
        if (s.empty()) return 0;
        try {
            return std::stoll(s);
        // Blanket catch: malformed numeric header parsed leniently as 0 (invalid bulk/array length yields empty value)
        } catch (...) {
            return 0;
        }
    }

    // === 状态 ===

    Options m_options;
    std::unique_ptr<QTcpSocket> m_socket;    QByteArray m_buffer;             // 未消费的接收缓冲
    QElapsedTimer m_lastFailure;     // 最近一次连接/IO 失败时间 (失效=无冷却)
    mutable std::mutex m_mutex;
};

// ============================================================================
// RespClient 公共接口
// ============================================================================

RespClient::RespClient(Options options)
    : m_impl(std::make_unique<Impl>(std::move(options))) {}

RespClient::~RespClient() = default;

Result<RespValue> RespClient::command(const std::vector<std::string>& args) {
    return m_impl->command(args);
}

Result<std::vector<RespValue>>
RespClient::commandPipeline(const std::vector<std::vector<std::string>>& commands) {
    return m_impl->commandPipeline(commands);
}

Result<void> RespClient::ping() {
    return m_impl->ping();
}

void RespClient::setTimeouts(int connectTimeoutMs, int ioTimeoutMs) {
    m_impl->setTimeouts(connectTimeoutMs, ioTimeoutMs);
}

void RespClient::disconnect() {
    m_impl->disconnect();
}

bool RespClient::isConnected() const {
    return m_impl->isConnected();
}

} // namespace cache
} // namespace sc
