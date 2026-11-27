/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
typedef enum { CWC_ALARM_START, CWC_ALARM_END, CWC_ALARM_ABSOLUTE } CwcAlarmAnchor;
typedef struct {
  CwcAlarmAnchor anchor;
  gint offset, repeat, interval;
  gchar *absolute, *description;
} CwcAlarm;
void cwc_alarm_free(CwcAlarm *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcAlarm, cwc_alarm_free)
CwcAlarm *cwc_alarm_read(ICalComponent *, GError **);
ICalComponent *cwc_alarm_write(ICalComponent *, const CwcAlarm *, GError **);
ICalComponent *cwc_alarm_default(gboolean all_day, guint timed_minutes, guint all_day_minutes);
