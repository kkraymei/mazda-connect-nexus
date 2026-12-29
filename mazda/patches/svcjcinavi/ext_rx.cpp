// SPDX-License-Identifier: AGPL-3.0-or-later
//
// External speed limit receiver for the svcjcinavi merge shim.
//
// The C3 (MdPilot) sends the limit it shows on the instrument cluster to
// UDP :46100 (common/ext_speed.h). While a fresh packet carries a limit,
// every HUD frame the merge shim forwards gets that limit instead of the
// stock navigation's, the CarPlay shim gets it through /tmp/hud_oem_speed,
// and the reply tells the C3 what the stock navigation itself says.
//
// The stock navigation may send HUD frames only when its own content
// changes, so a change of the external value (a new limit, or the C3 going
// quiet and the stock value coming back) is pushed at once: the last frame
// pair svcjcinavi sent is repeated with the new limit over our own
// com.jci.vbs.navi connection (as the CarPlay shim writes the HUD), never
// svcjcinavi's connection or state. While CarPlay owns the HUD nothing is
// repeated: the CarPlay shim repaints from the published file.
//
// Off unless libpatch.conf has external_speed = true. Any failure (no
// socket, no connection, bad packets) leaves the stock behaviour.
//
// Packets are read from two places:
//   * the wired C3 link (USB network card, 192.168.55.0/24, set up by
//     link_setup.cpp): only when they arrived on that interface;
//   * the head unit's Wi-Fi network (192.168.53.0/24). The stock firewall
//     drops inbound traffic on wlan0 and nothing here opens it, so this path
//     only works if the firewall is changed by hand.

#define LOG_TAG "EXTSPD"
#include "log.h"
#include "ext_rx.h"
#include "link_setup.h"

#include "../common/config.h"
#include "../common/ext_speed.h"
#include "../common/hud_share.h"
#include "../common/usb_link.h"
#include "../common/preload.h"
#include "../common/string_safe.h"
#include "../common/thread_util.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

extern "C" int VBS_NAVI_SetHUDDisplayMsgReq(void *, VbsNaviHudDisplay *,
                                            void *, void *, void *);
extern "C" int VBS_NAVI_TMC_SetHUD_Display_Msg2(void *, VbsNaviHudMsg2 *,
                                                void *, void *, void *);

