#ifndef RTCBRIDGE_H
#define RTCBRIDGE_H

// llfcrtc.dll 的 C ABI 门面
//
// 为什么是纯 C 接口：
//   - libwebrtc 用 clang-cl + libc++ 编译，Qt 工程用 MSVC + MSVC STL 编译，
//     std::string / std::vector 等 STL 类型跨这条边界就是未定义行为；
//   - 只传 const char* / int / 回调函数指针，这条边界上不存在任何 STL 类型，
//     所以两边用不同编译器也安全；
//   - 将来把 RtcEngine 搬进独立进程时，这份结构体就是 IPC 的消息形状。

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#define LLFC_RTC_ABI_VERSION 2

// 导出宏：编译 DLL 时定义 LLFC_RTC_BUILD，Qt 侧包含头文件时自动走 dllimport
#if defined(_WIN32)
#  ifdef LLFC_RTC_BUILD
#    define LLFC_RTC_API __declspec(dllexport)
#  else
#    define LLFC_RTC_API __declspec(dllimport)
#  endif
#else
#  define LLFC_RTC_API
#endif

typedef struct llfc_rtc llfc_rtc;

// 回调都在媒体线程里触发，实现侧（Qt）负责转投到主线程，不允许在回调里阻塞
typedef void (*llfc_rtc_log_cb)(int level, const char* msg);                    // 1=info 2=warn 3=error
typedef void (*llfc_rtc_sdp_cb)(void* user, const char* type, const char* sdp);
typedef void (*llfc_rtc_ice_cb)(void* user, const char* sdp_mid, int sdp_mline_index, const char* candidate);
typedef void (*llfc_rtc_state_cb)(void* user, int state);                       // 见 RtcState
typedef void (*llfc_rtc_stats_cb)(void* user, int bitrate_kbps, int rtt_ms, int loss_permille, const char* codec);
typedef void (*llfc_rtc_error_cb)(void* user, int code, const char* msg);

// 视频帧回调：RGBA8888 紧排（stride 已按 width*4 对齐交给上层自行校验）。
// is_local 1=本地采集预览 0=远端收到的画面。
// 在媒体线程里同步回调，实现侧必须立刻拷走，不得保存这个指针。
typedef void (*llfc_rtc_video_cb)(void* user, const uint8_t* rgba,
                                  int width, int height, int stride, int is_local);

typedef struct llfc_rtc_callbacks {
    llfc_rtc_log_cb on_log;
    llfc_rtc_sdp_cb on_local_sdp;
    llfc_rtc_ice_cb on_ice;
    llfc_rtc_state_cb on_state;
    llfc_rtc_stats_cb on_stats;
    llfc_rtc_error_cb on_error;
    llfc_rtc_video_cb on_video;   // 可为 NULL（纯语音通话）
} llfc_rtc_callbacks;

// 版本/自检
LLFC_RTC_API int         llfc_rtc_abi_version(void);
LLFC_RTC_API const char* llfc_rtc_version(void);       // 形如 "libwebrtc m157 / llfcrtc 1.0"

// 生命周期：一个通话一个实例，Start 之后才创建 PeerConnection
LLFC_RTC_API llfc_rtc* llfc_rtc_create(void* user, const llfc_rtc_callbacks* cbs);
LLFC_RTC_API void      llfc_rtc_destroy(llfc_rtc* rtc);

// 通话控制
LLFC_RTC_API int  llfc_rtc_start(llfc_rtc* rtc, int video, int max_bitrate_kbps);
LLFC_RTC_API void llfc_rtc_create_offer(llfc_rtc* rtc);
LLFC_RTC_API void llfc_rtc_set_remote_sdp(llfc_rtc* rtc, const char* type, const char* sdp);
LLFC_RTC_API void llfc_rtc_add_ice(llfc_rtc* rtc, const char* sdp_mid, int sdp_mline_index, const char* candidate);
LLFC_RTC_API void llfc_rtc_set_mute(llfc_rtc* rtc, int mute);
LLFC_RTC_API void llfc_rtc_set_speaker_mute(llfc_rtc* rtc, int mute);
LLFC_RTC_API void llfc_rtc_set_camera(llfc_rtc* rtc, int on);
LLFC_RTC_API void llfc_rtc_stop(llfc_rtc* rtc);

// ICE 服务器（内网阶段传空数组即可，将来 coturn 只改这里的数据来源）
LLFC_RTC_API int llfc_rtc_add_ice_server(llfc_rtc* rtc, const char* urls, const char* username, const char* credential);

// 统计：返回 JSON，{"bitrate_kbps":..,"rtt_ms":..,"loss_rate":..,"codec":"..","audio_in_bytes":..,"audio_out_bytes":..,"selected_pair":"..","relay_used":false}
LLFC_RTC_API const char* llfc_rtc_stats_json(llfc_rtc* rtc);

// 设备枚举：返回 JSON 数组 [{"id":"..","name":"..","kind":"audio_in"|"audio_out"|"video"}]
LLFC_RTC_API const char* llfc_rtc_devices_json(llfc_rtc* rtc);

#ifdef __cplusplus
}
#endif

#endif // RTCBRIDGE_H
