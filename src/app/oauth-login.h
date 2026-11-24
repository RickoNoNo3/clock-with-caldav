/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "backends/eds.h"
/* The native dialog launches the system browser and accepts complete callback
 * URIs through EDS's response handler or explicit paste. */
void cwc_oauth_login_async(GtkWindow *,ESourceRegistry *,ESource *,GCancellable *,GAsyncReadyCallback,gpointer);
gboolean cwc_oauth_login_finish(GAsyncResult *,GError **);
