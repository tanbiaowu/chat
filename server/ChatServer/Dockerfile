# ===== llfcchat ChatServer (chatserver1) 运行时镜像 =====
# 基于 VM 编译产物构建：docker build -t llfc/chatserver1 -f Dockerfile .
# 前提（详见 docker/DEPLOY.md）：
#   1) VM 上已编译出 build/ChatServer
#   2) 已把 /usr/local/mysql-connector-cpp/lib64 拷贝为 mysql-connector-cpp-lib/
FROM ubuntu:24.04

# 运行依赖（dev 包自带 .so，与 VM 同为 Ubuntu 24.04 官方源，版本必然匹配）
RUN apt-get update && apt-get install -y --no-install-recommends \
    libgrpc++-dev \
    libprotobuf-dev \
    libjsoncpp-dev \
    libhiredis-dev \
    libboost-filesystem-dev \
    libboost-system-dev \
    libspdlog-dev \
    ca-certificates \
    && rm -rf /var/lib/apt/lists/*

# mysql-connector-cpp 运行库（COPY 自构建上下文，来自 VM 的 /usr/local/mysql-connector-cpp）
COPY mysql-connector-cpp-lib /usr/local/mysql-connector-cpp/lib64
ENV LD_LIBRARY_PATH=/usr/local/mysql-connector-cpp/lib64

# 二进制 + 容器版配置
COPY build/ChatServer /app/ChatServer
COPY config.docker.ini /app/config.ini

WORKDIR /app
EXPOSE 8090 50055
CMD ["./ChatServer"]
