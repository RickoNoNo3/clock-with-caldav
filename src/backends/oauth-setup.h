/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/source-settings.h"
/* Prepare returns a registered, disabled account. Matching pending accounts
 * are reused so interrupted setup can resume with the same UID. */
ESource *cwc_oauth_setup_prepare(ESourceRegistry *,const gchar *,const gchar *,const gchar *,const gchar *,const CwcProxySettings *,GCancellable *,GError **);
/* Keep this identity from before authorization to reject changed connections. */
gchar *cwc_oauth_setup_identity(ESourceRegistry *,ESource *);
gboolean cwc_oauth_setup_finish(ESourceRegistry *,ESource *,const gchar *,GCancellable *,GError **);
/* Return certificate details so the caller can request explicit trust and retry. */
gboolean cwc_oauth_setup_finish_full(ESourceRegistry *,ESource *,const gchar *,gchar **,GTlsCertificateFlags *,GCancellable *,GError **);
