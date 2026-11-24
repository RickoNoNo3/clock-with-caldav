/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
#include "backends/proxy.h"
const gchar *cwc_source_selectable_extension(ESource *);
ESource *cwc_source_ref_default(ESourceRegistry *,const gchar *);
typedef struct {
  const gchar *extension;
  gchar *name, *url, *user, *password, *color, *auth_method, *auth_name;
  gboolean password_auth, calendar, remote, connection_editable, enabled, selected, default_calendar, refresh_enabled;
  guint refresh_minutes, timeout;
  CwcProxySettings proxy;
} CwcSourceSettings;
CwcSourceSettings *cwc_source_settings_read(ESourceRegistry *, ESource *);
void cwc_source_settings_free(CwcSourceSettings *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcSourceSettings, cwc_source_settings_free)
gboolean cwc_source_settings_save(ESourceRegistry *, ESource *, CwcSourceSettings *, GCancellable *, GError **);
