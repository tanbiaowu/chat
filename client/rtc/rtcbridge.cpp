// llfcrtc.dll 实现：libwebrtc 封装为纯 C ABI
//
// 结构：
//   Runtime —— 进程级单例：网络线程 + 信令线程 + ADM + APM + PeerConnectionFactory
//              （方案 01 第 11 节：PeerConnectionFactory 必须进程级单例）
//   Core    —— 一次通话的全部状态：PeerConnection、音频轨、ICE 配置、静音位；
//              自身引用计数，保证异步回调期间不悬空
//   C ABI   —— 只做参数转换与异常兜底
//
// 线程：所有 factory/PeerConnection 调用都投递到信令线程；webrtc 的回调本来就在
//       信令线程里跑，这里只把结果丢给 C 回调函数指针，Qt 侧负责转主线程。

#include "rtcbridge.h"

// winsock2 必须排在 windows.h 之前，否则会拿到 winsock.h 的旧定义
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <objbase.h>
#endif

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iostream>   // abseil 的 str_format 需要完整的 ostream 定义
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "api/audio/audio_mixer.h"
#include "api/audio/builtin_audio_processing_builder.h"
#include "api/audio/create_audio_device_module.h"
#include "api/audio_options.h"
#include "api/audio_codecs/builtin_audio_decoder_factory.h"
#include "api/audio_codecs/builtin_audio_encoder_factory.h"
#include "api/create_peerconnection_factory.h"
#include "api/environment/environment.h"
#include "api/environment/environment_factory.h"
#include "api/jsep.h"
#include "api/peer_connection_interface.h"
#include "api/rtc_error.h"
#include "api/scoped_refptr.h"
#include "api/set_local_description_observer_interface.h"
#include "api/set_remote_description_observer_interface.h"
#include "api/transport/bitrate_settings.h"
#include "api/video/adapted_video_track_source.h"
#include "api/video/i420_buffer.h"
#include "api/video/video_frame.h"
#include "api/video/video_sink_interface.h"
#include "api/video_codecs/builtin_video_decoder_factory.h"
#include "api/video_codecs/builtin_video_encoder_factory.h"
#include "api/video_codecs/video_decoder_factory.h"
#include "api/video_codecs/video_encoder_factory.h"
#include "media/base/media_engine.h"
#include "modules/audio_device/include/audio_device.h"
#include "modules/audio_mixer/audio_mixer_impl.h"
#include "modules/video_capture/video_capture.h"
#include "modules/video_capture/video_capture_factory.h"
#include "rtc_base/thread.h"
#include "api/stats/rtc_stats_collector_callback.h"
#include "api/stats/rtcstats_objects.h"
#include "api/stats/rtc_stats_report.h"

namespace {

using webrtc::scoped_refptr;

int StateToC(webrtc::PeerConnectionInterface::PeerConnectionState s) {
    using S = webrtc::PeerConnectionInterface::PeerConnectionState;
    switch (s) {
    case S::kConnected: return 2;   // Connected
    case S::kFailed: return 3;      // Failed
    case S::kClosed: return 4;      // Closed
    default: return 1;              // Connecting（短暂断流交给 ICE 自己恢复）
    }
}

// 手动引用计数壳：webrtc 的观察者接口要求 AddRef/Release
template <typename T>
struct RefCounted : public T {
    mutable std::atomic<int> refs{0};
    void AddRef() const override { refs.fetch_add(1, std::memory_order_relaxed); }
    webrtc::RefCountReleaseStatus Release() const override {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete this;
            return webrtc::RefCountReleaseStatus::kDroppedLastRef;
        }
        return webrtc::RefCountReleaseStatus::kOtherRefsRemained;
    }
};

// ---------------------------------------------------------------- Runtime

struct Runtime {
    webrtc::Environment env = webrtc::CreateEnvironment();
    std::unique_ptr<webrtc::Thread> network;
    std::unique_ptr<webrtc::Thread> signaling;
    scoped_refptr<webrtc::AudioDeviceModule> adm;
    scoped_refptr<webrtc::AudioProcessing> apm;
    std::unique_ptr<webrtc::VideoEncoderFactory> ve_factory;
    std::unique_ptr<webrtc::VideoDecoderFactory> vd_factory;
    scoped_refptr<webrtc::PeerConnectionFactoryInterface> factory;
    bool ok = false;
    std::string error;

    void Init() {
        // 宿主进程可能还没初始化 Winsock（例如控制台自检程序），
        // 没有 WSAStartup 时 UDP socket 会静默创建失败，ICE 就只剩 TCP 候选，
        // 表现为双方一直卡在 connecting。这里自己确保一次，幂等。
#ifdef _WIN32
        WSADATA wsa = {0};
        const int wsa_rc = WSAStartup(MAKEWORD(2, 2), &wsa);
        if (wsa_rc != 0) {
            std::fprintf(stderr, "[llfcrtc] WSAStartup failed rc=%d\n", wsa_rc);
        }
#endif

        network = webrtc::Thread::CreateWithSocketServer();
        signaling = webrtc::Thread::Create();
        if (!network || !signaling) {
            error = "create webrtc threads failed";
            return;
        }
        network->Start();
        signaling->Start();

        adm = webrtc::CreateAudioDeviceModule(
            env, webrtc::AudioDeviceModule::kPlatformDefaultAudio);
        if (!adm) {
            error = "create audio device module failed (no sound card?)";
            return;
        }

        // Windows ADM 只有在 Init() 之后才会枚举麦克风/扬声器，
        // 不做这一步 devices_json 永远是空数组（P1 验收要看到设备列表）
        adm->Init();

        // P1 验收项“不啸叫”靠这里的 AEC：回声消除 + 噪声抑制
        webrtc::AudioProcessing::Config apm_config;
        apm_config.echo_canceller.enabled = true;
        apm_config.noise_suppression.enabled = true;
        apm = webrtc::BuiltinAudioProcessingBuilder(apm_config).Build(env);
        if (!apm) {
            error = "create audio processing module failed";
            return;
        }

        scoped_refptr<webrtc::AudioMixer> mixer = webrtc::AudioMixerImpl::Create();
        // 视频：内置 H264 / VP8 / VP9 / AV1 编解码，摄像头采集在 Core 里按需启动
        auto ve = webrtc::CreateBuiltinVideoEncoderFactory();
        auto vd = webrtc::CreateBuiltinVideoDecoderFactory();
        factory = webrtc::CreatePeerConnectionFactory(
            network.get(), signaling.get(), adm,
            webrtc::CreateBuiltinAudioEncoderFactory(),
            webrtc::CreateBuiltinAudioDecoderFactory(),
            std::move(ve), std::move(vd),
            mixer, apm);
        if (!factory) {
            error = "create PeerConnectionFactory failed";
            return;
        }
        ok = true;
    }
};

