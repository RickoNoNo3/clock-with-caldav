/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <libxfce4panel/libxfce4panel.h>
GtkBuilder *panel_utils_builder_new(XfcePanelPlugin *, const gchar *, GObject **);
void cwc_panel_popup_window(XfcePanelPlugin *,GtkWindow *);
