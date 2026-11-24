/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/event.h"
GtkWidget *cwc_free_busy_open(GtkWindow *,const gchar *,ICalComponent *);
typedef gboolean (*CwcFreeBusySelected)(GtkWidget *,ICalComponent *,gint64,gint64,GtkWidget *,GError **);
GtkWidget *cwc_free_busy_open_select(GtkWindow *,const gchar *,ICalComponent *,CwcFreeBusySelected);
