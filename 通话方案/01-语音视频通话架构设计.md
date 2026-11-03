---
title: 语音视频通话架构设计
date: 2026-11-01 22:30:00
tags: [C++聊天项目]
categories: [C++聊天项目]
---

## 0. 先说结论（关键决策速查）

| 问题 | 决策 | 理由 |
| --- | --- | --- |
| 媒体走哪里 | 1v1 走 **P2P（SRTP over UDP）**，服务器只转发信令 | 服务器零带宽成本，延迟最低；群聊再上 SFU |
| 信令走哪里 | **复用现有 ChatServer 的 TCP 长连接**，不新建 Node/WS 服务 | 已有登录态、在线表、踢人、跨服 gRPC，省一套鉴权 |
| 媒体引擎 | **原生 libwebrtc**（Windows x64）+ Qt 只负责 UI | 自带 AEC3/NS/AGC、VP8/H264、拥塞控制，不自研 |
| 信令协议 | 3 个 ReqId + `action` 字段（JSON） | 避免为每个动作都加一对 ID，扩展只改 action |
| 帧长度 | `MAX_LENGTH` 由 2048 提到 **8192** | SDP（音频+视频+候选）常超 2KB，现有帧会被服务器断开 |
| 通话状态放哪 | **Redis**（互斥占位 + 会话 HASH + 超时 ZSET），MySQL 存通话记录 | 多 ChatServer 实例共享状态 |
| 业务代码放哪 | 先放 ChatServer（新增 `CallMgr`），不拆独立进程 | 1v1 信令量极小；预留拆出 CallServer 的接口 |
| 进程/线程模型 | 客户端**单进程多线程**；服务端**不新增进程** | 拆进程只在需要崩溃隔离/多端复用时才划算，详见第 11 节 |
| 内网阶段 | 不配 STUN/TURN，host candidate 直连 | 同网段能直接通；`ice_servers` 由服务器下发，后面加 coturn 只改配置 |

---

## 1. 目标与边界

**第一版做什么**

- 1v1 语音通话、1v1 视频通话（通话中可开关麦克风/摄像头）
- 完整呼叫流程：邀请 → 振铃 → 接听/拒接 → 通话 → 挂断
- 异常流程：对方不在线、忙线、超时未接、主叫取消、通话中断线、被踢下线
- 通话记录落库，聊天窗口里出现一条"通话时长 02:31"的卡片

**第一版不做**

- 群组通话 / 多人会议（需要 SFU：mediasoup、LiveKit、SRS）
- 服务端录制、混流、转码
- 屏幕共享（libwebrtc 的 DesktopCapturer 可以二期加）
- 公网穿透（先内网，架构上留好 TURN 的口子）

**核心原则：媒体流不经过你的服务器。** 服务器只做三件事：鉴权、状态仲裁、转发 SDP/ICE。这样 1v1 通话的服务器成本几乎为零，也是面试时能讲清楚的设计取舍。

---

## 2. 总体架构

```
┌──────────────────────┐                        ┌──────────────────────┐
│   客户端 A (Qt)       │                        │   客户端 B (Qt)       │
│  ┌────────────────┐  │                        │  ┌────────────────┐  │
│  │ UI 层           │  │                        │  │ UI 层           │  │
│  │ CallDialog      │  │                        │  │ CallDialog      │  │
│  │ CallWindow      │  │                        │  │ CallWindow      │  │
│  └───────┬────────┘  │                        │  └───────┬────────┘  │
│  ┌───────▼────────┐  │                        │  ┌───────▼────────┐  │
│  │ CallMgr 状态机  │  │                        │  │ CallMgr 状态机  │  │
│  └──┬──────────┬──┘  │                        │  └──┬──────────┬──┘  │
│     │          │     │                        │     │          │     │
│  ┌──▼───────┐ ┌▼───────────┐                ┌─▼───────────┐ ┌▼──────┐ │
│  │ TcpMgr   │ │ RtcEngine  │                │ RtcEngine   │ │TcpMgr │ │
│  │(已有长连接)│ │(libwebrtc)│                │(libwebrtc)  │ │       │ │
│  └──┬───────┘ └─────┬──────┘                └─────┬──────┘ └───┬───┘ │
└─────┼───────────────┼─────────────────────────────┼────────────┼─────┘
      │ TCP 信令       │        SRTP / UDP 媒体       │            │
      │               └──────────P2P 直连────────────┘            │
      │                                                          │
┌─────▼──────────────────────────────────────────────────────────▼─────┐
│                        ChatServer (已有)                              │
│  CServer/CSession ──► LogicSystem ──► CallMgr ──► RedisMgr/MysqlDao   │
│                                    │                                  │
│                                    └── ChatGrpcClient ──► 另一台      │
│                                        (跨服 NotifyCallSignal)        │
└───────────────────────────────┬──────────────────────────────────────┘
                                │
              ┌─────────────────┼──────────────────┐
              ▼                 ▼                  ▼
          MySQL             Redis            （可选）coturn
       call_record      call:user:*          TURN 中继
                        call:id:*            （公网阶段）
                        call:timeout
```

**为什么要复用 ChatServer 而不是另起一个信令服务？**

1. 客户端已经有一条带鉴权的长连接（登录时 `ID_CHAT_LOGIN` 已经校验 token），信令直接复用，不用再做一套 WebSocket 鉴权。
2. 在线状态、多端互踢、跨服路由（`ChatGrpcClient`）都已经实现，通话要用的"对方在不在线、在哪台服"直接查 `uip_{uid}`。
3. 通话是低频操作（信令只有几条），不需要为它单独做高并发架构。

**什么时候该拆出独立 CallServer？** 当出现以下情况：信令 QPS 高到影响聊天、需要独立扩容、需要给 H5/小程序端提供 WSS 接入。到时候把 `CallMgr` 挪出去，加一层 gRPC 接口即可，客户端只改 `call_host` 配置。

---

## 3. 协议设计（客户端 ↔ ChatServer）

### 3.1 复用现有帧格式

现有协议：`2 字节 msg_id + 2 字节 body_len + body(JSON)`，服务器 `const.h` 里 `#define MAX_LENGTH 1024*2`。

**必须先改这一处**：视频通话的 SDP 里面包含音频+视频 m-line、ICE 候选、DTLS 指纹，实测 1.5KB~4KB，会超过 2048 被服务器当成非法包直接断开。

```cpp
// server/ChatServer/const.h
#define MAX_LENGTH  1024*4*2   // 由 2048 提到 8192

// client 侧 tcpmgr.cpp 的解析逻辑同步检查（如果有长度校验也要放宽）
```

2 字节长度字段上限 65535，8192 完全安全。改完后加一条保护：如果 SDP 序列化后超过 8192，客户端分片或直接失败提示，别让服务器静默断开。

### 3.2 新增 ReqId

在 `client/llfcchat/core/global.h` 与 `server/ChatServer/const.h` 的 `MSG_IDS` 中同步追加（现有到 1048）：

```cpp
ID_CALL_SIGNAL_REQ        = 1049,  // 客户端 -> 服务器：呼叫控制/协商
ID_CALL_SIGNAL_RSP        = 1050,  // 服务器 -> 客户端：应答/错误
ID_NOTIFY_CALL_SIGNAL_REQ = 1051,  // 服务器 -> 对端：推送呼叫事件
```

