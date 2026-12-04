#include "rtcengine.h"

#include "rtcbridge.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QMetaObject>
#include <QPointer>
#include <QStringList>

#include <cstring>
#include <QFile>
#include <QTextStream>

namespace {

// RTC 诊断日志同时写文件：Release 图形程序没有控制台，qDebug 看不到。
// 文件就在 exe 同目录 rtc.log，出问题直接发这个文件。
void LogToFile(const QString& line)
{
    static QFile f(QCoreApplication::applicationDirPath() + QStringLiteral("/rtc.log"));
    static QTextStream ts(&f);
    static bool opened = false;
    if (!opened) {
        f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text);
        opened = true;
    }
    if (!f.isOpen()) return;
    ts << QDateTime::currentDateTime().toString(QStringLiteral("hh:mm:ss.zzz"))
       << ' ' << line << '\n';
    ts.flush();
}

// llfcrtc.dll 导出的函数表
struct BridgeApi {
    int (*abi_version)() = nullptr;
    const char* (*version)() = nullptr;
    llfc_rtc* (*create)(void*, const llfc_rtc_callbacks*) = nullptr;
    void (*destroy)(llfc_rtc*) = nullptr;
    int (*start)(llfc_rtc*, int, int) = nullptr;
    void (*create_offer)(llfc_rtc*) = nullptr;
    void (*set_remote_sdp)(llfc_rtc*, const char*, const char*) = nullptr;
    void (*add_ice)(llfc_rtc*, const char*, int, const char*) = nullptr;
    void (*set_mute)(llfc_rtc*, int) = nullptr;
    void (*set_speaker_mute)(llfc_rtc*, int) = nullptr;
    void (*set_camera)(llfc_rtc*, int) = nullptr;
    void (*stop)(llfc_rtc*) = nullptr;
    int (*add_ice_server)(llfc_rtc*, const char*, const char*, const char*) = nullptr;
    const char* (*stats_json)(llfc_rtc*) = nullptr;
    const char* (*devices_json)(llfc_rtc*) = nullptr;
};

BridgeApi g_api;
QLibrary* g_lib = nullptr;
bool g_load_attempted = false;
bool g_loaded = false;
QString g_load_error;
QString g_version;