Runtime& Rt() {
    // 进程级单例：故意不析构。libwebrtc 的线程/ADM 在 CRT 退出阶段销毁容易互相等待，
    // 而 DLL 的生命周期本来就等于宿主进程，交给系统回收更稳（客户端退出不会卡住）。
    //
    // 关键：Runtime::Init() 必须在一个 MTA 线程上跑，不能在 Qt 主线程（STA）上跑——
    // 否则 ADM 内部的 ScopedCOMInitializer(STA) 会和 Qt 的 STA 冲突，或者
    // WebRTC 工作线程的 MTA 和 ADM 的 STA 冲突，直接 CHECK abort。
    static Runtime* rt = []() {
        Runtime* r = new Runtime();
        std::thread init_thread([r]() {
#ifdef _WIN32
            CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);
#endif
            r->Init();
        });
        init_thread.join();
        return r;
    }();
    return *rt;
}

// 所有 pc/factory 调用都必须落在信令线程；在信令线程内直接调，否则 BlockingCall
template <typename F>
void OnSignaling(F&& fn) {
    Runtime& rt = Rt();
    if (!rt.signaling) {
        fn();
        return;
    }
    if (rt.signaling->IsCurrent()) {
        fn();
    } else {
        rt.signaling->BlockingCall(std::forward<F>(fn));
    }
}

} // namespace

// ---------------------------------------------------------------- 视频

namespace {

// I420 -> RGBA8888。自己算而不是外链 libyuv，避免依赖 webrtc.lib 里可能被裁掉的导出符号。
// 整数近似取自 libyuv 的 BT.601 系数（U/V 已减 128）。
void I420ToRgba(const uint8_t* y, int y_stride,
                const uint8_t* u, int u_stride,
                const uint8_t* v, int v_stride,
                int width, int height,
                uint8_t* dst, int dst_stride) {
    for (int row = 0; row < height; ++row) {
        const uint8_t* py = y + static_cast<size_t>(row) * y_stride;
        const uint8_t* pu = u + static_cast<size_t>(row >> 1) * u_stride;
        const uint8_t* pv = v + static_cast<size_t>(row >> 1) * v_stride;
        uint8_t* p = dst + static_cast<size_t>(row) * dst_stride;
        for (int col = 0; col < width; ++col) {
            const int Y = py[col];
            const int U = pu[col >> 1] - 128;
            const int V = pv[col >> 1] - 128;
            int r = Y + ((1436 * V) >> 10);
            int g = Y - ((352 * U + 731 * V) >> 10);
            int b = Y + ((1809 * U) >> 10);
            p[0] = static_cast<uint8_t>(r < 0 ? 0 : (r > 255 ? 255 : r));
            p[1] = static_cast<uint8_t>(g < 0 ? 0 : (g > 255 ? 255 : g));
            p[2] = static_cast<uint8_t>(b < 0 ? 0 : (b > 255 ? 255 : b));
            p[3] = 255;
            p += 4;
        }
    }
}

// 摄像头采集源：把 VideoCaptureModule 的帧同时喂给编码轨和本地预览
// Notifier<T> 不实现 AddRef/Release（接口里是纯虚），这里自己带一个原子计数。
class CameraSource : public webrtc::AdaptedVideoTrackSource {
 public:
    // VideoTrackSourceInterface
    SourceState state() const override { return kLive; }
    bool remote() const override { return false; }
    bool is_screencast() const override { return false; }
    std::optional<bool> needs_denoising() const override { return std::nullopt; }

    // RefCountInterface
    void AddRef() const override { refs_.fetch_add(1, std::memory_order_relaxed); }
    webrtc::RefCountReleaseStatus Release() const override {
        if (refs_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete this;
            return webrtc::RefCountReleaseStatus::kDroppedLastRef;
        }
        return webrtc::RefCountReleaseStatus::kOtherRefsRemained;
    }

    // 由采集 sink 调用，转成 Adapted 的适配 + 分发逻辑
    void PushFrame(const webrtc::VideoFrame& frame) {
        AdaptedVideoTrackSource::OnFrame(frame);
    }

 private:
    ~CameraSource() override = default;
    mutable std::atomic<int> refs_{0};
};

// 采集回调：webrtc 的 VideoSinkInterface（和 AdaptedVideoTrackSource::OnFrame 同名但不同类，
// 分开实现可以避免名字冲突）
struct CaptureSink : public webrtc::VideoSinkInterface<webrtc::VideoFrame> {
    webrtc::scoped_refptr<CameraSource> source;
    std::function<void(const webrtc::VideoFrame&)> local_cb;

    void OnFrame(const webrtc::VideoFrame& frame) override {
        if (source) source->PushFrame(frame);
        if (local_cb) local_cb(frame);
    }
};

// 远端解码后的画面
struct RemoteSink : public webrtc::VideoSinkInterface<webrtc::VideoFrame> {
    std::function<void(const webrtc::VideoFrame&)> cb;
    void OnFrame(const webrtc::VideoFrame& frame) override {
        if (cb) cb(frame);
    }
};

} // namespace

