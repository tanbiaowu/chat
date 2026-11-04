// P1 双端媒体自检：同一进程里建两个 RtcEngine 实例，模拟"两个客户端"，
// 通过 host candidate 直连交换 offer/answer/ICE，验证 ICE+DTLS 建连成功。
// 只使用 llfcrtc.dll 的 C ABI，和 Qt 客户端调用的路径完全一致。
#include <stdio.h>
#include <string.h>
#include <windows.h>

#define MAXBUF 8192

typedef struct llfc_rtc llfc_rtc;

typedef void (*log_cb)(int, const char*);
typedef void (*sdp_cb)(void*, const char*, const char*);
typedef void (*ice_cb)(void*, const char*, int, const char*);
typedef void (*state_cb)(void*, int);
typedef void (*stats_cb)(void*, int, int, int, const char*);
typedef void (*err_cb)(void*, int, const char*);

typedef struct {
    log_cb on_log;
    sdp_cb on_local_sdp;
    ice_cb on_ice;
    state_cb on_state;
    stats_cb on_stats;
    err_cb on_error;
} callbacks_t;

typedef struct {
    llfc_rtc* he;
    char name[8];
    int state;
    int errors;
    char sdp_type[16];
    char sdp[MAXBUF];
    char pend_cand[64][256];
    char pend_mid[64][64];
    int pend_mline[64];
    int pend_n;
    int got_sdp;
    int got_ice;
} peer_t;

static int (*api_start)(llfc_rtc*, int, int);
static void (*api_offer)(llfc_rtc*);
static void (*api_set_remote)(llfc_rtc*, const char*, const char*);
static void (*api_add_ice)(llfc_rtc*, const char*, int, const char*);
static void (*api_stop)(llfc_rtc*);
static void (*api_destroy)(llfc_rtc*);

static peer_t g_a, g_b;

static void __cdecl cb_log(int level, const char* msg) {
    printf("[log %d] %s\n", level, msg ? msg : "");
}

static void __cdecl cb_sdp(void* user, const char* type, const char* sdp) {
    peer_t* p = (peer_t*)user;
    if (!p) return;
    lstrcpynA(p->sdp_type, type ? type : "?", sizeof(p->sdp_type));
    lstrcpynA(p->sdp, sdp ? sdp : "", MAXBUF);
    p->got_sdp = 1;
    printf("[%s] local sdp: type=%s bytes=%d\n", p->name, p->sdp_type, (int)lstrlenA(p->sdp));
}

static void __cdecl cb_ice(void* user, const char* mid, int mline, const char* cand) {
    peer_t* p = (peer_t*)user;
    if (!p || !cand) return;
    p->got_ice += 1;
    printf("[%s] cand: %.110s`n", p->name, cand);
    if (p->pend_n >= 64) return;
    lstrcpynA(p->pend_cand[p->pend_n], cand, sizeof(p->pend_cand[0]));
    lstrcpynA(p->pend_mid[p->pend_n], mid ? mid : "0", sizeof(p->pend_mid[0]));
    p->pend_mline[p->pend_n] = mline;
    p->pend_n += 1;
}

static void __cdecl cb_state(void* user, int state) {
    peer_t* p = (peer_t*)user;
    if (!p) return;
    p->state = state;
    printf("[%s] state -> %d\n", p->name, state);
}

static void __cdecl cb_err(void* user, int code, const char* msg) {
    peer_t* p = (peer_t*)user;
    if (p) p->errors += 1;
    printf("[%s] error %d: %s\n", p ? p->name : "?", code, msg ? msg : "");
}

// 把一端攒下的 candidate 喂给对端
static void FlushIce(peer_t* from, peer_t* to) {
    int i;
    for (i = 0; i < from->pend_n; ++i) {
        api_add_ice(to->he, from->pend_mid[i], from->pend_mline[i], from->pend_cand[i]);
    }
    printf("[%s] pushed %d candidates to %s\n", from->name, from->pend_n, to->name);
    from->pend_n = 0;
}

