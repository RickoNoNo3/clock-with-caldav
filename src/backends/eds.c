/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/oauth-source.h"
#include "backends/eds.h"
#include "backends/proxy.h"
#include "backends/dav-components.h"
#include "backends/edit.h"
#include "calendar/recurrence.h"
#include "calendar/revision.h"
#include "calendar/overlay.h"
#include "calendar/people.h"
#include <glib/gi18n-lib.h>
ESourceRegistry *cwc_registry_open(GCancellable *cancel, GError **error) {
  if (cancel && g_cancellable_set_error_if_cancelled(cancel, error)) return NULL;
  /* EDS shares registry initialization between callers and caches its result.
   * An individual request must not cancel that process-wide initialization. */
  ESourceRegistry *registry = e_source_registry_new_sync(NULL, error);
  if (registry && cancel && g_cancellable_set_error_if_cancelled(cancel, error))
    g_clear_object(&registry);
  return registry;
}
ESource *cwc_calendar_create_local(ESourceRegistry *registry, const gchar *name,
                                 GCancellable *cancel, GError **error) {
  g_autoptr(ESource) source = e_source_new(NULL, NULL, error);
  if (!source) return NULL;
  e_source_set_parent(source, "local-stub");
  e_source_set_display_name(source, name);
  ESourceCalendar *ext = e_source_get_extension(source, E_SOURCE_EXTENSION_CALENDAR);
  e_source_backend_set_backend_name(E_SOURCE_BACKEND(ext), "local");
  e_source_selectable_set_color(E_SOURCE_SELECTABLE(ext), "#3584e4");
  if (!e_source_registry_commit_source_sync(registry, source, cancel, error)) return NULL;
  return g_steal_pointer(&source);
}
ECalClient *cwc_calendar_connect(ESource *source, GCancellable *cancel, GError **error) {
  if((cancel && g_cancellable_set_error_if_cancelled(cancel,error)) || !cwc_oauth_source_check_uri(NULL,source,NULL,error)) return NULL;
  gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  for (;;) {
    g_autoptr(GError) local_error = NULL;
    ECalClient *client = E_CAL_CLIENT(e_cal_client_connect_sync(source, E_CAL_CLIENT_SOURCE_TYPE_EVENTS, 1, cancel, &local_error));
    if (client) return client;
    /* A factory's source registry can receive a new source after its creator does. */
    gboolean retryable = g_error_matches(local_error, G_IO_ERROR, G_IO_ERROR_FAILED) ||
      g_error_matches(local_error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
    if (g_get_monotonic_time() >= deadline || !retryable) { g_propagate_error(error, g_steal_pointer(&local_error)); return NULL; }
    if (cancel && g_cancellable_set_error_if_cancelled(cancel, error)) return NULL;
    g_usleep(100000);
  }
}
ECalClient *cwc_calendar_connect_cached(ESource *source, GCancellable *cancel, GError **error) {
  if ((cancel && g_cancellable_set_error_if_cancelled(cancel,error)) || !cwc_oauth_source_check_uri(NULL,source,NULL,error)) return NULL;
  /* Browsing needs the local backend, independently of remote connectivity. */
  return E_CAL_CLIENT(e_cal_client_connect_sync(source,E_CAL_CLIENT_SOURCE_TYPE_EVENTS,0,cancel,error));
}
static ESource *dav_source(const gchar *name, const gchar *url, const gchar *user, const gchar *extension, GError **error) {
#if EDS_CHECK_VERSION(3, 46, 0)
  g_autoptr(GUri) uri = g_uri_parse(url, G_URI_FLAGS_NONE, error);
  if (!uri) return NULL;
  const gchar *scheme = g_uri_get_scheme(uri);
  if (!scheme || (g_strcmp0(scheme, "https") && g_strcmp0(scheme, "http")) ||
      !g_uri_get_host(uri) || !*g_uri_get_host(uri) || g_uri_get_userinfo(uri)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
      _("Use an HTTP(S) calendar URL and enter credentials in the account fields"));
    return NULL;
  }
#else
  SoupURI *uri = soup_uri_new(url);
  if (!uri || !SOUP_URI_VALID_FOR_HTTP(uri) || !uri->host || !*uri->host || uri->user || uri->password) {
    if (uri) soup_uri_free(uri);
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
      _("Use an HTTP(S) calendar URL and enter credentials in the account fields"));
    return NULL;
  }
