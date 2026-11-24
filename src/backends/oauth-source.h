/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
/* Serialize refreshes by the provider's shared credential identity, including
 * separate application processes, before asking EDS to read or renew a token. */
gboolean cwc_oauth_access_token_sync(ESourceRegistry *,ESource *,gchar **,gint *,GCancellable *,GError **);
/* Registered OAuth sources use the serialized token provider in DAV sessions.
 * Other authentication methods retain the original source. */
ESource *cwc_oauth_source_ref(ESourceRegistry *,ESource *,GError **);
gboolean cwc_oauth_source_is_managed(ESource *);
/* A NULL URL checks the source's current DAV URI. Password authentication
 * follows its own transport policy; registered OAuth providers and external OAuth2 sources require TLS. */
gboolean cwc_oauth_source_check_uri(ESourceRegistry *,ESource *,const gchar *,GError **);
/* Exchange a validated code while holding the same credential lock as refresh. */
gboolean cwc_oauth_receive_token_sync(ESourceRegistry *,ESource *,EOAuth2Service *,const gchar *,GCancellable *,GError **);
/* EDS selects the credential owner; the snapshot combines that owner's
 * identity with the selected connection's effective proxy and TLS trust. */
ESource *cwc_oauth_credentials_ref(ESourceRegistry *,ESource *);
ESource *cwc_oauth_credentials_snapshot(ESourceRegistry *,ESource *,GError **);
