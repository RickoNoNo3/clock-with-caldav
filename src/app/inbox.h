/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/snapshot.h"
#include <gtk/gtk.h>
GtkWidget *cwc_inbox_open(GtkWindow *,const CwcSnapshot *,GCallback,gpointer);