#endif
  g_autoptr(ESource) source = e_source_new(NULL, NULL, error);
  if (!source) {
#if !EDS_CHECK_VERSION(3, 46, 0)
    soup_uri_free(uri);
#endif
    return NULL;
  }
  e_source_set_display_name(source, name);
  if (extension) {
    ESourceCalendar *cal = e_source_get_extension(source, extension);
    e_source_backend_set_backend_name(E_SOURCE_BACKEND(cal), "caldav");
    e_source_selectable_set_color(E_SOURCE_SELECTABLE(cal), "#3584e4");
  } else {
    ESourceCollection *collection = e_source_get_extension(source, E_SOURCE_EXTENSION_COLLECTION);
    e_source_backend_set_backend_name(E_SOURCE_BACKEND(collection), "webdav");
    e_source_collection_set_identity(collection, user ? user : "");
    e_source_collection_set_calendar_url(collection, url);
    e_source_collection_set_calendar_enabled(collection, TRUE);
    e_source_collection_set_contacts_enabled(collection, FALSE);
    e_source_collection_set_mail_enabled(collection, FALSE);
  }
  ESourceWebdav *dav = e_source_get_extension(source, E_SOURCE_EXTENSION_WEBDAV_BACKEND);
  e_source_webdav_set_uri(dav, uri);
#if !EDS_CHECK_VERSION(3, 46, 0)
  soup_uri_free(uri);
