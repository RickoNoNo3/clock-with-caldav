/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/snapshot.h"
#define CWC_TYPE_AGENDA (cwc_agenda_get_type())
G_DECLARE_FINAL_TYPE(CwcAgenda, cwc_agenda, CWC, AGENDA, GtkBox)
GtkWidget *cwc_agenda_new(const gchar *);
GtkWidget *cwc_agenda_calendar(CwcAgenda *);
void cwc_agenda_set_timezone(CwcAgenda *, const gchar *);
void cwc_launch_calendar(const gchar *, const gchar *, const gchar *, const gchar *, GtkWindow *);
void cwc_agenda_set_max_height(CwcAgenda *, gint);
/* Month uses the GtkCalendar range 0–11. */
void cwc_agenda_select_date(CwcAgenda *, guint year, guint month, guint day);

void cwc_agenda_language_changed(CwcAgenda *);
