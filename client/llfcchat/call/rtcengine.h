#ifndef RTCENGINE_H
#define RTCENGINE_H

// IRtcEngine 的进程内实现：动态加载 llfcrtc.dll（纯 C ABI 门面）
//
// 为什么动态加载而不是直接链 webrtc.lib：
//   1. Qt 工程是 MSVC + MSVC STL，libwebrtc 是 clang-cl + libc++，静态链接会把
//      两套 STL 塞进同一个 exe，符号和 CRT 都会打架；走 DLL 只需要对齐 C ABI；
//   2. 媒体库缺失/加载失败时聊天主功能仍然可用，只降级通话（P0 的状态机不受影响）；
//   3. 将来把 DLL 换成独立进程（llfcchat_rtc.exe + IPC）时，这一层只换实现。

#include <QObject>

#include "irtcengine.h"

class RtcEngineBridgePrivate;

class RtcEngineBridge : public QObject, public IRtcEngine
{
    Q_OBJECT
public:
    explicit RtcEngineBridge(QObject* parent = nullptr);
    ~RtcEngineBridge() override;

    bool Start(CallMediaMode mode, int max_bitrate_kbps,
               const QList<RtcIceServerCfg>& ice_servers) override;
    void CreateOffer() override;
    void SetRemoteSdp(const QString& type, const QString& sdp) override;
    void AddIceCandidate(const RtcIceCandidate& c) override;
    void SetMute(bool mute) override;
    void SetSpeakerMute(bool mute) override;
    void SetCameraEnabled(bool on) override;
    void Stop() override;

    RtcCallStats Stats() override;
    RtcDeviceList EnumerateDevices() override;
    QString Version() const override;

private:
    RtcEngineBridgePrivate* d;
};

#endif // RTCENGINE_H
