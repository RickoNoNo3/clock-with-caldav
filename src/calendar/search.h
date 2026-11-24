/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
gboolean cwc_event_matches(const CwcEvent *, const gchar *query);
/* Inclusive civil dates become an exclusive UTC interval in the display zone. */
gboolean cwc_search_date(const gchar *, GDate *);
gboolean cwc_search_bounds(const gchar *, const gchar *, GTimeZone *, gint64 *, gint64 *);