// ---------------------------------------------------------------- Core

struct Core : public webrtc::PeerConnectionObserver, public webrtc::RefCountInterface {
    void* user = nullptr;
    llfc_rtc_callbacks cbs{};
    std::mutex mu;

    scoped_refptr<webrtc::PeerConnectionInterface> pc;
    scoped_refptr<webrtc::AudioTrackInterface> track;  // 本地麦克风
    scoped_refptr<webrtc::AudioTrackInterface> remote_audio_track;  // 远端对端音频
    bool speaker_muted = false;  // 扬声器是否静音
    webrtc::PeerConnectionInterface::RTCConfiguration cfg;

    // 视频：摄像头源 + 发送轨 + 远端渲染 sink
    scoped_refptr<CameraSource> camera;
    std::shared_ptr<CaptureSink> capture_sink;
    scoped_refptr<webrtc::VideoTrackInterface> video_track;
    std::shared_ptr<RemoteSink> remote_sink;
    scoped_refptr<webrtc::VideoCaptureModule> video_capture;
    std::string camera_id;              // 空 = 第一台
    std::atomic<int64_t> last_local_ms{0};
    std::atomic<int64_t> last_remote_ms{0};
    std::atomic<int> video_width{0};
    std::atomic<int> video_height{0};
    std::vector<uint8_t> rgba_buf;

    bool started = false;
    bool video = false;
    bool video_added = false;
    bool muted = false;
    int max_bitrate_kbps = 0;

    // 统计相邻两次采样的基准，用来算码率
    std::atomic<int64_t> stats_prev_ms{0};
    std::atomic<uint64_t> stats_prev_sent{0};
    std::atomic<uint64_t> stats_prev_recv{0};
    std::mutex stats_mu;
    std::string stats_json = "{}";
    std::string devices_json = "[]";
    mutable std::atomic<int> refs{0};