**为什么不给 invite/accept/reject/hangup 各配一对 ID？** 因为动作多、字段相似，用一个 `action` 字段做分发，客户端只需要一个 handler，协议演进（加"通话中邀请第三方""切换摄像头"）不用改 ID 表。代价是服务器要做 action 白名单校验——这正好是必须做的事。

### 3.3 消息体：统一信封

```json
{
  "action":  "invite",
  "call_id": "c_9f3a1c8e",
  "from_uid": 10001,
  "peer_uid": 10002,
  "mode": 2,
  "ts": 1762000000,
  "seq": 12,
  "payload": { }
}
```

| 字段 | 说明 |
| --- | --- |
| `action` | 见下表，服务器按白名单校验 |
| `call_id` | 一次通话的全局唯一 ID，由**服务器**生成并回给主叫（客户端预生成的只作请求关联） |
| `from_uid` | 发送者 uid，服务器从 session 里取，**不信任客户端填的值** |
| `peer_uid` | 目标 uid，仅 invite 时使用 |
| `mode` | 1=语音，2=视频 |
| `seq` | 客户端自增序号，用于日志排查和乱序丢弃 |
| `payload` | 各 action 的私有字段（SDP、ICE、原因码） |

### 3.4 action 一览

| action | 方向 | payload | 服务器行为 |
| --- | --- | --- | --- |
| `invite` | C→S | `{peer_uid, mode, thread_id}` | 校验、占位、生成 call_id、落库、推给对端 |
| `invite_rsp` | S→C | `{call_id, ice_servers[], rtc_config}` | 主叫拿到权威 call_id 和 ICE 配置 |
| `ringing` | C→S→C | `{}` | 被叫启动振铃后回执，转给主叫显示"对方振铃中" |
| `accept` | C→S→C | `{}` | 抢占成功、状态转 connected、记录 answer_time |
| `reject` | C→S→C | `{reason:1}` | 释放占位、状态 rejected、通知主叫 |
| `cancel` | C→S→C | `{}` | 主叫在振铃阶段取消，通知被叫停止振铃 |
| `hangup` | C→S→C | `{reason}` | 通话结束、结算时长、落库、通知对端 |
| `sdp` | C→S→C | `{sdp_type:"offer"|"answer", sdp:"v=0..."}` | 原样透传给对端，服务器不解析 |
| `ice` | C→S→C | `{candidate:"candidate:...", sdp_mid:"0", sdp_mline_index:0}` | 原样透传（trickle ICE） |
| `busy` | S→C | `{reason:5}` | 服务器判定忙线时主动下发 |
| `error` | S→C | `{code, msg}` | 统一错误 |

`hangup` 的 `reason`：1 主叫挂断、2 被叫挂断、3 拒接、4 超时未接、5 忙线、6 主叫取消、7 网络中断、8 服务端异常。

### 3.5 错误码

| code | 含义 | 客户端表现 |
| --- | --- | --- |
| 0 | 成功 | — |
| 2001 | 对方不在线 | Toast "对方不在线" |
| 2002 | 对方忙线中 | Toast "对方正在通话" |
| 2003 | 非好友关系 | 拒绝发起 |
| 2004 | 不能呼叫自己 / 非法的 peer_uid | 忽略 |
| 2005 | 通话不存在或已结束 | 关闭通话窗口 |
| 2006 | 状态非法（如已接通又 accept） | 记日志，挂断 |
| 2007 | 呼叫频率过高 | 提示稍后重试 |
| 2008 | 服务器内部错误 | 提示重试 |
| 2009 | SDP 过大 | 提示版本不匹配 |

### 3.6 关键时序

**正常接听（视频）**

```
主叫A                ChatServer                   被叫B
  |--invite(peer,mode=2)-->|                        |
  |                        | 1.好友校验 2.查 uip_ 在线
  |                        | 3.SET NX call:user:A/B 抢占
  |                        | 4.INSERT call_record(ringing)
  |<--rsp(call_id,ice)-----|                        |
  |                        |--notify invite-------->|
  |                        |<----------rsp ok-------|
  |                        |<----------ringing------|
  |<--notify ringing-------|--notify ringing------->|
  |                        |<----------accept-------|
  |<--notify accept--------|--notify accept-------->|
  |--sdp(offer)----------->|--sdp(offer)----------->|
  |<-----------------------|<--sdp(answer)----------|
  |--ice------------------>|--ice------------------>|
  |<-----------------------|<--ice------------------|
  |=============== SRTP/UDP 媒体 P2P 直连 ===========|
  |   (GetStats: 码率/RTT/丢包/候选对类型)           |
  |--hangup--------------->|--notify hangup-------->|
  |<--rsp(已保存记录)------| UPDATE call_record      |
```

**超时未接**：服务器侧 35s 定时器触发 → 写 `end_reason=4` → 给双方推 `hangup(reason=4)`。

**双方同时呼叫对方（glare）**：靠 Redis 的 `SET NX` 抢占，先到的一方成功，后到的一方拿到 `2002`；客户端本地再做一层保护——手上已有通话时收到 invite，直接回 `busy` 而不弹窗。

---

## 4. 服务端设计

### 4.1 模块划分

```
server/ChatServer/
  CallMgr.h/.cpp       新增：通话会话表、状态机、Redis 占位、超时线程
  CallDao.h/.cpp       新增：call_record 读写（也可以并入 MysqlDao）
  LogicSystem.h/.cpp   修改：注册 CallSignalHandler（1049）
  const.h              修改：MSG_IDS 追加 3 个、MAX_LENGTH 改 8192、CallEndReason 枚举
  data.h               修改：CallSession 结构体
  message.proto        修改：ChatService 增加 NotifyCallSignal RPC（跨服）
  ChatGrpcClient.h/.cpp修改：增加 NotifyCallSignal 的客户端方法
  ConfigMgr            修改：读 [call] 段（ice_servers、call_timeout）
```

`CallMgr` 用现成的 `Singleton` 模板，持有 `RedisMgr`、`MysqlDao`、`UserMgr` 的引用，对外只暴露：

```cpp
class CallMgr : public Singleton<CallMgr> {
public:
    // 处理客户端上行信令，返回给发起方的响应（JSON）
    Json::Value HandleClientSignal(std::shared_ptr<CSession> session,
                                   int from_uid, const Json::Value& msg);
    // 处理跨服 gRPC 推来的信令
    void HandleRemoteSignal(const CallSignalReq& req);
    // 客户端断开时兜底：结束其进行中的通话
    void OnUserOffline(int uid);
    // 每秒扫一次超时
    void OnTimer();
private:
    std::mutex _mutex;
    std::unordered_map<std::string, std::shared_ptr<CallSession>> _calls; // call_id -> 会话
    std::unordered_map<int, std::string> _user_calls;                     // uid -> call_id
};
```

`CallSession` 只需要这些字段：

