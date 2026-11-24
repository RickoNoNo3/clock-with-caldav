/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "backends/proxy.h"
GtkWidget *cwc_proxy_editor_new(const CwcProxySettings *);
void cwc_proxy_editor_read(GtkWidget *,CwcProxySettings *);
