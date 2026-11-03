---
title: 生产化部署与多进程演进
date: 2026-11-01 23:10:00
tags: [C++聊天项目]
categories: [C++聊天项目]
---

## 0. 两个问题的答案

**问题一：后续升级到多进程 OK 吗？**

OK，而且是推荐的节奏。但"后续能升"不是自动成立的，取决于现在有没有留好缝。只要满足下面 7 条，迁移就是"新增一个 `IpcRtcEngine` 实现类 + 一个子进程入口"，UI 和 CallMgr 一行不改：

| # | 现在必须做到的 | 做不到的后果 |
| --- | --- | --- |
| 1 | `IRtcEngine` 是纯虚接口，头文件里没有 `webrtc::` 类型 | 迁移时所有 include 了 webrtc 的 UI/业务文件全要改 |
| 2 | 工厂函数创建引擎，`CallMgr` 不 `new` 具体类 | 换成 IPC 实现时要改 CallMgr |
| 3 | 帧通过 `QImage` 回调交付，且 `QImage` 能包装外部内存 | 共享内存传帧时要大改渲染路径 |
| 4 | 渲染目标抽象成 `VideoView`，UI 不假设"像素一定在本地" | 想走"子进程渲染 + 窗口嵌入"零拷贝方案时，UI 全要重写 |
| 5 | 设备枚举/权限检查在引擎侧，UI 只读引擎报上来的设备列表 | 子进程里拿不到设备时 UI 逻辑全废 |
| 6 | 状态回调用自定义枚举，不用 webrtc 的枚举 | IPC 序列化 webrtc 内部枚举，版本一升级就崩 |
| 7 | 日志带 `call_id` + `pid`，两进程写同一套格式 | 拆完进程后日志对不上，故障无法定位 |

**问题二：怎么模拟正式生产环境？**

生产环境不是"多起几个容器"，而是四件事凑齐：**边缘（TLS/反代/限流）+ 媒体基础设施（TURN）+ 可观测性（指标/日志/告警）+ 故障演练**。你现在缺的是后三件，容器化反而已经做得差不多了（`docker/DEPLOY.md`）。

下面给一套**单机全量模拟**的方案：一台机器、一个 `docker compose`、全部组件，端口不冲突，行为和生产一致。

---

## 1. 多进程演进：现在就要留的缝

### 1.1 引擎接口（唯一需要现在定死的东西）

```cpp
// call/irtcengine.h —— 只依赖 Qt 和 STL，禁止出现任何 webrtc 头
#pragma once
#include <QImage>
#include <QString>
#include <functional>
#include <memory>
#include <vector>

enum class CallMode { Audio = 1, Video = 2 };
enum class RtcState { Idle, Connecting, Connected, Failed, Closed };

struct IceServerCfg {
    std::vector<std::string> urls;
    std::string username;
    std::string credential;
};

struct CallConfig {
    CallMode mode = CallMode::Audio;
    bool is_caller = false;
    std::vector<IceServerCfg> ice_servers;
    int max_bitrate_kbps = 1500;
};

struct IceCandidate {
    std::string candidate;
    std::string sdp_mid;
    int sdp_mline_index = 0;
};

struct CallStats {
    int bitrate_kbps = 0;
    int rtt_ms = 0;
    double loss_rate = 0.0;
    std::string codec;
    int width = 0, height = 0;
    bool relay_used = false;          // 是否走了 TURN 中继
    std::string selected_pair;        // host/host, relay/relay ...
};

struct DeviceList {
    std::vector<std::pair<std::string, std::string>> cameras;  // id, 名称
    std::vector<std::pair<std::string, std::string>> mics;
};

class IRtcEngine {
public:
    virtual ~IRtcEngine() = default;

    virtual bool Start(const CallConfig& cfg) = 0;
    virtual void SetRemoteSdp(const std::string& type, const std::string& sdp) = 0;
    virtual void AddIceCandidate(const IceCandidate& c) = 0;
    virtual void SetMute(bool mute) = 0;
    virtual void SetCameraEnabled(bool on) = 0;
    virtual void SwitchCamera(const std::string& device_id) = 0;
    virtual void Stop() = 0;

    // 渲染目标：进程内实现自己画；子进程实现把 HWND 交给子进程
    virtual void AttachRenderTarget(quintptr remote_wid, quintptr local_wid) = 0;

    virtual DeviceList EnumerateDevices() = 0;

    // 回调（实现方保证在 Qt 主线程触发，UI 可直接用）
    std::function<void(const std::string& type, const std::string& sdp)> on_local_sdp;
    std::function<void(const IceCandidate&)> on_ice;
    std::function<void(RtcState)> on_state;
    std::function<void(const QImage&)> on_local_frame;
    std::function<void(const QImage&)> on_remote_frame;
    std::function<void(const CallStats&)> on_stats;
    std::function<void(int code, const std::string& msg)> on_error;
};

// 两个实现，同一套接口
std::unique_ptr<IRtcEngine> CreateInProcessEngine();
std::unique_ptr<IRtcEngine> CreateIpcEngine(const QString& child_exe);
```