    void AddRef() const override { refs.fetch_add(1, std::memory_order_relaxed); }
    webrtc::RefCountReleaseStatus Release() const override {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete this;
            return webrtc::RefCountReleaseStatus::kDroppedLastRef;
        }
        return webrtc::RefCountReleaseStatus::kOtherRefsRemained;
    }

    void EmitState(int state) {
        if (cbs.on_state) cbs.on_state(user, state);
    }
    void EmitError(int code, const std::string& msg) {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "ERROR code=%d msg=%s", code, msg.c_str());
        EmitLog(3, buf);   // 错误也写日志，方便排查
        if (cbs.on_error) cbs.on_error(user, code, msg.c_str());
    }
    void EmitLog(int level, const std::string& msg) {
        if (cbs.on_log) cbs.on_log(level, msg.c_str());
    }
    void EmitSdp(const std::string& type, const std::string& sdp) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "local sdp: type=%s bytes=%zu",
                      type.c_str(), sdp.size());
        EmitLog(1, buf);
        if (cbs.on_local_sdp) cbs.on_local_sdp(user, type.c_str(), sdp.c_str());
    }

    // 一帧视频 -> RGBA -> 上层回调。25fps 节流：跨线程投递到 Qt 很贵，
    // 高于 25fps 人手分辨不出来，但事件队列会被打爆。
    void EmitVideo(const webrtc::VideoFrame& frame, bool is_local) {
        if (!cbs.on_video) return;
        auto& slot = is_local ? last_local_ms : last_remote_ms;
        const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count();
        const int64_t prev = slot.load(std::memory_order_relaxed);
        if (now - prev < 40) return;
        slot.store(now, std::memory_order_relaxed);

        scoped_refptr<webrtc::VideoFrameBuffer> buf = frame.video_frame_buffer();
        if (!buf) return;
        scoped_refptr<webrtc::I420BufferInterface> i420 = buf->ToI420();
        if (!i420) return;
        const int w = i420->width();
        const int h = i420->height();
        if (w <= 0 || h <= 0) return;

        rgba_buf.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
        I420ToRgba(i420->DataY(), i420->StrideY(), i420->DataU(), i420->StrideU(),
                   i420->DataV(), i420->StrideV(), w, h, rgba_buf.data(), w * 4);
        video_width.store(w, std::memory_order_relaxed);
        video_height.store(h, std::memory_order_relaxed);
        cbs.on_video(user, rgba_buf.data(), w, h, w * 4, is_local ? 1 : 0);
    }

    // 启动摄像头采集（必须在信令线程里调）。成功返回 true。
    bool StartCamera(std::string* err) {
        Runtime& rt = Rt();
        if (!rt.factory) {
            *err = "factory not ready";
            return false;
        }
        if (!camera) {
            camera = scoped_refptr<CameraSource>(new CameraSource());
        }
        if (!video_track) {
            video_track = rt.factory->CreateVideoTrack(camera, "llfc-video");
            if (!video_track) {
                *err = "create video track failed";
                return false;
            }
        }
        if (video_capture) return true;   // 已经在采集

        // 找设备：camera_id 为空就取第一台
        std::string dev_id;
        std::string dev_name;
        {
            std::unique_ptr<webrtc::VideoCaptureModule::DeviceInfo> info(
                webrtc::VideoCaptureFactory::CreateDeviceInfo());
            if (!info) {
                *err = "create capture device info failed";
                return false;
            }
            const uint32_t n = info->NumberOfDevices();
            if (n == 0) {
                *err = "no camera device found";
                return false;
            }
            bool found = false;
            for (uint32_t i = 0; i < n; ++i) {
                char name[webrtc::kVideoCaptureDeviceNameLength] = {0};
                char id[webrtc::kVideoCaptureUniqueNameLength] = {0};
                if (info->GetDeviceName(i, name, sizeof(name), id, sizeof(id)) != 0) {
                    continue;
                }
                if (camera_id.empty() || camera_id == id) {
                    dev_id = id;
                    dev_name = name;
                    found = true;
                    break;
                }
            }
            if (!found) {
                *err = "camera id not found: " + camera_id;
                return false;
            }
        }

        video_capture = webrtc::VideoCaptureFactory::Create(dev_id.c_str());
        if (!video_capture) {
            *err = "open camera failed: " + dev_name;
            return false;
        }

        if (!capture_sink) {
            capture_sink = std::make_shared<CaptureSink>();
            capture_sink->source = camera;
        }
        scoped_refptr<Core> keep(this);
        capture_sink->local_cb = [keep](const webrtc::VideoFrame& f) {
            keep->EmitVideo(f, true);
        };
        video_capture->RegisterCaptureDataCallback(capture_sink.get());

        webrtc::VideoCaptureCapability cap;
        cap.width = 640;
        cap.height = 480;
        cap.maxFPS = 30;
        cap.videoType = webrtc::VideoType::kI420;
        const int32_t rc = video_capture->StartCapture(cap);
        if (rc != 0) {
            *err = "StartCapture failed rc=" + std::to_string(rc);
            video_capture->DeRegisterCaptureDataCallback();
            video_capture = nullptr;
            return false;
        }
        EmitLog(1, "camera started: " + dev_name + " 640x480@30");
        return true;
    }

    void StopCamera() {
        if (video_capture) {
            video_capture->StopCapture();
            video_capture->DeRegisterCaptureDataCallback();
            video_capture = nullptr;
            EmitLog(1, "camera stopped");
        }
    }

    // ---- PeerConnectionObserver ----
    void OnDataChannel(scoped_refptr<webrtc::DataChannelInterface>) override {}
    void OnIceGatheringChange(webrtc::PeerConnectionInterface::IceGatheringState s) override {
        // 0=new 1=gathering 2=complete；联调时报“只有 tcp 候选”时先看这一行
        EmitLog(1, std::string("ice gathering state: ") + std::to_string(static_cast<int>(s)));
    }
    void OnIceCandidate(const webrtc::IceCandidateInterface* candidate) override {
        if (!candidate || !cbs.on_ice) return;
        cbs.on_ice(user, candidate->sdp_mid().c_str(), candidate->sdp_mline_index(),
                   candidate->ToString().c_str());
    }
    void OnConnectionChange(webrtc::PeerConnectionInterface::PeerConnectionState s) override {
        EmitState(StateToC(s));
    }
    void OnIceConnectionChange(webrtc::PeerConnectionInterface::IceConnectionState s) override {
        using S = webrtc::PeerConnectionInterface::IceConnectionState;
        EmitLog(1, std::string("ice connection state: ") + std::to_string(static_cast<int>(s)));
        if (s == S::kIceConnectionConnected || s == S::kIceConnectionCompleted) EmitState(2);
        else if (s == S::kIceConnectionFailed) EmitState(3);
    }
    void OnSignalingChange(webrtc::PeerConnectionInterface::SignalingState s) override {
        EmitLog(1, std::string("signaling state: ") + std::to_string(static_cast<int>(s)));
    }
    void OnTrack(scoped_refptr<webrtc::RtpTransceiverInterface> transceiver) override {
        if (!transceiver) return;
        const std::string mid = transceiver->mid() ? *transceiver->mid() : std::string("(none)");
        if (transceiver->media_type() != webrtc::MediaType::VIDEO) {
            EmitLog(1, "OnTrack remote audio, mid=" + mid);
            // 保存远端音频轨道，用于扬声器静音控制
            scoped_refptr<webrtc::MediaStreamTrackInterface> mt = transceiver->receiver()->track();
            if (mt && mt->kind() == webrtc::MediaStreamTrackInterface::kAudioKind) {
                remote_audio_track = scoped_refptr<webrtc::AudioTrackInterface>(
                    static_cast<webrtc::AudioTrackInterface*>(mt.get()));
                // 应用当前的扬声器静音状态
                if (remote_audio_track) {
                    remote_audio_track->set_enabled(!speaker_muted);
                }
            }
            return;
        }
        scoped_refptr<webrtc::MediaStreamTrackInterface> mt = transceiver->receiver()->track();
        if (!mt || mt->kind() != webrtc::MediaStreamTrackInterface::kVideoKind) {
            EmitLog(2, "OnTrack video but track missing, mid=" + mid);
            return;
        }
        scoped_refptr<webrtc::VideoTrackInterface> vt(
            static_cast<webrtc::VideoTrackInterface*>(mt.get()));
        if (!remote_sink) {
            remote_sink = std::make_shared<RemoteSink>();
        }
        scoped_refptr<Core> keep(this);
        remote_sink->cb = [keep](const webrtc::VideoFrame& f) {
            keep->EmitVideo(f, false);
        };
        vt->AddOrUpdateSink(remote_sink.get(), webrtc::VideoSinkWants());
        EmitLog(1, "OnTrack remote video, mid=" + mid);
    }

    // 每 2 秒抓一次真实收发字节数，直接回答“有没有音频数据”
    void StartStatsPoll();
    void StopStatsPoll();
    std::thread stats_thread;
    std::atomic<bool> stats_stop{false};

    // 被叫端：start 是异步的，offer 可能在 pc 创建好之前就到了。
    // 把 remote SDP 暂存，等 pc 就绪后自动应用。
    std::mutex pending_mu;
    std::string pending_remote_type;
    std::string pending_remote_sdp;
    bool has_pending_remote = false;
};

namespace {

// 生成 offer/answer：成功后落本地描述并把 SDP 抛给上层
struct CreateDescCbCore : public webrtc::CreateSessionDescriptionObserver {
    Core* core = nullptr;
    mutable std::atomic<int> refs{0};

    void AddRef() const override { refs.fetch_add(1, std::memory_order_relaxed); }
    webrtc::RefCountReleaseStatus Release() const override {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete this;
            return webrtc::RefCountReleaseStatus::kDroppedLastRef;
        }
        return webrtc::RefCountReleaseStatus::kOtherRefsRemained;
    }