```cpp
struct CallSession {
    std::string call_id;
    int from_uid = 0;
    int to_uid = 0;
    int mode = 1;              // 1 语音 2 视频
    int state = 0;             // 0 ringing 1 connected 2 ended
    int64_t create_ts = 0;
    int64_t answer_ts = 0;
    int64_t end_ts = 0;
    int64_t thread_id = 0;
    std::string from_server;   // 主叫所在 ChatServer id
    std::string to_server;     // 被叫所在 ChatServer id
};
```

### 4.2 Redis 设计

```
# 用户占位：保证一个用户同时只有一通电话（NX 是并发安全的关键）
SET call:user:{uid} {call_id} NX EX 300

# 通话会话
HSET call:id:{call_id} from {a} to {b} mode {m} state ringing create_ts {t}
EXPIRE call:id:{call_id} 300

# 超时扫描（服务器重启也能恢复）
ZADD call:timeout {deadline_ts} {call_id}

# 在线判断复用现有键
EXISTS uip_{uid}       # 已有：登录时写入 ChatServer ip
```

结束时：`DEL call:user:{from}`、`DEL call:user:{to}`、`ZREM call:timeout {call_id}`，`call:id:{call_id}` 改成 `state=ended` 再保留 60s（方便重连的客户端查最后一通电话的结果）。

> 为什么占位要用 `SET NX` 而不是先查再写？两台客户端同时呼叫同一个人，或者一人同时点语音+视频，先查后写会有竞态。`SET NX` 是原子的，谁先拿到谁赢，天然解决 glare。

### 4.3 数据库表

```sql
CREATE TABLE `call_record` (
  `id`          BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  `call_id`     VARCHAR(64)     NOT NULL,
  `from_uid`    INT             NOT NULL,
  `to_uid`      INT             NOT NULL,
  `mode`        TINYINT         NOT NULL DEFAULT 1 COMMENT '1语音 2视频',
  `state`       TINYINT         NOT NULL DEFAULT 0 COMMENT '0邀请中 1通话中 2已结束',
  `end_reason`  TINYINT         NOT NULL DEFAULT 0 COMMENT '0未结束 1主叫挂断 2被叫挂断 3拒接 4超时 5忙线 6取消 7断线 8异常',
  `thread_id`   BIGINT          NOT NULL DEFAULT 0,
  `create_time` DATETIME        NOT NULL DEFAULT CURRENT_TIMESTAMP,
  `answer_time` DATETIME        NULL,
  `end_time`    DATETIME        NULL,
  `duration`    INT             NOT NULL DEFAULT 0 COMMENT '秒',
  PRIMARY KEY (`id`),
  UNIQUE KEY `uk_call_id` (`call_id`),
  KEY `idx_from` (`from_uid`, `create_time`),
  KEY `idx_to`   (`to_uid`, `create_time`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='通话记录';
```

写入策略：**invite 时 INSERT（state=0）**，accept 时 UPDATE（state=1, answer_time），hangup/超时时 UPDATE（state=2, end_time, duration, end_reason）。这样未接来电也天然有记录，不用单独建表。

### 4.4 服务器侧状态机

```
        invite(校验通过)              accept
IDLE ──────────────────► RINGING ─────────────► CONNECTED
                            │  │                    │
              reject/cancel │  │ timeout 35s        │ hangup / 断线
                            ▼  ▼                    ▼
                        REJECTED / CANCELED / TIMEOUT ──► ENDED
```

每次状态迁移都必须做三件事：改 Redis、改 MySQL、给双方推事件。**先落库再推事件**，否则客户端已经挂了电话、记录却没写进去。

### 4.5 跨服路由

现有 `ChatGrpcClient` 已有 `NotifyKickUser`，照抄一个 `NotifyCallSignal`：

```proto
message CallSignalReq {
  int32  from_uid = 1;
  int32  to_uid   = 2;
  string call_id  = 3;
  string action   = 4;
  string payload  = 5;     // 原样转发的 JSON 字符串
}
message CallSignalRsp { int32 error = 1; }

service ChatService {
  // ...
  rpc NotifyCallSignal(CallSignalReq) returns (CallSignalRsp) {}
}
```

路由逻辑：

1. 查 `uip_{to_uid}` 得到对端 ChatServer 的 ip:port；
2. 如果就是本机，走 `CServer::GetSession(uid)` 直接推；
3. 否则 gRPC 调对端，对端收到后用自己的 `CSession` 推给客户端；
4. 对端不存在或推送失败 → 回 `2001`，主叫收到"对方不在线"。

> 注意：`uip_` 只记录 ChatServer 的地址，不记录 session。真正常驻的映射是各 ChatServer 内存里的 `_sessions`（`CServer::GetSession`），跨服时由对端自己查。这一点和现有的踢人逻辑完全一致。

### 4.6 ICE 服务器配置下发

`config.ini` 增加：

```ini
[call]
call_timeout = 35
ice_servers = [{"urls":["stun:127.0.0.1:3478"]}]
```

在 `invite_rsp` 里原样下发给客户端。**内网阶段可以留空数组**，客户端拿到空数组就用 host candidate 直连；将来部署 coturn 只改配置、重启服务器，客户端不用发版。这是整个设计里最重要的一个"预留口子"。

服务器根据 `mode` 还可以下发不同的 `rtc_config`（例如语音通话限制 `max_bitrate`），客户端不写死。

---

## 5. 客户端设计

### 5.1 目录结构

```
client/llfcchat/call/
  callmgr.h/.cpp          # 通话状态机 + 信令收发 + 超时兜底
  rtcengine.h/.cpp        # libwebrtc 封装（pimpl，头文件不暴露 webrtc 类型）
  rtcengineimpl.h/.cpp    # 真正的实现，只有它 include webrtc 头
  videorenderer.h/.cpp    # 实现 rtc::VideoSinkInterface，I420 -> QImage
  audiosession.h/.cpp     # ADM 初始化、设备枚举与切换（可选）
  calldialog.h/.cpp/.ui   # 来电/去电弹窗（头像、昵称、接听/拒绝、30s 倒计时）
  callwindow.h/.cpp/.ui   # 通话主窗口（远端画面、本地小窗、静音、关摄像头、挂断、计时）
```

**`rtcengine.h` 里绝对不能出现 `#include "api/..."`**，原因见 5.5 的 Qt 宏冲突。

### 5.2 分层与职责

```
CallWindow / CallDialog  ←── 只做 UI，通过信号槽和 CallMgr 交互
        │
     CallMgr             ←── 状态机唯一权威；管 call_id、超时、信令编解码
        │
   ┌────┴─────┐
TcpMgr      RtcEngine     ←── RtcEngine 只管 WebRTC，不碰业务
（已有）      │
          PeerConnectionFactory / PeerConnection / ADM / VideoCapture
```

- **TcpMgr**：新增 1049/1050/1051 的 handler，解析 JSON 后 `emit sig_call_signal(QJsonObject)`，不写业务逻辑。
- **CallMgr**：单例，住主线程；维护 `_state`、`_call_id`、`_peer_uid`、`_mode`、`_deadline`；收到信令驱动状态迁移和 RtcEngine 动作。
- **RtcEngine**：`Start(bool video)`、`SetRemoteSdp`、`AddIceCandidate`、`SetMute(bool)`、`SetCameraEnabled(bool)`、`Stop()`；对外只回调和 Qt 信号（`sigLocalFrame`、`sigRemoteFrame`、`sigIceCandidate`、`sigConnected`、`sigFailed`）。

