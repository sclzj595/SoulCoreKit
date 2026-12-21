# cache.cmake — 缓存系统模块 [v2.9.2 / v3.1.0]
# Layer: Infrastructure (I10) — 数据基础设施
# 依赖: core + logging (PRIVATE) + Qt6::Network (PRIVATE, RESP 客户端)
# 职责: ICache/MemoryCache/DiskCache/MultiLevelCache/RedisCache/SizeEstimator/RespClient
#
# v3.1.0 变更:
#   - RedisCache 完整实现落地: 自研 RESP v2 客户端, 零外部依赖
#   - 移除 SOULCOREKIT_ENABLE_REDIS 选项与 hiredis 依赖 (不再需要)

add_library(soul_cache STATIC
    src/soul/cache/disk_cache.cpp
    src/soul/cache/redis_cache.cpp
    src/soul/cache/resp_client.cpp  # v3.1.0: 自研 RESP 客户端
)

target_include_directories(soul_cache PUBLIC
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/include>
)

target_link_libraries(soul_cache PUBLIC soul_core)
target_link_libraries(soul_cache PRIVATE soul_logging)
target_link_libraries(soul_cache PRIVATE Qt6::Network)  # v3.1.0: RespClient (QTcpSocket)