**关键点说明**

- `AttachRenderTarget` 是所有缝里最关键的一条。有了它，两种子进程方案都能支持：
  - 共享内存回传帧：实现里忽略 `wid`，照常走 `on_remote_frame`；
  - 子进程渲染 + 窗口嵌入：实现里把 `wid` 传给子进程，子进程 `SetParent` 挂上去，**零拷贝**。
  
  如果 UI 写死"我拿到 QImage 自己 paintEvent 画"，第二种方案就再也做不了了。
- 回调统一在 Qt 主线程触发：进程内实现自己 `invokeMethod`，IPC 实现把管道消息投到主线程。这样 UI 层完全不用关心引擎在哪个进程。
- `EnumerateDevices` 放在接口上：子进程方案里设备枚举必须由子进程做（它拿着设备句柄）。

### 1.2 `VideoView` 抽象（第二关键）

```cpp
// call/videoview.h
class VideoView : public QWidget {
    Q_OBJECT
public:
    // 方案 A：引擎会把帧推过来
    void setFrame(const QImage& img);
    // 方案 B：让引擎把外部窗口挂进来
    void attachForeignWindow(quintptr wid);
protected:
    void paintEvent(QPaintEvent*) override;   // 有 frame 就画，有 foreign window 就留空
};
```

UI 只跟 `VideoView` 打交道，永远不直接持有 `QImage` 或 `WId`。这条做到了，渲染方案的切换才是"改一个类"。

### 1.3 子进程的工程形态（生产版，不是玩具版）

| 项 | 生产做法 | 为什么 |
| --- | --- | --- |
| 启动时机 | **按需启动**，通话结束就退出 | 常驻会一直占着摄像头/麦克风，用户会投诉"摄像头灯一直亮" |
| 父进程退出 | Job Object `KILL_ON_JOB_CLOSE` + 子进程 `WaitForSingleObject(parent)` | 否则孤儿进程占着设备，用户下次打不开 |
| 崩溃恢复 | 不恢复通话，判 `Failed` 通知对端挂断，下次通话重新拉起 | 恢复 DTLS/ICE 会话的复杂度远超重建 |
| 崩溃循环 | 60 秒内崩溃 ≥3 次就禁止本次会话再拉起，提示"音视频组件异常" | 否则无限重启把 CPU 打满 |
| 版本 | `hello{proto_version, engine_version, os}` 握手，不一致拒绝通话 | 主/子进程必须同版本发布 |
| 日志 | 同一个 `call_id` + `pid` + `role=main|rtc`，写同一目录 | 排查时按 call_id 聚合两个进程 |
| 崩溃上报 | 子进程也装 `SetUnhandledExceptionFilter` + MiniDump | 子进程崩溃才是要抓的那种 |

**迁移顺序建议**（很重要）：

1. 单进程跑通 P0~P2（能听见、能看见）；
2. 加崩溃捕获，跑一两周，看崩溃是否集中在 webrtc；
3. 再把 `CreateInProcessEngine()` 换成 `CreateIpcEngine()`，做 3~4 天。

反过来先做多进程，你会同时调"WebRTC 通不通"和"IPC 通不通"，出问题无法分层定位。

---

## 2. "生产环境"到底指什么

先对齐定义。生产环境和开发环境的差别不在"服务多"，而在这五件事：

| 维度 | 开发环境（你现在） | 生产环境 |
| --- | --- | --- |
| 配置与密钥 | `config.ini` 里明文 `123456`，硬编码 IP | 环境变量注入，密钥轮换，不同环境不同配置 |
| 网络边界 | 客户端直连 8080/8090 | TLS 终结在 nginx，内部服务不暴露公网 |
| 媒体可达性 | 内网 host candidate 直连 | 必须有 TURN，且 TURN 凭据是动态的 |
| 可观测性 | 只有滚动日志文件 | 指标 + 结构化日志 + 告警 + 通话质量上报 |
| 故障处理 | 挂了手动重启 | 健康检查、自动重启、故障演练有预案 |

