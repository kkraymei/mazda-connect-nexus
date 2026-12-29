/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Android Open Accessory host for one explicitly selected Linux USB port. */
#include "usb.h"
#include <libusb.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static libusb_context *usb;
static libusb_device_handle *phone;
static unsigned char ep_in, ep_out;
static int claimed;

static int sysfs_number(const char *port, const char *attribute)
{
    char path[128];
    int value = -1;
    snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/%s", port, attribute);
    FILE *file = fopen(path, "r");
    if (file) {
        if (fscanf(file, "%d", &value) != 1) value = -1;
        fclose(file);
    }
    return value;
}

static libusb_device *port_device(const char *port)
{
    int bus = sysfs_number(port, "busnum");
    int addr = sysfs_number(port, "devnum");
    libusb_device **devices;
    libusb_device *result = NULL;
    if (bus < 1 || addr < 1 || libusb_get_device_list(usb, &devices) < 0) return NULL;
    for (size_t i = 0; devices[i]; i++) {
        if (libusb_get_bus_number(devices[i]) == bus &&
            libusb_get_device_address(devices[i]) == addr) {
            result = libusb_ref_device(devices[i]);
            break;
        }
    }
    libusb_free_device_list(devices, 1);
    return result;
}

static int accessory(const struct libusb_device_descriptor *desc)
{
    return desc->idVendor == 0x18d1 &&
           (desc->idProduct == 0x2d00 || desc->idProduct == 0x2d01);
}

static const char *start_accessory(libusb_device_handle *handle, carlife_usb_interrupt interrupt,
                                   const void *context)
{
    static const char *const identity[] = {
        "Baidu", "CarLife", "Baidu CarLife", "1.0.0", "http://carlife.baidu.com/",
        "CPHUD-CarLife"
    };
    unsigned char protocol[2];
    int rc = libusb_control_transfer(handle, 0xc0, 51, 0, 0, protocol, sizeof protocol, 1000);
    if (rc != sizeof protocol || !(protocol[0] || protocol[1])) {
        fprintf(stderr, "USB AOA_PROTOCOL_UNAVAILABLE (%d)\n", rc);
        return "USB_AOA_UNAVAILABLE";
    }
    for (size_t i = 0; i < sizeof identity / sizeof identity[0]; i++) {
        const char *stopped = interrupt(context);
        if (stopped) return stopped;
        size_t size = strlen(identity[i]) + 1;
        rc = libusb_control_transfer(handle, 0x40, 52, 0, i,
                                     (unsigned char *)identity[i], size, 1000);
        if (rc != (int)size) {
            fprintf(stderr, "USB AOA_IDENTITY_FAILED index=%zu (%d)\n", i, rc);
            return "USB_AOA_IDENTITY_FAILED";
        }
    }
    const char *stopped = interrupt(context);
    if (stopped) return stopped;
    rc = libusb_control_transfer(handle, 0x40, 53, 0, 0, NULL, 0, 1000);
    if (rc != 0) {
        fprintf(stderr, "USB AOA_START_FAILED (%d)\n", rc);
        return "USB_AOA_START_FAILED";
    }
    fprintf(stderr, "USB AOA_START_SENT\n");
    return NULL;
}

static int claim_accessory(libusb_device *device)
{
    struct libusb_config_descriptor *config;
    int rc = libusb_get_active_config_descriptor(device, &config);
    if (rc < 0) return rc;
    for (int i = 0; i < config->bNumInterfaces; i++) {
        const struct libusb_interface *interface = &config->interface[i];
        for (int j = 0; j < interface->num_altsetting; j++) {
            const struct libusb_interface_descriptor *alt = &interface->altsetting[j];
            if (alt->bInterfaceNumber != 0 || alt->bAlternateSetting != 0 ||
                alt->bInterfaceClass != LIBUSB_CLASS_VENDOR_SPEC) continue;
            for (int k = 0; k < alt->bNumEndpoints; k++) {
                const struct libusb_endpoint_descriptor *ep = &alt->endpoint[k];
                if ((ep->bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) != LIBUSB_TRANSFER_TYPE_BULK)
                    continue;
                if (ep->bEndpointAddress & LIBUSB_ENDPOINT_IN) ep_in = ep->bEndpointAddress;
                else ep_out = ep->bEndpointAddress;
            }
        }
    }
    libusb_free_config_descriptor(config);
    if (!ep_in || !ep_out) return LIBUSB_ERROR_NOT_FOUND;
    rc = libusb_open(device, &phone);
    if (rc < 0) return rc;
    /* Keep the original driver and other projection services attached. */
    rc = libusb_claim_interface(phone, 0);
    if (rc == 0) claimed = 1;
    return rc;
}

