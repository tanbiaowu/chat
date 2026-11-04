// P1 自检：从 MSVC/纯 C 一侧加载 llfcrtc.dll，验证 C ABI 边界与 libwebrtc 运行时
// 这个程序不依赖 Qt、不使用 STL —— 与 Qt 客户端加载 DLL 的方式完全一致。
#include <stdio.h>
#include <windows.h>

#define ABI_VERSION 1

typedef struct llfc_rtc llfc_rtc;

typedef void (*log_cb)(int level, const char* msg);
typedef void (*sdp_cb)(void* user, const char* type, const char* sdp);
typedef void (*ice_cb)(void* user, const char* mid, int mline, const char* cand);
typedef void (*state_cb)(void* user, int state);
typedef void (*stats_cb)(void* user, int kbps, int rtt, int loss, const char* codec);
typedef void (*err_cb)(void* user, int code, const char* msg);

typedef struct {
    log_cb on_log;
    sdp_cb on_local_sdp;
    ice_cb on_ice;
    state_cb on_state;
    stats_cb on_stats;
    err_cb on_error;
} callbacks_t;

static volatile int g_sdp = 0;
static volatile int g_ice = 0;
static volatile int g_err = 0;
static int g_state = 0;
static char g_sdp_head[256] = {0};

static void __cdecl on_log(int level, const char* msg) {
    printf("[log %d] %s\n", level, msg ? msg : "");
}

static void __cdecl on_sdp(void* user, const char* type, const char* sdp) {
    (void)user;
    g_sdp = 1;
    if (sdp) {
        int n = 0;
        const char* p = sdp;
        while (*p) { if (*p == '\n') ++n; ++p; }
        printf("[sdp] type=%s bytes=%d lines=%d\n", type ? type : "?", (int)lstrlenA(sdp), n);
        lstrcpynA(g_sdp_head, sdp, sizeof(g_sdp_head));
    }
}

static void __cdecl on_ice(void* user, const char* mid, int mline, const char* cand) {
    (void)user; (void)mid; (void)mline;
    if (g_ice == 0) printf("[ice] first candidate: %s\n", cand ? cand : "");
    g_ice += 1;
}

static void __cdecl on_state(void* user, int state) {
    (void)user;
    g_state = state;
    printf("[state] %d\n", state);
}

static void __cdecl on_err(void* user, int code, const char* msg) {
    (void)user;
    g_err += 1;
    printf("[error] code=%d msg=%s\n", code, msg ? msg : "");
}

int main(void) {
    HMODULE h = NULL;
    int abi = 0;
    const char* ver = NULL;
    llfc_rtc* (*p_create)(void*, const callbacks_t*);
    void (*p_destroy)(llfc_rtc*);
    int (*p_start)(llfc_rtc*, int, int);
    void (*p_offer)(llfc_rtc*);
    void (*p_stop)(llfc_rtc*);
    const char* (*p_devices)(llfc_rtc*);
    callbacks_t cb;
    llfc_rtc* rtc = NULL;
    int i;

    setvbuf(stdout, NULL, _IONBF, 0);

    h = LoadLibraryA("llfcrtc.dll");
    if (!h) {
        printf("FAIL load dll, err=%lu\n", GetLastError());
        return 2;
    }
    printf("dll loaded\n");

    abi = ((int (__cdecl*)(void))GetProcAddress(h, "llfc_rtc_abi_version"))();
    ver = ((const char* (__cdecl*)(void))GetProcAddress(h, "llfc_rtc_version"))();
    printf("abi=%d (expect %d) version=%s\n", abi, ABI_VERSION, ver ? ver : "?");
    if (abi != ABI_VERSION) { printf("FAIL abi mismatch\n"); return 3; }

    p_create = (llfc_rtc* (__cdecl*)(void*, const callbacks_t*))GetProcAddress(h, "llfc_rtc_create");
    p_destroy = (void (__cdecl*)(llfc_rtc*))GetProcAddress(h, "llfc_rtc_destroy");
    p_start = (int (__cdecl*)(llfc_rtc*, int, int))GetProcAddress(h, "llfc_rtc_start");
    p_offer = (void (__cdecl*)(llfc_rtc*))GetProcAddress(h, "llfc_rtc_create_offer");
    p_stop = (void (__cdecl*)(llfc_rtc*))GetProcAddress(h, "llfc_rtc_stop");
    p_devices = (const char* (__cdecl*)(llfc_rtc*))GetProcAddress(h, "llfc_rtc_devices_json");
    if (!p_create || !p_destroy || !p_start || !p_offer || !p_stop || !p_devices) {
        printf("FAIL missing export\n");
        return 4;
    }

    cb.on_log = on_log;
    cb.on_local_sdp = on_sdp;
    cb.on_ice = on_ice;
    cb.on_state = on_state;
    cb.on_stats = NULL;
    cb.on_error = on_err;

    rtc = p_create(NULL, &cb);
    if (!rtc) { printf("FAIL create\n"); return 5; }

    printf("devices: %.200s\n", p_devices(rtc) ? p_devices(rtc) : "(null)");

    if (p_start(rtc, 0, 64) != 0) { printf("FAIL start(audio)\n"); p_destroy(rtc); return 6; }
    printf("started audio engine\n");

    p_offer(rtc);
    for (i = 0; i < 100 && !g_sdp && !g_err; ++i) Sleep(100);   // 最多 10s
    printf("sdp=%d ice=%d err=%d state=%d\n", g_sdp, g_ice, g_err, g_state);
    printf("first sdp line: %s\n", g_sdp_head);

    printf("calling stop...\n");
    p_stop(rtc);
    printf("stop returned, calling destroy...\n");
    p_destroy(rtc);
    printf("destroy returned\n");

    if (!g_sdp) { printf("FAIL no local sdp\n"); return 7; }
    if (g_err) { printf("FAIL engine error\n"); return 8; }
    printf("SMOKE_OK\n");
    return 0;
}
