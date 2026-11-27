/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
/* NULL without an error means the reminder no longer occurs at this time. */
EReminderData *cwc_reminder_current(ECalClient *,const EReminderData *,ICalTimezone *,GCancellable *,GError **);
/* DATE-based, same-day reminders use a civil clock time in the display zone. */
gboolean cwc_reminder_local_time(const EReminderData *,ICalTimezone *,gint64 *);
GPtrArray *cwc_reminder_local_candidates(ESourceRegistry *,ICalTimezone *,gint64,GCancellable *);
