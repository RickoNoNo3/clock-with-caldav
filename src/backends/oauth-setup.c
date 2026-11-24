/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/oauth-setup.h"
#include "backends/oauth-source.h"
#include <glib/gi18n-lib.h>
static GMutex setup_mutex;
static void add(GChecksum *sum,const gchar *value) {const gchar *text=value ?: "";g_checksum_update(sum,(const guchar *)text,strlen(text)+1);}
gchar *cwc_oauth_setup_identity(ESourceRegistry *registry,ESource *source) {
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  g_autoptr(GChecksum) sum=g_checksum_new(G_CHECKSUM_SHA256);
  add(sum,settings->url);add(sum,settings->user);add(sum,settings->auth_method);
  g_autofree gchar *mode=g_strdup_printf("%u",settings->proxy.mode);add(sum,mode);
  CwcProxySettings *p=&settings->proxy;
  if(p->mode==CWC_PROXY_KEEP) add(sum,p->uid);
  else if(p->mode==CWC_PROXY_AUTO) add(sum,p->pac_url);
  else if(p->mode==CWC_PROXY_MANUAL) {
    add(sum,p->http_host);add(sum,p->https_host);add(sum,p->socks_host);add(sum,p->ignore_hosts);
    g_autofree gchar *ports=g_strdup_printf("%u/%u/%u",p->http_host && *p->http_host ? p->http_port:0,p->https_host && *p->https_host ? p->https_port:0,p->socks_host && *p->socks_host ? p->socks_port:0);add(sum,ports);
  }
  return g_strdup(g_checksum_get_string(sum));
}
ESource *cwc_oauth_setup_prepare(ESourceRegistry *registry,const gchar *name,const gchar *url,const gchar *user,const gchar *method,
                               const CwcProxySettings *proxy,GCancellable *cancel,GError **error) {
  if(g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
  if(!name || !*name) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Enter a name"));return NULL;}
  g_autofree gchar *username=g_strdup(user ?: "");g_strstrip(username);
  if(!*username) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Enter an account username before authorization"));return NULL;}
  g_autofree gchar *scheme=url ? g_uri_parse_scheme(url):NULL;
  if(!scheme || g_ascii_strcasecmp(scheme,"https")) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Use an HTTPS CalDAV address for OAuth authorization"));return NULL;}
  g_autoptr(ESource) candidate=cwc_account_prepare(registry,name,url,username,proxy,error);if(!candidate) return NULL;
  ESourceAuthentication *auth=e_source_get_extension(candidate,E_SOURCE_EXTENSION_AUTHENTICATION);
  e_source_authentication_set_method(auth,method ?: "");
  g_autoptr(EOAuth2Service) service=e_oauth2_services_find(e_source_registry_get_oauth2_services(registry),candidate);
  if(!service) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Select an available OAuth provider"));return NULL;}
  const gchar *client=e_oauth2_service_get_client_id(service,candidate);
  if(!client || !*client) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("OAuth provider has no client identifier configured"));return NULL;}
  if(!cwc_oauth_source_check_uri(registry,candidate,NULL,error)) return NULL;
  e_source_set_enabled(candidate,FALSE);cwc_source_authorization_pending_set(candidate,TRUE);
  g_autofree gchar *identity=cwc_oauth_setup_identity(registry,candidate);
  g_autoptr(GMutexLocker) lock=g_mutex_locker_new(&setup_mutex);
  GList *sources=e_source_registry_list_sources(registry,E_SOURCE_EXTENSION_COLLECTION);ESource *existing=NULL;gboolean complete=FALSE;
  for(GList *it=sources;it;it=it->next) {
    ESource *source=it->data;
    if(!e_source_get_writable(source) || !e_source_has_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND)) continue;
    g_autofree gchar *key=cwc_oauth_setup_identity(registry,source);
    if(!g_strcmp0(key,identity)) {complete=!cwc_source_authorization_pending_get(source);existing=g_object_ref(source);break;}
  }
  g_list_free_full(sources,g_object_unref);
  if(complete) {g_object_unref(existing);g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_EXISTS,_("An account already uses this connection"));return NULL;}
  if(existing) {
    if(e_source_get_enabled(existing) || g_strcmp0(e_source_get_display_name(existing),name)) {
      g_autofree gchar *previous=e_source_dup_display_name(existing);gboolean enabled=e_source_get_enabled(existing);e_source_set_enabled(existing,FALSE);e_source_set_display_name(existing,name);
      if(!e_source_write_sync(existing,cancel,error)) {e_source_set_display_name(existing,previous);e_source_set_enabled(existing,enabled);g_object_unref(existing);return NULL;}
    }
    return existing;
  }
  if(!e_source_registry_commit_source_sync(registry,candidate,cancel,error)) return NULL;
  ESource *registered=e_source_registry_ref_source(registry,e_source_get_uid(candidate));
  if(!registered) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Refresh the account list to check the added account"));
  return registered;
}
gboolean cwc_oauth_setup_finish_full(ESourceRegistry *registry,ESource *source,const gchar *expected,gchar **certificate,GTlsCertificateFlags *flags,GCancellable *cancel,GError **error) {
  if(g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
  g_autoptr(ESource) current=e_source_registry_ref_source(registry,e_source_get_uid(source));
  if(!current) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("This account or calendar has been removed"));return FALSE;}
  g_autofree gchar *identity=cwc_oauth_setup_identity(registry,current);
  if(!expected || g_strcmp0(expected,identity)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_BUSY,_("The account connection changed during authorization; sign in again"));return FALSE;}
  if(!cwc_source_authorization_pending_get(current)) return TRUE;
  g_autoptr(GPtrArray) found=cwc_account_discover_source(registry,current,NULL,certificate,flags,cancel,error);if(!found) return FALSE;
  if(!found->len) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("No calendars were discovered at this address"));return FALSE;}
  if(g_cancellable_set_error_if_cancelled(cancel,error)) return FALSE;
  g_autofree gchar *latest=cwc_oauth_setup_identity(registry,current);
  if(g_strcmp0(latest,expected)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_BUSY,_("The account connection changed during authorization; sign in again"));return FALSE;}
  /* The final state transition is one source write. Once verified, it finishes
   * independently of cancellation so a resumed setup observes a coherent UID. */
  gboolean enabled=e_source_get_enabled(current);
  cwc_source_authorization_pending_set(current,FALSE);e_source_set_enabled(current,TRUE);
  if(!e_source_write_sync(current,NULL,error)) {cwc_source_authorization_pending_set(current,TRUE);e_source_set_enabled(current,enabled);return FALSE;}
  return TRUE;
}
gboolean cwc_oauth_setup_finish(ESourceRegistry *registry,ESource *source,const gchar *expected,GCancellable *cancel,GError **error) {
  return cwc_oauth_setup_finish_full(registry,source,expected,NULL,NULL,cancel,error);
}
