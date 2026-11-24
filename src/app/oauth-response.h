/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gio/gio.h>
/* Register an absent private-scheme handler without replacing user choices. */
gboolean cwc_oauth_response_ensure_scheme(const gchar *,const gchar *,GError **);
/* Standalone URI-handler mode forwards to the active EDS-compatible receiver;
 * it starts no application window or background calendar services. */
gint cwc_oauth_response_forward(const gchar *);
