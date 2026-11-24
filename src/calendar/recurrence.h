/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
gboolean cwc_recurrence_expand(ECalClient *, const GPtrArray *, gint64, gint64, GPtrArray *, GCancellable *, GError **);
ICalComponent *cwc_recurrence_find(ECalClient *, const GPtrArray *, ICalComponent *, GCancellable *, GError **);

/* Embedded definitions take precedence; a NULL client uses UTC as the default. */
gboolean cwc_recurrence_expand_with_zones(ECalClient *,GHashTable *,const GPtrArray *,gint64,gint64,GPtrArray *,GCancellable *,GError **);

/* Calendar days precede elapsed hours, minutes and seconds across DST. */
gboolean cwc_recurrence_duration_end(gint64,ICalTimezone *,ICalDuration *,gint64 *);

typedef struct {gint64 start,end;} CwcRecurrencePeriod;
/* A bounded numeric projection avoids copying metadata for every occurrence. */
gboolean cwc_recurrence_periods_with_zones(GHashTable *,const GPtrArray *,gint64,gint64,GArray *,GCancellable *,GError **);

/* Move an inherited future boundary before replacing/deleting its first slot. */
gboolean cwc_recurrence_preserve_range(ECalClient *,GPtrArray *,ICalComponent *,GCancellable *,GError **);