所以"模拟生产"的验收标准是：**你能回答"昨天呼叫成功率多少、ICE 失败率多少、TURN 中继占比多少、哪一通电话失败了以及为什么"**。答不上来就还是开发环境。

---

## 3. 单机全量模拟拓扑

```
                    ┌────────────────────────────────────────────┐
   客户端 ──443──►  │ nginx (TLS 终结, 限流)                      │
                    │   /        → GateServer 8080 (HTTP)        │
                    │   /static  → 静态资源                      │
                    └──────────────┬─────────────────────────────┘
                                   │
                 ┌─────────────────┼──────────────────┐
                 ▼                 ▼                  ▼
          GateServer          StatusServer      ChatServer x2
             (8080)              (50052)          (8090/8091)
                 │                 │              + gRPC 50055/50056
                 └────────┬────────┴──────────────────┘
                          ▼
                  MySQL(3306) / Redis(6379)   ← 只在 compose 内网，不映射宿主

   媒体面（不经过上面任何服务）:
   客户端 ──UDP 3478──► coturn ──relay UDP 49160-49200──► 对端

   可观测:
   各服务 /metrics ──► Prometheus(9090) ──► Grafana(3000)
   各服务 stdout   ──► docker logs / Loki
   客户端通话质量  ──► POST /call/report ──► MySQL ──► Grafana
```

### 3.1 端口规划（避免和你宿主机上裸跑的进程打架）

| 组件 | 宿主端口 | 说明 |
| --- | --- | --- |
| nginx | 8443 (https) / 8080 (http→跳转) | 对外唯一入口 |
| GateServer | 18080（仅 compose 内网，不映射） | 由 nginx 反代 |
| ChatServer1/2 | 18090/18091、gRPC 15055/15056 | **必须映射**，客户端要直连信令 |
| StatusServer | 15052（内网） | |
| ResourceServer | 15053（内网） | |
| MySQL | 不映射（用 `docker exec` 进） | 避免 3308 被别的程序占用 |
| Redis | 不映射 | |
| coturn | 3478/udp+tcp、49160-49200/udp | **必须映射**，媒体面 |
| Prometheus / Grafana | 19090 / 13000 | |

> 客户端要直连 ChatServer，所以 ChatServer 的端口必须暴露；GateServer 反而应该藏在 nginx 后面。这一点和你现在的部署是反的（现在客户端直连 8080）。

### 3.2 需要新增的 compose 服务（模板）

```yaml
  nginx:
    image: nginx:1.27-alpine
    ports: ["8443:443", "8080:80"]
    volumes:
      - ./docker/nginx/nginx.conf:/etc/nginx/nginx.conf:ro
      - ./docker/nginx/certs:/etc/nginx/certs:ro
    depends_on: [gateserver]

  coturn:
    image: coturn/coturn:4.6
    network_mode: host          # TURN 必须能拿到真实源 IP，bridge 会打洞失败
    command: >
      -n --log-file=stdout
      --listening-port=3478
      --min-port=49160 --max-port=49200
      --realm=llfc.local
      --use-auth-secret
      --static-auth-secret=${TURN_SECRET}
      --fingerprint --no-multicast-peers --no-cli
    ports:
      - "3478:3478/udp"
      - "3478:3478/tcp"
      - "49160-49200:49160-49200/udp"

  prometheus:
    image: prom/prometheus:v2.55.0
    volumes: ["./docker/prometheus/prometheus.yml:/etc/prometheus/prometheus.yml:ro"]
    ports: ["19090:9090"]

  grafana:
    image: grafana/grafana:11.2.0
    environment: { GF_SECURITY_ADMIN_PASSWORD: "${GRAFANA_PWD}" }
    ports: ["13000:3000"]
```

`docker/.env`（**不要提交到 git**）：

```
TURN_SECRET=<随机 32 字节>
MYSQL_ROOT_PASSWORD=<强密码>
REDIS_PASSWORD=<强密码>
GRAFANA_PWD=<强密码>
```

服务端配置文件改成从环境变量读，`ConfigMgr` 里加一层覆盖：`getenv("MYSQL_PASSWD")` 优先于 ini。