namespace {

typedef int (*SetFn)(void *, VbsNaviHudDisplay *, void *, void *, void *);
typedef int (*Msg2Fn)(void *, VbsNaviHudMsg2 *, void *, void *, void *);

#ifndef LIBPATCH_SVCJCINAVI_SO   // host tests point this elsewhere
#define LIBPATCH_SVCJCINAVI_SO "/jci/navi/svcjcinavi.so"
#endif
constexpr const char *kSvcjcinaviSo = LIBPATCH_SVCJCINAVI_SO;
constexpr const char *kBusName      = "com.jci.cphud.extspeed";
constexpr int         kServiceBus   = 0;     // JCIDBUS_conn_connect: service bus
// A maneuver frame whose street strip has not followed within this long is
// treated as a finished pair (svcjcinavi sends them back to back).
constexpr int64_t     kPairWindowMs = 300;
constexpr int         kRecvTimeoutMs = 250;

pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;   // guards everything below

ext_speed::Tracker g_trk;
uint16_t g_override   = 0;       // last override applied (0 = stock)

bool     g_have_oem   = false;
uint16_t g_oem_limit  = 0;
uint8_t  g_oem_unit   = 0;
int64_t  g_oem_rx_ms  = 0;
// Unit code the stock nav uses for a km/h limit on this unit, learned from
// its own frames (2 until one is seen), so the C3 value is painted exactly
// like a stock sign.
uint8_t  g_kmh_unit   = ext_speed::kUnitKmh;

bool     g_pub_done   = false;
uint16_t g_pub_limit  = 0;
uint8_t  g_pub_unit   = 0;

// Last frame pair svcjcinavi forwarded (what a resend repeats).
bool              g_last_valid = false;
VbsNaviHudDisplay g_last_disp  = {};
char              g_last_street[128] = { 0 };
bool              g_last_street_null = false;   // svcjcinavi passed a NULL strip
uint8_t           g_last_sync  = 0;
int64_t           g_pair_open_ms = -1;   // a maneuver frame went out, strip pending
uint32_t          g_gen = 0;             // bumped on every forwarded / dropped pair

// Called with g_mu held.
void effective_locked(uint16_t *limit, uint8_t *unit)
{
    if (g_override != 0) {
        *limit = g_override;
        *unit  = g_kmh_unit;
    }
}

// Called with g_mu held.
void publish_locked()
{
    uint16_t l = g_oem_limit;
    uint8_t  u = g_oem_unit;
    effective_locked(&l, &u);
    if (g_pub_done && g_pub_limit == l && g_pub_unit == u) return;
    if (hud_share::publish_oem_speed(l, u)) {
        g_pub_done = true; g_pub_limit = l; g_pub_unit = u;
        LOGV("published HUD speed=%u unit=%u for CarPlay", static_cast<unsigned>(l),
             static_cast<unsigned>(u));
    } else {
        LOGW("could not write %s (errno=%d)", hud_share::kOemSpeedFile, errno);
    }
}

// --- own com.jci.vbs.navi connection for resends ------------------------

typedef void *(*ConnCreateFn)(void *, int);
typedef int   (*ConnConnectFn)(void *, const char *, int, void *);
typedef int   (*WorkerStartFn)(void *);
typedef void  (*ConnVoidFn)(void *);

SetFn  g_set  = nullptr;
Msg2Fn g_msg2 = nullptr;
void  *g_conn = nullptr;
bool   g_conn_failed = false;

bool ensure_conn()
{
    if (g_conn) return true;
    if (g_conn_failed) return false;
    g_conn_failed = true;     // one attempt per process; resends are a bonus

    static void *vbs_handle = nullptr;
    g_set = reinterpret_cast<SetFn>(resolve_real_symbol(
        "VBS_NAVI_SetHUDDisplayMsgReq", "libjcivbsnaviclient.so",
        "/jci/lib/libjcivbsnaviclient.so",
        reinterpret_cast<void *>(&VBS_NAVI_SetHUDDisplayMsgReq), &vbs_handle));
    g_msg2 = reinterpret_cast<Msg2Fn>(resolve_real_symbol(
        "VBS_NAVI_TMC_SetHUD_Display_Msg2", "libjcivbsnaviclient.so",
        "/jci/lib/libjcivbsnaviclient.so",
        reinterpret_cast<void *>(&VBS_NAVI_TMC_SetHUD_Display_Msg2), &vbs_handle));
    void *dh = dlopen("libjcidbus.so", RTLD_NOW | RTLD_NOLOAD);
    if (dh == nullptr) dh = dlopen("libjcidbus.so", RTLD_NOW);
    void *scope = dh ? dh : RTLD_DEFAULT;
    ConnCreateFn  create  = reinterpret_cast<ConnCreateFn>(dlsym(scope, "JCIDBUS_conn_create"));
    ConnConnectFn connect = reinterpret_cast<ConnConnectFn>(dlsym(scope, "JCIDBUS_conn_connect"));
    WorkerStartFn wstart  = reinterpret_cast<WorkerStartFn>(dlsym(scope, "JCIDBUS_worker_start"));
    ConnVoidFn    cfree   = reinterpret_cast<ConnVoidFn>(dlsym(scope, "JCIDBUS_conn_free"));
    if (!g_set || !g_msg2 || !create || !connect || !wstart || !cfree) {
        LOGE("resend disabled: HUD setters or libjcidbus not resolvable");
        return false;
    }
    void *c = create(nullptr, 0);
    if (c == nullptr) {
        LOGE("resend disabled: JCIDBUS_conn_create failed");
        return false;
    }
    if (connect(c, kBusName, kServiceBus, nullptr) == 0) {
        LOGE("resend disabled: could not connect to the service bus as %s", kBusName);
        cfree(c);
        return false;
    }
    wstart(c);
    g_conn = c;
    g_conn_failed = false;
    LOGW("HUD resend connection up (%s)", kBusName);
    return true;
}

// Repeat svcjcinavi's last frame pair with the current effective limit.
// Receiver thread only.
void resend()
{
    VbsNaviHudDisplay d;
    char street[sizeof(g_last_street)];
    bool street_null;
    uint8_t sync;
    uint32_t gen;
    {
        pthread_mutex_lock(&g_mu);
        const int64_t now = ext_speed::now_ms();
        const bool pair_open = g_pair_open_ms >= 0 && now - g_pair_open_ms <= kPairWindowMs;
        const bool cp = hud_share::carplay_is_active(time(nullptr));
        if (!g_last_valid || pair_open || cp) {
            LOGD("no resend (%s)", !g_last_valid ? "no frame sent yet"
                                   : pair_open ? "svcjcinavi is sending" : "CarPlay owns the HUD");
            pthread_mutex_unlock(&g_mu);
            return;
        }
        d = g_last_disp;
        uint16_t l = g_oem_limit;
        uint8_t  u = g_oem_unit;
        effective_locked(&l, &u);
        d.displaySpeedLimit = l;
        d.displaySpeedUnit  = u;
        memcpy(street, g_last_street, sizeof(street));
        street_null = g_last_street_null;
        sync = g_last_sync;
        gen  = g_gen;
        pthread_mutex_unlock(&g_mu);
    }
    if (!ensure_conn()) return;
    pthread_mutex_lock(&g_mu);
    const bool still = (gen == g_gen) && g_pair_open_ms < 0;
    pthread_mutex_unlock(&g_mu);
    if (!still) {
        LOGD("no resend (svcjcinavi sent a new frame meanwhile)");
        return;
    }
    VbsNaviHudMsg2 m = { street_null ? nullptr : street, sync };
    int rc1 = g_set(g_conn, &d, nullptr, nullptr, nullptr);
    int rc2 = g_msg2(g_conn, &m, nullptr, nullptr, nullptr);
    LOGD("resend: man=%u speed=%u unit=%u sync=%u rc=%d/%d",
         static_cast<unsigned>(d.nextManeuverInfo), static_cast<unsigned>(d.displaySpeedLimit),
         static_cast<unsigned>(d.displaySpeedUnit), static_cast<unsigned>(sync), rc1, rc2);
}

// Re-evaluate freshness; on a change publish and resend. Receiver thread.
void update_override()
{
    pthread_mutex_lock(&g_mu);
    const uint16_t want = g_trk.override_code(ext_speed::now_ms());
    const bool changed = want != g_override;
    if (changed) {
        LOGW("HUD speed: %u -> %u (%s)", static_cast<unsigned>(g_override),
             static_cast<unsigned>(want), want ? "C3 / cluster value" : "stock navigation");
        g_override = want;
        publish_locked();
    }
    pthread_mutex_unlock(&g_mu);
    if (changed) resend();
}

int open_socket()
{
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct timeval tv = { 0, kRecvTimeoutMs * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, IPPROTO_IP, IP_PKTINFO, &one, sizeof(one));   // arrival interface
    struct sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(ext_speed::kPort);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, reinterpret_cast<struct sockaddr *>(&a), sizeof(a)) != 0) {
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }
    return fd;
}

