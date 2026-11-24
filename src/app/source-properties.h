/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "backends/source-settings.h"
GtkWidget *cwc_source_properties_open(GtkWindow *, ESource *, CwcSourceSettings *, GCallback, gpointer);