const char *carlife_usb_open(const char *port, carlife_usb_interrupt interrupt, const void *context)
{
    unsigned bus, first_port;
    int suffix;
    if (strlen(port) > 32 || strspn(port, "0123456789.-") != strlen(port) ||
        sscanf(port, "%u-%u%n", &bus, &first_port, &suffix) != 2 ||
        !bus || !first_port || (port[suffix] && port[suffix] != '.')) {
        fprintf(stderr, "USB expected sysfs port such as 1-1.2\n");
        return "USB_BAD_PORT";
    }
    int rc = libusb_init(&usb);
    if (rc < 0) {
        fprintf(stderr, "USB libusb initialization failed (%d)\n", rc);
        return "USB_INIT_FAILED";
    }
    libusb_device *device = port_device(port);
    struct libusb_device_descriptor desc;
    if (!device || libusb_get_device_descriptor(device, &desc) < 0) {
        if (device) libusb_unref_device(device);
        fprintf(stderr, "USB NO_PHONE at %s\n", port);
        return "USB_NO_PHONE";
    }
    if (accessory(&desc)) {   /* 0.9 resident: still in accessory mode from a session before: take it as it is */
        rc = claim_accessory(device);
        libusb_unref_device(device);
        fprintf(stderr, "USB already in accessory mode: %s (%d)\n", rc ? "CLAIM_FAILED" : "ACCESSORY_READY", rc);
        return rc == 0 ? NULL : rc == LIBUSB_ERROR_BUSY ? "USB_CLAIM_BUSY" : "USB_CLAIM_FAILED";
    }
    if (desc.bDeviceClass == LIBUSB_CLASS_HUB) {
        fprintf(stderr, "USB select an Android phone in normal mode at %s\n", port);
        libusb_unref_device(device);
        return "USB_WRONG_MODE";
    }
    int old_address = libusb_get_device_address(device);
    rc = libusb_open(device, &phone);
    libusb_unref_device(device);
    if (rc < 0) {
        fprintf(stderr, "USB OPEN_FAILED (%d)\n", rc);
        return "USB_OPEN_FAILED";
    }
    const char *failure = interrupt(context);
    if (!failure) failure = start_accessory(phone, interrupt, context);
    libusb_close(phone);
    phone = NULL;
    if (failure) return failure;

    for (int attempt = 0; attempt < 75; attempt++) {
        usleep(200000);
        failure = interrupt(context);
        if (failure) return failure;
        device = port_device(port);
        if (!device) continue;
        if (libusb_get_device_address(device) != old_address &&
            libusb_get_device_descriptor(device, &desc) == 0 && accessory(&desc)) {
            rc = claim_accessory(device);
            libusb_unref_device(device);
            fprintf(stderr, "USB %s (%d)\n", rc ? "CLAIM_FAILED" : "ACCESSORY_READY", rc);
            return rc == 0 ? NULL : rc == LIBUSB_ERROR_BUSY ? "USB_CLAIM_BUSY" : "USB_CLAIM_FAILED";
        }
        libusb_unref_device(device);
    }
    fprintf(stderr, "USB AOA_REENUM_TIMEOUT at %s\n", port);
    return "USB_AOA_REENUM_TIMEOUT";
}

int carlife_usb_read(void *buffer, int size, unsigned timeout)
{
    int received = 0;
    int rc = libusb_bulk_transfer(phone, ep_in, buffer, size, &received, timeout);
    if (rc == 0 || rc == LIBUSB_ERROR_TIMEOUT) return received;
    fprintf(stderr, "USB READ_ENDED (%d)\n", rc);
    return -1;
}

int carlife_usb_write(const void *buffer, int size, unsigned timeout)
{
    int sent = 0;
    int rc = libusb_bulk_transfer(phone, ep_out, (void *)buffer, size, &sent, timeout);
    if (rc == 0 && sent == size) return 0;
    fprintf(stderr, "USB WRITE_FAILED (%d, %d/%d bytes)\n", rc, sent, size);
    return -1;
}

void carlife_usb_close(void)
{
    if (claimed) libusb_release_interface(phone, 0);
    if (phone) libusb_close(phone);
    if (usb) libusb_exit(usb);
}
