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
#endif

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>   // abseil 的 str_format 需要完整的 ostream 定义
#include <memory>
#include <mutex>
#include <optional>
#include <string>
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
#include "modules/audio_device/include/audio_device.h"
#include "modules/audio_mixer/audio_mixer_impl.h"
#include "rtc_base/thread.h"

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
        factory = webrtc::CreatePeerConnectionFactory(
            network.get(), signaling.get(), adm,
            webrtc::CreateBuiltinAudioEncoderFactory(),
            webrtc::CreateBuiltinAudioDecoderFactory(),
            /*video_encoder_factory*/ nullptr,
            /*video_decoder_factory*/ nullptr,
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
    static Runtime* rt = []() {
        Runtime* r = new Runtime();
        r->Init();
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

// ---------------------------------------------------------------- Core

struct Core : public webrtc::PeerConnectionObserver, public webrtc::RefCountInterface {
    void* user = nullptr;
    llfc_rtc_callbacks cbs{};
    std::mutex mu;

    scoped_refptr<webrtc::PeerConnectionInterface> pc;
    scoped_refptr<webrtc::AudioTrackInterface> track;
    webrtc::PeerConnectionInterface::RTCConfiguration cfg;

    bool started = false;
    bool video = false;
    bool muted = false;
    int max_bitrate_kbps = 0;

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
        if (cbs.on_error) cbs.on_error(user, code, msg.c_str());
    }
    void EmitLog(int level, const std::string& msg) {
        if (cbs.on_log) cbs.on_log(level, msg.c_str());
    }
    void EmitSdp(const std::string& type, const std::string& sdp) {
        if (cbs.on_local_sdp) cbs.on_local_sdp(user, type.c_str(), sdp.c_str());
    }

    // ---- PeerConnectionObserver ----
    void OnSignalingChange(webrtc::PeerConnectionInterface::SignalingState) override {}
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
        if (s == S::kIceConnectionConnected || s == S::kIceConnectionCompleted) EmitState(2);
        else if (s == S::kIceConnectionFailed) EmitState(3);
    }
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

} // namespace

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
        if (core->max_bitrate_kbps > 0) {
            webrtc::BitrateSettings bs;
            bs.max_bitrate_bps = core->max_bitrate_kbps * 1000;
            core->pc->SetBitrate(bs);
        }
        core->started = true;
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
    OnSignaling([core, keep, desc = std::move(desc), is_offer]() mutable {
        if (!core->pc) {
            core->EmitError(2007, "set_remote_sdp: PeerConnection not created");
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

void llfc_rtc_set_camera(llfc_rtc* h, int on) {
    // P1 只有音频：开关摄像头是显式空操作，P2 再落地视频轨
    Core* core = reinterpret_cast<Core*>(h);
    if (!core) return;
    if (on && !core->video) core->EmitLog(2, "set_camera ignored: audio-only call");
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
        if (core->pc) {
            core->pc->Close();
            core->pc = nullptr;
        }
        core->track = nullptr;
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
    out += "]";
    core->devices_json = out;
    return core->devices_json.c_str();
}

} // extern "C"