### 5.3 状态机

```
                    ┌──────────────────────────────────────────┐
                    ▼                                          │
   ┌────────┐  invite 发出   ┌──────────────┐  收到 ringing   ┌─┴────────────┐
   │  Idle  │───────────────►│ OutgoingCall │────────────────►│ OutgoingRing │
   └────────┘                └──────┬───────┘                 └──────┬───────┘
        ▲                           │ 收到 accept                    │
        │                           ▼                                │
        │                    ┌──────────────┐  ICE+DTLS 通  ┌───────▼───────┐
        │                    │  Connecting  │──────────────►│   Connected   │
        │                    └──────┬───────┘               └───────┬───────┘
        │                           │ 失败/超时                     │ hangup
        │                    ┌──────▼───────────────────────────────▼───────┐
        │                    │  Ended（带原因，UI 提示 1.5s 后回 Idle）      │
        │                    └──────────────────────────────────────────────┘
        │
        │ 收到 invite      ┌──────────────┐ 点接听  ┌──────────────┐
        └─────────────────►│ IncomingRing │────────►│  Connecting  │
                           └──────┬───────┘         └──────────────┘
                                  │ 拒绝/超时/主叫取消
                                  ▼
                                Ended
```

状态迁移必须满足的约束：

1. **只有 `Idle` 能发起或接受新通话**；其他状态收到 invite 一律回 `busy`。
2. `Connected` 之后收到的 `invite`、`accept` 全部丢弃并记日志。
3. `Ended` 必须在 1.5s 内回到 `Idle`，否则用户会卡在"通话中"没法再打。
4. 客户端自己也有 **35s 振铃超时**（定时器），即使服务器 timer 挂了也不会一直响。

### 5.4 libwebrtc 封装要点（Windows / Qt）

**线程模型（最容易出错的地方）**

libwebrtc 有自己的 network / worker / signaling 线程，回调都在这些线程里；Qt 的 UI 只能在主线程碰。规则：

- 创建 `rtc::Thread`：`_network_thread`、`_worker_thread`、`_signaling_thread`，全部 `Start()`；
- `PeerConnectionFactory` 用这三个线程创建，**所有 PeerConnection 调用都在 signaling 线程执行**（用 `_signaling_thread->Invoke<>()` 包一层，或者干脆让 CallMgr 的调用都通过 `invokeMethod` 投递）；
- 视频帧（`OnFrame`）在 worker/解码线程，**不要直接碰 QWidget**，转成 `QImage` 后 `emit` 到主线程（`QImage` 是隐式共享，跨线程传是安全的，记得 `qRegisterMetaType<QImage>()`）；
- 退出时顺序必须是：`PeerConnection->Close()` → 释放 tracks/transceivers → 停采集 → 停 ADM → 释放 factory → 停三个线程。顺序错了就是退出崩溃或卡死。

**工厂与轨道**

```cpp
// 版本不同签名会有差异，这里只表达结构
_audioDeviceModule = webrtc::AudioDeviceModule::Create(
        webrtc::AudioDeviceModule::kPlatformDefaultAudio);

_audioProcessing = webrtc::AudioProcessingBuilder().Create();   // AEC3 / NS / AGC

_factory = webrtc::CreatePeerConnectionFactory(
        _network_thread.get(), _worker_thread.get(), _signaling_thread.get(),
        _audioDeviceModule.get(),
        webrtc::CreateBuiltinAudioEncoderFactory(),
        webrtc::CreateBuiltinAudioDecoderFactory(),
        webrtc::CreateBuiltinVideoEncoderFactory(),
        webrtc::CreateBuiltinVideoDecoderFactory(),
        nullptr, _audioProcessing);

// 音频轨
_audioTrack = _factory->CreateAudioTrack("audio", _factory->CreateAudioSource({}));

// 视频轨：VideoCaptureModule 采集 -> 自定义 VideoTrackSource 转发
_videoCapture = webrtc::VideoCaptureFactory::Create(deviceId);
_videoSource  = rtc::make_ref_counted<CaptureTrackSource>(_videoCapture); // 继承 VideoTrackSource
_videoTrack   = _factory->CreateVideoTrack("video", _videoSource);
```

**RTCConfiguration**

```cpp
webrtc::PeerConnectionInterface::RTCConfiguration config;
config.sdp_semantics = webrtc::SdpSemantics::kUnifiedPlan;  // 新 API 必须
config.type = webrtc::PeerConnectionInterface::kAll;        // 内网也先 all
config.network_ignore_mask = webrtc::kDefaultNetworkIgnoreMask; // 忽略 VMware/VirtualBox 虚拟网卡
for (auto& s : ice_servers_from_server) config.servers.push_back(s);
```

> `network_ignore_mask` 是内网调试的关键：装了 VMware/VirtualBox 的机器会多出好几块虚拟网卡，ICE 候选对变多、连通性检查变慢甚至选错网卡，表现为"能连上但没声音"。

**SDP 协商（Unified Plan，trickle ICE）**

1. 主叫：`AddTrack(audio)`、`AddTrack(video)` → `CreateOffer` → `SetLocalDescription`；
2. `OnIceCandidate` 里拿到候选就发 `ice` 信令（不等收集完，降低建连时间）；
3. 被叫：`SetRemoteDescription(offer)` → `AddTrack` 前先看 `SetRemoteDescription` 的 transceiver 方向 → `CreateAnswer` → `SetLocalDescription`；
4. 双方持续交换 `ice`，直到 `IceConnectionState == connected`；
5. 远端 SDP 里如果缺视频 m-line（对方是语音版），本地不要加 video track，否则协商失败。

**渲染**

```cpp
void OnFrame(const webrtc::VideoFrame& frame) override {
    rtc::scoped_refptr<webrtc::I420BufferInterface> i420 =
            frame.video_frame_buffer()->ToI420();
    libyuv::I420ToARGB(i420->DataY(), i420->StrideY(),
                       i420->DataU(), i420->StrideU(),
                       i420->DataV(), i420->StrideV(),
                       _argb.data(), _width * 4,
                       _width, _height);
    QImage img(_argb.data(), _width, _height, QImage::Format_RGB32);
    emit sigRemoteFrame(img.copy());   // copy 一次，避免缓冲被复用
}
```

优化：预分配 `_argb`，按 30fps 节流；本地预览要**水平镜像**；`QImage::copy()` 会产生一次拷贝，720p 30fps 约 80MB/s，CPU 可以接受，介意的话用双缓冲 `QImage` 交替。

**音量/静音**：`_audioTrack->set_enabled(!mute)` 是软静音（不中断采集，恢复快）；`adm->SetMicrophoneVolume(0)` 是硬静音。推荐前者。

**通话质量展示（加分项）**：每 2s `GetStats()` 取 `outbound-rtp` 的 `bytesSent` 算码率、`candidate-pair` 的 `currentRoundTripTime`、`inbound-rtp` 的 `packetsLost`/`jitter`，显示在通话窗口角落——面试时这是"你真的读懂过 WebRTC"的证据。

