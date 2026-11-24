/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/source-settings.h"
#include "backends/oauth-source.h"
#include <glib/gi18n-lib.h>

const gchar *cwc_source_selectable_extension(ESource *source) {
  const gchar *types[]={E_SOURCE_EXTENSION_CALENDAR,E_SOURCE_EXTENSION_TASK_LIST,E_SOURCE_EXTENSION_MEMO_LIST};
  for(guint i=0;i<G_N_ELEMENTS(types);i++) if(e_source_has_extension(source,types[i])) return types[i];
  return NULL;
}
ESource *cwc_source_ref_default(ESourceRegistry *registry,const gchar *extension) {
  if(!g_strcmp0(extension,E_SOURCE_EXTENSION_CALENDAR)) return e_source_registry_ref_default_calendar(registry);
  if(!g_strcmp0(extension,E_SOURCE_EXTENSION_TASK_LIST)) return e_source_registry_ref_default_task_list(registry);
  if(!g_strcmp0(extension,E_SOURCE_EXTENSION_MEMO_LIST)) return e_source_registry_ref_default_memo_list(registry);
  return NULL;
}
static void set_default(ESourceRegistry *registry,const gchar *extension,ESource *source) {
  if(!g_strcmp0(extension,E_SOURCE_EXTENSION_CALENDAR)) e_source_registry_set_default_calendar(registry,source);
  else if(!g_strcmp0(extension,E_SOURCE_EXTENSION_TASK_LIST)) e_source_registry_set_default_task_list(registry,source);
  else if(!g_strcmp0(extension,E_SOURCE_EXTENSION_MEMO_LIST)) e_source_registry_set_default_memo_list(registry,source);
}
void cwc_source_settings_free(CwcSourceSettings *s) {
  if (!s) return;
  g_free(s->name); g_free(s->url); g_free(s->user); g_free(s->color); g_free(s->auth_method); g_free(s->auth_name);
  if (s->password) { volatile gchar *p = s->password; gsize length = strlen(s->password); for (gsize i = 0; i < length; i++) p[i] = 0; }
  g_free(s->password); cwc_proxy_settings_clear(&s->proxy); g_free(s);
}
CwcSourceSettings *cwc_source_settings_read(ESourceRegistry *registry, ESource *source) {
  CwcSourceSettings *s = g_new0(CwcSourceSettings, 1);
  s->name = e_source_dup_display_name(source); s->enabled = e_source_get_enabled(source);
  s->extension=cwc_source_selectable_extension(source);
  s->calendar = e_source_has_extension(source, E_SOURCE_EXTENSION_CALENDAR);
  s->remote = e_source_has_extension(source, E_SOURCE_EXTENSION_WEBDAV_BACKEND);
  s->timeout = 30; s->refresh_minutes = 5;
  if (s->extension) {
    ESourceSelectable *sel = e_source_get_extension(source, s->extension);
    s->color = e_source_selectable_dup_color(sel); s->selected = e_source_selectable_get_selected(sel);
    g_autoptr(ESource) def = cwc_source_ref_default(registry,s->extension);
    s->default_calendar = def && e_source_equal(source, def);
  }
  if (s->remote) {
    cwc_proxy_settings_read(registry,source,&s->proxy);
    ESourceWebdav *dav = e_source_get_extension(source, E_SOURCE_EXTENSION_WEBDAV_BACKEND);
#if EDS_CHECK_VERSION(3, 46, 0)
    g_autoptr(GUri) uri = e_source_webdav_dup_uri(dav);
    s->url = uri ? g_uri_to_string_partial(uri, G_URI_HIDE_USERINFO) : g_strdup("");
#else
    SoupURI *uri = e_source_webdav_dup_uri(dav);
    if (uri) soup_uri_set_user(uri, NULL);
    s->url = uri ? soup_uri_to_string(uri, FALSE) : g_strdup(""); if (uri) soup_uri_free(uri);
#endif
    ESourceAuthentication *auth = e_source_get_extension(source, E_SOURCE_EXTENSION_AUTHENTICATION);
    s->user = e_source_authentication_dup_user(auth); s->timeout = cwc_source_timeout_get(source);
    s->auth_method = e_source_authentication_dup_method(auth);
    s->password_auth = !s->auth_method || !*s->auth_method ||
      !g_strcmp0(s->auth_method, "none") || !g_strcmp0(s->auth_method, "plain/password");
    EOAuth2Service *service = e_oauth2_services_find(e_source_registry_get_oauth2_services(registry), source);
    s->auth_name = g_strdup(service ? e_oauth2_service_get_display_name(service) :
      !g_strcmp0(s->auth_method, "none") ? _("No authentication") :
      s->password_auth ? _("Password") : s->auth_method);
    g_clear_object(&service);
    ESourceRefresh *refresh = e_source_get_extension(source, E_SOURCE_EXTENSION_REFRESH);
    s->refresh_enabled = e_source_refresh_get_enabled(refresh);
    s->refresh_minutes = e_source_refresh_get_interval_minutes(refresh);
    const gchar *extension = e_source_has_extension(source, E_SOURCE_EXTENSION_COLLECTION) ? E_SOURCE_EXTENSION_COLLECTION : s->extension;
    ESourceBackend *backend = extension ? e_source_get_extension(source, extension):NULL;
    const gchar *name = backend ? e_source_backend_get_backend_name(backend):NULL;
    /* Collection providers own the connection settings of their child calendars. */
    s->connection_editable = !g_strcmp0(name, "webdav") ||
      (!g_strcmp0(name, "caldav") && (!e_source_get_parent(source) || !*e_source_get_parent(source)));
    if (!g_strcmp0(name, "webdav")) {
      ESourceCollection *col = E_SOURCE_COLLECTION(backend);
      g_free(s->url); s->url = e_source_collection_dup_calendar_url(col);
    }
  }
  return s;
}
static void apply(ESourceRegistry *registry, ESource *source, const CwcSourceSettings *s, ESource *connection, const gchar *auth_method) {
  e_source_set_display_name(source, s->name); e_source_set_enabled(source, s->enabled);
  if (s->extension) {
    ESourceSelectable *sel = e_source_get_extension(source, s->extension);
    e_source_selectable_set_color(sel, s->color); e_source_selectable_set_selected(sel, s->selected);
  }
  if (s->remote) {
    cwc_proxy_settings_apply(registry,source,&s->proxy);
    ESourceRefresh *refresh = e_source_get_extension(source, E_SOURCE_EXTENSION_REFRESH);
    e_source_refresh_set_enabled(refresh, s->refresh_enabled);
    e_source_refresh_set_interval_minutes(refresh, s->refresh_minutes);
    ESourceWebdav *dav = e_source_get_extension(source, E_SOURCE_EXTENSION_WEBDAV_BACKEND);
    cwc_source_timeout_set(source,s->timeout);
    if (connection) {
      ESourceWebdav *new_dav = e_source_get_extension(connection, E_SOURCE_EXTENSION_WEBDAV_BACKEND);
#if EDS_CHECK_VERSION(3, 46, 0)
      g_autoptr(GUri) uri = e_source_webdav_dup_uri(new_dav); e_source_webdav_set_uri(dav, uri);
#else
      SoupURI *uri = e_source_webdav_dup_uri(new_dav); e_source_webdav_set_uri(dav, uri); soup_uri_free(uri);
#endif
      ESourceAuthentication *auth = e_source_get_extension(source, E_SOURCE_EXTENSION_AUTHENTICATION);
      e_source_authentication_set_user(auth, s->user ?: "");
      e_source_authentication_set_method(auth, auth_method);
      if (e_source_has_extension(source, E_SOURCE_EXTENSION_COLLECTION)) {
        ESourceCollection *col = e_source_get_extension(source, E_SOURCE_EXTENSION_COLLECTION);
        e_source_collection_set_calendar_url(col, s->url); e_source_collection_set_identity(col, s->user ?: "");
      }
    }
  }
}
static gboolean same_proxy(const CwcProxySettings *a,const CwcProxySettings *b) {
  if(a->mode!=b->mode) return FALSE;
  if(a->mode==CWC_PROXY_KEEP) return !g_strcmp0(a->uid ?: "",b->uid ?: "");
  if(a->mode==CWC_PROXY_AUTO) return !g_strcmp0(a->pac_url ?: "",b->pac_url ?: "");
  if(a->mode!=CWC_PROXY_MANUAL) return TRUE;
  const gchar *ah[]={a->http_host,a->https_host,a->socks_host},*bh[]={b->http_host,b->https_host,b->socks_host};
  guint ap[]={a->http_port,a->https_port,a->socks_port},bp[]={b->http_port,b->https_port,b->socks_port};
  for(guint i=0;i<G_N_ELEMENTS(ah);i++) if(g_strcmp0(ah[i] ?: "",bh[i] ?: "") || ((ah[i] && *ah[i]) && ap[i]!=bp[i])) return FALSE;
  return !g_strcmp0(a->ignore_hosts ?: "",b->ignore_hosts ?: "");
}
gboolean cwc_source_settings_save(ESourceRegistry *registry, ESource *source, CwcSourceSettings *s,
                                  GCancellable *cancel, GError **error) {
  g_autoptr(GMutexLocker) proxy_lock=g_mutex_locker_new(cwc_proxy_source_mutex());
  g_autoptr(CwcSourceSettings) old = cwc_source_settings_read(registry, source);
  if (!e_source_get_writable(source)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED, _("These settings are managed by the account provider")); return FALSE;
  }
  if (!s->name || !*s->name || (old->connection_editable && (!s->url || !*s->url)) || (old->extension && (!s->color ||
      strlen(s->color) != 7 || s->color[0] != '#' || strspn(s->color + 1, "0123456789abcdefABCDEF") != 6)) ||
      (old->remote && (s->refresh_minutes < 1 || s->refresh_minutes > 10080 || s->timeout < 5 || s->timeout > 600))) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Enter a name, a valid calendar color and valid connection intervals")); return FALSE;
  }
  gboolean authorization_pending=cwc_source_authorization_pending_get(source);
  if (authorization_pending && s->enabled) {
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PENDING,_("Sign in to finish setting up this account"));return FALSE;
  }
  if (old->remote && !old->password_auth && s->password && *s->password) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
      _("Use Sign in / Reconnect to authorize this account")); return FALSE;
  }
  if(old->remote && !old->password_auth && !cwc_oauth_source_check_uri(registry,source,s->url,error)) return FALSE;
  s->proxy.can_inherit=old->proxy.can_inherit;
  if(old->remote && !cwc_proxy_settings_validate(&s->proxy,error)) return FALSE;
  g_autoptr(ESource) connection = NULL, old_connection = NULL;
  if (old->connection_editable) {
    connection = cwc_dav_source(s->name, s->url, s->user, error); if (!connection) return FALSE;
    old_connection = cwc_dav_source(old->name, old->url, old->user, NULL);
  }
  /* The source's actual type controls which settings may be written. */
  s->extension=old->extension; s->calendar = old->calendar; s->remote = old->remote;
  gboolean connection_changed = old->connection_editable && (g_strcmp0(old->url, s->url) || g_strcmp0(old->user, s->user));
  gboolean reauthenticate = !authorization_pending && old->connection_editable && (connection_changed || (s->password && *s->password));
  ESourceAuthentication *auth = old->remote ? e_source_get_extension(source, E_SOURCE_EXTENSION_AUTHENTICATION) : NULL;
  g_autofree gchar *old_method = auth ? e_source_authentication_dup_method(auth) : NULL;
  /* Provider authentication survives connection edits. Its credentials are
   * obtained by EDS through the provider's authorization mechanism. */
  const gchar *method = old->password_auth ? (s->user && *s->user ? "plain/password" : "none") : old_method;
  apply(registry, source, s, connection_changed ? connection : NULL, method);
  if(old->remote && same_proxy(&old->proxy,&s->proxy)) cwc_proxy_settings_restore_policy(source,&old->proxy);
  if (!e_source_write_sync(source, cancel, error)) {
    apply(registry, source, old, connection_changed ? old_connection : NULL, old_method);
    if(old->remote) cwc_proxy_settings_restore_policy(source,&old->proxy);
    if (auth) e_source_authentication_set_method(auth, old_method);
    return FALSE;
  }
  g_clear_pointer(&proxy_lock,g_mutex_locker_free);
  if (s->extension && s->default_calendar != old->default_calendar) {
    if (s->default_calendar) set_default(registry,s->extension,source);
    else if (old->default_calendar) set_default(registry,s->extension,NULL);
  }
  if (old->connection_editable && old->password_auth && s->password && *s->password &&
      !e_source_store_password_sync(source, s->password, TRUE, cancel, error)) return FALSE;
  if (reauthenticate) {
    gchar *password = NULL;
    if (old->password_auth && !e_source_lookup_password_sync(source, cancel, &password, error)) return FALSE;
    ENamedParameters *credentials = e_named_parameters_new();
    if (s->user && *s->user) e_named_parameters_set(credentials, E_SOURCE_CREDENTIAL_USERNAME, s->user);
    if (password) e_named_parameters_set(credentials, E_SOURCE_CREDENTIAL_PASSWORD, password);
    gboolean ok = e_source_invoke_authenticate_sync(source, credentials, cancel, error);
    e_named_parameters_free(credentials);
    if (password) { volatile gchar *p = password; gsize length = strlen(password); for (gsize i = 0; i < length; i++) p[i] = 0; g_free(password); }
    if (!ok) return FALSE;
  }
  return TRUE;
}
