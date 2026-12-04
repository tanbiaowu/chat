#ifndef IRTCENGINE_H
#define IRTCENGINE_H

// 媒体引擎抽象接口
//
// 设计约束（来自通话方案 01 第 11 节，多进程演进的 7 条缝）：
//   1. 这个头文件只依赖 Qt 与 STL，**不出现任何 webrtc 类型**；
//   2. 只通过工厂函数创建实现，业务代码（CallMgr）不 new 具体类；
//   3. 状态用自定义枚举 RtcState，不用 webrtc 的枚举；
//   4. 帧通过 QImage 交付（P1 只有音频，帧接口先占位）；
//   5. 设备/权限在引擎侧处理，UI 只读引擎上报的设备列表；
//   6. 所有回调保证在 Qt 主线程触发。
//
// P1 阶段只跑音频：CallMediaMode::Audio。视频在 P2 打开。

#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <utility>

enum class CallMediaMode {
    Audio = 1,
    Video = 2
};

enum class RtcState {
    Idle = 0,
    Connecting = 1,
    Connected = 2,
    Failed = 3,
    Closed = 4
};

struct RtcIceServerCfg {
    QStringList urls;
    QString username;
    QString credential;
};

struct RtcIceCandidate {
    QString candidate;
    QString sdp_mid;
    int sdp_mline_index = 0;
};

struct RtcCallStats {
    int bitrate_kbps = 0;
    int rtt_ms = 0;
    double loss_rate = 0.0;
    QString codec;
    int width = 0;
    int height = 0;
    bool relay_used = false;      // 是否走了 TURN 中继
    QString selected_pair;        // host/host, relay/relay ...
};

struct RtcDeviceList {
    QList<QPair<QString, QString>> cameras;   // id, 名称
    QList<QPair<QString, QString>> mics;
};

class IRtcEngine
{
public:
    virtual ~IRtcEngine() = default;

    // 建立本次通话的 PeerConnection（mode=Audio 时不加视频轨）
    virtual bool Start(CallMediaMode mode, int max_bitrate_kbps,
                       const QList<RtcIceServerCfg>& ice_servers) = 0;

    // 主叫：生成并发送 offer
    virtual void CreateOffer() = 0;
    // 被叫：设置远端 offer 后生成 answer；主叫收到 answer 时也是这个入口
    virtual void SetRemoteSdp(const QString& type, const QString& sdp) = 0;
    virtual void AddIceCandidate(const RtcIceCandidate& c) = 0;

    virtual void SetMute(bool mute) = 0;
    virtual void SetSpeakerMute(bool mute) = 0;
    virtual void SetCameraEnabled(bool on) = 0;

    virtual void Stop() = 0;

    virtual RtcCallStats Stats() = 0;
    virtual RtcDeviceList EnumerateDevices() = 0;
    virtual QString Version() const = 0;

    // 回调（实现方保证在 Qt 主线程触发，UI/CallMgr 可以直接用）
    std::function<void(const QString& type, const QString& sdp)> on_local_sdp;
    std::function<void(const RtcIceCandidate&)> on_ice;
    std::function<void(RtcState)> on_state;
    std::function<void(const RtcCallStats&)> on_stats;
    std::function<void(int code, const QString& msg)> on_error;
    // 视频帧：is_local=true 是本地摄像头预览，false 是远端画面
    std::function<void(const QImage& frame, bool is_local)> on_video_frame;
};

// 工厂：进程内实现（P1）；将来多进程时新增 CreateIpcEngine 即可，调用方不改
std::unique_ptr<IRtcEngine> CreateInProcessEngine();

// 引擎是否可用（媒体库加载成功）。不可用时上层降级为“无媒体”通话并明确提示。
bool RtcEngineAvailable();

// 引擎产物版本串，写日志用
QString RtcEngineBuildInfo();

#endif // IRTCENGINE_H
