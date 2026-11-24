/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "app/editor.h"
GtkWidget *cwc_import_open(GtkWindow *, CwcSnapshot *, GCallback, gpointer);
GtkWidget *cwc_import_review_open(GtkWindow *, CwcSnapshot *, const CwcPending *, GCallback, gpointer);
