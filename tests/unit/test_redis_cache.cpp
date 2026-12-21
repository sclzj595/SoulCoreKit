// ============================================================================
// test_redis_cache.cpp — RedisCache 全链路测试 [v2.9.2 → v3.1.0 重写]
// ============================================================================
//
// v3.1.0: 自研 RESP 客户端 + RedisCache 完整实现
// 测试策略: 进程内 MiniRedisServer (独立线程, 手动轮询循环) 提供真实
// RESP2 协议服务 — 无需外部 Redis, 无 flaky 风险, 全链路 (协议→解析→语义) 覆盖。
//
// 覆盖:
//   - PING / put-get 往返 / 未命中语义 (Ok+nullopt vs Err)
//   - TTL 显式与默认 / PX 过期
//   - remove / contains / clear (前缀安全) / size (DBSIZE)
//   - getMany (MGET) / putMany (pipeline)
//   - 键前缀隔离
//   - 后端不可用 → Err + errorCount / 失败冷却
//   - 二进制安全 (\r\n 与非 UTF-8 字节)
//   - HealthIndicator (up + latency_ms)

#include <QtTest>
#include <QTcpServer>
#include <QTcpSocket>
#include <QElapsedTimer>

#include "soul/cache/redis_cache.h"
#include "soul/core/health.h"  // IHealthIndicator / HealthStatus 完整定义

#include <atomic>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>

using namespace sc::cache;
using sc::HealthStatus;  // HealthStatus 定义在 sc 命名空间（soul/core/health.h）

// ============================================================================
// MiniRedisServer — 进程内 RESP2 mock 服务器 (独立线程手动轮询)
// ============================================================================

class MiniRedisServer : public QThread {
    Q_OBJECT

public:
    MiniRedisServer() = default;
    ~MiniRedisServer() override { stop(); }

    /// @brief 启动并等待监听就绪
    /// @return 成功返回 true (port() 有效)
    bool startAndWait() {
        start();
        m_ready.acquire();
        return m_port != 0;
    }

    quint16 port() const { return m_port; }

    void stop() {
        if (isRunning()) {
            m_stop = true;
            wait(3000);
        }
    }

    // === 断言辅助 (跨线程加锁) ===

    bool hasKey(const QByteArray& key) {
        QMutexLocker lock(&m_dataMutex);
        return m_data.contains(key);
    }

    int liveKeyCount() {
        QMutexLocker lock(&m_dataMutex);
        purgeExpiredLocked();
        return m_data.size();
    }

protected:
    void run() override {
        QTcpServer server;
        if (!server.listen(QHostAddress::LocalHost, 0)) {
            m_port = 0;
            m_ready.release();
            return;
        }
        m_port = server.serverPort();
        m_ready.release();

        QList<QTcpSocket*> clients;
        QHash<QTcpSocket*, QByteArray> buffers;

        while (!m_stop) {
            if (server.waitForNewConnection(5)) {
                while (server.hasPendingConnections()) {
                    QTcpSocket* client = server.nextPendingConnection();
                    clients.append(client);
                    buffers.insert(client, QByteArray());
                }
            }
            for (QTcpSocket* client : clients) {
                if (client->state() != QAbstractSocket::ConnectedState) continue;
                while (client->waitForReadyRead(0) || client->bytesAvailable() > 0) {
                    buffers[client] += client->readAll();
                }
                QByteArray& buf = buffers[client];
                while (true) {
                    const auto parsed = parseCommand(buf);
                    if (!parsed) break;
                    const QByteArray reply = handleCommand(*parsed);
                    client->write(reply);
                }
            }
            // 清理已断开连接
            for (int i = clients.size() - 1; i >= 0; --i) {
                if (clients[i]->state() == QAbstractSocket::UnconnectedState) {
                    buffers.remove(clients[i]);
                    clients[i]->deleteLater();
                    clients.removeAt(i);
                }
            }
        }
        for (QTcpSocket* client : clients) {
            client->abort();
            client->deleteLater();
        }
    }

private:
    struct Command {
        QVector<QByteArray> args;
    };

