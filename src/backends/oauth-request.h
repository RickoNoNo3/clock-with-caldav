/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gio/gio.h>
typedef struct _CwcOAuthRequest CwcOAuthRequest;
typedef struct {
  const gchar *provider, *client_id, *authorization_uri, *token_uri, *redirect_uri, *source_identity;
  GHashTable *parameters;
} CwcOAuthRequestConfig;
typedef struct {
  gchar *provider, *client_id, *token_uri, *redirect_uri, *source_identity;
  gchar *code, *verifier;
} CwcOAuthGrant;
/* The caller binds source_identity to its selected source, credential owner and
 * connection settings, and checks provider-specific redirect ownership. */
CwcOAuthRequest *cwc_oauth_request_new(const CwcOAuthRequestConfig *,GError **);
void cwc_oauth_request_free(CwcOAuthRequest *);
const gchar *cwc_oauth_request_get_uri(CwcOAuthRequest *);
/* Match the configured callback endpoint byte-for-byte, before parsing fields. */
gboolean cwc_oauth_request_is_callback(CwcOAuthRequest *,const gchar *);
gboolean cwc_oauth_request_accept(CwcOAuthRequest *,const gchar *,const gchar *,GError **);
/* A validated response yields exactly one grant; concurrent calls serialize.
 * The caller submits that grant to its pinned token endpoint with redirects
 * disabled, and preserves the provider's shared credential identity. */
CwcOAuthGrant *cwc_oauth_request_take_grant(CwcOAuthRequest *,const gchar *,GError **);
void cwc_oauth_request_cancel(CwcOAuthRequest *);
void cwc_oauth_grant_free(CwcOAuthGrant *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcOAuthRequest,cwc_oauth_request_free)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcOAuthGrant,cwc_oauth_grant_free)