### 5.5 与 Qt 的集成坑

1. **Qt 宏冲突**：Qt 把 `emit`/`signals`/`slots` 定义成宏，个别 WebRTC 头（以及它们依赖的第三方头）里会用到同名标识符。解决办法二选一：
   - 在 `rtcengineimpl.cpp` 顶部先 `#include <winsock2.h>` `#include <windows.h>`，再 `#undef signals` / `#undef slots` / `#undef emit`，最后 include WebRTC；
   - 或者编译选项加 `QT_NO_KEYWORDS`（但这样 `signals:` 全要改成 `Q_SIGNALS`，改动大，不推荐）。
2. **moc 与 WebRTC 头**：`moc` 解析不了 WebRTC 的复杂模板/宏，所以 `rtcengine.h` 必须是纯 Qt 头 + pimpl。
3. **`winsock2.h` 顺序**：WebRTC 头会拉 `windows.h`，和 Qt 的 `winsock2.h` 顺序冲突时会出现 `winsock2.h already included` 或 `WIN32_LEAN_AND_MEAN` 重定义，统一在 `rtcengineimpl.cpp` 最先 include 解决。
4. **`/bigobj`**：加，WebRTC 模板实例化会让 obj 超过 65535 个节。
5. **`NOMINMAX`**：加，否则 `std::min/max` 和 Windows 宏打架。

### 5.6 UI 与现有界面的接线

- `friendinfopage.ui` 已有 `voice_chat` 按钮（当前只有样式，没连槽）：加 `on_voice_chat_clicked()` → `CallMgr::instance()->StartCall(uid, 1)`；再照样式表补一个 `video_chat` 按钮和图标。
- `chatdialog` 顶部工具栏也放语音/视频按钮，聊天中直接发起。
- 来电弹窗 `CallDialog`：`setWindowFlags(Qt::WindowStaysOnTopHint | Qt::FramelessWindowHint)`，显示头像、昵称、"邀请你视频通话"、接听（绿）/拒绝（红），30s 倒计时进度条，同时 `QApplication::beep()` 振铃（或循环播放 `res/ring.wav`）。
- 通话窗口 `CallWindow`：
  - 视频：远端全屏铺底（保持宽高比，黑边），本地小窗右上角可拖拽；
  - 语音：显示头像 + 通话计时 + "正在通话"；
  - 底部按钮：静音、关摄像头、切换摄像头（预留）、挂断；
  - 左上角显示对方昵称和网络质量。
- **通话记录卡片**：通话结束后服务器往会话里插一条消息（`msg_type=3`，content 存 JSON：`{"call":1,"mode":2,"duration":151,"reason":1}`），客户端在 `TextBubble` 里识别并渲染成"📞 通话时长 02:31"。这样通话记录和聊天记录天然在一条时间线上。

### 5.7 异常处理清单

| 场景 | 处理 |
| --- | --- |
| 主叫发出 invite 后 35s 无应答 | 服务器定时器结束 + 客户端本地定时器兜底，双方提示"无人接听" |
| 被叫正在通话 | 服务器 `SET NX` 失败 → 2002，主叫提示"对方忙线" |
| 通话中一方断网 | TCP 断开触发 `CSession` 关闭 → `CallMgr::OnUserOffline` → 给对方推 hangup(7)；客户端还有 30s 心跳超时兜底 |
| 通话中被踢下线 | 现有 `ID_NOTIFY_OFF_LINE_REQ` 处理里增加 `CallMgr::ForceHangup()` |
| 摄像头被其他程序占用 | `VideoCaptureModule::StartCapture` 失败 → 降级为语音，提示"摄像头不可用" |
| 摄像头/麦克风权限被系统禁用 | Windows 设置→隐私→相机/麦克风→允许桌面应用；启动时枚举设备为空就明确提示 |
| 同一用户两个客户端（多端） | 已被踢人逻辑保证单端在线；若保留多端，invite 时推给所有端，任一端接听即取消其他端振铃 |
| 服务器重启 | Redis 里的 call 占位 TTL 自然过期；客户端 35s 超时后回 Idle |

---

## 6. libwebrtc 编译与接入（Windows x64）

### 6.1 编译产物

```bat
:: 1. 准备 depot_tools，加入 PATH，设置（重要：用本机 VS 而不是 Google 内部工具链）
set DEPOT_TOOLS_WIN_TOOLCHAIN=0
set vs2022_install=C:\Program Files\Microsoft Visual Studio\2022\Community

:: 2. 拉源码（约 20GB，1~3 小时，视网络）
mkdir webrtc-checkout && cd webrtc-checkout
fetch --nohooks webrtc
gclient sync

:: 3. 生成构建文件
cd src
gn gen out/Release --args="is_debug=false rtc_include_tests=false rtc_build_examples=false rtc_build_tools=false rtc_use_h264=true target_cpu=\"x64\" is_component_build=false"

:: 4. 编译（首次 1~3 小时，之后增量）
autoninja -C out/Release webrtc
```

产物：`out/Release/obj/webrtc.lib`（Release 约 300~500MB）。

- `rtc_use_h264=true`：启用 OpenH264 编码 + Windows MediaFoundation 硬解，视频质量/CPU 都更好（VP8 始终可用，作为兜底）。
- `rtc_include_tests=false`：不编译测试，省一半时间。

### 6.2 链接进 Qt 工程

新建 `client/llfcchat/webrtc.pri`：

```qmake
WEBRTC_ROOT = $$PWD/third_party/webrtc
WEBRTC_OUT  = $$WEBRTC_ROOT/out/Release

INCLUDEPATH += $$WEBRTC_ROOT
DEPENDPATH  += $$WEBRTC_ROOT

CONFIG += c++17
QMAKE_CXXFLAGS += /std:c++17 /bigobj /utf-8
DEFINES += WEBRTC_WIN NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS

LIBS += "$$WEBRTC_OUT/obj/webrtc.lib"
LIBS += -lwinmm -lmsdmo -ldmoguids -lwmcodecdspuuid -lamstrmid -lstrmiids \
        -lmfuuid -lmfplat -lmf -lmfreadwrite -lmswsock -lws2_32 -lsecur32 \
        -lcrypt32 -liphlpapi -ldbghelp -lshlwapi -lole32 -loleaut32 -lksuser \
        -ld3d11 -ldxgi
```

`llfcchat.pro` 里 `include(webrtc.pri)`，并把 `call/*.cpp` 加进 `SOURCES`。

**CRT 必须一致**：WebRTC 用 clang-cl + MSVC STL 编出来，Qt 的 msvc2019 kit 用 MSVC 编。要么（推荐）把整个 Qt 工程也切到 **clang-cl kit**（Qt 6.7 的 msvc2019_64 库和 clang-cl 是 ABI 兼容的，只需要把 kits 里的编译器换成 `clang-cl.exe` + `lld-link`），要么确认两边都是 `/MD`：

```bat
dumpbin /directives out\Release\obj\webrtc.lib | findstr RuntimeLibrary
```

出现 `LNK2038: mismatch detected for 'RuntimeLibrary'` 就是这里的问题，统一 `/MD`（Release）/`/MDd`（Debug）即可，不要混 `/MT`。

