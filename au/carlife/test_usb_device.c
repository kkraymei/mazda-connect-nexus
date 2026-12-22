/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Test-only USB device. Exercises the release binary's libusb backend under QEMU. */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <libusb.h>
#include <linux/input.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct libusb_context { int unused; };
struct libusb_device { int address, accessory; };
struct libusb_device_handle { libusb_device *device; };

static struct libusb_context context;
static struct libusb_device handset = {8, 0}, neighbor = {9, 1}, accessory = {10, 1};
static libusb_device *devices[] = {&neighbor, &handset, NULL};
static libusb_device_handle handle;
static int aoa_step, opened, claimed, released, writes, remaining, read_timeout;
static int input_fd = -1, input_grabbed, input_closed, final_reads;
static int home_pipe = -1, home_step;

static int scenario(const char *name)
{
    const char *selected = getenv("CARLIFE_TEST_USB");
    return selected && !strcmp(selected, name);
}

FILE *fopen(const char *path, const char *mode)
{
    static FILE *(*original)(const char *, const char *);
    static char bus[] = "1\n", initial[] = "8\n", next[] = "10\n";
    if (!strcmp(path, "/sys/bus/usb/devices/1-1.2/busnum")) return fmemopen(bus, 2, "r");
    if (!strcmp(path, "/sys/bus/usb/devices/1-1.2/devnum")) {
        char *addr = scenario("already") ? next :
                     aoa_step == 8 && !scenario("wait-reenum") ? next : initial;
        return fmemopen(addr, strlen(addr), "r");
    }
    if (!original) original = dlsym(RTLD_NEXT, "fopen");
    assert(original);
    return original(path, mode);
}

int open(const char *path, int flags, ...)
{
    static int (*original)(const char *, int, ...);
    if ((scenario("keys") || scenario("home") || scenario("back-short") || scenario("back-long")) &&
        !strcmp(path, "/dev/input/filtered-keyboard0")) {
        static const struct input_event events[] = {
            {.type = EV_KEY, .code = KEY_HOME, .value = 1},
            {.type = EV_KEY, .code = KEY_HOME, .value = 0},
            {.type = EV_KEY, .code = KEY_E, .value = 1},
            {.type = EV_KEY, .code = KEY_R, .value = 1},
            {.type = EV_KEY, .code = KEY_M, .value = 1},
            {.type = EV_KEY, .code = KEY_ENTER, .value = 1},
            {.type = EV_KEY, .code = KEY_ENTER, .value = 0},
            {.type = EV_KEY, .code = KEY_E, .value = 2},
            {.type = EV_KEY, .code = KEY_G, .value = 1},
            {.type = EV_KEY, .code = KEY_Z, .value = 1},
            {.type = EV_KEY, .code = KEY_X, .value = 1}
        };
        static const struct input_event back[] = {
            {.type = EV_KEY, .code = KEY_BACKSPACE, .value = 1},
            {.type = EV_KEY, .code = KEY_BACKSPACE, .value = 0}
        };
        const struct input_event *input = scenario("keys") ? events : back;
        size_t count = scenario("keys") ? sizeof events : scenario("back-short") ? sizeof back : sizeof back[0];
        int fd[2];
        assert(pipe2(fd, O_NONBLOCK | O_CLOEXEC) == 0);
        if (scenario("home")) {
            home_pipe = fd[1];
            input = events;
            count = sizeof events[0];
        }
        assert(write(fd[1], input, count) == (ssize_t)count);
        /* Keep the write end open until the probe exits, like a live evdev. */
        input_fd = fd[0];
        return fd[0];
    }
    if (!original) original = dlsym(RTLD_NEXT, "open");
    assert(original);
    if (flags & O_CREAT) {
        va_list args;
        va_start(args, flags);
        int mode = va_arg(args, int);
        va_end(args);
        return original(path, flags, mode);
    }
    return original(path, flags);
}

int ioctl(int fd, unsigned long request, ...)
{
    static int (*original)(int, unsigned long, ...);
    va_list args;
    va_start(args, request);
    if (request == EVIOCGRAB && fd == input_fd) {
        int grabbed = va_arg(args, int);
        va_end(args);
        assert(grabbed != input_grabbed);
        input_grabbed = grabbed;
        return 0;
    }
    void *arg = va_arg(args, void *);
    va_end(args);
    if (!original) original = dlsym(RTLD_NEXT, "ioctl");
    assert(original);
    return original(fd, request, arg);
}

int close(int fd)
{
    static int (*original)(int);
    if (fd == input_fd) input_closed = 1;
    if (!original) original = dlsym(RTLD_NEXT, "close");
    assert(original);
    return original(fd);
}

__attribute__((destructor)) static void report_input(void)
{
    if (input_fd >= 0)
        fprintf(stderr, "MOCK input: grab=%d close=%d\n", input_grabbed, input_closed);
}

int libusb_init(libusb_context **out)
{
    *out = &context;
    return 0;
}

void libusb_exit(libusb_context *ctx)
{
    assert(ctx == &context && !opened && claimed == released);
    fprintf(stderr, "MOCK USB close: claims=%d releases=%d writes=%d\n", claimed, released, writes);
}

ssize_t libusb_get_device_list(libusb_context *ctx, libusb_device ***list)
{
    assert(ctx == &context);
    if (scenario("already")) devices[1] = &accessory;   /* 0.9: still in accessory mode from before */
    *list = devices;
    return 2;
}

void libusb_free_device_list(libusb_device **list, int unref)
{
    assert(list == devices && unref == 1);
}

