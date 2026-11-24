/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "backends/outbox.h"
GtkWidget *cwc_records_open(GtkWindow *);
GtkWidget *cwc_records_open_pending(GtkWindow *,const CwcPending *);
