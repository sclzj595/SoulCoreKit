#ifndef SOUL_CACHE_REDIS_CACHE_H
#define SOUL_CACHE_REDIS_CACHE_H

// ============================================================================
// redis_cache.h — Redis Cache Adapter [v2.9.2 接口 / v3.1.0 完整实现]
// ============================================================================
//
// 实现 ICache<string,string> 接口，后端为 Redis。
// 可作为 MultiLevelCache 的 L3 远程缓存层。
//
// v3.1.0: 完整实现落地
//   - 自研 RESP v2 协议客户端 (resp_client.h)，零外部依赖，无需 hiredis
//   - 惰性连接 + 失败冷却重连
//   - MGET 批量读 / pipeline 批量写 / SCAN 前缀安全清空
//   - createHealthIndicator() 返回真实健康检查 (PING + 延迟)
//
// 失败模型:
//   Redis 不可用 → get() 返回 Err(NotConnected / Timeout)
//   未命中       → get() 返回 Ok(nullopt)  (正常, 非错误)
//   调用方可根据 Result 决定降级策略 (如 fallback 到 DiskCache)
//
// 设计原则:
//   - 接口不可见 Redis 具体实现 (调用方只依赖 ICache)
//   - 序列化: string → string 直传 (RESP bulk 二进制安全)
//
// 用法:
//   auto redis = std::make_shared<RedisCache>("tcp://127.0.0.1:6379");
//   redis->setKeyPrefix("myapp:");
//   redis->setDefaultTtl(std::chrono::minutes(10));
//
//   auto result = redis->get("user:42");
//   if (result.isErr()) {
//       // Redis 不可用 → 降级到 DiskCache
//   } else if (result.unwrap().has_value()) {
//       // 命中
//   } else {
//       // 未命中 → 回源数据库
//   }
//
// 健康检查:
//   auto& health = HealthAggregator::instance();
//   health.registerIndicator(redis->createHealthIndicator());

#include "soul/cache/icache.h"
#include "soul/cache/resp_client.h"

#include <memory>
#include <mutex>
#include <string>

namespace sc {
class IHealthIndicator;  // soul/core/health.h (v3.1.0: 修正前向声明归属)

namespace cache {

// ============================================================================
// RedisCache — Redis 缓存适配器
// ============================================================================

class RedisCache : public ICache<std::string, std::string>,
                   public std::enable_shared_from_this<RedisCache> {
public:
    /// @brief 构造
    /// @param connectionString Redis 连接字符串:
    ///        "tcp://host:port" / "host:port" / "host" (默认端口 6379)
    explicit RedisCache(const std::string& connectionString);

    ~RedisCache() override;

    // === ICache 接口 ===

    Result<std::optional<std::string>> get(const std::string& key) override;
    Result<void> put(const std::string& key, const std::string& value,
                     std::optional<std::chrono::milliseconds> ttl = std::nullopt) override;
    Result<void> remove(const std::string& key) override;
    Result<bool> contains(const std::string& key) override;
    Result<void> clear() override;
    Result<std::unordered_map<std::string, std::string>>
        getMany(const std::vector<std::string>& keys) override;
    Result<void> putMany(const std::unordered_map<std::string, std::string>& entries,
                         std::optional<std::chrono::milliseconds> ttl = std::nullopt) override;
    std::size_t size() const override;
    CacheStats stats() const override;

    // === RedisCache 特有 ===

    /// @brief 设置键前缀 (如 "myapp:" → key = "myapp:user:42")
    void setKeyPrefix(const std::string& prefix);

    /// @brief 设置默认 TTL (nullopt = 永不过期)
    void setDefaultTtl(std::optional<std::chrono::milliseconds> ttl);

    /// @brief 设置连接与 IO 超时 (毫秒)
    void setTimeouts(int connectTimeoutMs, int ioTimeoutMs);

    /// @brief 创建 HealthIndicator (用于 HealthAggregator)
    /// @return 基于 PING + 延迟测量的健康指示器
    /// @note 通过 weak_ptr 持有本对象, 指示器生命周期可超过缓存实例
    std::shared_ptr<IHealthIndicator> createHealthIndicator();

    /// @brief 测试连接 (连接 + PING)
    Result<void> ping();

private:
    std::string makeKey(const std::string& key) const;

    /// 连接/IO 层错误 → Err 并累加 stats (统一出口)
    template<typename T>
    Result<T> backendError(const Error& error);

    /// Redis -ERR 响应 → Err(DatabaseError) 并累加 stats
    template<typename T>
    Result<T> redisError(const RespValue& reply);

    /// SCAN 循环收集匹配键 (clear() 内部使用)
    Result<std::vector<std::string>> scanKeys(const std::string& pattern);

    std::string m_connectionString;
    std::string m_keyPrefix;
    std::optional<std::chrono::milliseconds> m_defaultTtl;
    mutable CacheStats m_stats;
    mutable std::mutex m_mutex;             // 保护 m_stats / m_keyPrefix / m_defaultTtl
    std::unique_ptr<RespClient> m_client;   // v3.1.0: 自研 RESP 客户端
};

} // namespace cache
} // namespace sc

#endif // SOUL_CACHE_REDIS_CACHE_H
