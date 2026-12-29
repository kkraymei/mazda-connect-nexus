/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef CARLIFE_USB_H
#define CARLIFE_USB_H

typedef const char *(*carlife_usb_interrupt)(const void *context);
/* Returns NULL after claiming the interface, or a result describing the failure. */
const char *carlife_usb_open(const char *port, carlife_usb_interrupt interrupt, const void *context);
int carlife_usb_read(void *buffer, int size, unsigned timeout);
int carlife_usb_write(const void *buffer, int size, unsigned timeout);
void carlife_usb_close(void);

#endif