    void OnSuccess(webrtc::SessionDescriptionInterface* desc) override;
    void OnFailure(webrtc::RTCError error) override;
};

struct SetLocalCb : public webrtc::SetLocalDescriptionObserverInterface {
    Core* core = nullptr;
    mutable std::atomic<int> refs{0};
    void AddRef() const override { refs.fetch_add(1, std::memory_order_relaxed); }
    webrtc::RefCountReleaseStatus Release() const override {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete this;
            return webrtc::RefCountReleaseStatus::kDroppedLastRef;
        }
        return webrtc::RefCountReleaseStatus::kOtherRefsRemained;
    }
    void OnSetLocalDescriptionComplete(webrtc::RTCError error) override {
        if (!error.ok()) {
            core->EmitError(2006, std::string("set local description failed: ") + error.message());
        }
    }
};

struct SetRemoteCb : public webrtc::SetRemoteDescriptionObserverInterface {
    Core* core = nullptr;
    bool remote_is_offer = false;
    mutable std::atomic<int> refs{0};
    void AddRef() const override { refs.fetch_add(1, std::memory_order_relaxed); }
    webrtc::RefCountReleaseStatus Release() const override {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete this;
            return webrtc::RefCountReleaseStatus::kDroppedLastRef;
        }
        return webrtc::RefCountReleaseStatus::kOtherRefsRemained;
    }
    void OnSetRemoteDescriptionComplete(webrtc::RTCError error) override;
};

void CreateDescCbCore::OnSuccess(webrtc::SessionDescriptionInterface* desc) {
    Core* c = core;
    std::string sdp;
    desc->ToString(&sdp);
    const std::string type = desc->type();

    if (!c->pc) {
        delete desc;
        return;
    }
    scoped_refptr<SetLocalCb> obs(new SetLocalCb());
    obs->core = c;
    c->pc->SetLocalDescription(std::unique_ptr<webrtc::SessionDescriptionInterface>(desc), obs);
    c->EmitSdp(type, sdp);
}

void CreateDescCbCore::OnFailure(webrtc::RTCError error) {
    core->EmitError(2006, std::string("create session description failed: ") + error.message());
}

void SetRemoteCb::OnSetRemoteDescriptionComplete(webrtc::RTCError error) {
    Core* c = core;
    if (!error.ok()) {
        c->EmitError(2007, std::string("set remote description failed: ") + error.message());
        return;
    }
    if (!remote_is_offer || !c->pc) return; // answer 落地即完成协商

    scoped_refptr<CreateDescCbCore> obs(new CreateDescCbCore());
    obs->core = c;
    c->pc->CreateAnswer(obs.get(), webrtc::PeerConnectionInterface::RTCOfferAnswerOptions());
}

// 统计回调：把收发字节数/音量电平打成一行日志
struct StatsDump : public webrtc::RTCStatsCollectorCallback {
    Core* core = nullptr;
    mutable std::atomic<int> refs{0};
    void AddRef() const override { refs.fetch_add(1, std::memory_order_relaxed); }
    webrtc::RefCountReleaseStatus Release() const override {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete this;
            return webrtc::RefCountReleaseStatus::kDroppedLastRef;
        }
        return webrtc::RefCountReleaseStatus::kOtherRefsRemained;
    }
    void OnStatsDelivered(
        const scoped_refptr<const webrtc::RTCStatsReport>& report) override {
        if (!report || !core) return;
        uint64_t sent = 0, recv = 0;
        double mic = -1.0, remote = -1.0;
        for (const webrtc::RTCOutboundRtpStreamStats* s :
             report->GetStatsOfType<webrtc::RTCOutboundRtpStreamStats>()) {
            if (s->bytes_sent) sent += *s->bytes_sent;
        }
        for (const webrtc::RTCInboundRtpStreamStats* s :
             report->GetStatsOfType<webrtc::RTCInboundRtpStreamStats>()) {
            if (s->bytes_received) recv += *s->bytes_received;
            if (s->audio_level) remote = *s->audio_level;
        }
        for (const webrtc::RTCAudioSourceStats* s :
             report->GetStatsOfType<webrtc::RTCAudioSourceStats>()) {
            if (s->audio_level) mic = *s->audio_level;
        }
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "stats: send_bytes=%llu recv_bytes=%llu mic_level=%.2f remote_level=%.2f",
                      (unsigned long long)sent, (unsigned long long)recv, mic, remote);
        core->EmitLog(1, buf);

        // ---- P5：把码率 / RTT / 丢包 / 编码算出来，真正回吐给上层 ----
        // 之前这里只打日志，cbs.on_stats 从来没被调用过，质量面板拿不到任何数据。
        const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count();
        const int64_t prev_ms = core->stats_prev_ms.load(std::memory_order_relaxed);
        const uint64_t prev_sent = core->stats_prev_sent.load(std::memory_order_relaxed);
        const uint64_t prev_recv = core->stats_prev_recv.load(std::memory_order_relaxed);
        core->stats_prev_ms.store(now_ms, std::memory_order_relaxed);
        core->stats_prev_sent.store(sent, std::memory_order_relaxed);
        core->stats_prev_recv.store(recv, std::memory_order_relaxed);

        int bitrate_kbps = 0;
        if (prev_ms > 0 && now_ms > prev_ms) {
            const uint64_t d_sent = sent >= prev_sent ? sent - prev_sent : 0;
            const uint64_t d_recv = recv >= prev_recv ? recv - prev_recv : 0;
            const double secs = static_cast<double>(now_ms - prev_ms) / 1000.0;
            bitrate_kbps = static_cast<int>(static_cast<double>(d_sent) * 8.0 / 1000.0 / secs) +
                           static_cast<int>(static_cast<double>(d_recv) * 8.0 / 1000.0 / secs);
        }

        int rtt_ms = 0;
        for (const webrtc::RTCIceCandidatePairStats* p :
             report->GetStatsOfType<webrtc::RTCIceCandidatePairStats>()) {
            if (!p->current_round_trip_time) continue;
            const double ms = *p->current_round_trip_time * 1000.0;
            if (ms > 0 && (rtt_ms == 0 || static_cast<int>(ms) < rtt_ms)) {
                rtt_ms = static_cast<int>(ms);
            }
        }

        int64_t lost = 0;
        int64_t got = 0;
        for (const webrtc::RTCInboundRtpStreamStats* s :
             report->GetStatsOfType<webrtc::RTCInboundRtpStreamStats>()) {
            if (s->packets_lost) lost += *s->packets_lost;
            if (s->packets_received) got += *s->packets_received;
        }
        int loss_permille = 0;
        if (got + lost > 0) {
            loss_permille = static_cast<int>(static_cast<double>(lost) * 1000.0 /
                                             static_cast<double>(got + lost));
        }

        std::string codec;
        for (const webrtc::RTCOutboundRtpStreamStats* s :
             report->GetStatsOfType<webrtc::RTCOutboundRtpStreamStats>()) {
            if (!s->codec_id) continue;
            const webrtc::RTCStats* cs = report->Get(*s->codec_id);
            if (!cs || cs->type() != webrtc::RTCCodecStats::kType) continue;
            // cast_to 返回的是引用，类型已用 type() 校验过
            const webrtc::RTCCodecStats& cstats = cs->cast_to<webrtc::RTCCodecStats>();
            if (cstats.mime_type && !cstats.mime_type->empty()) {
                codec = *cstats.mime_type;
                break;
            }
        }

        char sbuf[256];
        std::snprintf(sbuf, sizeof(sbuf),
                      "{\"bitrate_kbps\":%d,\"rtt_ms\":%d,\"loss_rate\":%.3f,\"codec\":\"%s\"}",
                      bitrate_kbps, rtt_ms, static_cast<double>(loss_permille) / 1000.0, codec.c_str());
        {
            std::lock_guard<std::mutex> lk(core->stats_mu);
            core->stats_json = sbuf;
        }

        if (core->cbs.on_stats) {
            core->cbs.on_stats(core->user, bitrate_kbps, rtt_ms, loss_permille, codec.c_str());
        }
    }
};

} // namespace

