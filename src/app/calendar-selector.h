/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/snapshot.h"
#define CWC_TYPE_CALENDAR_SELECTOR (cwc_calendar_selector_get_type())
G_DECLARE_FINAL_TYPE(CwcCalendarSelector,cwc_calendar_selector,CWC,CALENDAR_SELECTOR,GtkMenuButton)
GtkWidget *cwc_calendar_selector_new(void);
void cwc_calendar_selector_set_snapshot(CwcCalendarSelector *,const CwcSnapshot *);

void cwc_calendar_selector_language_changed(CwcCalendarSelector *);
