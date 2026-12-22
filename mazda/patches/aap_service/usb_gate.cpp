// SPDX-License-Identifier: AGPL-3.0-or-later
// CarLife gate (au-0.3.11+hicar14.14). The resident CarLife (carlife-probe, started by hicard.sh)
// switches a chosen phone to Android accessory mode itself; the phone then comes back as
// 18d1:2d00 / 2d01, which stock aap_service opens and claims within ~0.15 s of the add event (AA
// simulator, 2026-12-13), taking the phone from CarLife. While hicard.sh holds the claim file
// (/tmp/cphud-carlife-claim, from just before carlife-probe starts until the phone is unplugged),
// libusb_claim_interface on an accessory-mode device answers LIBUSB_ERROR_BUSY, what libusb says when
// another process has the interface, without touching the device. Without the file, and for every
// other device, the call goes to libusb unchanged.
//
// It is an LD_PRELOAD interposer, so it acts in every process this library is preloaded into; the
// installer preloads it into aap_service only. No C++ runtime, no allocation, no threads.
// Log: one line per refused claim to /tmp/cphud-carlife-gate.log, capped at 64 KB.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <dlfcn.h>
#include <fcntl.h>
#include <libusb-1.0/libusb.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define GATE_EXPORT extern "C" __attribute__((visibility("default")))

#ifndef CARLIFE_CLAIM_FILE
#define CARLIFE_CLAIM_FILE "/tmp/cphud-carlife-claim"
#endif
#ifndef CARLIFE_GATE_LOG
#define CARLIFE_GATE_LOG "/tmp/cphud-carlife-gate.log"
#endif

namespace {

typedef int (*claim_fn)(libusb_device_handle *, int);
typedef libusb_device *(*getdev_fn)(libusb_device_handle *);
typedef int (*getdesc_fn)(libusb_device *, struct libusb_device_descriptor *);

claim_fn real_claim;
getdev_fn get_dev;
getdesc_fn get_desc;

void *usb_sym(const char *name)
{
    void *p = dlsym(RTLD_NEXT, name);
    if (!p) {
        void *h = dlopen("libusb-1.0.so.0", RTLD_NOW | RTLD_NOLOAD);
        if (h) p = dlsym(h, name);
    }
    return p;
}

// 18d1:2d00..2d05 (accessory, with adb / audio); false when it cannot be read.
bool accessory(libusb_device_handle *h)
{
    struct libusb_device_descriptor d;
    libusb_device *dev;
    if (!get_dev) get_dev = reinterpret_cast<getdev_fn>(usb_sym("libusb_get_device"));
    if (!get_desc) get_desc = reinterpret_cast<getdesc_fn>(usb_sym("libusb_get_device_descriptor"));
    if (!h || !get_dev || !get_desc) return false;
    dev = get_dev(h);
    if (!dev || get_desc(dev, &d) != 0) return false;
    return d.idVendor == 0x18d1 && d.idProduct >= 0x2d00 && d.idProduct <= 0x2d05;
}

void gate_log(int iface)
{
    struct stat st;
    struct timespec ts;
    char line[128];
    int fd, n;
    if (stat(CARLIFE_GATE_LOG, &st) == 0 && st.st_size > 65536) return;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    n = snprintf(line, sizeof line, "%ld.%03ld pid %d: CarLife has the phone: claim of interface %d refused (BUSY)\n",
                 (long)ts.tv_sec, ts.tv_nsec / 1000000, (int)getpid(), iface);
    fd = open(CARLIFE_GATE_LOG, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    if (n > 0) { ssize_t w = write(fd, line, (size_t)n); (void)w; }
    close(fd);
}

}  // namespace

GATE_EXPORT int libusb_claim_interface(libusb_device_handle *h, int iface)
{
    if (!real_claim) real_claim = reinterpret_cast<claim_fn>(usb_sym("libusb_claim_interface"));
    if (access(CARLIFE_CLAIM_FILE, F_OK) == 0 && accessory(h)) {
        gate_log(iface);
        return LIBUSB_ERROR_BUSY;
    }
    if (!real_claim) return LIBUSB_ERROR_OTHER;   // cannot happen in a process that links libusb
    return real_claim(h, iface);
}