void Core::StartStatsPoll() {
    stats_stop = false;
    stats_thread = std::thread([this]() {
        while (!stats_stop) {
            for (int i = 0; i < 20 && !stats_stop; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (stats_stop) break;
            // keep 保证这一轮 GetStats 的回调落地之前 Core 还活着
            scoped_refptr<Core> keep(this);
            OnSignaling([keep]() {
                if (!keep->pc) return;
                scoped_refptr<StatsDump> d(new StatsDump());
                d->core = keep.get();
                keep->pc->GetStats(d.get());
            });
        }
    });
}

void Core::StopStatsPoll() {
    stats_stop = true;
    // 这里只从 Qt 主线程调用（llfc_rtc_stop / destroy），不在信令线程上，
    // 所以 join 不会自死锁。之前用 detach，统计线程会在 Core 被 delete 之后
    // 继续读 stats_stop，挂断瞬间就可能访问已释放内存。
    if (stats_thread.joinable()) {
        stats_thread.join();
    }
}

// ---------------------------------------------------------------- C ABI

std::string JsonEscape(const char* s) {
    std::string out;
    if (!s) return out;
    for (const char* p = s; *p; ++p) {
        switch (*p) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(*p) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(*p));
                out += buf;
            } else {
                out += *p;
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------- C ABI

extern "C" {

int llfc_rtc_abi_version(void) { return LLFC_RTC_ABI_VERSION; }

const char* llfc_rtc_version(void) { return "libwebrtc m157 / llfcrtc 1.0"; }

llfc_rtc* llfc_rtc_create(void* user, const llfc_rtc_callbacks* cbs) {
    if (!Rt().ok) return nullptr;
    Core* core = new (std::nothrow) Core();
    if (!core) return nullptr;
    core->AddRef();
    core->user = user;
    if (cbs) core->cbs = *cbs;
    return reinterpret_cast<llfc_rtc*>(core);
}

int llfc_rtc_add_ice_server(llfc_rtc* h, const char* urls, const char* username,
                            const char* credential) {
    Core* core = reinterpret_cast<Core*>(h);
    if (!core || !urls) return -1;
    std::string all(urls);
    size_t pos = 0;
    while (pos <= all.size()) {
        size_t next = all.find(',', pos);
        std::string one = all.substr(pos, next == std::string::npos ? std::string::npos : next - pos);
        if (!one.empty()) {
            webrtc::PeerConnectionInterface::IceServer server;
            server.urls.push_back(one);
            if (username && *username) server.username = username;
            if (credential && *credential) server.password = credential;
            core->cfg.servers.push_back(server);
        }
        if (next == std::string::npos) break;
        pos = next + 1;
    }
    return 0;
}

int llfc_rtc_start(llfc_rtc* h, int video, int max_bitrate_kbps) {
    Core* core = reinterpret_cast<Core*>(h);
    if (!core) return -1;
    Runtime& rt = Rt();
    if (!rt.ok) {
        core->EmitError(2004, rt.error.empty() ? std::string("media engine init failed")
                                               : rt.error);
        return -2;
    }

    {
        std::lock_guard<std::mutex> lock(core->mu);
        if (core->started) return 0;
        core->video = (video != 0);
        core->max_bitrate_kbps = max_bitrate_kbps;
    }

    scoped_refptr<Core> keep(core);
    OnSignaling([core, keep]() {
        Runtime& rt = Rt();
        webrtc::PeerConnectionInterface::RTCConfiguration config = core->cfg;
        webrtc::PeerConnectionDependencies deps(core);
        auto created = rt.factory->CreatePeerConnectionOrError(config, std::move(deps));
        if (!created.ok()) {
            core->EmitError(2005,
                            std::string("create PeerConnection failed: ") + created.error().message());
            return;
        }
        core->pc = created.value();

        webrtc::AudioOptions opts;
        opts.echo_cancellation = true;
        opts.noise_suppression = true;
        opts.auto_gain_control = true;
        scoped_refptr<webrtc::AudioSourceInterface> source = rt.factory->CreateAudioSource(opts);
        core->track = rt.factory->CreateAudioTrack("llfc-audio", source.get());
        if (!core->track) {
            core->EmitError(2005, "create audio track failed");
            core->pc = nullptr;
            return;
        }
        core->track->set_enabled(!core->muted);
        auto added = core->pc->AddTrack(core->track, {"llfc-stream"});
        if (!added.ok()) {
            core->EmitError(2005, std::string("add audio track failed: ") + added.error().message());
            core->pc = nullptr;
            return;
        }

        // 视频：只有发起/接受视频通话时才挂视频轨。摄像头打不开不致命，
        // 退化成单向（本端不发画面），但通话本身还能继续。
        if (core->video) {
            std::string cam_err;
            if (core->StartCamera(&cam_err)) {
                auto vadd = core->pc->AddTrack(core->video_track, {"llfc-stream"});
                if (!vadd.ok()) {
                    core->EmitLog(2, std::string("add video track failed: ") + vadd.error().message());
                    core->StopCamera();
                } else {
                    core->video_added = true;
                    core->EmitLog(1, "video track added");
                }
            } else {
                core->EmitLog(2, "camera unavailable: " + cam_err + " (audio-only)");
            }
        }

        if (core->max_bitrate_kbps > 0) {
            webrtc::BitrateSettings bs;
            bs.max_bitrate_bps = core->max_bitrate_kbps * 1000;
            core->pc->SetBitrate(bs);
        }
        core->started = true;

        // 落盘诊断：录音/播放设备初始化状态（rt 在函数开头已经取过）
        char adm_buf[160];
        std::snprintf(adm_buf, sizeof(adm_buf),
                      "adm: rec_init=%d play_init=%d mic=%d speaker=%d",
                      rt.adm ? rt.adm->RecordingIsInitialized() : -1,
                      rt.adm ? rt.adm->PlayoutIsInitialized() : -1,
                      rt.adm ? rt.adm->MicrophoneIsInitialized() : -1,
                      rt.adm ? rt.adm->SpeakerIsInitialized() : -1);
        core->EmitLog(1, adm_buf);

        // 如果在 pc 创建之前就收到了 remote SDP（被叫端异步 start 竞态），现在补上
        {
            std::lock_guard<std::mutex> lk(core->pending_mu);
            if (core->has_pending_remote) {
                core->EmitLog(1, "applying queued remote sdp");
                webrtc::SdpParseError perr;
                webrtc::SdpType stype = core->pending_remote_type == "offer"
                    ? webrtc::SdpType::kOffer : webrtc::SdpType::kAnswer;
                auto desc = webrtc::CreateSessionDescription(
                    stype, core->pending_remote_sdp, &perr);
                if (desc) {
                    scoped_refptr<SetRemoteCb> obs(new SetRemoteCb());
                    obs->core = core;
                    obs->remote_is_offer = (core->pending_remote_type == "offer");
                    core->pc->SetRemoteDescription(std::move(desc), obs);
                } else {
                    core->EmitError(2007, std::string("queued sdp parse failed: ") + perr.description);
                }
                core->has_pending_remote = false;
            }
        }

        core->StartStatsPoll();
        core->EmitState(1);
    });

    return core->started ? 0 : -3;
}

void llfc_rtc_create_offer(llfc_rtc* h) {
    Core* core = reinterpret_cast<Core*>(h);
    if (!core) return;
    scoped_refptr<Core> keep(core);
    OnSignaling([core, keep]() {
        if (!core->pc) {
            core->EmitError(2006, "create_offer: PeerConnection not created");
            return;
        }
        scoped_refptr<CreateDescCbCore> obs(new CreateDescCbCore());
        obs->core = core;
        core->pc->CreateOffer(obs.get(), webrtc::PeerConnectionInterface::RTCOfferAnswerOptions());
    });
}

void llfc_rtc_set_remote_sdp(llfc_rtc* h, const char* type, const char* sdp) {
    Core* core = reinterpret_cast<Core*>(h);
    if (!core || !type || !sdp) return;

    std::optional<webrtc::SdpType> sdp_type = webrtc::SdpTypeFromString(type);
    if (!sdp_type.has_value()) {
        core->EmitError(2007, std::string("unknown SDP type: ") + type);
        return;
    }
    webrtc::SdpParseError parse_error;
    std::unique_ptr<webrtc::SessionDescriptionInterface> desc =
        webrtc::CreateSessionDescription(*sdp_type, sdp, &parse_error);
    if (!desc) {
        core->EmitError(2007, std::string("SDP parse failed: ") + parse_error.description);
        return;
    }

    scoped_refptr<Core> keep(core);
    const bool is_offer = (*sdp_type == webrtc::SdpType::kOffer);
    std::string type_str = is_offer ? "offer" : "answer";
    OnSignaling([core, keep, desc = std::move(desc), is_offer,
                 sdp_str = std::string(sdp), type_str]() mutable {
        if (!core->pc) {
            // pc 还没创建好（start 是异步的），把 remote SDP 暂存，等 pc 好了再应用
            std::lock_guard<std::mutex> lk(core->pending_mu);
            core->pending_remote_type = type_str;
            core->pending_remote_sdp = sdp_str;
            core->has_pending_remote = true;
            core->EmitLog(1, "remote sdp queued, waiting for pc");
            return;
        }
        scoped_refptr<SetRemoteCb> obs(new SetRemoteCb());
        obs->core = core;
        obs->remote_is_offer = is_offer;
        core->pc->SetRemoteDescription(std::move(desc), obs);
    });
}

void llfc_rtc_add_ice(llfc_rtc* h, const char* sdp_mid, int sdp_mline_index,
                      const char* candidate) {
    Core* core = reinterpret_cast<Core*>(h);
    if (!core || !candidate) return;
    scoped_refptr<Core> keep(core);
    std::string mid = sdp_mid ? sdp_mid : "";
    std::string cand = candidate;
    OnSignaling([core, keep, mid, cand, sdp_mline_index]() {
        if (!core->pc) return;
        webrtc::SdpParseError err;
        std::unique_ptr<webrtc::IceCandidateInterface> ice(
            webrtc::CreateIceCandidate(mid, sdp_mline_index, cand, &err));
        if (!ice) {
            core->EmitLog(2, std::string("ICE parse failed: ") + err.description);
            return;
        }
        if (!core->pc->AddIceCandidate(ice.get())) {
            core->EmitLog(2, "AddIceCandidate rejected (ICE may be closed)");
        }
    });
}

void llfc_rtc_set_mute(llfc_rtc* h, int mute) {
    Core* core = reinterpret_cast<Core*>(h);
    if (!core) return;
    core->muted = (mute != 0);
    scoped_refptr<Core> keep(core);
    OnSignaling([core, keep]() {
        if (core->track) core->track->set_enabled(!core->muted);
    });
}

void llfc_rtc_set_speaker_mute(llfc_rtc* h, int mute) {
    Core* core = reinterpret_cast<Core*>(h);
    if (!core) return;
    core->speaker_muted = (mute != 0);
    scoped_refptr<Core> keep(core);
    OnSignaling([core, keep]() {
        if (core->remote_audio_track) {
            core->remote_audio_track->set_enabled(!core->speaker_muted);
        }
    });
}

void llfc_rtc_set_camera(llfc_rtc* h, int on) {
    Core* core = reinterpret_cast<Core*>(h);
    if (!core) return;
    if (!core->video) {
        if (on) core->EmitLog(2, "set_camera ignored: audio-only call");
        return;
    }
    scoped_refptr<Core> keep(core);
    OnSignaling([core, keep, on]() {
        if (on) {
            std::string err;
            if (core->StartCamera(&err)) {
                if (core->video_track) {
                    core->video_track->set_enabled(true);
                    if (core->pc && !core->video_added) {
                        core->pc->AddTrack(core->video_track, {"llfc-stream"});
                        core->video_added = true;
                    }
                }
            } else {
                core->EmitLog(2, "set_camera on failed: " + err);
            }
        } else {
            if (core->video_track) core->video_track->set_enabled(false);
            core->StopCamera();
        }
        core->EmitLog(1, on ? "camera on" : "camera off");
    });
}

void llfc_rtc_stop(llfc_rtc* h) {
    Core* core = reinterpret_cast<Core*>(h);
    if (!core) return;
    {
        std::lock_guard<std::mutex> lock(core->mu);
        if (!core->started && !core->pc) return;
        core->started = false;
    }
    scoped_refptr<Core> keep(core);
    OnSignaling([core, keep]() {
        core->StopStatsPoll();
        core->StopCamera();
        if (core->remote_sink) {
            // 远端 track 由 pc 持有，这里随 pc Close 一起失效
            core->remote_sink.reset();
        }
        if (core->pc) {
            core->pc->Close();
            core->pc = nullptr;
        }
        core->track = nullptr;
        core->video_track = nullptr;
    });
    core->EmitState(4);
}

void llfc_rtc_destroy(llfc_rtc* h) {
    Core* core = reinterpret_cast<Core*>(h);
    if (!core) return;
    llfc_rtc_stop(h);
    core->Release(); // 与 create 的 AddRef 配对；异步回调仍持引用时延后释放
}

const char* llfc_rtc_stats_json(llfc_rtc* h) {
    Core* core = reinterpret_cast<Core*>(h);
    return core ? core->stats_json.c_str() : "{}";
}

const char* llfc_rtc_devices_json(llfc_rtc* h) {
    Core* core = reinterpret_cast<Core*>(h);
    if (!core) return "[]";
    Runtime& rt = Rt();
    if (!rt.adm) return core->devices_json.c_str();

    std::string out = "[";
    bool first = true;
    const int16_t in_count = rt.adm->RecordingDevices();
    for (int16_t i = 0; i < in_count; ++i) {
        char name[128] = {0};
        char guid[128] = {0};
        if (rt.adm->RecordingDeviceName(i, name, guid) != 0) continue;
        if (!first) out += ",";
        first = false;
        out += "{\"id\":\"" + JsonEscape(guid) + "\",\"name\":\"" + JsonEscape(name) +
               "\",\"kind\":\"audio_in\"}";
    }
    const int16_t out_count = rt.adm->PlayoutDevices();
    for (int16_t i = 0; i < out_count; ++i) {
        char name[128] = {0};
        char guid[128] = {0};
        if (rt.adm->PlayoutDeviceName(i, name, guid) != 0) continue;
        if (!first) out += ",";
        first = false;
        out += "{\"id\":\"" + JsonEscape(guid) + "\",\"name\":\"" + JsonEscape(name) +
               "\",\"kind\":\"audio_out\"}";
    }

    // 摄像头
    std::unique_ptr<webrtc::VideoCaptureModule::DeviceInfo> cam_info(
        webrtc::VideoCaptureFactory::CreateDeviceInfo());
    if (cam_info) {
        const uint32_t n = cam_info->NumberOfDevices();
        for (uint32_t i = 0; i < n; ++i) {
            char name[webrtc::kVideoCaptureDeviceNameLength] = {0};
            char id[webrtc::kVideoCaptureUniqueNameLength] = {0};
            if (cam_info->GetDeviceName(i, name, sizeof(name), id, sizeof(id)) != 0) continue;
            if (!first) out += ",";
            first = false;
            out += "{\"id\":\"" + JsonEscape(id) + "\",\"name\":\"" + JsonEscape(name) +
                   "\",\"kind\":\"video\"}";
        }
    }

    out += "]";
    core->devices_json = out;
    return core->devices_json.c_str();
}

} // extern "C"
