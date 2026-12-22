// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Head-unit side of the wired C3 link (common/usb_link.h): loads cdc_ncm,
// gives the C3's USB network interface 192.168.55.1/24 and lets UDP 46100
// from 192.168.55.0/24 on usb* through the stock firewall. Runs on the
// external speed receiver thread (ext_rx.cpp), so only with
// external_speed = true.

#ifndef LIBPATCH_SVCJCINAVI_LINK_SETUP_H
#define LIBPATCH_SVCJCINAVI_LINK_SETUP_H

#include <stdint.h>

namespace link_setup {

// Receiver thread, called often; acts at most every 2 s.
void tick(int64_t now_ms);

// Interface index of the C3 link (0 = not present). Receiver thread only.
int ifindex();

} // namespace link_setup

#endif // LIBPATCH_SVCJCINAVI_LINK_SETUP_H