bool LoadBridge()
{
    if (g_load_attempted) {
        return g_loaded;
    }
    g_load_attempted = true;

    // 依次尝试：exe 同目录 → 同目录 rtc 子目录 → 源码树默认产物位置
    QStringList candidates;
    const QString appDir = QCoreApplication::applicationDirPath();
    candidates << appDir + QLatin1String("/llfcrtc.dll")
               << appDir + QLatin1String("/rtc/llfcrtc.dll");

    for (const QString& path : candidates) {
        if (!QFileInfo::exists(path)) {
            continue;
        }
        g_lib = new QLibrary(path);
        if (!g_lib->load()) {
            g_load_error = QStringLiteral("%1 加载失败: %2").arg(path, g_lib->errorString());
            delete g_lib;
            g_lib = nullptr;
            continue;
        }

        auto resolve = [path](const char* name) -> void* {
            void* fn = reinterpret_cast<void*>(g_lib->resolve(name));
            if (!fn) {
                qWarning() << "llfcrtc resolve failed:" << name << "in" << path;
            }
            return fn;
        };

        g_api.abi_version   = reinterpret_cast<int (*)()>(resolve("llfc_rtc_abi_version"));
        g_api.version       = reinterpret_cast<const char* (*)()>(resolve("llfc_rtc_version"));
        g_api.create        = reinterpret_cast<llfc_rtc* (*)(void*, const llfc_rtc_callbacks*)>(resolve("llfc_rtc_create"));
        g_api.destroy       = reinterpret_cast<void (*)(llfc_rtc*)>(resolve("llfc_rtc_destroy"));
        g_api.start         = reinterpret_cast<int (*)(llfc_rtc*, int, int)>(resolve("llfc_rtc_start"));
        g_api.create_offer  = reinterpret_cast<void (*)(llfc_rtc*)>(resolve("llfc_rtc_create_offer"));
        g_api.set_remote_sdp= reinterpret_cast<void (*)(llfc_rtc*, const char*, const char*)>(resolve("llfc_rtc_set_remote_sdp"));
        g_api.add_ice       = reinterpret_cast<void (*)(llfc_rtc*, const char*, int, const char*)>(resolve("llfc_rtc_add_ice"));
        g_api.set_mute      = reinterpret_cast<void (*)(llfc_rtc*, int)>(resolve("llfc_rtc_set_mute"));
        g_api.set_speaker_mute = reinterpret_cast<void (*)(llfc_rtc*, int)>(resolve("llfc_rtc_set_speaker_mute"));
        g_api.set_camera    = reinterpret_cast<void (*)(llfc_rtc*, int)>(resolve("llfc_rtc_set_camera"));
        g_api.stop          = reinterpret_cast<void (*)(llfc_rtc*)>(resolve("llfc_rtc_stop"));
        g_api.add_ice_server= reinterpret_cast<int (*)(llfc_rtc*, const char*, const char*, const char*)>(resolve("llfc_rtc_add_ice_server"));
        g_api.stats_json    = reinterpret_cast<const char* (*)(llfc_rtc*)>(resolve("llfc_rtc_stats_json"));
        g_api.devices_json  = reinterpret_cast<const char* (*)(llfc_rtc*)>(resolve("llfc_rtc_devices_json"));

        const bool complete = g_api.abi_version && g_api.version && g_api.create && g_api.destroy
                && g_api.start && g_api.create_offer && g_api.set_remote_sdp && g_api.add_ice
                && g_api.set_mute && g_api.set_camera && g_api.stop && g_api.add_ice_server
                && g_api.stats_json && g_api.devices_json;
        if (!complete) {
            g_load_error = QStringLiteral("%1 导出符号不完整（版本不匹配）").arg(path);
            g_lib->unload();
            delete g_lib;
            g_lib = nullptr;
            continue;
        }

        const int abi = g_api.abi_version();
        if (abi != LLFC_RTC_ABI_VERSION) {
            g_load_error = QStringLiteral("llfcrtc ABI 版本不一致：dll=%1 client=%2").arg(abi).arg(LLFC_RTC_ABI_VERSION);
            g_lib->unload();
            delete g_lib;
            g_lib = nullptr;
            continue;
        }

        g_version = QString::fromUtf8(g_api.version());
        g_loaded = true;
        qInfo() << "llfcrtc media engine loaded:" << g_version << "from" << path;
        return true;
    }

    if (g_load_error.isEmpty()) {
        g_load_error = QStringLiteral("未找到 llfcrtc.dll（媒体功能不可用）");
    }
    qWarning() << "llfcrtc not available:" << g_load_error;
    return false;
}

} // namespace

class RtcEngineBridgePrivate
{
public:
    llfc_rtc* rtc = nullptr;
    bool started = false;
    bool video = false;
};

