// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Wired C3 link, head-unit side (see link_setup.h and common/usb_link.h).
//
// Waits for the stock network start (/var/run/start_network_ready: usbnet
// is loaded and jci-fw.sh has built the firewall, which flushes all rules),
// then once:
//   * loads cdc_ncm (the stock firmware ships it but leaves it unloaded);
//   * inserts one firewall rule: UDP 46100 from 192.168.55.0/24 on usb*.
//     Nothing else is opened; Wi-Fi stays closed.
// and every 2 s: if the C3 gadget's interface is present, makes sure it is
// up with 192.168.55.1/24. The stock MirrorLink udev rule also starts a DHCP
// client on any cdc_ncm interface, which clears the address once at start;
// the next check puts it back.
//
// Helpers run with an empty environment (no LD_PRELOAD) and a 5 s limit.

#define LOG_TAG "EXTSPD"
#include "log.h"
#include "link_setup.h"

#include "../common/ext_speed.h"
#include "../common/usb_link.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

#ifndef LIBPATCH_LINK_ROOT   // host tests point this at an empty folder
#define LIBPATCH_LINK_ROOT ""
#endif
constexpr const char *kRoot       = LIBPATCH_LINK_ROOT;
constexpr const char *kNetReady   = "/var/run/start_network_ready";
constexpr const char *kModDir     = "/lib/modules/3.0.35/kernel/drivers/net/usb/";
constexpr const char *kInsmod     = "/sbin/insmod";
constexpr const char *kIptables   = "/usr/sbin/iptables";
constexpr int64_t     kPeriodMs   = 2000;
constexpr int         kHelperMs   = 5000;

int64_t g_next_ms   = 0;
bool    g_started   = false;   // module + firewall step done (or tried)
char    g_if[IFNAMSIZ] = { 0 };
int     g_ifindex   = 0;
bool    g_addr_ok   = false;

bool exists(const char *path)
{
    char p[256];
    int w = snprintf(p, sizeof(p), "%s%s", kRoot, path);
    return w > 0 && static_cast<size_t>(w) < sizeof(p) && access(p, F_OK) == 0;
}

// Runs argv[0] with no environment, output to /dev/null. Returns the exit
// status, or -1 if it could not run or did not finish in time.
int run(const char *const argv[])
{
    static char *const kEnv[] = { const_cast<char *>("PATH=/sbin:/usr/sbin:/bin:/usr/bin"), nullptr };
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        // Child of a multithreaded process: async-signal-safe calls only.
        int fd = open("/dev/null", O_RDWR);
        if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        execve(argv[0], const_cast<char *const *>(argv), kEnv);
        _exit(127);
    }
    int status = 0;
    for (int waited = 0; ; waited += 50) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        if (r < 0) return errno == ECHILD ? 0 : -1;   // SIGCHLD ignored: status lost
        if (waited >= kHelperMs) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            return -1;
        }
        usleep(50 * 1000);
    }
}

void load_module(const char *name)
{
    char sys[64], ko[128];
    snprintf(sys, sizeof(sys), "/sys/module/%s", name);
    if (exists(sys)) return;
    snprintf(ko, sizeof(ko), "%s%s.ko", kModDir, name);
    const char *const argv[] = { kInsmod, ko, nullptr };
    const int rc = run(argv);
    if (rc == 0 && exists(sys)) LOGW("loaded %s", name);
    else LOGE("insmod %s failed (rc=%d)", ko, rc);
}

