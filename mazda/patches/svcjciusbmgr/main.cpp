// SPDX-License-Identifier: AGPL-3.0-or-later
//
// libpatch-svcjciusbmgr.so: keeps the CMU's USB manager (jciUSBMGR) from
// switching Huawei / Honor phones into Android accessory mode, so a HiCar
// phone can stay a CDC NCM network device.
//
// Why: for every Android-looking device, usbmgr asks for the AOA protocol
// (CUsbMgrUSBDeviceTypeDetector::checkDevAOAProtocolVersion, vendor request 51)
// and then starts accessory mode (52 strings, 53 start). On a Huawei phone
// that has no Android Auto, this tears down the USB network that HiCar's
// carInfo has just brought up, within 0.5 s of every re-enumeration (car logs
// 2026-11-24, au/captures/20261124-car-hicar-probe). When request 51 fails,
// usbmgr logs "Failed getting the protocol version" and treats the phone as an
// MTP device, which is what happens to any phone without AOA.
//
// What: libusb_control_transfer is interposed. Vendor-type AOA requests
// (0xC0/51, 0x40/52..58) to a device whose vendor id is Huawei (12d1) or Honor
// (339b) return LIBUSB_ERROR_PIPE (a STALL, what a non-AOA device answers)
// without reaching the bus. Everything else, including every request to any
// other phone, goes to the real libusb unchanged: other Android phones keep
// Android Auto, iPhones keep CarPlay.
//
// Safety: usbmgr is reset_board="yes" on the car, so a fault here would
// restart the unit (the installer sets it to "no" while this shim is in). The
// shim therefore does nothing but compare bytes and call through. No C++
// runtime, no allocation, no threads. If the real function cannot be found it
// falls back to libusb-1.0.so.0 by name; it never fabricates a success.
//
// CarLife (au-0.3.11+hicar14.14): a phone whose vendor id has a file
// /data_persist/cphud-hicar/carlife/vid-<4 hex digits> (hicard.sh writes them from carlife.conf) is
// blocked the same way, so usbmgr leaves it alone and the resident CarLife (carlife-probe, started by
// hicard.sh) switches it to accessory mode itself. Without such a file nothing changes.
//
// Off switch without uninstalling: /data_persist/cphud-au/usbmgr_aoa_allow
// (any content) makes every request pass through. It is checked on each
// blocked request.
//
// Log: one line per blocked request to /tmp/cphud-usbmgr.log, capped at 64 KB.

#include <dlfcn.h>
#include <fcntl.h>
#include <libusb-1.0/libusb.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define EXPORT extern "C" __attribute__((visibility("default")))

