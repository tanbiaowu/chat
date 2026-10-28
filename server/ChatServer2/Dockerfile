# ===== llfcchat ChatServer2 (chatserver2) 运行时镜像 =====
# 基于 VM 编译产物构建：docker build -t llfc/chatserver2 -f Dockerfile .
FROM ubuntu:24.04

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

COPY mysql-connector-cpp-lib /usr/local/mysql-connector-cpp/lib64
ENV LD_LIBRARY_PATH=/usr/local/mysql-connector-cpp/lib64

COPY build/ChatServer2 /app/ChatServer2
COPY config.docker.ini /app/config.ini

WORKDIR /app
EXPOSE 8091 50056
CMD ["./ChatServer2"]