void open_firewall()
{
    char port[8];
    snprintf(port, sizeof(port), "%u", static_cast<unsigned>(ext_speed::kPort));
    const char *const check[] = { kIptables, "-C", "INPUT", "-i", "usb+", "-s", usb_link::kNetCidr,
                                  "-p", "udp", "--dport", port, "-j", "ACCEPT", nullptr };
    if (run(check) == 0) {
        LOGD("firewall rule for the C3 link already there");
        return;
    }
    const char *const add[] = { kIptables, "-I", "INPUT", "1", "-i", "usb+", "-s", usb_link::kNetCidr,
                                "-p", "udp", "--dport", port, "-j", "ACCEPT", nullptr };
    const int rc = run(add);
    if (rc == 0) LOGW("firewall: UDP %s from %s on usb* accepted", port, usb_link::kNetCidr);
    else LOGE("firewall rule for the C3 link failed (rc=%d)", rc);
}

// Brings the interface up with 192.168.55.1/24 if it is not already.
bool ensure_addr(const char *ifname)
{
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return false;
    struct ifreq r;
    bool ok = true;

    memset(&r, 0, sizeof(r));
    strncpy(r.ifr_name, ifname, IFNAMSIZ - 1);
    uint32_t have = 0;
    if (ioctl(s, SIOCGIFADDR, &r) == 0)
        have = ntohl(reinterpret_cast<struct sockaddr_in *>(&r.ifr_addr)->sin_addr.s_addr);
    if (have != usb_link::kCmuAddr) {
        memset(&r, 0, sizeof(r));
        strncpy(r.ifr_name, ifname, IFNAMSIZ - 1);
        struct sockaddr_in *a = reinterpret_cast<struct sockaddr_in *>(&r.ifr_addr);
        a->sin_family = AF_INET;
        a->sin_addr.s_addr = htonl(usb_link::kCmuAddr);
        if (ioctl(s, SIOCSIFADDR, &r) != 0) ok = false;
        a = reinterpret_cast<struct sockaddr_in *>(&r.ifr_netmask);
        a->sin_family = AF_INET;
        a->sin_addr.s_addr = htonl(usb_link::kNetMask);
        if (ok && ioctl(s, SIOCSIFNETMASK, &r) != 0) ok = false;
        if (ok) LOGW("C3 link %s: address 192.168.55.1/24 set", ifname);
        else LOGE("C3 link %s: setting the address failed (errno=%d)", ifname, errno);
    }
    memset(&r, 0, sizeof(r));
    strncpy(r.ifr_name, ifname, IFNAMSIZ - 1);
    if (ioctl(s, SIOCGIFFLAGS, &r) == 0 && !(r.ifr_flags & IFF_UP)) {
        r.ifr_flags |= IFF_UP;
        if (ioctl(s, SIOCSIFFLAGS, &r) != 0) {
            LOGE("C3 link %s: could not bring it up (errno=%d)", ifname, errno);
            ok = false;
        }
    }
    close(s);
    return ok;
}

} // namespace

namespace link_setup {

void tick(int64_t now_ms)
{
    if (now_ms < g_next_ms) return;
    g_next_ms = now_ms + kPeriodMs;
    if (!exists(kNetReady)) return;   // stock network (and firewall) not started yet

    if (!g_started) {
        g_started = true;
        load_module("usbnet");        // normally loaded by start_network.sh
        load_module("cdc_ncm");
        open_firewall();
    }

    char name[IFNAMSIZ];
    if (!usb_link::find_iface(kRoot, name, sizeof(name))) {
        if (g_ifindex != 0) LOGW("C3 link %s gone", g_if);
        g_ifindex = 0;
        g_if[0] = '\0';
        g_addr_ok = false;
        return;
    }
    if (strcmp(name, g_if) != 0) {
        strncpy(g_if, name, sizeof(g_if) - 1);
        g_if[sizeof(g_if) - 1] = '\0';
        LOGW("C3 link found on %s", g_if);
        g_addr_ok = false;
    }
    g_ifindex = static_cast<int>(if_nametoindex(g_if));
    const bool ok = ensure_addr(g_if);
    if (ok && !g_addr_ok) LOGD("C3 link %s ready (ifindex %d)", g_if, g_ifindex);
    g_addr_ok = ok;
}

int ifindex()
{
    return g_ifindex;
}

} // namespace link_setup
