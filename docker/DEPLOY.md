# llfcchat 服务端 Docker 部署指南

> 方案：**运行时镜像**（基于 VM 已编译产物 COPY 二进制 + 依赖库），
> 5 个 C++ 服务用 docker-compose 编排，与 MySQL/Redis 容器统一一键拉起。

## 架构

```
客户端 (Windows Qt)
   │  TCP 8080
   ▼
gateserver (容器, 宿主 8080)
   │ gRPC 50052          ┌── chatserver1 (容器, 8090 + 50055)
   ▼                     │ gRPC peer
statusserver (容器 50052)├── chatserver2 (容器, 8091 + 50056)
   │ 返回给客户端         │
   ▼                     ▼
客户端直连 chatserver1/2 ──► reserver (容器, 50053) 传文件
   └── mysql (容器 3306)  redis (容器 6379)
```

## 一、构建前准备（在 VM 上）

1. **确认编译产物存在**（5 个服务已编译过）：

```bash
ls ~/llfcchat/server/ChatServer/build/ChatServer
ls ~/llfcchat/server/ChatServer2/build/ChatServer2
ls ~/llfcchat/server/GateServer/build/GateServer
ls ~/llfcchat/server/StatusServer/build/StatusServer
ls ~/llfcchat/server/ResourceServer/build/ResourceServer
```

2. **拷贝 mysql-connector-cpp 运行库**到各服务构建上下文（Dockerfile COPY 用）：

```bash
cd ~/llfcchat
for d in ChatServer ChatServer2 GateServer StatusServer ResourceServer; do
  mkdir -p server/$d/mysql-connector-cpp-lib
  cp -r /usr/local/mysql-connector-cpp/lib64/. server/$d/mysql-connector-cpp-lib/
done
```

## 二、构建镜像

```bash
cd ~/llfcchat
docker compose build
```

构建 5 个镜像（llfc/statusserver、chatserver1、chatserver2、reserver、gateserver）。
首次构建会下载 ubuntu:24.04 并安装依赖库，约几分钟。

## 三、一键启动

```bash
docker compose up -d
```

启动顺序自动处理（mysql/redis → 5 个服务）。查看状态：

```bash
docker compose ps
```

**注意**：启动前先停掉 VM 上裸跑的 5 个 nohup 进程，避免端口冲突：

```bash
pkill -9 -f "ChatServer"; pkill -9 -f "GateServer"; pkill -9 -f "StatusServer"; pkill -9 -f "ResourceServer"
```

## 四、验证

```bash
# 服务日志
docker logs -f llfc_gateserver
docker logs -f llfc_chatserver1
docker logs -f llfc_chatserver2

# 客户端验证
# Windows 客户端 config.ini 的 host 保持 192.168.1.100 不变，
# 登录 → 加好友 → 聊天 → 聊天记录加载 → 传文件
```

## 五、停止 / 重启 / 重建

```bash
docker compose down          # 停止并删除容器（数据卷保留）
docker compose up -d         # 再启动
docker compose build --no-cache   # 强制重新构建
```

## 六、配置说明（容器版 config.docker.ini 与裸跑版的差异）

| 配置 | 裸跑版 | 容器版 | 原因 |
|---|---|---|---|
| [Mysql] Host/Port | 127.0.0.1:3308 | mysql:3306 | compose 内网服务名 |
| [Redis] Host/Port | 127.0.0.1:6380 | redis:6379 | 同上 |
| 服务间 gRPC | 127.0.0.1:50xxx | statusserver/chatserver1/chatserver2 服务名 | compose 内网 DNS |
| 返回给客户端的地址 | 192.168.1.100 | 192.168.1.100（不变）| 客户端必须可达 |
| GateServer→VarifyServer | 127.0.0.1:50051 | host.docker.internal:50051 | 验证码 node 服务裸跑在宿主 |

> 如果以后把整套部署到云服务器，把 config.docker.ini 里的
> `192.168.1.100` 全部换成云服务器公网 IP 即可。

## 七、常见问题

- **容器启动即退出**：`docker logs llfc_chatserver1` 看报错；多半是 mysql/redis 未就绪
  （`depends_on` 只保证启动顺序，不保证就绪，可稍等重试）。
- **日志位置**：服务 spdlog 日志在容器内 `/app/logs/<服务名>.log`；
  需持久化可加 volume：`- ./docker/logs/<svc>:/app/logs`。
- **mysql 数据**：保留在 `./docker/mysql/data`（bind mount），重建容器不丢数据。
- **重新部署代码**：改代码 → VM 重新 cmake/make → 重新拷贝 mysql-connector-cpp-lib
  （一般不需要）→ `docker compose build` 对应服务 → `docker compose up -d`。
