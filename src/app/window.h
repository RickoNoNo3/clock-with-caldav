/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "app/editor.h"
#define CWC_TYPE_WINDOW (cwc_window_get_type())
G_DECLARE_FINAL_TYPE(CwcWindow, cwc_window, CWC, WINDOW, GtkApplicationWindow)
GtkWidget *cwc_window_new(GtkApplication *);
void cwc_window_set_date(CwcWindow *, const gchar *);
void cwc_window_set_view(CwcWindow *, guint);
void cwc_window_reload(CwcWindow *);
void cwc_window_open_event(CwcWindow *, const gchar *, const gchar *, const gchar *);
void cwc_window_open_pending(CwcWindow *, const gchar *);
void cwc_window_create_event(CwcWindow *, GDateTime *);

void cwc_window_language_changed(CwcWindow *);