### 6.3 常见编译/链接错误对照

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| `LNK2038 RuntimeLibrary mismatch` | CRT 不一致 | 同上，统一 `/MD`，或整体切 clang-cl |
| `LNK2005` 重复符号（`operator new`、STL） | 静态库自带 CRT | `/NODEFAULTLIB:libcmt`，或改用 clang-cl 同套 STL |
| `winsock2.h already included` | 头顺序 | `rtcengineimpl.cpp` 第一行 include `winsock2.h` |
| `error C2059: 语法错误:“public”` | Qt `signals` 宏污染 | `#undef signals/slots/emit`，或 pimpl 隔离 |
| `fatal error C1128: 节数超过对象文件格式限制` | 模板太多 | `/bigobj` |
| 启动即崩溃在 `PeerConnectionFactory` | 线程没 Start / ADM 未 Init | 检查三个线程和 `adm->Init()` 返回值 |
| 退出时卡死/崩溃 | 释放顺序错 | 先 Close PeerConnection，再停线程 |

---

## 7. 从内网到公网（后续演进，不用现在做）

1. **TURN**：一台有公网 IP 的服务器跑 coturn，开放 3478/udp、3478/tcp、49152-65535/udp；`config.ini` 的 `ice_servers` 填 `turn:...`，客户端零改动（因为配置是服务器下发的）。
2. **证书**：coturn 用 `turns:` 需要 TLS 证书；内网阶段不需要。
3. **对称型 NAT / 企业防火墙**：只能靠 TURN 中继，此时服务器开始产生带宽成本。
4. **群组通话**：引入 SFU（LiveKit 最省事，mediasoup 最灵活），客户端 `RtcEngine` 从"一个 PeerConnection"改成"一个上行 PeerConnection + N 个下行"，CallMgr 状态机加"房间"概念。
5. **录制**：SFU 侧录制，客户端不参与。

---

## 8. 实施计划（建议顺序）

| 阶段 | 内容 | 产出 / 验收 | 预估 |
| --- | --- | --- | --- |
| P0 | 协议落地：`MAX_LENGTH` 改 8192、3 个 ReqId、`CallMgr` 骨架 + Redis 占位 + 落库；客户端只弹窗、不通媒体 | 两个客户端能看到来电弹窗，接听后双方打印 call_id，DB 里能查到记录 | 0.5~1 天 |
| P1 | 编译 libwebrtc + `RtcEngine` 跑通**纯音频**（先不做视频） | 本机开两个客户端，能听到对方声音，AEC 正常（不啸叫） | 2~3 天（编译占大头） |
| P2 | 视频采集 + 渲染 + 通话 UI | 视频画面双向可见，可静音/关摄像头/挂断 | 1~2 天 |
| P3 | 异常路径全量：拒接、取消、超时、忙线、断线、被踢、摄像头占用 | 每个场景都有明确提示，状态机能回 Idle | 1 天 |
| P4 | 通话记录卡片 + 未接来电红点 + 历史查询 | 聊天窗口出现通话记录，好友列表显示未接来电 | 0.5 天 |
| P5（可选） | coturn + 公网验证 + GetStats 质量面板 | 跨网络通话成功，能看到码率/RTT/丢包 | 1 天 |

**建议并行**：P1 的 libwebrtc 编译放后台跑（几小时），同时把 P0 的服务端和客户端弹窗做完，不要干等编译。

---

## 9. 内网联调 checklist

- [ ] 两台机器同一网段，能互相 ping 通；
- [ ] Windows 防火墙首次弹窗点"允许"，或手动放行 `llfcchat.exe` 的 UDP 入站；
- [ ] 关闭 VMware/VirtualBox 虚拟网卡，或在 `RTCConfiguration` 里设 `network_ignore_mask`；
- [ ] 两台机器的系统时间误差 < 5 分钟（DTLS 证书有效期校验）；
- [ ] 摄像头/麦克风权限：设置 → 隐私和安全性 → 相机/麦克风 → 允许桌面应用；
- [ ] 先测"本机两个客户端"（回环），再测"两台机器"（局域网），最后才测跨网；
- [ ] 日志里打印选中的候选对（`candidate-pair` 的 local/remote candidate type），host 对 host 才是真 P2P。

---

## 10. 面试/文档可以讲的点

1. **为什么媒体不走服务器**：1v1 场景服务器只承担信令，带宽成本≈0；代价是 NAT 穿透失败需要 TURN 兜底，所以 `ice_servers` 必须由服务器下发而不是写死在客户端。
2. **glare 怎么解决**：Redis `SET NX` 做用户级通话占位，天然原子；客户端本地状态机再兜一层。
3. **SDP 为什么需要特殊处理**：现有 2KB 帧限制装不下视频 SDP，放大到 8KB；再大就要分片，或者把信令拆到独立通道。
4. **回声怎么消**：不是自己写，是 libwebrtc 的 AEC3（在 `AudioProcessing` 里），前提是采集和播放都走同一个 ADM，否则参考信号对不上，AEC 失效——这是很多人自研 RTC 时踩的坑。
5. **怎么定位"连上了没声音"**：先看 `IceConnectionState`/`DtlsState`，再看 `GetStats` 的 `inbound-rtp.bytesReceived` 是否增长，最后才怀疑设备；顺序错了会在错误的方向上耗一天。
6. **为什么通话记录和聊天记录共用一张消息表**：用户体验上是一条时间线，实现上只需要加一个 `msg_type`，比单独做"通话历史页"成本低得多。

---

## 11. 进程与线程模型：到底要不要拆进程

### 11.1 结论

| 位置 | 结论 | 一句话理由 |
| --- | --- | --- |
| 客户端 | **单进程 + 多线程**（`RtcEngine` 可整体搬进子进程，见 11.9） | libwebrtc 自己就是多线程模型，拆进程的收益在崩溃隔离而不在性能 |
| 服务端 | **不新增进程**，`CallMgr` 跑在现有 ChatServer 进程里 | 1v1 信令是低频小包，CallMgr 只是内存 map + Redis 读写 |
| 服务端扩容 | 靠**多实例 ChatServer**（你已经有 chatserver1/2）横向扩，不是靠单机多进程 | 用户天然按登录落点分散到不同 ChatServer |

> 注意区分两件事：**多进程**是为了水平扩展和故障隔离（服务端），**多线程**是为了并行干活（客户端媒体管线）。它们不是同一个层面的选择。

### 11.2 客户端：为什么单进程就够

一次通话在单进程里真正干活的线程：

```
主线程            Qt UI / 事件循环 / CallMgr 状态机
TcpThread         已有：TCP 收包、心跳（你现在的 TcpMgr 就住在这里）
network thread    WebRTC：ICE、STUN、SRTP 收发
worker thread     WebRTC：编解码、jitter buffer、AEC
signaling thread  WebRTC：PeerConnection 的 API 线程、SDP 协商
ADM 内部线程      音频采集 / 播放（Windows Core Audio）
MF 内部线程       视频采集（MediaFoundation）
渲染线程          可选：I420 → ARGB 转换
```

总共 8~12 个线程，对桌面程序完全正常。**这些线程由 libwebrtc 自己管，你不需要再开。**

