/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
#define CWC_TYPE_CALENDAR_WATCH (cwc_calendar_watch_get_type())
G_DECLARE_FINAL_TYPE(CwcCalendarWatch,cwc_calendar_watch,CWC,CALENDAR_WATCH,GObject)
/* Call on the main context. Widgets share one subscription per source in this process. */
CwcCalendarWatch *cwc_calendar_watch_new(void);
CwcCalendarWatch *cwc_calendar_watch_new_for_kind(ICalComponentKind);
gboolean cwc_calendar_watch_ready(CwcCalendarWatch *,const gchar *);
/* invalidated is immediate; changed coalesces notifications for UI refresh. */
