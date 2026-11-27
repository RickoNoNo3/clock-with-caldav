/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#define CWC_TYPE_DATE_CALENDAR (cwc_date_calendar_get_type())
G_DECLARE_FINAL_TYPE(CwcDateCalendar,cwc_date_calendar,CWC,DATE_CALENDAR,GtkBox)
GtkWidget *cwc_date_calendar_new(void);
void cwc_date_calendar_get_date(CwcDateCalendar *,guint *,guint *,guint *);
gboolean cwc_date_calendar_select_month(CwcDateCalendar *,guint month,guint year);
void cwc_date_calendar_select_day(CwcDateCalendar *,guint day);
void cwc_date_calendar_mark_day(CwcDateCalendar *,guint day);
void cwc_date_calendar_clear_marks(CwcDateCalendar *);
gboolean cwc_date_calendar_get_day_is_marked(CwcDateCalendar *,guint day);
void cwc_date_calendar_set_display_options(CwcDateCalendar *,GtkCalendarDisplayOptions);
GtkCalendarDisplayOptions cwc_date_calendar_get_display_options(CwcDateCalendar *);
void cwc_date_calendar_refresh(CwcDateCalendar *);