namespace {

typedef int (*ctrl_fn)(libusb_device_handle *, uint8_t, uint8_t, uint16_t, uint16_t, unsigned char *,
                       uint16_t, unsigned int);
typedef libusb_device *(*getdev_fn)(libusb_device_handle *);
typedef int (*getdesc_fn)(libusb_device *, struct libusb_device_descriptor *);

// Overridable for the host test (test/usbmgr_hook/run.sh) only.
#ifndef USBMGR_ALLOW_FILE
#define USBMGR_ALLOW_FILE "/data_persist/cphud-au/usbmgr_aoa_allow"
#endif
#ifndef USBMGR_LOG_FILE
#define USBMGR_LOG_FILE "/tmp/cphud-usbmgr.log"
#endif
#ifndef USBMGR_CARLIFE_DIR
#define USBMGR_CARLIFE_DIR "/data_persist/cphud-hicar/carlife"   // in the resident HiCar folder: uninstall removes it
#endif
const char kAllowFile[] = USBMGR_ALLOW_FILE;
const char kCarlifeDir[] = USBMGR_CARLIFE_DIR;
const char kLog[] = USBMGR_LOG_FILE;

// Resolved once; a benign race (two threads storing the same pointer) is fine.
ctrl_fn real_ctrl;
getdev_fn get_dev;
getdesc_fn get_desc;

void *libusb_handle()
{
    return dlopen("libusb-1.0.so.0", RTLD_NOW | RTLD_NOLOAD);
}

// A libusb function, wherever this process has libusb. On the car svcjciusbmgr.so is
// dlopen()ed by sm_svclauncher, so libusb sits in that library's LOCAL scope: neither
// RTLD_DEFAULT nor RTLD_NEXT sees it there, only a handle to libusb itself does (the
// 0.3.9 shim looked up libusb_get_device through RTLD_DEFAULT only, never learnt the
// vendor id and let every request through: car run 005, 2026-11-25).
void *usb_sym(const char *name, void *first_scope)
{
    void *p = dlsym(first_scope, name);
    if (!p) {
        void *h = libusb_handle();
        if (h) p = dlsym(h, name);
    }
    return p;
}

ctrl_fn resolve_ctrl()
{
    if (!real_ctrl) real_ctrl = reinterpret_cast<ctrl_fn>(usb_sym("libusb_control_transfer", RTLD_NEXT));
    return real_ctrl;
}

bool is_aoa_request(uint8_t rt, uint8_t req)
{
    if (rt == (LIBUSB_ENDPOINT_IN | LIBUSB_REQUEST_TYPE_VENDOR) && req == 51) return true;   // GET_PROTOCOL
    if (rt == (LIBUSB_ENDPOINT_OUT | LIBUSB_REQUEST_TYPE_VENDOR) && req >= 52 && req <= 58)  // strings, start,
        return true;                                                                         // HID, audio
    return false;
}

// Vendor id of the device behind h; 0 if it cannot be read.
unsigned vendor_of(libusb_device_handle *h)
{
    struct libusb_device_descriptor d;
    libusb_device *dev;
    if (!get_dev) get_dev = reinterpret_cast<getdev_fn>(usb_sym("libusb_get_device", RTLD_DEFAULT));
    if (!get_desc) get_desc = reinterpret_cast<getdesc_fn>(usb_sym("libusb_get_device_descriptor", RTLD_DEFAULT));
    if (!h || !get_dev || !get_desc) return 0;
    dev = get_dev(h);
    if (!dev || get_desc(dev, &d) != 0) return 0;
    return d.idVendor;
}

bool is_hicar_vendor(unsigned vid) { return vid == 0x12d1 || vid == 0x339b; }

// A phone chosen for CarLife: its vendor file exists (checked per AOA request, a handful per plug-in).
bool is_carlife_vendor(unsigned vid)
{
    char path[sizeof kCarlifeDir + 16];
    if (!vid || vid > 0xffff) return false;
    snprintf(path, sizeof path, "%s/vid-%04x", kCarlifeDir, vid);
    return access(path, F_OK) == 0;
}

// One line per AOA request seen (they are rare: a handful per phone plug-in), so the car's
// log shows both what was blocked and what was let through, and why.
void log_aoa(const char *what, unsigned vid, uint8_t rt, uint8_t req, uint16_t idx)
{
    struct stat st;
    char line[160];
    struct timespec ts;
    int fd, n;
    if (stat(kLog, &st) == 0 && st.st_size > 65536) return;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    n = snprintf(line, sizeof line, "%ld.%03ld %s AOA %02x/%u idx %u to %04x\n", (long)ts.tv_sec,
                 ts.tv_nsec / 1000000, what, rt, req, idx, vid);
    fd = open(kLog, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    if (n > 0) { ssize_t w = write(fd, line, (size_t)n); (void)w; }
    close(fd);
}

}  // namespace

EXPORT int libusb_control_transfer(libusb_device_handle *h, uint8_t rt, uint8_t req, uint16_t val,
                                   uint16_t idx, unsigned char *data, uint16_t len, unsigned int timeout)
{
    ctrl_fn real = resolve_ctrl();
    if (is_aoa_request(rt, req)) {
        unsigned vid = vendor_of(h);
        bool hicar = is_hicar_vendor(vid);
        if ((hicar || is_carlife_vendor(vid)) && access(kAllowFile, F_OK) != 0) {
            log_aoa(hicar ? "blocked" : "blocked (CarLife)", vid, rt, req, idx);
            return LIBUSB_ERROR_PIPE;
        }
        log_aoa(vid ? "passed" : "passed (vendor unknown)", vid, rt, req, idx);
    }
    if (!real) return LIBUSB_ERROR_OTHER;   // cannot happen in a process that links libusb
    return real(h, rt, req, val, idx, data, len, timeout);
}