namespace {

void OnLog(int level, const char* msg)
{
    const QString m = QString::fromUtf8(msg ? msg : "");
    LogToFile(QStringLiteral("[%1] %2").arg(level).arg(m));
    switch (level) {
    case 3: qWarning().noquote() << "[rtc]" << msg; break;
    case 2: qInfo().noquote() << "[rtc]" << msg; break;
    default: qDebug().noquote() << "[rtc]" << msg; break;
    }
}

// 以下回调都在 libwebrtc 的线程里被调用：只做字符串拷贝，其余全部投递到主线程，
// 绝不在回调里碰 UI、发 TCP 或等锁（否则会和 Qt 主线程互相等死）。

void CbLocalSdp(void* user, const char* type, const char* sdp)
{
    auto* self = static_cast<RtcEngineBridge*>(user);
    const QString t = QString::fromUtf8(type ? type : "");
    const QString s = QString::fromUtf8(sdp ? sdp : "");
    QMetaObject::invokeMethod(self, [self, t, s]() {
        if (self->on_local_sdp) {
            self->on_local_sdp(t, s);
        }
    }, Qt::QueuedConnection);
}

void CbIce(void* user, const char* sdp_mid, int sdp_mline_index, const char* candidate)
{
    auto* self = static_cast<RtcEngineBridge*>(user);
    RtcIceCandidate cand;
    cand.sdp_mid = QString::fromUtf8(sdp_mid ? sdp_mid : "");
    cand.sdp_mline_index = sdp_mline_index;
    cand.candidate = QString::fromUtf8(candidate ? candidate : "");
    QMetaObject::invokeMethod(self, [self, cand]() {
        if (self->on_ice) {
            self->on_ice(cand);
        }
    }, Qt::QueuedConnection);
}

void CbState(void* user, int state)
{
    auto* self = static_cast<RtcEngineBridge*>(user);
    const RtcState s = static_cast<RtcState>(state);
    QMetaObject::invokeMethod(self, [self, s]() {
        if (self->on_state) {
            self->on_state(s);
        }
    }, Qt::QueuedConnection);
}

void CbStats(void* user, int bitrate_kbps, int rtt_ms, int loss_permille, const char* codec)
{
    auto* self = static_cast<RtcEngineBridge*>(user);
    RtcCallStats st;
    st.bitrate_kbps = bitrate_kbps;
    st.rtt_ms = rtt_ms;
    st.loss_rate = static_cast<double>(loss_permille) / 1000.0;
    st.codec = QString::fromUtf8(codec ? codec : "");
    QMetaObject::invokeMethod(self, [self, st]() {
        if (self->on_stats) {
            self->on_stats(st);
        }
    }, Qt::QueuedConnection);
}

void CbError(void* user, int code, const char* msg)
{
    auto* self = static_cast<RtcEngineBridge*>(user);
    const QString m = QString::fromUtf8(msg ? msg : "");
    QMetaObject::invokeMethod(self, [self, code, m]() {
        if (self->on_error) {
            self->on_error(code, m);
        }
    }, Qt::QueuedConnection);
}

// 视频帧：回调里立刻从 RGBA 指针拷成 QImage（DLL 的缓冲区下一帧就被复用），
// 再投递到主线程。每秒最多 25 帧，单帧 < 1.2MB，拷一次成本可以接受。
void CbVideo(void* user, const uint8_t* rgba, int width, int height, int stride, int is_local)
{
    auto* self = static_cast<RtcEngineBridge*>(user);
    if (!rgba || width <= 0 || height <= 0) {
        return;
    }
    const int row_bytes = width * 4;
    QImage img(width, height, QImage::Format_RGBA8888);
    if (img.isNull()) {
        return;
    }
    if (stride == row_bytes) {
        std::memcpy(img.bits(), rgba, static_cast<size_t>(row_bytes) * height);
    } else {
        for (int y = 0; y < height; ++y) {
            std::memcpy(img.scanLine(y), rgba + static_cast<size_t>(y) * stride, row_bytes);
        }
    }
    QMetaObject::invokeMethod(self, [self, img, is_local]() {
        if (self->on_video_frame) {
            self->on_video_frame(img, is_local != 0);
        }
    }, Qt::QueuedConnection);
}

} // namespace

RtcEngineBridge::RtcEngineBridge(QObject* parent)
    : QObject(parent)
    , d(new RtcEngineBridgePrivate())
{
    if (!LoadBridge()) {
        if (on_error) {
            on_error(2008, g_load_error);
        }
        return;
    }

    llfc_rtc_callbacks cbs;
    std::memset(&cbs, 0, sizeof(cbs));
    cbs.on_log = &OnLog;
    cbs.on_local_sdp = &CbLocalSdp;
    cbs.on_ice = &CbIce;
    cbs.on_state = &CbState;
    cbs.on_stats = &CbStats;
    cbs.on_error = &CbError;
    cbs.on_video = &CbVideo;

    d->rtc = g_api.create(this, &cbs);
    if (!d->rtc) {
        if (on_error) {
            on_error(2008, QStringLiteral("llfcrtc 实例创建失败"));
        }
    }
}

RtcEngineBridge::~RtcEngineBridge()
{
    if (d->rtc) {
        g_api.stop(d->rtc);
        g_api.destroy(d->rtc);
        d->rtc = nullptr;
    }
    delete d;
}

