#ifndef CALLMGR_H
#define CALLMGR_H

#include <QObject>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QTimer>
#include "singleton.h"

#include <memory>

class CallDialog;
class IRtcEngine;

// 客户端通话状态机
//
// P0 阶段只负责信令与状态，不建立媒体连接（媒体在 P2 接入 RtcEngine）。
// 状态迁移的约束：
//   1. 只有 Idle 状态能发起或接听新通话；
//   2. Ended 必须在 1.5 秒内回到 Idle，避免卡在“通话中”；
//   3. 振铃 35 秒无应答，本地兜底结束，不依赖服务器定时器。
class CallMgr : public QObject, public Singleton<CallMgr>
{
    Q_OBJECT
    friend class Singleton<CallMgr>;

public:
    enum class State {
        Idle = 0,
        OutgoingCalling,
        OutgoingRinging,
        IncomingRing,
        Connecting,
        Connected,
        Ended
    };
    Q_ENUM(State)

    // 发起通话：mode 1=语音 2=视频
    void StartCall(int peer_uid, int mode, int thread_id = 0);

    // 析构必须在 public：Singleton 用 shared_ptr 托管，删除器需要能访问
    ~CallMgr() override;

    // 来电弹窗上点“接听”
    void AcceptCall();

    // 拒绝 / 取消 / 挂断，按当前状态选择对应信令
    void DeclineCall();

    State CurrentState() const { return _state; }
    QString CurrentCallId() const { return _call_id; }

signals:
    void sig_state_changed(int state);

private slots:
    void OnCallSignal(const QJsonObject& msg);
    void OnRingTimeout();

private:
    CallMgr();

    void SetState(State s);
    void SendSignal(const QJsonObject& obj);
    void ResetCall();
    void ShowDialog(const QString& name, bool incoming);
    void CloseDialog();
    QString ReasonText(int reason) const;

    // 媒体（P1）：只有信令走通、双方都 accept 之后才建立 PeerConnection
    void EnsureRtcEngine();
    void StartMedia(const QJsonArray& ice_servers);
    void StopMedia();
    bool MediaActive() const { return _rtc_started; }

    State _state = State::Idle;
    QString _call_id;
    int _peer_uid = 0;
    int _mode = 1;
    int _thread_id = 0;
    QTimer _ring_timer;
    CallDialog* _dialog = nullptr;

    std::unique_ptr<IRtcEngine> _rtc;
    bool _rtc_started = false;
    bool _offer_sent = false;
    QJsonArray _ice_servers;
};

#endif // CALLMGR_H
