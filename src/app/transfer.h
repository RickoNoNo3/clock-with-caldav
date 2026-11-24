/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "app/editor.h"
GtkWidget *cwc_transfer_open(GtkWindow *,CwcSnapshot *,const gchar *,const gchar *,gboolean,GCallback,gpointer);
GtkWidget *cwc_transfer_review_open(GtkWindow *,CwcSnapshot *,const CwcPending *,GCallback,gpointer);
