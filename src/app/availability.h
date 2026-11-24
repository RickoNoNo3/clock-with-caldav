/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
GtkWidget *cwc_availability_open(GtkWindow *,const gchar *,const gchar *);
/* Starts a non-destructive check; an edited draft retains its original baseline. */
void cwc_availability_check(GtkWidget *);
