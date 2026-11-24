/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/dav-sync-source.h"
#include "backends/source-settings.h"
#include "backends/records.h"
#include <glib/gi18n-lib.h>
#include <string.h>
void cwc_dav_sync_context_free(CwcDavSyncContext *c) {if(c) {g_free(c->source);g_free(c->binding);g_free(c->collection);g_free(c);}}
ICalComponentKind cwc_dav_sync_source_kind(ESource *source) {
  if(!source || !e_source_has_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND)) return I_CAL_NO_COMPONENT;
  const gchar *extension=cwc_source_selectable_extension(source);if(!extension) return I_CAL_NO_COMPONENT;
  g_autofree gchar *backend=e_source_backend_dup_backend_name(e_source_get_extension(source,extension));if(g_strcmp0(backend,"caldav")) return I_CAL_NO_COMPONENT;
  return !strcmp(extension,E_SOURCE_EXTENSION_CALENDAR) ? I_CAL_VEVENT_COMPONENT:!strcmp(extension,E_SOURCE_EXTENSION_TASK_LIST) ? I_CAL_VTODO_COMPONENT:I_CAL_VJOURNAL_COMPONENT;
}
static void hash_field(GChecksum *sum,const gchar *field) {
  const gchar *value=field ?: "";gchar length[32];g_snprintf(length,sizeof length,"%zu:",strlen(value));g_checksum_update(sum,(const guchar *)length,strlen(length));g_checksum_update(sum,(const guchar *)value,strlen(value));
}
CwcDavSyncContext *cwc_dav_sync_context_new(ESourceRegistry *registry,ESource *source,GError **error) {
  ICalComponentKind kind=cwc_dav_sync_source_kind(source);
  if(kind==I_CAL_NO_COMPONENT) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Select a CalDAV calendar, task list or journal list"));return NULL;}
  if(!e_source_registry_check_enabled(registry,source) || cwc_source_authorization_pending_get(source)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Enable and authorize this account before synchronizing"));return NULL;}
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  if(!settings->url || !*settings->url) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The calendar collection address is missing"));return NULL;}
  g_autoptr(CwcDavSyncContext) c=g_new0(CwcDavSyncContext,1);c->source=e_source_dup_uid(source);c->collection=g_strdup(settings->url);c->kind=kind;
  g_autoptr(GChecksum) sum=g_checksum_new(G_CHECKSUM_SHA256);g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);g_autoptr(ESource) current=g_object_ref(source);
  while(current) {
    const gchar *uid=e_source_get_uid(current);
    if(!g_hash_table_add(seen,g_strdup(uid)) || g_hash_table_size(seen)>64) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The account hierarchy is invalid"));return NULL;}
    g_autoptr(CwcSourceSettings) entry=cwc_source_settings_read(registry,current);g_autofree gchar *parent=e_source_dup_parent(current);
    const gchar *extension=cwc_source_selectable_extension(current);g_autofree gchar *backend=extension ? e_source_backend_dup_backend_name(e_source_get_extension(current,extension)):NULL;
    ESourceAuthentication *auth=e_source_get_extension(current,E_SOURCE_EXTENSION_AUTHENTICATION);g_autofree gchar *user=e_source_authentication_dup_user(auth),*method=e_source_authentication_dup_method(auth),*host=e_source_authentication_dup_host(auth),*port=g_strdup_printf("%u",e_source_authentication_get_port(auth));
    g_autofree gchar *identity=e_source_has_extension(current,E_SOURCE_EXTENSION_COLLECTION) ? e_source_collection_dup_identity(e_source_get_extension(current,E_SOURCE_EXTENSION_COLLECTION)):NULL;
    const gchar *fields[]={uid,entry->url,parent,extension,backend,user,method,host,port,identity};for(guint i=0;i<G_N_ELEMENTS(fields);i++) hash_field(sum,fields[i]);
    g_clear_object(&current);if(parent && *parent) {current=e_source_registry_ref_source(registry,parent);if(!current) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("The calendar account was removed"));return NULL;}}
  }
  c->binding=g_strdup(g_checksum_get_string(sum));return g_steal_pointer(&c);
}
gboolean cwc_dav_sync_context_check(ESourceRegistry *registry,const CwcDavSyncContext *c,GError **error) {
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,c->source);if(!source) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("Calendar source was removed"));return FALSE;}
  g_autoptr(CwcDavSyncContext) current=cwc_dav_sync_context_new(registry,source,error);if(!current) return FALSE;
  if(g_strcmp0(c->binding,current->binding) || c->kind!=current->kind || g_strcmp0(c->collection,current->collection)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG,_("The calendar connection changed during synchronization"));return FALSE;}
  return TRUE;
}
static gboolean same_inventory(const CwcDavDelta *a,const CwcDavDelta *b) {
  if(!a->token || g_hash_table_size(a->changes)!=g_hash_table_size(b->changes)) return FALSE;
  GHashTableIter iter;gpointer key,value;g_hash_table_iter_init(&iter,a->changes);while(g_hash_table_iter_next(&iter,&key,&value)) if(g_strcmp0(value,g_hash_table_lookup(b->changes,key))) return FALSE;return TRUE;
}
static CwcDavSyncResult *synchronize(ESourceRegistry *registry,ESource *source,CwcDavSyncContext *context,CwcDavSyncState *state,GCancellable *cancel,GError **error) {
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,cancel,error);if(!session) return NULL;
  CwcDavComponents components;
  if(!cwc_dav_components_read(session,context->collection,&components,cancel,error)) return NULL;
  guint32 required=context->kind==I_CAL_VEVENT_COMPONENT ? E_WEBDAV_RESOURCE_SUPPORTS_EVENTS:context->kind==I_CAL_VTODO_COMPONENT ? E_WEBDAV_RESOURCE_SUPPORTS_TASKS:E_WEBDAV_RESOURCE_SUPPORTS_MEMOS;
  if(!components.calendar || (components.known && !(components.supports & required))) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("This collection does not support the selected calendar component"));return NULL;}
  const CwcDavDelta *previous=cwc_dav_sync_state_snapshot(state);g_autoptr(GError) local=NULL;
  g_autoptr(CwcDavDelta) delta=cwc_dav_delta_fetch(session,context->collection,previous->token,cancel,&local);
  const gchar *condition=e_webdav_session_get_last_dav_error_code(session);
  gboolean fallback=!delta && (g_error_matches(local,E_SOUP_SESSION_ERROR,405) || g_error_matches(local,E_SOUP_SESSION_ERROR,501) || (g_error_matches(local,E_SOUP_SESSION_ERROR,403) && condition && strstr(condition,"[supported-report]")));
  if(!delta && !fallback) {g_propagate_error(error,g_steal_pointer(&local));return NULL;}
  g_autoptr(ECalClient) client=context->kind==I_CAL_VEVENT_COMPONENT ? cwc_calendar_connect(source,cancel,error):cwc_records_connect(source,context->kind,cancel,error);if(!client) return NULL;
  if(fallback) {
    if(!cwc_dav_sync_context_check(registry,context,error) || !e_client_refresh_sync(E_CLIENT(client),cancel,error)) return NULL;
    CwcDavSyncResult *result=g_new0(CwcDavSyncResult,1);result->fallback=TRUE;return result;
  }
  g_autoptr(CwcDavDelta) candidate=cwc_dav_delta_apply(previous,delta,error);if(!candidate) return NULL;
  guint downloaded=g_hash_table_size(candidate->changes)-(candidate->identities ? g_hash_table_size(candidate->identities):0);
  if(!cwc_dav_sync_identify(session,context->collection,candidate,cancel,error)) return NULL;
  gboolean matches=FALSE;if(!cwc_dav_sync_cache_matches(candidate,client,cancel,&matches,error)) return NULL;
  gboolean refreshed=!matches;
  if(!matches && !e_client_refresh_sync(E_CLIENT(client),cancel,error)) return NULL;
  gint64 deadline=g_get_monotonic_time()+MAX(5u,cwc_source_timeout_get(source))*G_TIME_SPAN_SECOND;
  while(!matches) {
    if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
    if(!cwc_dav_sync_context_check(registry,context,error) || !cwc_dav_sync_cache_matches(candidate,client,cancel,&matches,error)) return NULL;
    if(matches) break;
    if(g_get_monotonic_time()>=deadline) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_TIMED_OUT,_("The calendar cache has not confirmed the synchronized resources"));return NULL;}
    g_usleep(50000);
  }
  if((cancel && g_cancellable_set_error_if_cancelled(cancel,error)) || !cwc_dav_sync_context_check(registry,context,error)) return NULL;
  gboolean changed=refreshed || !same_inventory(previous,candidate);
  if(!cwc_dav_sync_state_commit(state,candidate,cancel,error)) return NULL;
  CwcDavSyncResult *result=g_new0(CwcDavSyncResult,1);result->changed=changed;result->resources=g_hash_table_size(candidate->changes);result->downloaded=downloaded;return result;
}