    /// 尝试从 buf 解析一条完整 RESP 命令; 成功则消费并返回
    static std::optional<Command> parseCommand(QByteArray& buf) {
        if (buf.size() < 4 || buf[0] != '*') return std::nullopt;
        const int lineEnd = buf.indexOf("\r\n");
        if (lineEnd < 0) return std::nullopt;
        const int count = QByteArray(buf.constData() + 1, lineEnd - 1).toInt();
        if (count <= 0) {
            buf.remove(0, lineEnd + 2);
            return Command{};
        }
        int pos = lineEnd + 2;
        Command cmd;
        for (int i = 0; i < count; ++i) {
            if (pos >= buf.size() || buf[pos] != '$') return std::nullopt;
            const int argLineEnd = buf.indexOf("\r\n", pos);
            if (argLineEnd < 0) return std::nullopt;
            const int len = QByteArray(buf.constData() + pos + 1, argLineEnd - pos - 1).toInt();
            if (len < 0) return std::nullopt;
            if (argLineEnd + 2 + len + 2 > buf.size()) return std::nullopt;
            cmd.args.append(QByteArray(buf.constData() + argLineEnd + 2, len));
            pos = argLineEnd + 2 + len + 2;
        }
        buf.remove(0, pos);
        return cmd;
    }

    // === RESP 回复编码 ===

    static QByteArray simple(const char* s) {
        return QByteArray("+") + s + "\r\n";
    }
    static QByteArray integer(qint64 n) {
        return QByteArray(":") + QByteArray::number(n) + "\r\n";
    }
    static QByteArray bulk(const QByteArray& data) {
        return QByteArray("$") + QByteArray::number(data.size()) + "\r\n" + data + "\r\n";
    }
    static QByteArray nilBulk() { return "$-1\r\n"; }
    static QByteArray array(const QList<QByteArray>& items) {
        QByteArray out = "*" + QByteArray::number(items.size()) + "\r\n";
        for (const auto& item : items) out += item;
        return out;
    }

    /// 简化 glob: 仅支持 '*' 通配
    static bool globMatch(const QByteArray& pattern, const QByteArray& str) {
        int p = 0, s = 0, star = -1, mark = 0;
        while (s < str.size()) {
            if (p < pattern.size() && (pattern[p] == str[s])) {
                ++p; ++s;
            } else if (p < pattern.size() && pattern[p] == '*') {
                star = p++;
                mark = s;
            } else if (star >= 0) {
                p = star + 1;
                s = ++mark;
            } else {
                return false;
            }
        }
        while (p < pattern.size() && pattern[p] == '*') ++p;
        return p == pattern.size();
    }

    void purgeExpiredLocked() {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (auto it = m_data.begin(); it != m_data.end();) {
            if (it.value().second != 0 && it.value().second <= now) {
                it = m_data.erase(it);
            } else {
                ++it;
            }
        }
    }