拆成子进程（像 QQ/微信那样把音视频放进独立进程）要付的代价：

1. **视频帧要跨进程**：管道传 720p 30fps 至少 80MB/s，得用共享内存 + 环形缓冲 + 帧号同步，代码量比通话本身还大；
2. **状态一致性**：通话状态机在子进程，UI 在主进程，来电弹窗、挂断、踢人下线都要双向同步，多一套 IPC 协议；
3. **进程守护**：子进程崩了要重启、恢复通话状态、清理摄像头句柄，否则摄像头被残留进程占着，下次打不开；
4. **调试变难**：断点要跨两个进程，崩溃栈要两边符号；
5. **收益有限**：你的 IM 不是 7×24 常驻的商业客户端，崩溃一次重启的代价可接受。

**结论：P0~P4 全部单进程。** 真要做进程隔离，等这套东西稳定跑起来、且你有明确的"媒体库崩溃拖垮主程序"的实际数据再说。

### 11.3 但有两个"必须遵守"的单进程规则

**规则一：`PeerConnectionFactory` 是进程级单例，不要每次通话 new 一个。**

libwebrtc 的 factory 初始化时会拉起音频设备、编解码器注册表、field trials。每次通话新建/销毁，轻则泄漏，重则第二次通话没声音、退出时崩溃（音频设备被重复初始化）。正确结构：

```cpp
class RtcEngine {                 // 进程内唯一（Singleton）
    rtc::scoped_refptr<webrtc::PeerConnectionFactoryInterface> _factory;  // 进程生命周期
    std::unique_ptr<PeerConnection> _pc;                                  // 每次通话一个
    void StartCall(...);          // 只创建 _pc / tracks
    void EndCall();               // 只销毁 _pc / tracks，factory 保留
};
```

`CallMgr` 也是单例，但它是"业务状态机"，`RtcEngine` 是"媒体引擎"，两者的生命周期都是进程级，**通话级的对象只有 PeerConnection 和 tracks**。

**规则二：任何 WebRTC 回调线程里都不许做阻塞或碰 UI。**

`OnFrame`、`OnIceCandidate`、`OnConnectionChange` 都在 WebRTC 的线程里。在这些回调里弹窗、发 TCP、等锁，轻则卡顿，重则和 Qt 主线程互相等死。统一做法：回调里只做数据转换 + `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` 投递到主线程。

### 11.4 视频渲染要不要单独开线程

要，但只用**一个**线程，不要用线程池：

- 主线程每帧做 `I420ToARGB`（720p 约 2~4ms）+ `drawImage`，30fps 下会吃掉 10% 左右的主线程时间，窗口拖动/滚动时会明显掉帧；
- 放到一个专用渲染线程做色彩空间转换，主线程只负责 `QPainter::drawImage`（约 0.5ms）；
- 用"最新帧覆盖"策略：渲染线程有 `_pending` 就丢掉旧帧，不要排队——视频通话丢帧比延迟累积好得多。

### 11.5 服务端：什么情况下才真的需要独立 CallServer 进程

判断标准（满足任意两条再拆）：

| 信号 | 说明 |
| --- | --- |
| 信令 QPS 影响到聊天 | 例如要给 H5/小程序端提供 WSS 接入，协议栈都不同 |
| 需要独立扩容 | 通话信令和聊天消息的扩容曲线差一个量级 |
| 需要独立发布 | 改通话逻辑不想重启聊天服务（通话涉及媒体参数调优，发版更频繁） |
| 需要隔离故障 | 一次通话异常不能影响聊天长连接 |

不满足就放在 ChatServer 里。**拆出去的成本**：GateServer 要下发 `call_host`、客户端要多维护一条连接、`CallMgr` 和 `CSession` 的在线状态要跨进程同步（Redis 已有，但要处理"推送时用户刚好掉线"的竞态）、踢人逻辑要跨服务回调挂断。对 1v1 来说这些成本完全不划算。

### 11.6 服务端内部的线程模型（直接复用现有结构）

你现在的 ChatServer 已经是：`AsioIOServicePool`（多个 io 线程）+ `LogicSystem`（单个业务线程 + 消息队列）。`CallMgr` 加进来时要注意：

- **不要在 io 线程里直接操作 `_calls` 和 Redis**：现有设计已经把所有业务投递到 `LogicSystem` 的队列里串行处理，CallMgr 的 `HandleClientSignal` 就跑在这个线程，天然无锁，**不要自己再加锁**；
- **超时定时器不要在独立线程里直接改 `_calls`**：`CallMgr::OnTimer()` 由 timer 线程触发时，把"某 call 超时"这件事包装成一条内部消息 `PostMsgToQue`，让 LogicSystem 线程去处理。这样 CallMgr 的所有状态变更都在同一个线程，不用加锁，也不会有数据竞争；
- **跨服 gRPC 回调同理**：gRPC 的完成队列线程收到 `NotifyCallSignal` 后，投递给 LogicSystem，不要就地处理。

一句话：**CallMgr 只被 LogicSystem 线程碰**，这和现有 `UserMgr`、`MysqlDao` 的用法是一致的。

### 11.7 面试可以这么答

> "客户端是单进程多线程。WebRTC 本身分 network/worker/signaling 三条线程，音频采集、视频采集、渲染各有自己的线程，所以进程里大概十来个线程，但都是库自己管的。我们没有做进程隔离，因为视频帧跨进程要用共享内存做环形缓冲，还要多一套状态同步和进程守护，对 1v1 通话收益很低；如果将来要给多端复用媒体能力，或者媒体库崩溃率影响主程序稳定性，才会考虑把 RTC 抽成独立进程或本地服务。服务端这边通话信令放在 ChatServer 进程内，因为信令是低频小包，状态机只被单个业务线程访问，不需要锁；扩容靠多实例而不是单机多进程。"

### 11.8 微信为什么要多进程，而你的刀该切在哪

**先纠正一个常见误解：微信的多进程不是为通话性能做的。**

微信桌面端是一个多进程组合：主进程（消息、通讯录、UI、长连接）、小程序容器（Chromium 多进程）、内置浏览器、音视频/播放器模块、崩溃捕获进程（crashpad handler）。其中 Chromium 的多进程是它自带的架构（渲染进程沙箱、site isolation、GPU 进程），属于"引入了一个容器"的必然结果，不是产品为了通话做的设计。真正和你的问题相关的是：**微信把音视频放进了独立进程**。

它这么做的四条理由，逐条对照你的项目：

| 微信的理由 | 微信为什么必须 | 对你是否成立 |
| --- | --- | --- |
| **崩溃隔离**：媒体库崩了绝不能断长连接 | 10 亿用户，任何一次崩溃都是事故；消息在线是产品的生命线 | **部分成立**。取决于你编出来的 libwebrtc 崩溃率。Windows 上 libwebrtc 在退出阶段（线程析构、设备关闭）崩溃并不罕见，如果确实频繁，隔离就是值得的 |
| **安全沙箱**：解码网络来的码流是攻击面 | 解码器被恶意码流打穿 = 用户设备沦陷，浏览器级安全要求 | **基本不成立**。你没有 AppContainer/沙箱基础设施，公网 1v1 会话也只连好友，攻击模型弱得多 |
| **内存回收**：长时间驻留 + 历史 32 位进程 | 32 位地址空间会耗尽，独立进程退出即可整块归还 | **不成立**。x64，一次通话结束就释放，不存在长期驻留 |
| **独立发版/灰度**：媒体模块迭代快于主程序 | 灰度、回滚、热修是常规操作 | **不成立**。单人项目，重编一个 exe 就是发版 |
| **多端复用**：一套 RTC 给 Win/Mac/移动端 | 统一媒体栈，减少重复实现 | **未来可能成立**。如果哪天要做移动端或网页端，把 RTC 抽成独立服务就有价值 |

