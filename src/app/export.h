/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/snapshot.h"
GtkWidget *cwc_export_series_open(GtkWindow *, const gchar *, const gchar *);

GtkWidget *cwc_export_calendar_open(GtkWindow *, CwcSnapshot *);
