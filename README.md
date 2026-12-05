# IM 即时通讯客户端与音视频通话

基于 Qt5 的 C++ 桌面 IM 客户端 + 微服务架构服务端。支持单聊、好友管理、图片与文件传输，以及基于 WebRTC 的点对点语音、视频通话。

> **项目说明**
> 本项目基于开源 IM 教程（llfcchat）二次开发。教程提供了基础 IM 架构与前两季功能，**本人的工作集中在 `Season_3` 分支（2026.11–2026.12）**，主要新增音视频通话、通话记录与通话质量面板，具体见下方「本人完成的工作」。
>
> 分支说明：`Season_2` 及更早分支为教程内容；`Season_3` 为包含通话功能的完整版本（仓库默认分支）。

## 功能

| 模块 | 内容 |
|---|---|
| 账号 | 注册、登录、重置密码、登录 token 校验 |
| 好友 | 用户搜索、好友申请与认证、联系人列表 |
| 单聊 | 文本、图片、文件传输，离线消息与未读数 |
| 音视频通话 | 语音/视频呼叫、接听、拒接、挂断，支持跨服呼叫 |
| 通话记录 | 结束后自动落库，聊天窗卡片展示时长/未接/拒接，会话列表未接红点 |
| 质量面板 | 实时码率、RTT、丢包率、编码格式 |

## 本人完成的工作

`Season_3` 分支共 10 次提交，85 个文件变动，新增 6645 行。

### 1. 通话信令链路

- 实现 `CALL_INVITE / CALL_ACCEPT / CALL_REJECT / CALL_HANGUP` 四状态通话状态机（`server/ChatServer/CallMgr`）
- 跨服呼叫不修改 gRPC proto，改由 Redis 队列中转信令，避免跨服协议变更带来的兼容成本
- 断线路径接入 `OnUserOffline`，对端离线时自动结束通话并写记录

### 2. WebRTC 媒体层

- 自写 `client/rtc`：C 接口实现 + C++ 桥接层（`p2p_rtc.c` / `rtcbridge.cpp`），与 Qt 主线程解耦
- SDP 与 ICE 候选经 IM 信令通道透传，媒体流 P2P 直连
- ICE 服务器地址从配置文件读取，不硬编码
- 视频码率由 64kbps 调整至 500kbps，修复花屏；支持扬声器静音

### 3. 通话记录

- 通话结束后生成 `CALL=4` 类型消息写入 `chat_message`，并推送给通话双方（支持跨服）
- 新增 `call_record` 表与初始化脚本 `sql备份/call_record.sql`
- 客户端渲染通话记录卡片（时长 / 未接 / 拒接），会话列表显示未接来电红点

### 4. 通话质量面板

- 基于 `RTCPeerConnection.getStats()` 每 100ms 采样，计算并展示码率、RTT、丢包率、编码格式
- 修复统计数据恒为空、以及挂断时崩溃的问题

### 5. 客户端改造

- 语音/视频通话窗口 UI、来电接听样式、拒接按钮
- 聊天窗口右上角增加通话入口
- 设置弹窗（账号与存储 / 快捷键 / 关于），快捷键配置持久化
- 通话记录卡片样式改造（头像气泡 + 语音/视频区分图标）

### 6. 工程化

- 6 个应用服务 + MySQL + Redis 的 Docker 编排，含健康检查与重启策略
- 修复配置项双空格导致的端口解析为空、服务监听随机端口的问题

## 技术栈

- **客户端**：C++11、Qt 5.15、WebRTC、Win32
- **服务端**：C++11、Boost.Asio、gRPC / Protobuf、MySQL 8.0、Redis 7
- **构建与部署**：qmake / CMake、Docker Compose
- **平台**：Windows（客户端）、Linux 容器（服务端）

## 系统架构

```
                    HTTP
   客户端 ──────────────────► GateServer ── 登录 / 注册 / 重置密码
      │                           │
      │                           ▼
      │                      StatusServer ── 在线状态、分配 ChatServer、token 下发
      │                           │
      │        TCP 长连接          │
      └──────────────► ChatServer 1 ◄──── gRPC / Redis ────► ChatServer 2
                            │
                    ┌───────┴───────┐
                 MySQL            Redis

    ResourceServer ── 文件分片上传 / 下载
    VarifyServer   ── gRPC 验证码服务
```

- **消息通道**：TCP 长连接，自定义帧格式（2 字节消息 ID + 2 字节长度 + JSON），心跳保活
- **跨服通信**：gRPC 点对点转发 + Redis 发布订阅，保证用户分布在不同 ChatServer 时消息可达
- **通话信令**：复用 IM 消息通道，SDP/ICE 作为通话信令载荷透传

## 快速开始

```bash
git clone git@github.com:tanbiaowu/chat.git
cd chat
git checkout Season_3
docker compose up -d
```

客户端使用 Qt 5.15 + MSVC2019 构建，工程文件为 `client/llfcchat/llfcchat.pro`。

详细部署步骤见 `docker/DEPLOY.md`，通话方案设计见 `通话方案/`。

## 目录结构

```
client/llfcchat     Qt 客户端（聊天、好友、设置、通话 UI）
client/rtc          WebRTC 媒体层（C 接口 + C++ 桥接）
server/GateServer   HTTP 入口
server/StatusServer 服务发现与状态管理
server/ChatServer   长连接与消息路由（含 CallMgr 通话状态机）
server/ChatServer2  第二个 ChatServer 实例，用于验证跨服
server/ResourceServer 文件服务
server/VarifyServer  验证码 gRPC 服务
docker/             Dockerfile 与部署文档
sql备份/            数据库结构与初始化脚本
webrtc-demo/        WebRTC 独立验证示例
通话方案/           通话模块架构设计与交付记录
开发文档/           教程原始文档（非本人编写）
```

## 已知限制

- 未部署 TURN（coturn），目前仅支持局域网与可直连的公网环境；NAT 为严格对称型时通话会失败
- 单机部署，未做并发压测，不提供并发或在线人数指标
- 依赖教程提供的初始化数据，`llfc3` 库结构见 `sql备份/`