int main(void) {
    HMODULE h;
    callbacks_t cbs_a, cbs_b;
    int abi, i;
    llfc_rtc* (*p_create)(void*, const callbacks_t*);
    int sa = 0, sb = 0;
    int connected_steps = 0;

    setvbuf(stdout, NULL, _IONBF, 0);

    h = LoadLibraryA("llfcrtc.dll");
    if (!h) { printf("FAIL load dll err=%lu\n", GetLastError()); return 2; }
    abi = ((int (__cdecl*)(void))GetProcAddress(h, "llfc_rtc_abi_version"))();
    if (abi != 1) { printf("FAIL abi=%d\n", abi); return 3; }

    p_create = (llfc_rtc* (__cdecl*)(void*, const callbacks_t*))GetProcAddress(h, "llfc_rtc_create");
    api_start = (int (*)(llfc_rtc*, int, int))GetProcAddress(h, "llfc_rtc_start");
    api_offer = (void (*)(llfc_rtc*))GetProcAddress(h, "llfc_rtc_create_offer");
    api_set_remote = (void (*)(llfc_rtc*, const char*, const char*))GetProcAddress(h, "llfc_rtc_set_remote_sdp");
    api_add_ice = (void (*)(llfc_rtc*, const char*, int, const char*))GetProcAddress(h, "llfc_rtc_add_ice");
    api_stop = (void (*)(llfc_rtc*))GetProcAddress(h, "llfc_rtc_stop");
    api_destroy = (void (*)(llfc_rtc*))GetProcAddress(h, "llfc_rtc_destroy");
    if (!p_create || !api_start || !api_offer || !api_set_remote || !api_add_ice || !api_stop || !api_destroy) {
        printf("FAIL missing export\n");
        return 4;
    }

    memset(&g_a, 0, sizeof(g_a));
    memset(&g_b, 0, sizeof(g_b));
    lstrcpyA(g_a.name, "A");
    lstrcpyA(g_b.name, "B");

    memset(&cbs_a, 0, sizeof(cbs_a));
    cbs_a.on_log = cb_log; cbs_a.on_local_sdp = cb_sdp; cbs_a.on_ice = cb_ice;
    cbs_a.on_state = cb_state; cbs_a.on_error = cb_err;
    cbs_b = cbs_a;

    g_a.he = p_create(&g_a, &cbs_a);
    g_b.he = p_create(&g_b, &cbs_b);
    if (!g_a.he || !g_b.he) { printf("FAIL create\n"); return 5; }

    // 主叫 A 先开口，B 收到 offer 后自动回 answer
    if (api_start(g_a.he, 0, 64) != 0) { printf("FAIL start A\n"); return 6; }
    if (api_start(g_b.he, 0, 64) != 0) { printf("FAIL start B\n"); return 7; }
    printf("both engines started (audio only)\n");

    api_offer(g_a.he);
    for (i = 0; i < 100 && !g_a.got_sdp; ++i) Sleep(50);
    if (!g_a.got_sdp) { printf("FAIL A no offer\n"); return 8; }

    api_set_remote(g_b.he, g_a.sdp_type, g_a.sdp);
    for (i = 0; i < 100 && !g_b.got_sdp; ++i) Sleep(50);
    if (!g_b.got_sdp) { printf("FAIL B no answer\n"); return 9; }

    api_set_remote(g_a.he, g_b.sdp_type, g_b.sdp);

    // 交换 ICE（异步候选会在几轮里陆续出现，每轮互推一次）
    for (i = 0; i < 120; ++i) {
        FlushIce(&g_a, &g_b);
        FlushIce(&g_b, &g_a);
        if (g_a.state == 2 && g_b.state == 2) break;
        Sleep(100);
    }

    printf("final: A state=%d ice=%d err=%d | B state=%d ice=%d err=%d\n",
           g_a.state, g_a.got_ice, g_a.errors, g_b.state, g_b.got_ice, g_b.errors);
    sa = g_a.state;
    sb = g_b.state;

    api_stop(g_a.he);
    api_stop(g_b.he);
    api_destroy(g_a.he);
    api_destroy(g_b.he);

    if (g_a.errors || g_b.errors) { printf("FAIL peer errors\n"); return 10; }
    if (g_a.got_ice <= 0 || g_b.got_ice <= 0) { printf("FAIL no ice candidates\n"); return 11; }
    if (sa != 2 || sb != 2) { printf("FAIL not connected (A=%d B=%d)\n", sa, sb); return 12; }

    printf("P2P_OK\n");
    return 0;
}