#endif
  cwc_source_timeout_set(source,30);
  ESourceAuthentication *auth = e_source_get_extension(source, E_SOURCE_EXTENSION_AUTHENTICATION);
  e_source_authentication_set_user(auth, user ? user : "");
  e_source_authentication_set_method(auth, user && *user ? "plain/password" : "none");
  ESourceOffline *offline = e_source_get_extension(source, E_SOURCE_EXTENSION_OFFLINE);
  e_source_offline_set_stay_synchronized(offline, TRUE);
  ESourceRefresh *refresh = e_source_get_extension(source, E_SOURCE_EXTENSION_REFRESH);
  e_source_refresh_set_enabled(refresh, TRUE);
  e_source_refresh_set_interval_minutes(refresh, 5);
  return g_steal_pointer(&source);
}
ESource *cwc_dav_source(const gchar *name, const gchar *url, const gchar *user, GError **error) {
  return dav_source(name, url, user, E_SOURCE_EXTENSION_CALENDAR, error);
}
ESource *cwc_calendar_create_subscription(ESourceRegistry *registry, const gchar *name, const gchar *url, const CwcProxySettings *proxy, GCancellable *cancel, GError **error) {
  if(proxy && !cwc_proxy_settings_validate(proxy,error)) return NULL;
  g_autofree gchar *normalized=!g_ascii_strncasecmp(url,"webcal://",9) ? g_strconcat("https://",url+9,NULL):g_strdup(url);
  g_autoptr(ESource) source=dav_source(name,normalized,"",E_SOURCE_EXTENSION_CALENDAR,error);
  if (!source) return NULL;
  ESourceCalendar *calendar=e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR);
  e_source_backend_set_backend_name(E_SOURCE_BACKEND(calendar),"webcal");
  if(proxy) cwc_proxy_settings_apply(registry,source,proxy);
  if (!e_source_registry_commit_source_sync(registry,source,cancel,error)) return NULL;
  return g_steal_pointer(&source);
}
ESource *cwc_dav_source_for_extension(const gchar *name,const gchar *url,const gchar *user,const gchar *extension,GError **error) {
  g_return_val_if_fail(!g_strcmp0(extension,E_SOURCE_EXTENSION_TASK_LIST) || !g_strcmp0(extension,E_SOURCE_EXTENSION_MEMO_LIST),NULL);
  return dav_source(name,url,user,extension,error);
}
static gboolean persist(ESourceRegistry *registry, ESource *source, const gchar *password, GCancellable *cancel, GError **error) {
  if (password && *password && !e_source_store_password_sync(source, password, TRUE, cancel, error)) return FALSE;
  if (!e_source_registry_commit_source_sync(registry, source, cancel, error)) {
    if (password && *password) e_source_delete_password_sync(source, NULL, NULL);
    return FALSE;
  }
  return TRUE;
}
ESource *cwc_calendar_create_dav(ESourceRegistry *registry, const gchar *name,
  const gchar *url, const gchar *user, const gchar *password, GCancellable *cancel, GError **error) {
  g_autoptr(ESource) source = cwc_dav_source(name, url, user, error);
  if (!source) return NULL;
  if (!persist(registry, source, password, cancel, error)) return NULL;
  return g_steal_pointer(&source);
}
ESource *cwc_account_create(ESourceRegistry *registry,const gchar *name,const gchar *url,const gchar *user,const gchar *password,GCancellable *cancel,GError **error) {
  return cwc_account_create_with_proxy(registry,name,url,user,password,NULL,cancel,error);
}
ESource *cwc_account_create_with_proxy(ESourceRegistry *registry, const gchar *name, const gchar *url,
  const gchar *user, const gchar *password,const CwcProxySettings *proxy, GCancellable *cancel, GError **error) {
  g_autoptr(ESource) source = cwc_account_prepare(registry,name,url,user,proxy,error);
  return source ? cwc_account_commit(registry,source,password,cancel,error) : NULL;
}
ESource *cwc_account_prepare(ESourceRegistry *registry,const gchar *name,const gchar *url,const gchar *user,
                           const CwcProxySettings *proxy,GError **error) {
  g_autoptr(ESource) source = dav_source(name, url, user, NULL, error);
  if(!source || (proxy && !cwc_proxy_settings_validate(proxy,error))) return NULL;
  if(proxy && proxy->mode==CWC_PROXY_INHERIT) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Select a proxy for the new account"));return NULL;}
  if(proxy) cwc_proxy_settings_apply(registry,source,proxy);
  return g_steal_pointer(&source);
}
ESource *cwc_account_commit(ESourceRegistry *registry,ESource *source,const gchar *password,GCancellable *cancel,GError **error) {
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);
  const gchar *user=e_source_authentication_get_user(auth);
  if(!persist(registry,source,password,cancel,error)) return NULL;
  g_autoptr(ESource) registered = e_source_registry_ref_source(registry, e_source_get_uid(source));
  if (!registered) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("Refresh the account list to check the added account")); return NULL;
  }
  ENamedParameters *credentials = e_named_parameters_new();
  if (user && *user) e_named_parameters_set(credentials, E_SOURCE_CREDENTIAL_USERNAME, user);
  if (password && *password) e_named_parameters_set(credentials, E_SOURCE_CREDENTIAL_PASSWORD, password);
  gboolean ok = e_source_invoke_authenticate_sync(registered, credentials, cancel, error);
  e_named_parameters_free(credentials);
  if (!ok) return NULL;
  return g_steal_pointer(&registered);
}
static ESource *discovery_ref_source(gpointer data,const gchar *uid) {
  gpointer *context=data; ESource *source=context[1];
  return !g_strcmp0(e_source_get_uid(source),uid) ? g_object_ref(source):e_source_registry_ref_source(context[0],uid);
}
GPtrArray *cwc_account_discover(const gchar *url,const gchar *user,const gchar *password,GCancellable *cancel,GError **error) {
  return cwc_account_discover_with_proxy(url,user,password,NULL,cancel,error);
}
GPtrArray *cwc_account_discover_with_proxy(const gchar *url, const gchar *user, const gchar *password,
                               const CwcProxySettings *proxy,GCancellable *cancel, GError **error) {
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(cancel,error); if(!registry) return NULL;
  g_autoptr(ESource) source=cwc_account_prepare(registry,_("Calendar discovery"),url,user,proxy,error);
  return source ? cwc_account_discover_source(registry,source,password,NULL,NULL,cancel,error) : NULL;
}
GPtrArray *cwc_account_discover_source(ESourceRegistry *registry,ESource *source,const gchar *password,
                                      gchar **certificate,GTlsCertificateFlags *certificate_errors,
                                      GCancellable *cancel,GError **error) {
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);
  const gchar *user=e_source_authentication_get_user(auth);
  ESourceCollection *collection=e_source_get_extension(source,E_SOURCE_EXTENSION_COLLECTION);
  const gchar *url=e_source_collection_get_calendar_url(collection);
  g_autoptr(ESource) transport=cwc_oauth_source_ref(registry,source,error);if(!transport) return NULL;
  gpointer context[]={registry,source};
  ENamedParameters *credentials = e_named_parameters_new();
  if (user && *user) e_named_parameters_set(credentials, E_SOURCE_CREDENTIAL_USERNAME, user);
  if (password && *password) e_named_parameters_set(credentials, E_SOURCE_CREDENTIAL_PASSWORD, password);
  GSList *found = NULL, *addresses = NULL;
  gchar *cert = NULL; GTlsCertificateFlags cert_errors = 0;
  gboolean ok = e_webdav_discover_sources_full_sync(transport, url, E_WEBDAV_DISCOVER_SUPPORTS_NONE, credentials, discovery_ref_source,context,
    &cert, &cert_errors, &found, &addresses, cancel, error);
  g_slist_free_full(addresses, g_free);
  if(certificate) *certificate=g_steal_pointer(&cert);
  if(certificate_errors) *certificate_errors=cert_errors;
  g_free(cert);
  if (!ok) { e_named_parameters_free(credentials); e_webdav_discover_free_discovered_sources(found); return NULL; }
  g_autoptr(EWebDAVSession) session=e_webdav_session_new(transport);
  if (!cwc_proxy_configure_session(SOUP_SESSION(session),registry,source,error)) {
    e_named_parameters_free(credentials); e_webdav_discover_free_discovered_sources(found); return NULL;
  }
  e_soup_session_set_credentials(E_SOUP_SESSION(session),credentials);
  e_named_parameters_free(credentials);
  GPtrArray *result = g_ptr_array_new_with_free_func((GDestroyNotify)e_webdav_discovered_source_free);
  for (GSList *it = found; it; it = it->next) {
    EWebDAVDiscoveredSource *item=it->data;
    const guint32 ordinary=E_WEBDAV_DISCOVER_SUPPORTS_EVENTS | E_WEBDAV_DISCOVER_SUPPORTS_TASKS | E_WEBDAV_DISCOVER_SUPPORTS_MEMOS;
    gboolean keep=(item->supports & ordinary)!=0;
    if (!(item->supports & (E_WEBDAV_DISCOVER_SUPPORTS_CONTACTS | E_WEBDAV_DISCOVER_SUPPORTS_WEBDAV_NOTES))) {
      CwcDavComponents components; g_autoptr(GError) probe_error=NULL;
      if (cwc_dav_components_read(session,item->href,&components,cancel,&probe_error)) {
        if (components.calendar && components.known) {
          item->supports|=components.supports;
          keep|=(components.supports & CWC_DAV_SUPPORTS_AVAILABILITY)!=0;
        }
      } else if (g_error_matches(probe_error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {
        g_propagate_error(error,g_steal_pointer(&probe_error));
        g_ptr_array_unref(result);
        e_webdav_discover_free_discovered_sources(found); return NULL;
      }
    }
    if (keep) g_ptr_array_add(result,e_webdav_discovered_source_copy(item));
  }
  e_webdav_discover_free_discovered_sources(found);
  found=NULL;
  g_slist_free(found);
  return result;
}
static gint query_order(gconstpointer a, gconstpointer b) {
  const CwcEvent *x = *(CwcEvent *const *)a, *y = *(CwcEvent *const *)b;
  return x->start < y->start ? -1 : x->start > y->start ? 1 : 0;
}
static GHashTable *query_families(GPtrArray *objects, GError **error) {
  GHashTable *families = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);
  for (guint i = 0; i < objects->len; i++) {
    ICalComponent *comp = objects->pdata[i]; const gchar *uid = i_cal_component_get_uid(comp);
    if (!uid || !*uid) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("A stored event requires a UID")); g_hash_table_unref(families); return NULL;
    }
    GPtrArray *family = g_hash_table_lookup(families, uid);
    if (!family) { family = g_ptr_array_new(); g_hash_table_insert(families, g_strdup(uid), family); }
    g_ptr_array_add(family, comp);
  }
  return families;
}
static GPtrArray *query_pending(ECalClient *client, gint64 start, gint64 end, const GPtrArray *pending, CwcQueryInfo *info, gboolean recover,
                                     GCancellable *cancel, GError **error) {
  if (end <= start) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("Choose a positive query interval")); return NULL;
  }
  GSList *list = NULL;
  /* One cached snapshot keeps master events and detached instances consistent. */
  if (!e_cal_client_get_object_list_sync(client, "#t", &list, cancel, error)) return NULL;
  g_autoptr(GPtrArray) objects = g_ptr_array_new_with_free_func(g_object_unref);
  for (GSList *it = list; it; it = it->next) g_ptr_array_add(objects, it->data);
  g_slist_free(list);
  if (recover && !cwc_calendar_recover_cached(client, objects, info, cancel, error)) return NULL;
  if (!recover) for (guint i=0;i<objects->len;i++) {
    ICalComponent *component=objects->pdata[i];
    if (i_cal_component_count_errors(component)) {
      g_autofree gchar *text=i_cal_component_as_ical_string(component);
      ICalComponent *clean=cwc_component_parse(text);
      if (clean) { g_object_unref(component); objects->pdata[i]=clean; }
    }
    if (cwc_calendar_is_local(client)) cwc_people_restore_local(objects->pdata[i]);
  }
  g_autoptr(GHashTable) originals = query_families(objects, error); if (!originals) return NULL;
  g_autoptr(GHashTable) revisions = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  GHashTableIter iter; gpointer key, value; g_hash_table_iter_init(&iter, originals);
  while (g_hash_table_iter_next(&iter, &key, &value))
    g_hash_table_insert(revisions, g_strdup(key), cwc_family_revision_for_source(e_client_get_source(E_CLIENT(client)), value));
  g_clear_pointer(&originals, g_hash_table_unref);
  if (pending && !cwc_overlay_apply(client, objects, pending, cancel, error)) return NULL;
  g_autoptr(GHashTable) families = query_families(objects, error); if (!families) return NULL;
  GPtrArray *events = g_ptr_array_new_with_free_func((GDestroyNotify)cwc_event_free);
  gboolean ok = TRUE;
  g_hash_table_iter_init(&iter, families);
  while (ok && g_hash_table_iter_next(&iter, NULL, &value)) {
    ok = cwc_recurrence_expand(client, value, start, end, events, cancel, error);
    if (ok && cancel && g_cancellable_set_error_if_cancelled(cancel, error)) ok = FALSE;
  }
  for (guint i = 0; ok && i < events->len; i++) {
    CwcEvent *event = events->pdata[i]; const gchar *uid = i_cal_component_get_uid(event->component);
    gchar *revision = g_hash_table_lookup(revisions, uid);
    event->revision = g_strdup(revision);
    if (pending) cwc_overlay_event(event);
  }
  if (!ok) { g_ptr_array_unref(events); return NULL; }
  g_ptr_array_sort(events, query_order); return events;
}
GPtrArray *cwc_calendar_query_cached(ECalClient *client, gint64 start, gint64 end, const GPtrArray *pending, GCancellable *cancel, GError **error) {
  return query_pending(client,start,end,pending,NULL,FALSE,cancel,error);
}
GPtrArray *cwc_calendar_query_pending_full(ECalClient *client, gint64 start, gint64 end, const GPtrArray *pending, CwcQueryInfo *info, GCancellable *cancel, GError **error) {
  return query_pending(client,start,end,pending,info,TRUE,cancel,error);
}
GPtrArray *cwc_calendar_query_pending(ECalClient *client, gint64 start, gint64 end, const GPtrArray *pending, GCancellable *cancel, GError **error) {
  return cwc_calendar_query_pending_full(client, start, end, pending, NULL, cancel, error);
}
GPtrArray *cwc_calendar_query(ECalClient *client, gint64 start, gint64 end, GCancellable *cancel, GError **error) {
  return cwc_calendar_query_pending(client, start, end, NULL, cancel, error);
}
gboolean cwc_calendar_is_local(ECalClient *client) {
  ESource *source=e_client_get_source(E_CLIENT(client));
  return e_source_has_extension(source,E_SOURCE_EXTENSION_CALENDAR) && !g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR)),"local");
}
gboolean cwc_calendar_save(ECalClient *client, ICalComponent *comp, gboolean create,
                           ECalObjModType scope, GCancellable *cancel, GError **error) {
  if (!cwc_component_validate(comp, error)) return FALSE;
  g_autoptr(ICalComponent) transport=NULL; ICalComponent *write=comp;
  if(cwc_calendar_is_local(client)) { transport=cwc_component_clone(comp); cwc_people_prepare_local(transport); write=transport; }
  if (create) {
    g_autofree gchar *uid = NULL;
    if (!e_cal_client_create_object_sync(client, write, E_CAL_OPERATION_FLAG_CONFLICT_FAIL, &uid, cancel, error))
      return FALSE;
    i_cal_component_set_uid(comp, uid);
    return TRUE;
  }
  return e_cal_client_modify_object_sync(client, write, scope, E_CAL_OPERATION_FLAG_CONFLICT_FAIL, cancel, error);
}
gboolean cwc_calendar_remove(ECalClient *client, ICalComponent *comp, ECalObjModType scope,
                             GCancellable *cancel, GError **error) {
  g_autofree gchar *rid = scope == E_CAL_OBJ_MOD_ALL ? NULL : cwc_component_rid(comp);
  return e_cal_client_remove_object_sync(client, i_cal_component_get_uid(comp), rid,
    scope, E_CAL_OPERATION_FLAG_CONFLICT_FAIL, cancel, error);
}
ICalComponent *cwc_calendar_prepare_edit(ECalClient *client, ICalComponent *occurrence,
                                         ECalObjModType scope, GCancellable *cancel, GError **error) {
  if (scope == E_CAL_OBJ_MOD_THIS) return cwc_component_single_instance(occurrence);
  ICalComponent *master = NULL;
  if (!e_cal_client_get_object_sync(client, i_cal_component_get_uid(occurrence), NULL, &master, cancel, error)) return NULL;
  if(cwc_calendar_is_local(client)) cwc_people_restore_local(master);
  if (scope == E_CAL_OBJ_MOD_ALL || !e_cal_util_component_is_instance(occurrence)) return master;
  ICalComponent *copy = cwc_component_clone(occurrence);
  const ICalPropertyKind kinds[] = {I_CAL_RRULE_PROPERTY, I_CAL_RDATE_PROPERTY, I_CAL_EXRULE_PROPERTY, I_CAL_EXDATE_PROPERTY};
  for (guint i = 0; i < G_N_ELEMENTS(kinds); i++) {
    cwc_component_remove_properties(copy, kinds[i]);
    ICalProperty *prop = i_cal_component_get_first_property(master, kinds[i]);
    while (prop) {
      ICalProperty *clone = cwc_property_clone(prop);
      i_cal_component_add_property(copy, clone); g_object_unref(clone); g_object_unref(prop);
      prop = i_cal_component_get_next_property(master, kinds[i]);
    }
  }
  g_object_unref(master);
  return copy;
}