bool RtcEngineBridge::Start(CallMediaMode mode, int max_bitrate_kbps,
                            const QList<RtcIceServerCfg>& ice_servers)
{
    if (!d->rtc) {
        if (on_error) {
            on_error(2008, g_load_error.isEmpty() ? QStringLiteral("媒体引擎未初始化") : g_load_error);
        }
        return false;
    }

    for (const RtcIceServerCfg& s : ice_servers) {
        g_api.add_ice_server(d->rtc,
                             s.urls.join(QLatin1Char(',')).toUtf8().constData(),
                             s.username.toUtf8().constData(),
                             s.credential.toUtf8().constData());
    }

    d->video = (mode == CallMediaMode::Video);
    const int rc = g_api.start(d->rtc, d->video ? 1 : 0, max_bitrate_kbps);
    d->started = (rc == 0);
    return d->started;
}

void RtcEngineBridge::CreateOffer()
{
    if (d->rtc && d->started) {
        g_api.create_offer(d->rtc);
    }
}

void RtcEngineBridge::SetRemoteSdp(const QString& type, const QString& sdp)
{
    if (d->rtc && d->started) {
        g_api.set_remote_sdp(d->rtc, type.toUtf8().constData(), sdp.toUtf8().constData());
    }
}

void RtcEngineBridge::AddIceCandidate(const RtcIceCandidate& c)
{
    if (d->rtc && d->started) {
        g_api.add_ice(d->rtc, c.sdp_mid.toUtf8().constData(), c.sdp_mline_index,
                      c.candidate.toUtf8().constData());
    }
}

void RtcEngineBridge::SetMute(bool mute)
{
    if (d->rtc) {
        g_api.set_mute(d->rtc, mute ? 1 : 0);
    }
}

void RtcEngineBridge::SetSpeakerMute(bool mute)
{
    if (d->rtc && g_api.set_speaker_mute) {
        g_api.set_speaker_mute(d->rtc, mute ? 1 : 0);
    }
}

void RtcEngineBridge::SetCameraEnabled(bool on)
{
    if (d->rtc) {
        g_api.set_camera(d->rtc, on ? 1 : 0);
    }
}

void RtcEngineBridge::Stop()
{
    if (d->rtc) {
        g_api.stop(d->rtc);
        d->started = false;
    }
}

RtcCallStats RtcEngineBridge::Stats()
{
    RtcCallStats out;
    if (!d->rtc || !g_api.stats_json) {
        return out;
    }
    const char* json = g_api.stats_json(d->rtc);
    if (!json) {
        return out;
    }
    const QJsonObject obj = QJsonDocument::fromJson(QByteArray(json)).object();
    out.bitrate_kbps = obj.value(QStringLiteral("bitrate_kbps")).toInt();
    out.rtt_ms = obj.value(QStringLiteral("rtt_ms")).toInt();
    out.loss_rate = obj.value(QStringLiteral("loss_rate")).toDouble();
    out.codec = obj.value(QStringLiteral("codec")).toString();
    out.width = obj.value(QStringLiteral("width")).toInt();
    out.height = obj.value(QStringLiteral("height")).toInt();
    out.relay_used = obj.value(QStringLiteral("relay_used")).toBool();
    out.selected_pair = obj.value(QStringLiteral("selected_pair")).toString();
    return out;
}

RtcDeviceList RtcEngineBridge::EnumerateDevices()
{
    RtcDeviceList list;
    if (!d->rtc || !g_api.devices_json) {
        return list;
    }
    const char* json = g_api.devices_json(d->rtc);
    if (!json) {
        return list;
    }
    const QJsonArray arr = QJsonDocument::fromJson(QByteArray(json)).array();
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        const QString kind = o.value(QStringLiteral("kind")).toString();
        const QPair<QString, QString> item(o.value(QStringLiteral("id")).toString(),
                                           o.value(QStringLiteral("name")).toString());
        if (kind == QLatin1String("video")) {
            list.cameras.append(item);
        } else {
            list.mics.append(item);
        }
    }
    return list;
}

QString RtcEngineBridge::Version() const
{
    return g_version;
}

std::unique_ptr<IRtcEngine> CreateInProcessEngine()
{
    return std::unique_ptr<IRtcEngine>(new RtcEngineBridge());
}

bool RtcEngineAvailable()
{
    return LoadBridge();
}

QString RtcEngineBuildInfo()
{
    LoadBridge();
    return g_loaded ? g_version : g_load_error;
}
