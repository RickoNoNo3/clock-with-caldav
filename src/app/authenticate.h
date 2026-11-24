/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "backends/eds.h"
/* Sign-in is interactive; destroying the parent cancels the request. */
void cwc_authenticate_async(GtkWindow *, const gchar *, GCancellable *, GAsyncReadyCallback, gpointer);
gboolean cwc_authenticate_finish(GAsyncResult *, GError **);
/* Update an unregistered source's trust after explicit consent; persistence belongs to account creation. */
void cwc_trust_source_async(GtkWindow *,ESource *,const gchar *,GTlsCertificateFlags,const gchar *,GCancellable *,GAsyncReadyCallback,gpointer);
gboolean cwc_trust_source_finish(GAsyncResult *,GError **);
/* Authorize a registered OAuth source without activating its disabled backend. */
void cwc_authorize_async(GtkWindow *, const gchar *, GCancellable *, GAsyncReadyCallback, gpointer);
gboolean cwc_authorize_finish(GAsyncResult *, GError **);
