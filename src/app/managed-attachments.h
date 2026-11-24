/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include <libical-glib/libical-glib.h>
GtkWidget *cwc_managed_editor_open(GtkWindow *,const gchar *,const gchar *);
gboolean cwc_managed_editor_changed(GtkWidget *);
GtkWidget *cwc_managed_editor_open_for_kind(GtkWindow *,const gchar *,const gchar *,ICalComponentKind);