**所以你的直觉有一半是对的**：进程边界应该切在"最不稳定、最不可信、生命周期最短"的模块上。微信切的是"媒体 + 容器"，业务逻辑（消息、通讯录、状态）始终留在主进程。

对应到你的项目：

```
❌ 错误切法：把 CallMgr、来电弹窗、信令也拆出去
    → 通话状态机和 UI 跨进程，多一套 IPC 同步，纯粹增加复杂度

✅ 正确切法：只把 RtcEngine 搬进子进程
    → CallMgr（业务状态机）、UI、TcpMgr 留在主进程
    → 子进程只干一件事：采集、编解码、SRTP、渲染
```

**判断依据建议用数据，不要拍脑袋。** 先在现有客户端加崩溃捕获（`SetUnhandledExceptionFilter` + `MiniDumpWriteDump`），跑一两周，看崩溃栈是否集中在 webrtc 的线程析构/设备关闭上。如果确实集中在那儿，做进程隔离的理由就非常硬——而且这时候你在文档里写的是"基于崩溃数据的决策"，比"因为微信这么做"有说服力得多。

### 11.9 最小可行的多进程方案（如果你决定做）

#### 进程划分

```
llfcchat.exe          主进程：Qt UI、TcpMgr 信令、CallMgr 状态机、UserMgr
llfcchat_rtc.exe      媒体进程：libwebrtc 全部（factory、PeerConnection、ADM、采集、渲染）
```

#### 两条 IPC 通道

**控制通道**（低频、必须可靠）：`QLocalSocket`（Windows 下就是命名管道），长度前缀 + JSON。

```
主进程 → 子进程:  start_call{video,call_id} / set_remote_sdp{sdp} / add_ice{cand}
                  / set_mute{b} / set_camera{b} / hangup
子进程 → 主进程:  local_sdp{sdp} / ice{cand} / state{ice,dtls} / stats{bitrate,rtt,loss}
                  / device_list{cams,mics} / error{code,msg}
```

控制消息很小，命名管道的吞吐完全够（一秒钟几条）。

**画面通道**（高频，别走管道）：两个选择。

| 方案 | 做法 | 优点 | 缺点 |
| --- | --- | --- | --- |
| A. 共享内存回传 | 子进程把 I420/ARGB 写进共享内存环形缓冲，主进程按帧号读取并渲染 | 主进程完全掌控窗口（全屏、画中画、截图都方便） | 720p30 约 80MB/s 内存带宽；帧生命周期要自己管（写者不能覆盖正在被读的帧） |
| B. 子进程自己渲染 + 窗口嵌入 | 子进程建无边框窗口，主进程 `QWindow::fromWinId(hwnd)` + `createWindowContainer()` 嵌入 | **零拷贝**，主进程不参与像素处理 | DPI 缩放、多显示器、全屏切换、焦点处理都要额外做 |

**推荐 B**，这也是 Chrome/微信的做法（渲染进程管自己的窗口，浏览器进程只负责合成和摆放）。但要提前想清楚：主窗口移动/缩放时要同步子窗口位置（可以给子窗口设 `WS_CHILD` 挂到主窗口的某个 HWND 下，让 Windows 自己管裁剪），以及 150% DPI 下子进程必须自己调 `SetProcessDpiAwarenessContext`。

#### 生命周期：必须用 Job Object

主进程崩溃时，如果子进程还活着，**摄像头和麦克风句柄被它占着，用户下次打不开**。解决：

```cpp
HANDLE job = CreateJobObject(nullptr, nullptr);
JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info));
AssignProcessToJobObject(job, pi.hProcess);   // 主进程退出 → 子进程被系统杀掉
```

再加一层保险：子进程起一个线程 `WaitForSingleObject(parent_process, INFINITE)`，父进程没了就自己 `ExitProcess`。

#### 崩溃恢复

子进程崩了，主进程会收到 `QProcess::finished`。**不要尝试恢复通话**（PeerConnection 状态、DTLS 会话、ICE 候选对全没了，恢复的逻辑比重建还复杂）。正确做法：

1. `CallMgr` 判定"本端媒体异常"，给对端发 `hangup(reason=8)`；
2. UI 提示"通话异常结束"，1.5s 回 Idle；
3. 下次发起通话时重新拉起子进程（懒启动，不常驻，省内存也省摄像头占用）。

#### 版本握手

子进程启动后先发一条 `hello{proto_version, webrtc_version, cams[], mics[]}`，主进程校验版本一致才允许发起通话。**主进程和子进程必须同版本发布**，否则 IPC 字段一改就是运行时崩溃，而且这种崩溃很难查。

#### 成本与工期

| 项 | 工作量 |
| --- | --- |
| 子进程骨架 + QLocalSocket 控制通道 + 握手 | 0.5 天 |
| 把 RtcEngine 从"进程内类"改成"IPC 代理"（接口不变） | 0.5~1 天 |
| 窗口嵌入 / 或共享内存帧传输（选一） | 1~1.5 天 |
| Job Object、崩溃恢复、双进程日志与 dump | 0.5 天 |
| 调试与联调（两个进程的断点、日志对齐） | 1 天 |
| **合计** | **3.5~4.5 天** |

#### 迁移成本为什么可控

因为第 5 节里 `RtcEngine` 已经是 **pimpl + 纯数据接口**：对外只有 `StartCall / SetRemoteSdp / AddIce / SetMute / Stop` 和几个 Qt 信号，头文件里没有一个 webrtc 类型。所以"进程内实现"和"IPC 代理实现"可以互换：

```cpp
// callmgr.cpp 里只依赖这个抽象
std::unique_ptr<IRtcEngine> engine = CreateInProcessEngine();
// 或者
std::unique_ptr<IRtcEngine> engine = CreateIpcEngine("llfcchat_rtc.exe");
```

建议的实施顺序：**先按单进程把 P0~P2 跑通（能听到声音、能看到画面），再花 2 天把 `RtcEngine` 换成 IPC 实现。** 反过来先做多进程，你会同时调试"WebRTC 能不能通"和"IPC 通不通"两件事，出问题时无法定位是哪一层的错——这是最容易把项目拖死的地方。

#### 什么时候不值得做

- 你还没跑通一次完整的通话：先跑通，再谈隔离；
- 你的崩溃率数据里 webrtc 占比很低：那瓶颈在别处；
- 你只有 1~2 周做这个项目：多进程的调试成本会吃掉大部分时间，而答辩时"我们用了多进程"远不如"通话稳定、异常路径完整"加分。
