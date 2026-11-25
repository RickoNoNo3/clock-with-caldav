/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
typedef enum { CWC_PROXY_KEEP, CWC_PROXY_SYSTEM, CWC_PROXY_DIRECT, CWC_PROXY_MANUAL, CWC_PROXY_AUTO, CWC_PROXY_INHERIT } CwcProxyMode;
typedef struct {
  CwcProxyMode mode;
  gboolean can_inherit;
  gboolean policy_managed, policy_follow, policy_override;
  gchar *uid, *http_host, *https_host, *socks_host, *pac_url, *ignore_hosts;
  guint http_port, https_port, socks_port;
} CwcProxySettings;
void cwc_proxy_settings_clear(CwcProxySettings *);
void cwc_proxy_settings_read(ESourceRegistry *, ESource *, CwcProxySettings *);
gboolean cwc_proxy_settings_validate(const CwcProxySettings *, GError **);
void cwc_proxy_settings_apply(ESourceRegistry *, ESource *, const CwcProxySettings *);
void cwc_proxy_settings_restore_policy(ESource *,const CwcProxySettings *);
GProxyResolver *cwc_proxy_ref_resolver(ESourceRegistry *, ESource *, GError **);
ESource *cwc_account_create_with_proxy(ESourceRegistry *,const gchar *,const gchar *,const gchar *,const gchar *,const CwcProxySettings *,GCancellable *,GError **);
ESource *cwc_calendar_create_subscription(ESourceRegistry *,const gchar *,const gchar *,const CwcProxySettings *,GCancellable *,GError **);
/* Prepare and inspect an unregistered account before committing its credentials and trust. */
ESource *cwc_account_prepare(ESourceRegistry *,const gchar *,const gchar *,const gchar *,const CwcProxySettings *,GError **);
ESource *cwc_account_commit(ESourceRegistry *,ESource *,const gchar *,GCancellable *,GError **);
GPtrArray *cwc_account_discover_source(ESourceRegistry *,ESource *,const gchar *,gchar **,GTlsCertificateFlags *,GCancellable *,GError **);
GPtrArray *cwc_account_discover_with_proxy(const gchar *,const gchar *,const gchar *,const CwcProxySettings *,GCancellable *,GError **);
#define CWC_TYPE_PROXY_SYNC (cwc_proxy_sync_get_type())
G_DECLARE_FINAL_TYPE(CwcProxySync,cwc_proxy_sync,CWC,PROXY_SYNC,GObject)
CwcProxySync *cwc_proxy_sync_new(ESourceRegistry *);
/* Serialize source settings writes with background proxy inheritance. */
GMutex *cwc_proxy_source_mutex(void);
gboolean cwc_proxy_configure_session(SoupSession *,ESourceRegistry *,ESource *,GError **);