// ifindex: interface the packet arrived on (0 = unknown).
bool sender_allowed(uint32_t addr, int ifindex)
{
#ifdef EXT_SPEED_ALLOW_LOOPBACK   // host test only
    if ((addr >> 24) == 127) return true;
#endif
    if (usb_link::from_link_net(addr))
        return ifindex != 0 && ifindex == link_setup::ifindex();
    return ext_speed::from_hotspot(addr);
}

// recvfrom plus the arrival interface (IP_PKTINFO).
ssize_t recv_packet(int fd, char *buf, size_t cap, struct sockaddr_in *from, int *ifindex)
{
    struct iovec iov = { buf, cap };
    union { char raw[CMSG_SPACE(sizeof(struct in_pktinfo))]; struct cmsghdr align; } ctl;
    struct msghdr m = {};
    m.msg_name = from;
    m.msg_namelen = sizeof(*from);
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = ctl.raw;
    m.msg_controllen = sizeof(ctl.raw);
    *ifindex = 0;
    ssize_t n = recvmsg(fd, &m, 0);
    if (n < 0) return n;
    if (m.msg_namelen < sizeof(*from) || (m.msg_flags & MSG_TRUNC)) return 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c != nullptr; c = CMSG_NXTHDR(&m, c)) {
        if (c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_PKTINFO) {
            struct in_pktinfo pi;
            memcpy(&pi, CMSG_DATA(c), sizeof(pi));
            *ifindex = pi.ipi_ifindex;
        }
    }
    return n;
}

void handle_packet(int fd, const char *buf, size_t n, const struct sockaddr_in &from)
{
    ext_speed::Packet pk;
    if (!ext_speed::parse(buf, n, &pk)) {
        static unsigned bad = 0;
        if ((bad++ % 50) == 0) LOGD("dropped an invalid packet (%u so far)", bad);
        return;
    }
    char reply[96];
    {
        pthread_mutex_lock(&g_mu);
        const int64_t now = ext_speed::now_ms();
        if (g_trk.accept(pk, now)) {
            LOGV("rx seq=%lu code=%u cam=%u src=%s", static_cast<unsigned long>(pk.seq),
                 static_cast<unsigned>(pk.code), static_cast<unsigned>(pk.cam), pk.src);
        }
        // The reply shows the state after this packet (override applied
        // below, before the reply goes out).
        pthread_mutex_unlock(&g_mu);
    }
    update_override();
    {
        pthread_mutex_lock(&g_mu);
        const int64_t now = ext_speed::now_ms();
        const uint16_t oem = g_have_oem ? ext_speed::oem_kmh(g_oem_limit, g_oem_unit) : 0;
        const long age = g_have_oem ? static_cast<long>(now - g_oem_rx_ms) : -1;
        ext_speed::format_ack(reply, sizeof(reply), pk.seq, oem, g_override != 0, age);
        pthread_mutex_unlock(&g_mu);
    }
    sendto(fd, reply, strlen(reply), MSG_DONTWAIT,
           reinterpret_cast<const struct sockaddr *>(&from), sizeof(from));
}

