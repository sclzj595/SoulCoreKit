/**
 * @file namedpipe/named_pipe_adapter.h
 * @brief 命名管道适配器
 * @details 基于 QLocalSocket 的本地 IPC 适配（Windows 命名管道 / Unix 本地套接字）。
 *          URL: pipe://<pipe-name> 或 pipe:///绝对/套接字/路径
 * @author SoulCoreKit Team
 * @date 2026-07-20
 * @version 1.1.0
 * @copyright MIT License
 */
#ifndef SOUL_NETWORK_NAMEDPIPE_NAMED_PIPE_ADAPTER_H
#define SOUL_NETWORK_NAMEDPIPE_NAMED_PIPE_ADAPTER_H

#include <memory>
#include "soul/network/core/network_adapter_base.h"

namespace sc {
namespace network {

class SC_NETWORK_EXPORT NamedPipeAdapter : public NetworkAdapterBase {
    Q_OBJECT
public:
    explicit NamedPipeAdapter(QObject* parent = nullptr);
    ~NamedPipeAdapter() override;

protected:
    Result<NetworkMessage> doSend(const NetworkMessage& message) override;
    void doSendAsync(const NetworkMessage& message, ResponseCallback callback) override;
    void doConnect(const QUrl& url) override;
    void doDisconnect() override;
    bool doIsConnected() const override;

private:
    class Impl;
    std::unique_ptr<Impl> d;
};

} // namespace network
} // namespace sc

#endif