### 3.3 nginx 关键配置

```nginx
limit_req_zone $binary_remote_addr zone=api:10m rate=20r/s;

server {
    listen 443 ssl;
    server_name llfc.local;
    ssl_certificate     /etc/nginx/certs/server.crt;
    ssl_certificate_key /etc/nginx/certs/server.key;
    ssl_protocols TLSv1.2 TLSv1.3;

    location / {
        limit_req zone=api burst=40 nodelay;
        proxy_pass http://gateserver:8080;
        proxy_set_header X-Real-IP $remote_addr;
        proxy_set_header X-Forwarded-Proto https;
    }
}
```

本地模拟用自签证书即可：

```powershell
openssl req -x509 -newkey rsa:2048 -nodes -days 365 `
  -keyout server.key -out server.crt -subj "/CN=llfc.local" `
  -addext "subjectAltName=DNS:llfc.local,IP:127.0.0.1"
```

客户端把 `host` 改成 `llfc.local`，并在 `QNetworkAccessManager` 里加载自签 CA（或用 `QSslConfiguration::setCaCertificates`）。

### 3.4 coturn 凭据：不要用固定密码

生产上 TURN 凭据必须是**短期**的，否则任何人都能拿你的服务器中继流量。coturn 的 `use-auth-secret` 模式下：

```
username   = "<过期时间戳>:<uid>"
credential = base64(HMAC-SHA1(TURN_SECRET, username))
```

服务器在 `invite_rsp` 里现算现发，有效期 10 分钟。客户端拿到就用，过期就重新呼叫。这样即使抓包拿到凭据，十分钟后也失效了。

---

## 4. 可观测性：这是"像生产"的核心

### 4.1 服务端指标（Prometheus）

在 GateServer / ChatServer 里暴露 `/metrics`（`prometheus-cpp` 或手写一个极简 HTTP 输出文本格式即可，别上重型库）：

| 指标 | 类型 | 用途 |
| --- | --- | --- |
| `llfc_online_users` | Gauge | 在线数，最基础 |
| `llfc_call_invite_total{result="ok|busy|offline|not_friend"}` | Counter | **呼叫成功率**的分母 |
| `llfc_call_connected_total` | Counter | 接通数 |
| `llfc_call_duration_seconds` | Histogram | 通话时长分布 |
| `llfc_call_ice_failed_total` | Counter | 媒体建连失败（客户端上报） |
| `llfc_call_relay_total` / `llfc_call_direct_total` | Counter | **TURN 中继占比**，直接对应带宽成本 |
| `llfc_signaling_latency_ms` | Histogram | invite→rsp 的耗时 |
| `llfc_grpc_error_total{method}` | Counter | 跨服调用健康度 |

**带 `call_id` 的日志规范**（比指标还重要）：

```json
{"ts":"2026-11-01T22:31:05.123+08:00","level":"info","svc":"chatserver1",
 "call_id":"c_9f3a1c8e","from":10001,"to":10002,"mode":2,
 "action":"accept","state":"ringing->connected","elapsed_ms":3214,"pid":4412}
```

一条通话的完整生命周期应该能用 `grep c_9f3a1c8e logs/*.log` 一条命令捞全，包括两个客户端进程的日志。

### 4.2 客户端通话质量上报（生产必备）

通话结束时（无论成功失败）POST 一条到 `/call/report`：

```json
{
  "call_id": "c_9f3a1c8e",
  "role": "caller",
  "result": "connected",
  "duration": 151,
  "ice_state": "connected",
  "dtls_state": "connected",
  "selected_pair": "host/host",
  "relay_used": false,
  "rtt_ms_avg": 12,
  "loss_rate_avg": 0.003,
  "codec": "VP8",
  "resolution": "640x480",
  "bitrate_kbps_avg": 780,
  "cpu_load": 0.12,
  "app_version": "1.0.0"
}
```

落一张 `call_quality` 表，Grafana 直接连 MySQL 出图。这一步做完，你就有了"通话质量看板"，答辩/面试时能拿出真实数据，比任何架构图都有说服力。

**失败也要上报**，并且带上原因枚举：`ice_failed`、`dtls_failed`、`no_media`、`camera_busy`、`peer_offline`、`crash`。ICE 失败率是 P2P 方案最关键的指标，没有它你根本不知道 TURN 该不该上。

### 4.3 告警（三条就够）

