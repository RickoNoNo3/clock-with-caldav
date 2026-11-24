/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "app/editor.h"
#define CWC_TYPE_SEARCH_WINDOW (cwc_search_window_get_type())
G_DECLARE_FINAL_TYPE(CwcSearchWindow, cwc_search_window, CWC, SEARCH_WINDOW, GtkWindow)
GtkWidget *cwc_search_window_new(GtkWindow *parent, GDateTime *date, const gchar *query);
void cwc_search_window_refresh(CwcSearchWindow *, const gchar *query);
