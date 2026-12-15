/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/snapshot.h"
#include "backends/outbox.h"
GtkWidget *cwc_editor_open(GtkWindow *, CwcSnapshot *, CwcEvent *, GDateTime *, GCallback, gpointer);
GtkWidget *cwc_editor_duplicate(GtkWindow *, CwcSnapshot *, CwcEvent *, ICalComponent *, GCallback, gpointer);
gboolean cwc_editor_propose_times(GtkWidget *, ICalComponent *, GError **);
void cwc_editor_propose_scoped_times(GtkWidget *, ICalComponent *, guint);
GtkWidget *cwc_editor_recover(GtkWindow *, CwcSnapshot *, const CwcPending *, GCallback, gpointer);
GtkWidget *cwc_editor_open_pending(GtkWindow *, CwcSnapshot *, const gchar *, GCallback, gpointer);