    QByteArray handleCommand(const Command& cmd) {
        if (cmd.args.isEmpty()) return simple("OK");
        const QByteArray op = cmd.args[0].toUpper();

        QMutexLocker lock(&m_dataMutex);

        if (op == "PING") {
            return simple("PONG");
        }
        if (op == "AUTH" || op == "SELECT" || op == "ECHO" || op == "CLIENT") {
            return simple("OK");
        }
        if (op == "SET") {
            if (cmd.args.size() < 3) return QByteArray("-ERR wrong number of arguments\r\n");
            const QByteArray& key = cmd.args[1];
            const QByteArray& value = cmd.args[2];
            qint64 expiry = 0;
            for (int i = 3; i + 1 < cmd.args.size(); ++i) {
                const QByteArray opt = cmd.args[i].toUpper();
                if (opt == "PX" || opt == "PEXPIRE") {
                    expiry = QDateTime::currentMSecsSinceEpoch() + cmd.args[i + 1].toLongLong();
                    ++i;
                } else if (opt == "EX") {
                    expiry = QDateTime::currentMSecsSinceEpoch() +
                             cmd.args[i + 1].toLongLong() * 1000;
                    ++i;
                }
            }
            m_data.insert(key, qMakePair(value, expiry));
            return simple("OK");
        }
        if (op == "GET") {
            if (cmd.args.size() < 2) return QByteArray("-ERR wrong number of arguments\r\n");
            const auto it = m_data.constFind(cmd.args[1]);
            if (it == m_data.constEnd()) return nilBulk();
            if (it.value().second != 0 &&
                it.value().second <= QDateTime::currentMSecsSinceEpoch()) {
                m_data.erase(it);
                return nilBulk();
            }
            return bulk(it.value().first);
        }
        if (op == "DEL") {
            qint64 removed = 0;
            for (int i = 1; i < cmd.args.size(); ++i) {
                if (m_data.remove(cmd.args[i])) ++removed;
            }
            return integer(removed);
        }
        if (op == "EXISTS") {
            if (cmd.args.size() < 2) return QByteArray("-ERR wrong number of arguments\r\n");
            const auto it = m_data.constFind(cmd.args[1]);
            if (it == m_data.constEnd()) return integer(0);
            if (it.value().second != 0 &&
                it.value().second <= QDateTime::currentMSecsSinceEpoch()) {
                m_data.erase(it);
                return integer(0);
            }
            return integer(1);
        }
        if (op == "MGET") {
            QList<QByteArray> items;
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            for (int i = 1; i < cmd.args.size(); ++i) {
                const auto it = m_data.constFind(cmd.args[i]);
                if (it == m_data.constEnd() ||
                    (it.value().second != 0 && it.value().second <= now)) {
                    items.append(nilBulk());
                } else {
                    items.append(bulk(it.value().first));
                }
            }
            return array(items);
        }
        if (op == "DBSIZE") {
            purgeExpiredLocked();
            return integer(m_data.size());
        }
        if (op == "SCAN") {
            // 单次返回全部匹配键 (cursor=0 结束), 满足客户端循环终止条件
            QByteArray pattern = "*";
            for (int i = 1; i + 1 < cmd.args.size(); ++i) {
                if (cmd.args[i].toUpper() == "MATCH") {
                    pattern = cmd.args[i + 1];
                    ++i;
                }
            }
            purgeExpiredLocked();
            QList<QByteArray> items;
            items.append(bulk("0"));  // cursor 0 = 遍历结束
            QList<QByteArray> keys;
            for (auto it = m_data.constBegin(); it != m_data.constEnd(); ++it) {
                if (globMatch(pattern, it.key())) keys.append(bulk(it.key()));
            }
            return array({bulk("0"), array(keys)});
        }
        return QByteArray("-ERR unknown command '") + op + "'\r\n";
    }

    QHash<QByteArray, QPair<QByteArray, qint64>> m_data;  // key → {value, expiryMs(0=永不过期)}
    mutable QMutex m_dataMutex;
    QSemaphore m_ready;
    std::atomic<bool> m_stop{false};
    quint16 m_port = 0;
};

// ============================================================================
// 测试主体
// ============================================================================