libusb_device *libusb_ref_device(libusb_device *dev) { return dev; }
void libusb_unref_device(libusb_device *dev) { assert(dev); }
uint8_t libusb_get_bus_number(libusb_device *dev) { assert(dev); return 1; }
uint8_t libusb_get_device_address(libusb_device *dev) { return dev->address; }

int libusb_get_device_descriptor(libusb_device *dev, struct libusb_device_descriptor *desc)
{
    memset(desc, 0, sizeof *desc);
    desc->idVendor = dev->accessory ? 0x18d1 : 0x1234;
    desc->idProduct = dev->accessory ? 0x2d01 : 0x5678;
    return 0;
}

int libusb_open(libusb_device *dev, libusb_device_handle **out)
{
    assert(dev != &neighbor && !opened);
    handle.device = dev;
    *out = &handle;
    opened = 1;
    return 0;
}

void libusb_close(libusb_device_handle *h)
{
    assert(h == &handle && opened);
    opened = 0;
}

int libusb_control_transfer(libusb_device_handle *h, uint8_t type, uint8_t request,
                            uint16_t value, uint16_t index, unsigned char *data,
                            uint16_t len, unsigned timeout)
{
    static const char *const expected[] = {
        "Baidu", "CarLife", "Baidu CarLife", "1.0.0", "http://carlife.baidu.com/", "CPHUD-CarLife"
    };
    assert(h == &handle && h->device == &handset && !value && timeout == 1000);
    switch (request) {
    case 51:
        assert(aoa_step++ == 0 && type == 0xc0 && !index && len == 2);
        if (scenario("no-aoa")) return LIBUSB_ERROR_PIPE;
        data[0] = 2;
        data[1] = 0;
        return 2;
    case 52:
        assert(aoa_step++ == index + 1 && type == 0x40 && index < 6);
        assert(len == strlen(expected[index]) + 1 && !memcmp(data, expected[index], len));
        return len;
    case 53:
        assert(aoa_step++ == 7 && type == 0x40 && !len && !index);
        devices[1] = &accessory;
        return 0;
    default:
        abort();
    }
}

int libusb_get_active_config_descriptor(libusb_device *dev, struct libusb_config_descriptor **result)
{
    static const struct libusb_endpoint_descriptor endpoints[] = {
        {.bEndpointAddress = 0x83, .bmAttributes = LIBUSB_TRANSFER_TYPE_INTERRUPT},
        {.bEndpointAddress = 0x84, .bmAttributes = LIBUSB_TRANSFER_TYPE_BULK},
        {.bEndpointAddress = 0x05, .bmAttributes = LIBUSB_TRANSFER_TYPE_BULK}
    };
    static const struct libusb_interface_descriptor alternate = {
        .bInterfaceClass = LIBUSB_CLASS_VENDOR_SPEC, .bNumEndpoints = 3, .endpoint = endpoints
    };
    static const struct libusb_interface interface = {.altsetting = &alternate, .num_altsetting = 1};
    static struct libusb_config_descriptor config = {.interface = &interface, .bNumInterfaces = 1};
    assert(dev == &accessory);
    *result = &config;
    return 0;
}

void libusb_free_config_descriptor(struct libusb_config_descriptor *config) { assert(config); }

int libusb_claim_interface(libusb_device_handle *h, int interface)
{
    assert(h == &handle && h->device == &accessory && !interface);
    if (scenario("busy")) return LIBUSB_ERROR_BUSY;
    claimed++;
    return 0;
}

int libusb_release_interface(libusb_device_handle *h, int interface)
{
    assert(h == &handle && !interface && claimed == 1);
    released++;
    return 0;
}

int libusb_bulk_transfer(libusb_device_handle *h, unsigned char endpoint, unsigned char *data,
                         int length, int *count, unsigned timeout)
{
    assert(h == &handle && h->device == &accessory && claimed == 1 && !released);
    if (endpoint == 0x84) {
        assert(timeout == 100 || timeout == 5);
        if (home_pipe >= 0 && !home_step++) {
            static const struct input_event events[] = {
                {.type = EV_KEY, .code = KEY_HOME, .value = 2},
                {.type = EV_KEY, .code = KEY_HOME, .value = 0},
                {.type = EV_KEY, .code = KEY_E, .value = 1}
            };
            assert(input_grabbed);
            usleep(1100000);
            assert(write(home_pipe, events, sizeof events) == sizeof events);
            *count = 0;
            return LIBUSB_ERROR_TIMEOUT;
        }
        int max_bytes = read_timeout ? 137 : 5;
        *count = read(STDIN_FILENO, data, length < max_bytes ? length : max_bytes);
        if (*count <= 0) {
            *count = 0;
            if (((scenario("keys") || scenario("back-short")) && writes < 18 && final_reads++ < 20) ||
                scenario("back-long")) {
                usleep(20000);
                return LIBUSB_ERROR_TIMEOUT;
            }
            return LIBUSB_ERROR_NO_DEVICE;
        }
        return read_timeout++ == 0 ? LIBUSB_ERROR_TIMEOUT : 0;
    }
    assert(endpoint == 0x05 && timeout && length > 0);
    if (scenario("partial")) {
        assert(++writes == 1);
        *count = length - 1;
        return LIBUSB_ERROR_TIMEOUT;
    }
    if (writes++ % 2 == 0) {
        assert(length == 8 && !remaining);
        remaining = (data[4] << 24) | (data[5] << 16) | (data[6] << 8) | data[7];
    } else {
        assert(length == remaining);
        remaining = 0;
    }
    *count = write(STDOUT_FILENO, data, length);
    assert(*count == length);
    return 0;
}
