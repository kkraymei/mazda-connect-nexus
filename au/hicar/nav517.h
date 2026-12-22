/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef HICAR_NAV517_H
#define HICAR_NAV517_H
#include "dmsdp.h"
/* Single active HiCar session, same thread as dm_tick. */
void nav517_tick(dm_session *d, long long now);
void nav517_close(void);
#endif