class TestRedisCache : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QVERIFY(m_server.startAndWait());
        m_port = m_server.port();
        QVERIFY(m_port != 0);
        m_url = "tcp://127.0.0.1:" + QByteArray::number(m_port).toStdString();
    }

    void cleanupTestCase() { m_server.stop(); }

    // 1. PING 连接
    void testPing() {
        RedisCache cache(m_url);
        QVERIFY(cache.ping().isOk());
        QVERIFY(cache.stats().errorCount == 0);
    }

    // 2. put/get 往返
    void testPutGetRoundtrip() {
        RedisCache cache(m_url);
        QVERIFY(cache.put("k1", "value1").isOk());

        auto result = cache.get("k1");
        QVERIFY(result.isOk());
        QVERIFY(result.unwrap().has_value());
        QCOMPARE(result.unwrap().value(), std::string("value1"));

        auto s = cache.stats();
        QVERIFY(s.hitCount >= 1);
        QVERIFY(s.putCount >= 1);
    }

    // 3. 未命中 = Ok + nullopt (非 Err) — 失败模型核心契约
    void testGetMiss() {
        RedisCache cache(m_url);
        auto result = cache.get("no-such-key-xyz");
        QVERIFY(result.isOk());
        QVERIFY(!result.unwrap().has_value());
        QVERIFY(cache.stats().missCount >= 1);
    }

    // 4. 显式 TTL 过期
    void testExplicitTtl() {
        RedisCache cache(m_url);
        QVERIFY(cache.put("ttl-key", "v", std::chrono::milliseconds(80)).isOk());
        QVERIFY(cache.get("ttl-key").unwrap().has_value());
        QTest::qWait(160);
        auto result = cache.get("ttl-key");
        QVERIFY(result.isOk());
        QVERIFY(!result.unwrap().has_value());
    }

    // 5. 默认 TTL
    void testDefaultTtl() {
        RedisCache cache(m_url);
        cache.setDefaultTtl(std::chrono::milliseconds(80));
        QVERIFY(cache.put("default-ttl-key", "v").isOk());
        QTest::qWait(160);
        auto result = cache.get("default-ttl-key");
        QVERIFY(result.isOk());
        QVERIFY(!result.unwrap().has_value());
    }

    // 6. remove
    void testRemove() {
        RedisCache cache(m_url);
        QVERIFY(cache.put("rm-key", "v").isOk());
        QVERIFY(cache.remove("rm-key").isOk());
        QVERIFY(!cache.get("rm-key").unwrap().has_value());
        QVERIFY(cache.stats().removeCount >= 1);
    }

    // 7. contains
    void testContains() {
        RedisCache cache(m_url);
        QVERIFY(cache.put("ct-key", "v").isOk());
        QVERIFY(cache.contains("ct-key").unwrap());
        QVERIFY(!cache.contains("ct-missing").unwrap());
    }

    // 8. getMany (MGET) — 只返回命中的键
    void testGetMany() {
        RedisCache cache(m_url);
        QVERIFY(cache.put("gm-a", "1").isOk());
        QVERIFY(cache.put("gm-b", "2").isOk());

        auto result = cache.getMany({"gm-a", "gm-b", "gm-missing"});
        QVERIFY(result.isOk());
        const auto& map = result.unwrap();
        QCOMPARE(map.size(), static_cast<std::size_t>(2));
        QCOMPARE(map.at("gm-a"), std::string("1"));
        QCOMPARE(map.at("gm-b"), std::string("2"));
        QVERIFY(map.find("gm-missing") == map.end());
    }

    // 9. putMany (pipeline)
    void testPutMany() {
        RedisCache cache(m_url);
        QVERIFY(cache.putMany({{"pm-a", "1"}, {"pm-b", "2"}, {"pm-c", "3"}}).isOk());

        auto result = cache.getMany({"pm-a", "pm-b", "pm-c"});
        QVERIFY(result.isOk());
        QCOMPARE(result.unwrap().size(), static_cast<std::size_t>(3));
    }

    // 10. 键前缀隔离
    void testKeyPrefix() {
        RedisCache cache(m_url);
        cache.setKeyPrefix("myapp:");
        QVERIFY(cache.put("user:42", "v").isOk());
        // mock 侧实际存储的键带前缀
        QVERIFY(m_server.hasKey("myapp:user:42"));
        QVERIFY(!m_server.hasKey("user:42"));
    }

    // 11. clear 前缀安全 — 只清本前缀, 不影响其他命名空间
    void testClearPrefixSafety() {
        RedisCache cacheA(m_url);
        cacheA.setKeyPrefix("ns-a:");
        RedisCache cacheB(m_url);
        cacheB.setKeyPrefix("ns-b:");

        QVERIFY(cacheA.put("x", "1").isOk());
        QVERIFY(cacheB.put("y", "2").isOk());

        QVERIFY(cacheA.clear().isOk());

        QVERIFY(!cacheA.get("x").unwrap().has_value());  // A 已清
        QVERIFY(cacheB.get("y").unwrap().has_value());   // B 不受影响
    }

    // 12. size (DBSIZE 快照)
    void testSize() {
        RedisCache cache(m_url);
        cache.setKeyPrefix("size-ns:");
        cache.put("a", "1");
        cache.put("b", "2");
        QVERIFY(m_server.hasKey("size-ns:a"));
        // size 是整库 DBSIZE, 至少包含本命名空间的 2 个键
        QVERIFY(cache.size() >= 2);
    }

    // 13. 二进制安全 — 值含 \r\n 与非 UTF-8 字节
    void testBinarySafety() {
        RedisCache cache(m_url);
        std::string binary;
        binary += "line1\r\n";
        binary += "line2\r\n";
        binary += static_cast<char>(0xC3);
        binary += static_cast<char>(0x28);
        binary += static_cast<char>(0x00);
        binary += static_cast<char>(0xFF);
        binary += "end";

        QVERIFY(cache.put("bin-key", binary).isOk());
        auto result = cache.get("bin-key");
        QVERIFY(result.isOk());
        QVERIFY(result.unwrap().has_value());
        QCOMPARE(result.unwrap().value(), binary);
    }

    // 14. 后端不可用 → Err (非 nullopt) + errorCount
    void testBackendUnavailable() {
        // 取一个已关闭的临时端口
        QTcpServer reserved;
        QVERIFY(reserved.listen(QHostAddress::LocalHost, 0));
        const quint16 closedPort = reserved.serverPort();
        reserved.close();

        RedisCache cache("tcp://127.0.0.1:" + std::to_string(closedPort));
        cache.setTimeouts(300, 300);

        auto getResult = cache.get("key1");
        QVERIFY(getResult.isErr());  // 失败模型: 不可用 → Err
        QVERIFY(cache.put("key1", "v").isErr());
        QVERIFY(cache.remove("key1").isErr());
        QVERIFY(cache.contains("key1").isErr());
        QVERIFY(cache.clear().isErr());
        QVERIFY(cache.ping().isErr());

        auto s = cache.stats();
        QVERIFY(s.errorCount >= 1);
        QVERIFY(!s.lastError.empty());
    }

    // 15. 失败冷却 — 连接失败后的快速失败窗口
    void testFailureCooldown() {
        QTcpServer reserved;
        QVERIFY(reserved.listen(QHostAddress::LocalHost, 0));
        const quint16 closedPort = reserved.serverPort();
        reserved.close();

        RedisCache cache("tcp://127.0.0.1:" + std::to_string(closedPort));
        cache.setTimeouts(300, 300);

        QElapsedTimer timer;
        timer.start();
        QVERIFY(cache.ping().isErr());
        const qint64 firstMs = timer.elapsed();

        timer.restart();
        QVERIFY(cache.ping().isErr());
        const qint64 secondMs = timer.elapsed();

        // 第二次应命中冷却窗口快速失败 (远小于第一次连接超时)
        QVERIFY2(secondMs < 250,
                 qPrintable(QString("cooldown not effective: %1ms vs %2ms")
                                .arg(secondMs).arg(firstMs)));
    }

    // 16. HealthIndicator — UP + latency_ms 详情
    void testHealthIndicator() {
        auto cache = std::make_shared<RedisCache>(m_url);
        auto indicator = cache->createHealthIndicator();
        QVERIFY(indicator != nullptr);
        QCOMPARE(indicator->name(), std::string("redis"));

        HealthStatus status = indicator->check();
        QVERIFY(status.isUp());
        QVERIFY(status.details.contains("latency_ms"));

        // 缓存析构后指示器不悬挂 (weak_ptr 语义)
        cache.reset();
        HealthStatus afterDestroy = indicator->check();
        QVERIFY(!afterDestroy.isUp());
    }

    // 17. stats 汇总
    void testStatsSummary() {
        RedisCache cache(m_url);
        cache.setKeyPrefix("stats-ns:");
        cache.put("a", "1");
        cache.get("a");                  // hit
        cache.get("missing");            // miss
        auto s = cache.stats();
        QVERIFY(s.putCount >= 1);
        QVERIFY(s.hitCount >= 1);
        QVERIFY(s.missCount >= 1);
        QVERIFY(s.errorCount == 0);
        QVERIFY(s.totalBytes >= 2);
        QVERIFY(!s.name.empty());
    }

private:
    MiniRedisServer m_server;
    quint16 m_port = 0;
    std::string m_url;
};

QTEST_MAIN(TestRedisCache)
#include "test_redis_cache.moc"
