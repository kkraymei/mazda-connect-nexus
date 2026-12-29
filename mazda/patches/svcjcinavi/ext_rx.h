// SPDX-License-Identifier: AGPL-3.0-or-later
//
// External (C3 / cluster) speed limit for the svcjcinavi merge shim.
// See common/ext_speed.h for the protocol and ext_rx.cpp for the thread.
//
// The merge hooks run on svcjcinavi's sender thread; the UDP receiver runs
// on its own thread. Everything shared lives behind ext_rx's mutex, so the
// hooks only call the functions below.

#ifndef LIBPATCH_SVCJCINAVI_EXT_RX_H
#define LIBPATCH_SVCJCINAVI_EXT_RX_H

#include <stdint.h>

#include "../common/oem/vbs_navi_hud.h"

namespace ext_rx {

// Start the receiver once (external_speed = true in libpatch.conf, already
// loaded). Safe to call from several places; only the first call acts.
void start();

// Sender thread: the stock navigation's own HUD limit, from an OEM frame.
// Also republishes the effective limit for the CarPlay shim.
void note_oem(uint16_t limit, uint8_t unit);

// Republish the effective limit (start-up announcement for CarPlay).
void publish();

// The limit to put on a frame: the C3 value while it is fresh and > 0,
// otherwise the stock one passed in.
void effective(uint16_t *limit, uint8_t *unit);

// Sender thread, around each forwarded frame pair: the maneuver frame is
// about to go out / its street strip went out. The pair is what a resend
// repeats. dropped() = the pair was swallowed (CarPlay owns the HUD).
void sending_disp(const VbsNaviHudDisplay &d);
void sent_msg2(const char *street, uint8_t sync);
void dropped();

} // namespace ext_rx

#endif // LIBPATCH_SVCJCINAVI_EXT_RX_H
