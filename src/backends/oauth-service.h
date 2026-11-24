/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <libedataserver/libedataserver.h>
/* Preserve the EDS provider identity and customizations while limiting token
 * responses to the configured endpoint. The returned reference is owned. */
EOAuth2Service *cwc_oauth_service_ref(EOAuth2Service *);
/* A validated code grant supplies its own verifier and immutable client and
 * endpoint metadata. Provider-specific form fields and message hooks remain. */
EOAuth2Service *cwc_oauth_service_for_grant(EOAuth2Service *provider,const gchar *client_id,const gchar *client_secret,const gchar *token_uri,const gchar *redirect_uri,const gchar *verifier);
