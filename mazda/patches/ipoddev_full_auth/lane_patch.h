// SPDX-License-Identifier: AGPL-3.0-or-later
//
// [AU] CarPlay lane guidance, stage 1: make the iPhone send lanes.
//
// ipoddev_full_auth's IdentificationInformation (0x1D01) declares a route
// guidance display component without lane guidance and does not list
// LaneGuidanceInformation (0x5204) among the messages it accepts, so the
// iPhone never sends lanes. lane_patch_identify() rewrites that one outbound
// link packet:
//   * MessagesReceivedFromDevice (param 7): append 0x5204
//   * every RouteGuidanceDisplayComponent (param 30): add
//       7 MaxLaneGuidanceDescriptionLength = 64
//       8 MaxLaneGuidanceStorageCapacity   = 8
// and recomputes the message length, the link length and both link
// checksums. Anything it does not fully understand is left untouched
// (returns 0), so the worst case is the stock behaviour.
//
// Pure functions, no I/O: host-tested in test/lane_patch_test.cpp.

#ifndef LIBPATCH_IPODDEV_FULL_AUTH_LANE_PATCH_H
#define LIBPATCH_IPODDEV_FULL_AUTH_LANE_PATCH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LANE_MSG_LANE_GUIDANCE_INFO 0x5204u

// Patch one complete outbound iAP2 link packet. Returns the new packet
// length written to out (cap must be >= len + 64), or 0 when the packet is
// not an IdentificationInformation, is malformed, or needs no change.
size_t lane_patch_identify(const uint8_t *packet, size_t len,
                           uint8_t *out, size_t cap);

// One-line text summary of a LaneGuidanceInformation control message
// (message points at the 0x40 0x40 header, length = whole message), e.g.
//   "index=3 lanes=4 [0:st=1 ang=0 hl=0] [1:st=2 ang=0,45 hl=1] ... desc_len=12"
// Returns the number of lanes decoded, or -1 if malformed.
int lane_decode(const uint8_t *message, size_t length, char *out,
                size_t out_size);

// ---- [AU] stage 2: lanes as directions, for the HUD ----------------------
// Direction bits (same values as blmjciaapa/hud/hud_lane.h OD_*).
enum {
    LANE_DIR_STRAIGHT = 1u << 0,
    LANE_DIR_SLIGHT_R = 1u << 1,
    LANE_DIR_RIGHT    = 1u << 2,
    LANE_DIR_SHARP_R  = 1u << 3,
    LANE_DIR_SLIGHT_L = 1u << 4,
    LANE_DIR_LEFT     = 1u << 5,
    LANE_DIR_SHARP_L  = 1u << 6,
};
#define LANE_MAX 8

// One LaneGuidanceInformation set (iAP2 0x5204), lanes left to right.
// Field meaning (from car captures, 2026-11-13; the "second lane from the
// right" on Wattle St was lane 2 of 4 with status 2):
//   top 1 = set index (0x5201 param 16 picks the set to show, 18 = show now)
//   top 2 = one lane: sub 0 position, 1 status (0 not good, 1 good,
//           2 preferred), 2 arrow angle (repeated), 3 highlighted angle
// Angles are signed degrees (0 straight, + right, - left).
typedef struct {
    int index;
    int count;
    uint8_t present[LANE_MAX];    // LANE_DIR_* of the lane's arrows
    uint8_t highlight[LANE_MAX];  // LANE_DIR_* to take (0 = none)
    uint8_t recommended[LANE_MAX];
} lane_set;

unsigned lane_dir_from_angle(int angle);

// Parse one 0x5204 control message. Returns lane count (0..8), -1 if malformed.
int lane_parse(const uint8_t *message, size_t length, lane_set *out);

// Text line for the HUD hand-off file (see hook.cpp lane_publish):
//   "cplanes v1 t=<epoch> state=<s> show=<0|1> idx=<k> n=<N> L=p/h/r,p/h/r,..."
// p, h = LANE_DIR_* bits of present / highlighted, r = 1 if recommended.
size_t lane_format(char *out, size_t out_size, long t, int state, int show,
                   const lane_set *set);

// [AU 0.3.11] Append the road the car is on now (0x5201 param 3, CurrentRoadName) to a
// lane_format line: " R=<road>" before the newline, always the last field (old readers
// ignore it). Control characters become spaces, the text is cut to LANE_ROAD_MAX bytes on
// a UTF-8 boundary, an empty road adds nothing. Returns the new line length.
#define LANE_ROAD_MAX 120
size_t lane_append_road(char *line, size_t line_size, const char *road);

#ifdef __cplusplus
}
#endif

#endif
