/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "backends/eds.h"
GtkWidget *cwc_collections_open(GtkWindow *, ESource *, GCallback, gpointer);
