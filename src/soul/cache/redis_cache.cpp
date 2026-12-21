// ============================================================================
// redis_cache.cpp — Redis Cache Adapter 完整实现 [v3.1.0]
// ============================================================================
//
// v2.9.2: 接口 + Stub (等待 hiredis)
// v3.1.0: 完整实现落地 — 自研 RESP v2 客户端 (resp_client.h), 零外部依赖
//
// 命令映射:
//   get       → GET key                        (bulk / nil)
//   put       → SET key value [PX ttl]         (+OK)
//   remove    → DEL key                        (:n)
//   contains  → EXISTS key                     (:0/:1)
//   clear     → SCAN MATCH prefix* + DEL 批量  (前缀安全, 不用 FLUSHDB)
//   getMany   → MGET k1 k2 ...                 (array)
//   putMany   → pipeline SET ...               (批量写)
//   size      → DBSIZE                         (:n, 整库快照)
//   ping      → PING                           (+PONG)
//
// 失败模型 (对齐 icache.h v2.9.2 契约):
//   后端不可用 → Err(NotConnected / ConnectionRefused / Timeout)
//   未命中     → Ok(nullopt)
//   Redis -ERR → Err(DatabaseError)

#include "soul/cache/redis_cache.h"
#include "soul/core/health.h"

#include <chrono>