void *rx_main(void *)
{
    // The shim is preloaded before svcjcinavi.so is loaded: wait for it, so
    // a misplaced preload never opens a port.
    for (;;) {
        void *h = dlopen(kSvcjcinaviSo, RTLD_NOW | RTLD_NOLOAD);
        if (h) { dlclose(h); break; }
        sleep(1);
    }
    int fd = -1;
    for (unsigned tries = 0; fd < 0; ++tries) {
        fd = open_socket();
        if (fd < 0) {
            if (tries % 12 == 0) LOGE("UDP :%u bind failed (errno=%d), retrying",
                                      static_cast<unsigned>(ext_speed::kPort), errno);
            sleep(5);
        }
    }
    LOGW("listening on UDP :%u for the C3 speed limit (USB link, Wi-Fi network)",
         static_cast<unsigned>(ext_speed::kPort));

    char buf[ext_speed::kMaxPacket + 2];
    for (;;) {
        struct sockaddr_in from = {};
        int ifindex = 0;
        ssize_t n = recv_packet(fd, buf, sizeof(buf), &from, &ifindex);
        if (n > 0 && from.sin_family == AF_INET &&
            sender_allowed(ntohl(from.sin_addr.s_addr), ifindex)) {
            handle_packet(fd, buf, static_cast<size_t>(n), from);
        } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            LOGE("recvmsg failed (errno=%d)", errno);
            sleep(1);
        }
        update_override();   // the C3 going quiet hands the HUD back to the stock limit
        link_setup::tick(ext_speed::now_ms());
    }
    return nullptr;
}

pthread_once_t g_once = PTHREAD_ONCE_INIT;

void start_once()
{
    if (!libpatch_config::external_speed()) {
        LOGD("external_speed=false: HUD keeps the stock navigation limit");
        return;
    }
    pthread_t t;
    if (preload_thread_create(&t, rx_main, nullptr) == 0) {
        pthread_detach(t);
    } else {
        LOGE("could not start the external speed receiver");
    }
}

} // namespace

namespace ext_rx {

void start()
{
    pthread_once(&g_once, start_once);
}

void note_oem(uint16_t limit, uint8_t unit)
{
    pthread_mutex_lock(&g_mu);
    g_have_oem  = true;
    g_oem_limit = limit;
    g_oem_unit  = unit;
    g_oem_rx_ms = ext_speed::now_ms();
    if (limit != 0 && limit != 0xFFFF && unit != ext_speed::kUnitMph && unit != g_kmh_unit) {
        LOGW("stock nav km/h unit code = %u", static_cast<unsigned>(unit));
        g_kmh_unit = unit;
    }
    publish_locked();
    pthread_mutex_unlock(&g_mu);
}

void publish()
{
    pthread_mutex_lock(&g_mu);
    publish_locked();
    pthread_mutex_unlock(&g_mu);
}

void effective(uint16_t *limit, uint8_t *unit)
{
    pthread_mutex_lock(&g_mu);
    effective_locked(limit, unit);
    pthread_mutex_unlock(&g_mu);
}

void sending_disp(const VbsNaviHudDisplay &d)
{
    pthread_mutex_lock(&g_mu);
    g_last_disp = d;
    g_pair_open_ms = ext_speed::now_ms();
    ++g_gen;
    pthread_mutex_unlock(&g_mu);
}

void sent_msg2(const char *street, uint8_t sync)
{
    pthread_mutex_lock(&g_mu);
    libpatch::copy_utf8_truncated(g_last_street, sizeof(g_last_street), street);
    g_last_street_null = (street == nullptr);
    g_last_sync  = sync;
    g_last_valid = true;
    g_pair_open_ms = -1;
    pthread_mutex_unlock(&g_mu);
}

void dropped()
{
    pthread_mutex_lock(&g_mu);
    g_pair_open_ms = -1;
    ++g_gen;
    pthread_mutex_unlock(&g_mu);
}

} // namespace ext_rx
