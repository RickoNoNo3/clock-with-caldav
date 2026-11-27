/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
void cwc_date_time_picker_attach(GtkWidget *entry, const gchar *caption);
void cwc_date_time_picker_set_date_only(GtkWidget *entry, gboolean date_only);
void cwc_date_time_picker_set_writable(GtkWidget *entry, gboolean writable);