namespace sc {
namespace cache {

namespace {

/// 解析连接字符串: "tcp://host:port" / "host:port" / "host"
/// @return {host, port}; 解析失败返回空 host
std::pair<std::string, uint16_t> parseConnectionString(const std::string& cs) {
    std::string s = cs;
    if (s.rfind("tcp://", 0) == 0) {
        s = s.substr(6);
    } else if (s.rfind("unix://", 0) == 0) {
        return {"", 0};  // 不支持 unix socket (QTcpSocket 限制)
    }
    // 去掉尾部路径 (如 "host:port/db")
    const auto slash = s.find('/');
    if (slash != std::string::npos) s = s.substr(0, slash);

    // IPv6 字面量 [::1]:6379
    if (!s.empty() && s[0] == '[') {
        const auto close = s.find(']');
        if (close != std::string::npos) {
            std::string host = s.substr(1, close - 1);
            uint16_t port = 6379;
            if (close + 1 < s.size() && s[close + 1] == ':') {
                port = static_cast<uint16_t>(
                    std::strtoul(s.substr(close + 2).c_str(), nullptr, 10));
            }
            return {host, port == 0 ? 6379 : port};
        }
    }

    const auto colon = s.rfind(':');
    if (colon == std::string::npos) {
        return {s, 6379};
    }
    const std::string host = s.substr(0, colon);
    const unsigned long port = std::strtoul(s.substr(colon + 1).c_str(), nullptr, 10);
    if (port == 0 || port > 65535) return {host, 6379};
    return {host, static_cast<uint16_t>(port)};
}

constexpr int kScanBatchSize = 100;

} // namespace

// ============================================================================
// 构造 / 析构
// ============================================================================

RedisCache::RedisCache(const std::string& connectionString)
    : m_connectionString(connectionString) {
    const auto [host, port] = parseConnectionString(connectionString);
    RespClient::Options options;
    options.host = host.empty() ? "invalid-host" : host;
    options.port = port;
    m_client = std::make_unique<RespClient>(std::move(options));
    m_stats.name = "RedisCache(" + connectionString + ")";
}

RedisCache::~RedisCache() = default;

std::string RedisCache::makeKey(const std::string& key) const {
    std::lock_guard lock(m_mutex);
    if (m_keyPrefix.empty()) return key;
    return m_keyPrefix + key;
}

void RedisCache::setKeyPrefix(const std::string& prefix) {
    std::lock_guard lock(m_mutex);
    m_keyPrefix = prefix;
}

void RedisCache::setDefaultTtl(std::optional<std::chrono::milliseconds> ttl) {
    std::lock_guard lock(m_mutex);
    m_defaultTtl = ttl;
}

void RedisCache::setTimeouts(int connectTimeoutMs, int ioTimeoutMs) {
    m_client->setTimeouts(connectTimeoutMs, ioTimeoutMs);
}

// ============================================================================
// 内部辅助 — 错误统一出口 / TTL 解析 / SCAN
// ============================================================================

template<typename T>
Result<T> RedisCache::backendError(const Error& error) {
    {
        std::lock_guard lock(m_mutex);
        m_stats.errorCount++;
        m_stats.lastError = error.message().toStdString();
    }
    return Result<T>::err(error);
}

template<typename T>
Result<T> RedisCache::redisError(const RespValue& reply) {
    const std::string msg = "Redis error: " + reply.str;
    {
        std::lock_guard lock(m_mutex);
        m_stats.errorCount++;
        m_stats.lastError = msg;
    }
    return Result<T>::err(Error(ErrorCode::DatabaseError, msg));
}

Result<std::vector<std::string>> RedisCache::scanKeys(const std::string& pattern) {
    std::vector<std::string> keys;
    std::string cursor = "0";
    do {
        auto reply = m_client->command(
            {"SCAN", cursor, "MATCH", pattern,
             "COUNT", std::to_string(kScanBatchSize)});
        if (reply.isErr()) {
            return backendError<std::vector<std::string>>(reply.unwrapErr());
        }
        const RespValue& v = reply.unwrap();
        if (v.isError()) return redisError<std::vector<std::string>>(v);
        if (!v.isArray() || v.items.size() != 2 || !v.items[0].isBulk() ||
            !v.items[1].isArray()) {
            return backendError<std::vector<std::string>>(
                Error(ErrorCode::ParseError, "Malformed SCAN reply"));
        }
        cursor = v.items[0].str;
        for (const auto& k : v.items[1].items) {
            if (k.isBulk()) keys.push_back(k.str);
        }
    } while (cursor != "0");
    return Result<std::vector<std::string>>::ok(std::move(keys));
}

// ============================================================================
// ICache 接口实现
// ============================================================================

Result<std::optional<std::string>> RedisCache::get(const std::string& key) {
    auto reply = m_client->command({"GET", makeKey(key)});
    if (reply.isErr()) {
        return backendError<std::optional<std::string>>(reply.unwrapErr());
    }
    const RespValue& v = reply.unwrap();
    if (v.isError()) return redisError<std::optional<std::string>>(v);
    if (v.isNil()) {
        std::lock_guard lock(m_mutex);
        m_stats.missCount++;
        return Result<std::optional<std::string>>::ok(std::nullopt);
    }
    if (!v.isBulk()) {
        return backendError<std::optional<std::string>>(
            Error(ErrorCode::ParseError, "Unexpected GET reply type"));
    }
    {
        std::lock_guard lock(m_mutex);
        m_stats.hitCount++;
    }
    return Result<std::optional<std::string>>::ok(v.str);
}

Result<void> RedisCache::put(const std::string& key, const std::string& value,
                              std::optional<std::chrono::milliseconds> ttl) {
    // TTL 解析: 显式 ttl 优先, 其次默认 TTL
    std::optional<std::chrono::milliseconds> effectiveTtl;
    {
        std::lock_guard lock(m_mutex);
        effectiveTtl = ttl.has_value() ? ttl : m_defaultTtl;
    }
    if (effectiveTtl.has_value() && *effectiveTtl <= std::chrono::milliseconds(0)) {
        return backendError<void>(
            Error(ErrorCode::InvalidArgument, "TTL must be positive"));
    }

    std::vector<std::string> args{"SET", makeKey(key), value};
    if (effectiveTtl.has_value()) {
        args.push_back("PX");
        args.push_back(std::to_string(effectiveTtl->count()));
    }

    auto reply = m_client->command(args);
    if (reply.isErr()) return backendError<void>(reply.unwrapErr());
    const RespValue& v = reply.unwrap();
    if (v.isError()) return redisError<void>(v);
    if (!v.isOkStatus()) {
        return backendError<void>(
            Error(ErrorCode::ParseError, "Unexpected SET reply: " + v.str));
    }
    {
        std::lock_guard lock(m_mutex);
        m_stats.putCount++;
        m_stats.totalBytes += key.size() + value.size();
    }
    return Result<void>::ok();
}

Result<void> RedisCache::remove(const std::string& key) {
    auto reply = m_client->command({"DEL", makeKey(key)});
    if (reply.isErr()) return backendError<void>(reply.unwrapErr());
    const RespValue& v = reply.unwrap();
    if (v.isError()) return redisError<void>(v);
    {
        std::lock_guard lock(m_mutex);
        m_stats.removeCount++;
    }
    return Result<void>::ok();
}

Result<bool> RedisCache::contains(const std::string& key) {
    auto reply = m_client->command({"EXISTS", makeKey(key)});
    if (reply.isErr()) return backendError<bool>(reply.unwrapErr());
    const RespValue& v = reply.unwrap();
    if (v.isError()) return redisError<bool>(v);
    if (!v.isInteger()) {
        return backendError<bool>(
            Error(ErrorCode::ParseError, "Unexpected EXISTS reply type"));
    }
    return Result<bool>::ok(v.integer != 0);
}

Result<void> RedisCache::clear() {
    // 前缀安全: 仅删除本实例前缀命名空间内的键 (无前缀时为整库, 但仍走 SCAN
    // 而非 FLUSHDB, 避免误伤共享实例上的其他应用数据)
    std::string pattern;
    {
        std::lock_guard lock(m_mutex);
        pattern = m_keyPrefix.empty() ? "*" : (m_keyPrefix + "*");
    }

    auto keysResult = scanKeys(pattern);
    if (keysResult.isErr()) {
        return backendError<void>(keysResult.unwrapErr());
    }
    const std::vector<std::string>& keys = keysResult.unwrap();
    if (keys.empty()) return Result<void>::ok();

    // 分批 pipeline DEL
    for (std::size_t i = 0; i < keys.size(); i += kScanBatchSize) {
        std::vector<std::vector<std::string>> dels;
        dels.reserve(kScanBatchSize);
        for (std::size_t j = i; j < keys.size() && j < i + kScanBatchSize; ++j) {
            dels.push_back({"DEL", keys[j]});
        }
        auto replies = m_client->commandPipeline(dels);
        if (replies.isErr()) return backendError<void>(replies.unwrapErr());
        for (const auto& r : replies.unwrap()) {
            if (r.isError()) return redisError<void>(r);
        }
    }
    {
        std::lock_guard lock(m_mutex);
        m_stats.removeCount += keys.size();
    }
    return Result<void>::ok();
}

Result<std::unordered_map<std::string, std::string>>
RedisCache::getMany(const std::vector<std::string>& keys) {
    if (keys.empty()) {
        return Result<std::unordered_map<std::string, std::string>>::ok({});
    }

    std::vector<std::string> args{"MGET"};
    args.reserve(keys.size() + 1);
    for (const auto& key : keys) args.push_back(makeKey(key));

    auto reply = m_client->command(args);
    if (reply.isErr()) {
        return backendError<std::unordered_map<std::string, std::string>>(
            reply.unwrapErr());
    }
    const RespValue& v = reply.unwrap();
    if (v.isError()) {
        return redisError<std::unordered_map<std::string, std::string>>(v);
    }
    if (!v.isArray() || v.items.size() != keys.size()) {
        return backendError<std::unordered_map<std::string, std::string>>(
            Error(ErrorCode::ParseError, "Malformed MGET reply"));
    }

    std::unordered_map<std::string, std::string> result;
    {
        std::lock_guard lock(m_mutex);
        for (std::size_t i = 0; i < keys.size(); ++i) {
            const RespValue& item = v.items[i];
            if (item.isBulk()) {
                result.emplace(keys[i], item.str);
                m_stats.hitCount++;
            } else {
                m_stats.missCount++;
            }
        }
    }
    return Result<std::unordered_map<std::string, std::string>>::ok(std::move(result));
}

Result<void> RedisCache::putMany(
    const std::unordered_map<std::string, std::string>& entries,
    std::optional<std::chrono::milliseconds> ttl) {
    if (entries.empty()) return Result<void>::ok();

    std::optional<std::chrono::milliseconds> effectiveTtl;
    {
        std::lock_guard lock(m_mutex);
        effectiveTtl = ttl.has_value() ? ttl : m_defaultTtl;
    }
    if (effectiveTtl.has_value() && *effectiveTtl <= std::chrono::milliseconds(0)) {
        return backendError<void>(
            Error(ErrorCode::InvalidArgument, "TTL must be positive"));
    }

    // Pipeline 批量 SET (非事务: 部分成功可能发生, 任一失败整体报 Err)
    std::vector<std::vector<std::string>> commands;
    commands.reserve(entries.size());
    std::size_t bytes = 0;
    for (const auto& [key, value] : entries) {
        std::vector<std::string> args{"SET", makeKey(key), value};
        if (effectiveTtl.has_value()) {
            args.push_back("PX");
            args.push_back(std::to_string(effectiveTtl->count()));
        }
        bytes += key.size() + value.size();
        commands.push_back(std::move(args));
    }

    auto replies = m_client->commandPipeline(commands);
    if (replies.isErr()) return backendError<void>(replies.unwrapErr());
    for (const auto& r : replies.unwrap()) {
        if (r.isError()) return redisError<void>(r);
    }
    {
        std::lock_guard lock(m_mutex);
        m_stats.putCount += entries.size();
        m_stats.totalBytes += bytes;
    }
    return Result<void>::ok();
}

std::size_t RedisCache::size() const {
    // DBSIZE = 整库键数快照 (非前缀过滤; 前缀模式下属近似值)
    auto reply = m_client->command({"DBSIZE"});
    if (reply.isErr()) {
        std::lock_guard lock(m_mutex);
        m_stats.errorCount++;
        m_stats.lastError = reply.unwrapErr().message().toStdString();
        return 0;
    }
    const RespValue& v = reply.unwrap();
    if (v.isError() || !v.isInteger()) return 0;
    return static_cast<std::size_t>(v.integer);
}

CacheStats RedisCache::stats() const {
    std::lock_guard lock(m_mutex);
    return m_stats;
}

// ============================================================================
// Health Indicator — PING + 延迟测量 [v3.1.0]
// ============================================================================

std::shared_ptr<IHealthIndicator> RedisCache::createHealthIndicator() {
    // weak_ptr: 指示器生命周期可独立于缓存实例 (注册进 HealthAggregator 后
    // 缓存先析构也不会悬挂)
    std::weak_ptr<RedisCache> weak = weak_from_this();
    return LambdaHealthIndicator::create("redis", [weak]() -> HealthStatus {
        const QString name = QStringLiteral("redis");
        auto self = weak.lock();
        if (!self) {
            return HealthStatus{name, HealthStatusCode::Unknown,
                                QStringLiteral("RedisCache instance destroyed"), {}};
        }
        const auto t0 = std::chrono::steady_clock::now();
        const Result<void> pong = self->m_client->ping();
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0);

        if (pong.isErr()) {
            return HealthStatus::down(
                name, pong.unwrapErr().message());
        }
        HealthStatus status = HealthStatus::up(name);
        status.details.insert(QStringLiteral("latency_ms"),
                              static_cast<double>(elapsed.count()));
        status.details.insert(
            QStringLiteral("endpoint"),
            QString::fromStdString(self->m_connectionString));
        return status;
    });
}

Result<void> RedisCache::ping() {
    auto result = m_client->ping();
    if (result.isErr()) return backendError<void>(result.unwrapErr());
    return Result<void>::ok();
}

// 显式实例化 (私有模板辅助, 供此翻译单元使用)
template Result<std::optional<std::string>>
    RedisCache::backendError<std::optional<std::string>>(const Error&);
template Result<bool> RedisCache::backendError<bool>(const Error&);
template Result<void> RedisCache::backendError<void>(const Error&);
template Result<std::vector<std::string>>
    RedisCache::backendError<std::vector<std::string>>(const Error&);
template Result<std::unordered_map<std::string, std::string>>
    RedisCache::backendError<std::unordered_map<std::string, std::string>>(const Error&);
template Result<std::optional<std::string>>
    RedisCache::redisError<std::optional<std::string>>(const RespValue&);
template Result<bool> RedisCache::redisError<bool>(const RespValue&);
template Result<void> RedisCache::redisError<void>(const RespValue&);
template Result<std::unordered_map<std::string, std::string>>
    RedisCache::redisError<std::unordered_map<std::string, std::string>>(const RespValue&);

} // namespace cache
} // namespace sc
