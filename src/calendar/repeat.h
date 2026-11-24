/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
typedef enum { CWC_REPEAT_NONE, CWC_REPEAT_DAILY, CWC_REPEAT_WEEKLY, CWC_REPEAT_MONTHLY, CWC_REPEAT_YEARLY, CWC_REPEAT_CUSTOM } CwcRepeatFrequency;
typedef enum { CWC_REPEAT_MONTH_DATE, CWC_REPEAT_MONTH_WEEKDAY, CWC_REPEAT_MONTH_LAST_WEEKDAY, CWC_REPEAT_MONTH_LAST_DAY } CwcRepeatMonth;
typedef enum { CWC_REPEAT_FOREVER, CWC_REPEAT_COUNT, CWC_REPEAT_UNTIL } CwcRepeatEnd;
typedef struct {
  CwcRepeatFrequency frequency;
  gint interval, week_start, count;
  guint weekdays;
  CwcRepeatMonth monthly;
  CwcRepeatEnd end;
  gchar until[11];
} CwcRepeat;
void cwc_repeat_default(ICalComponent *, CwcRepeat *);
gboolean cwc_repeat_read(ICalComponent *, ICalTimezone *, CwcRepeat *);
ICalComponent *cwc_repeat_apply(ICalComponent *, ICalTimezone *, const CwcRepeat *, GError **);
gboolean cwc_repeat_set_rule(ICalComponent *, const gchar *, GError **);