```yaml
- alert: ChatServerDown          # 任意一个 chatserver 掉线
- alert: CallSuccessRateLow      # 5 分钟内接通率 < 70%
- alert: IceFailureRateHigh      # 15 分钟内 ICE 失败率 > 5%
```

---

## 5. 故障演练：生产环境真正的验收

"模拟生产"最有价值的不是把服务跑起来，而是**主动制造故障并观察系统行为**。下面 8 个演练，每个都能写进文档：

| # | 演练 | 命令 | 预期行为 |
| --- | --- | --- | --- |
| 1 | 通话中杀掉主叫所在的 ChatServer | `docker kill llfc_chatserver1` | 客户端 30s 内心跳超时 → 提示断线重连；对端收到 hangup(7) |
| 2 | 通话中杀掉 coturn | `docker stop coturn` | 已在通话的不受影响（P2P 直连）；**新的跨网通话** ICE 失败并上报 |
| 3 | 模拟 20% 丢包 | `tc qdisc add dev eth0 root netem loss 20%` | 画面变糊、码率下降，但**不卡死**（拥塞控制生效） |
| 4 | 模拟 300ms 延迟 | `tc qdisc ... delay 300ms` | 声音延迟可感知但不中断；GetStats 的 RTT 上升 |
| 5 | 两台机器时钟差 6 分钟 | 改系统时间 | DTLS 握手失败 → 上报 `dtls_failed`（这条能验证监控是否有效） |
| 6 | 杀掉媒体子进程 | 任务管理器结束 `llfcchat_rtc.exe` | 通话判失败、提示、对端挂断、下次通话能重新拉起 |
| 7 | 摄像头被占用 | 先开相机应用再通话 | 降级为语音 + 明确提示，不崩 |
| 8 | Redis 挂掉 | `docker stop llfc_redis` | 呼叫返回"服务繁忙"，聊天不受影响（不能因为 Redis 挂了整个服务不可用） |

演练 1 和 2 是必做的：它们验证的是你最脆弱的两个假设——"长连接断了会重连"和"P2P 不依赖服务器"。

---

## 6. 差距清单：从现状到"像生产"

按性价比排序，建议按 P0 → P2 做：

| 优先级 | 项 | 现状 | 目标 | 工作量 |
| --- | --- | --- | --- | --- |
| P0 | 配置与密钥外置 | ini 明文 `123456` | `.env` + 环境变量覆盖，`.env` 进 `.gitignore` | 0.5 天 |
| P0 | Release 构建 | `x64/Debug/*.exe` | Release + 符号文件分离 | 0.5 天 |
| P0 | call_id 贯穿日志 | 无 | 服务端 + 客户端统一 JSON 日志 | 0.5 天 |
| P1 | nginx TLS 终结 | 客户端直连 8080 | 8443 → GateServer，自签证书 | 0.5 天 |
| P1 | coturn + 动态凭据 | 无 | `use-auth-secret`，服务器现算 | 1 天 |
| P1 | 通话质量上报 | 无 | `/call/report` + `call_quality` 表 | 1 天 |
| P1 | 崩溃捕获（客户端） | 无 | dump + 上报 + 符号 | 0.5 天 |
| P2 | Prometheus 指标 | 无 | `/metrics` + 3 张 Grafana 看板 | 1 天 |
| P2 | 故障演练脚本 | 无 | 8 个演练一键跑 | 0.5 天 |
| P2 | 客户端媒体子进程 | 单进程 | `IpcRtcEngine` + Job Object | 3~4 天 |

总计约 **9~10 天**（不含 libwebrtc 首次编译）。如果只有 2~3 天，做 P0 全部 + P1 的 TLS 和质量上报——这三件是"能不能讲清楚生产实践"的分水岭。

---

## 7. 一个容易忽略的点：别把"模拟生产"做成"堆容器"

常见误区：装了 Prometheus/Grafana/ELK，但没有任何业务指标，看板上只有 CPU 和内存——那只是"基础设施监控"，证明不了你懂生产。

真正有价值的是这三个业务问题：

1. **昨天 100 次呼叫里，多少接通、多少被拒、多少超时、多少 ICE 失败？**
2. **失败的那些，失败在哪一步（信令、NAT 穿透、DTLS、设备）？**
3. **TURN 中继占了多少？如果明天用户涨 10 倍，带宽成本是多少？**

能回答这三个问题，你的"生产环境"就成立了。
