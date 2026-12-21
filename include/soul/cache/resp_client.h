#ifndef SOUL_CACHE_RESP_CLIENT_H
#define SOUL_CACHE_RESP_CLIENT_H

// ============================================================================
// resp_client.h — RESP (REdis Serialization Protocol) v2 客户端 [v3.1.0 新增]
// ============================================================================
//
// 自研零依赖 Redis 协议客户端:
//   - 不引入 hiredis (与项目"最小依赖"原则一致, 参见 kafka_adapter 设计)
//   - 基于 QTcpSocket 阻塞 IO (waitFor* 系列, 无事件循环要求)
//   - 惰性连接: 首条命令时建立连接
//   - 失败冷却: 连接失败后 cooldown 内快速失败, 避免雪崩
//   - 管道 (pipeline) 批量执行: 一次写入多条命令, 统一读取响应
//
// 协议 (RESP2):
//   请求:  *<N>\r\n$<len>\r\n<arg>\r\n ...   (数组形式的 bulk string)
//   响应:  +<simple>\r\n                     简单字符串 (如 +OK)
//          -<msg>\r\n                        错误
//          :<int>\r\n                        整数
//          $<len>\r\n<data>\r\n / $-1\r\n    bulk string / nil
//          *<N>\r\n... / *-1\r\n            数组 / nil 数组
//
// 线程模型: Thread-Safe — 内部互斥串行化所有命令 (一问一答模式)。
//
// 用法:
//   RespClient::Options opt;
//   opt.host = "127.0.0.1"; opt.port = 6379;
//   RespClient client(opt);
//   auto pong = client.ping();                          // 连接 + PING
//   auto v = client.command({"GET", "user:42"});        // bulk 或 nil
//   auto vs = client.commandPipeline({                  // 管道批量
//       {"SET", "k1", "v1"}, {"SET", "k2", "v2"}});
//
// 错误模型:
//   连接失败/断连  → Err(NotConnected / ConnectionRefused)
//   IO 超时        → Err(Timeout)
//   Redis -ERR     → Ok(RespValue{type=Error})  (协议层成功, 业务层错误)
//   协议解析失败   → Err(ParseError), 连接标记为失效并关闭

#include "soul/core/result.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sc {
namespace cache {

// ============================================================================
// RespValue — RESP 响应值
// ============================================================================

struct RespValue {
    enum class Type {
        Nil,           // $-1 / *-1
        SimpleString,  // +OK
        Error,         // -ERR ...
        Integer,       // :123
        Bulk,          // $len + payload
        Array          // *N + items
    };

    Type type = Type::Nil;
    std::string str;                 // SimpleString / Error / Bulk payload
    long long integer = 0;           // Integer
    std::vector<RespValue> items;    // Array 元素

    bool isNil() const          { return type == Type::Nil; }
    bool isError() const        { return type == Type::Error; }
    bool isSimpleString() const { return type == Type::SimpleString; }
    bool isInteger() const      { return type == Type::Integer; }
    bool isBulk() const         { return type == Type::Bulk; }
    bool isArray() const        { return type == Type::Array; }
    bool isOkStatus() const     { return type == Type::SimpleString && str == "OK"; }
};

// ============================================================================
// RespClient — 阻塞式 Redis 客户端
// ============================================================================

class RespClient {
public:
    struct Options {
        std::string host = "127.0.0.1";
        uint16_t port = 6379;
        int connectTimeoutMs = 3000;        // TCP 连接超时
        int ioTimeoutMs = 3000;             // 单条命令读写超时
        std::string password;               // 非空时连接后自动 AUTH
        int database = 0;                   // 非 0 时连接后自动 SELECT
        int reconnectCooldownMs = 500;      // 连接失败后的快速失败窗口
    };

    explicit RespClient(Options options);
    ~RespClient();

    RespClient(const RespClient&) = delete;
    RespClient& operator=(const RespClient&) = delete;

    /// @brief 执行单条命令 (惰性连接; 断连后下次调用自动重连)
    /// @param args 命令及参数, 如 {"SET", "key", "value"}
    /// @return Ok(RespValue) 协议层响应; Err 连接/IO/解析失败
    /// @note Redis 返回 -ERR 时是 Ok(Error 类型), 调用方检查 isError()
    Result<RespValue> command(const std::vector<std::string>& args);

    /// @brief 管道批量执行: 一次性写入全部命令, 统一读取全部响应
    /// @return 响应数量与 commands 一致; 任一 IO/解析失败则整体 Err
    Result<std::vector<RespValue>>
    commandPipeline(const std::vector<std::vector<std::string>>& commands);

    /// @brief 连接并执行 PING (健康检查用)
    Result<void> ping();

    /// @brief 更新连接与 IO 超时 (毫秒)
    /// @note 不影响已建立的连接, 仅作用于后续连接/命令
    void setTimeouts(int connectTimeoutMs, int ioTimeoutMs);

    /// @brief 主动断开连接 (下次命令将重建连接)
    void disconnect();

    /// @brief 当前是否持有有效连接
    bool isConnected() const;

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace cache
} // namespace sc

#endif // SOUL_CACHE_RESP_CLIENT_H
