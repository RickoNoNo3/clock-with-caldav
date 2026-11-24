/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
GtkWidget *cwc_record_review_open(GtkWindow *,const gchar *,guint64);
gboolean cwc_record_review_changed(GtkWidget *);
