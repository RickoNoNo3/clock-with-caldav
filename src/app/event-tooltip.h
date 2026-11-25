/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/snapshot.h"
void cwc_event_tooltip_attach(GtkWidget *, const CwcEvent *, const CwcCalendar *, GTimeZone *);
GtkWidget *cwc_event_tooltip_create(const CwcEvent *, const CwcCalendar *, GTimeZone *);
void cwc_event_tooltip_watch(GtkWidget *);
