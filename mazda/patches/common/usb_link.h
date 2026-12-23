// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Wired link to the C3 for the external speed limit (common/ext_speed.h).
//
// The C3's spare USB-C port runs as a USB network card (CDC NCM gadget,
// MdPilot c3/usb_link.sh) and is plugged into a head-unit USB port. The head
// unit's cdc_ncm driver (not loaded by the stock firmware) makes it a usbN
// interface; the shim gives that interface kCmuAddr and the C3 sends its
// packets from kC3Addr. No Wi-Fi is needed.
//
//   head unit  192.168.55.1/24   (this side, set by the shim)
//   C3         192.168.55.2/24   (set by MdPilot)
//
// The interface is recognised by the gadget's USB descriptor (vendor,
// product id and product string, all set by MdPilot), never by name: the
// stock CarPlay gadget is usb0 and a MirrorLink phone would also be usbN.
//
// Header-only and logging-free so test/usb_link_test.cpp runs this code.

#ifndef LIBPATCH_COMMON_USB_LINK_H
#define LIBPATCH_COMMON_USB_LINK_H

#include <dirent.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace usb_link {

// 192.168.55.0/24, host byte order.
constexpr uint32_t kNet      = (192u << 24) | (168u << 16) | (55u << 8);
constexpr uint32_t kNetMask  = 0xFFFFFF00u;
constexpr uint32_t kCmuAddr  = kNet | 1u;
constexpr uint32_t kC3Addr   = kNet | 2u;
constexpr const char *kNetCidr = "192.168.55.0/24";

// USB descriptor of the C3 gadget (MdPilot c3/usb_link.sh sets the same).
constexpr const char *kVendor  = "1d6b";       // Linux Foundation
constexpr const char *kProduct = "0104";       // multifunction composite gadget
constexpr const char *kName    = "C3 HUD link";

inline bool from_link_net(uint32_t addr_host_order)
{
    return (addr_host_order & kNetMask) == kNet;
}

// Reads one sysfs attribute into out without the trailing newline.
inline bool read_attr(const char *path, char *out, size_t cap)
{
    if (cap == 0) return false;
    FILE *f = fopen(path, "r");
    if (f == nullptr) return false;
    size_t n = fread(out, 1, cap - 1, f);
    fclose(f);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) --n;
    out[n] = '\0';
    return n > 0;
}

// True if the network interface <root>/sys/class/net/<ifname> belongs to the
// C3 gadget. <ifname>/device is the USB interface; its parent directory holds
// the device descriptor attributes.
inline bool is_c3_iface(const char *root, const char *ifname)
{
    char path[256], v[16], p[16], name[64];
    const char *attrs[3] = { "idVendor", "idProduct", "product" };
    char *outs[3] = { v, p, name };
    const size_t caps[3] = { sizeof(v), sizeof(p), sizeof(name) };
    for (int i = 0; i < 3; ++i) {
        int w = snprintf(path, sizeof(path), "%s/sys/class/net/%s/device/../%s", root, ifname, attrs[i]);
        if (w < 0 || static_cast<size_t>(w) >= sizeof(path)) return false;
        if (!read_attr(path, outs[i], caps[i])) return false;
    }
    return strcmp(v, kVendor) == 0 && strcmp(p, kProduct) == 0 && strcmp(name, kName) == 0;
}

// Finds the C3 link interface under <root>/sys/class/net (usb* names only).
// Writes its name to out and returns true, or returns false.
inline bool find_iface(const char *root, char *out, size_t cap)
{
    char dir[200];
    int w = snprintf(dir, sizeof(dir), "%s/sys/class/net", root);
    if (w < 0 || static_cast<size_t>(w) >= sizeof(dir)) return false;
    DIR *d = opendir(dir);
    if (d == nullptr) return false;
    bool found = false;
    while (struct dirent *e = readdir(d)) {
        if (strncmp(e->d_name, "usb", 3) != 0) continue;
        if (strlen(e->d_name) >= cap) continue;
        if (is_c3_iface(root, e->d_name)) {
            strcpy(out, e->d_name);
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

} // namespace usb_link

#endif // LIBPATCH_COMMON_USB_LINK_H
