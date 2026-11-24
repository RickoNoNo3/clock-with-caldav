/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/oauth-source.h"
#include "backends/oauth-request.h"
typedef struct _CwcOAuthAuthorization CwcOAuthAuthorization;
CwcOAuthAuthorization *cwc_oauth_authorization_new(ESourceRegistry *,ESource *,GError **);
void cwc_oauth_authorization_free(CwcOAuthAuthorization *);
const gchar *cwc_oauth_authorization_get_uri(CwcOAuthAuthorization *);
gboolean cwc_oauth_authorization_is_callback(CwcOAuthAuthorization *,const gchar *);
gboolean cwc_oauth_authorization_accept(CwcOAuthAuthorization *,const gchar *,GError **);
gboolean cwc_oauth_authorization_exchange_sync(CwcOAuthAuthorization *,GCancellable *,GError **);
void cwc_oauth_authorization_cancel(CwcOAuthAuthorization *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcOAuthAuthorization,cwc_oauth_authorization_free)