CwcDavSyncResult *cwc_dav_sync_source(ESourceRegistry *registry,ESource *source,GCancellable *cancel,GError **error) {
  if(cancel && g_cancellable_set_error_if_cancelled(cancel,error)) return NULL;
  g_autoptr(CwcDavSyncContext) context=cwc_dav_sync_context_new(registry,source,error);
  if(!context || !cwc_dav_sync_context_check(registry,context,error)) return NULL;
  g_autoptr(CwcDavSyncState) state=cwc_dav_sync_state_open(context->source,context->binding,context->collection,cancel,error);if(!state) return NULL;
  g_autoptr(GError) failure=NULL;
  CwcDavSyncResult *result=synchronize(registry,source,context,state,cancel,&failure);
  if(!result && !failure) g_set_error_literal(&failure,G_IO_ERROR,G_IO_ERROR_FAILED,_("Calendar is unavailable"));
  /* A cancelled or obsolete worker preserves the last completed observation. */
  if(!(cancel && g_cancellable_is_cancelled(cancel)) && !g_error_matches(failure,G_IO_ERROR,G_IO_ERROR_CANCELLED) && cwc_dav_sync_context_check(registry,context,NULL))
    cwc_dav_sync_state_set_error(state,failure,cancel,NULL);
  if(failure) g_propagate_error(error,g_steal_pointer(&failure));
  return result;
}
