/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
typedef enum { CWC_PLACE_MOVE, CWC_PLACE_DATE, CWC_PLACE_START, CWC_PLACE_END } CwcPlacement;
ICalComponent *cwc_event_place(const CwcEvent *, GDateTime *, CwcPlacement, GError **);
