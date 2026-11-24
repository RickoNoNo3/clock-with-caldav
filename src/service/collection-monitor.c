/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "service/collection-monitor.h"
#include "backends/dav-sync-source.h"
#include "backends/source-settings.h"
#include <glib/gi18n-lib.h>
#include <string.h>
typedef struct {
  gchar *signature,*account;
  GCancellable *cancel;
  GError *error;
  gint64 due,interval,updated;
  guint failures;
  guint64 generation;
  gboolean automatic,manual;
} Entry;
typedef struct {guint failures;gint64 due;} AccountThrottle;
struct _CwcCollectionMonitor {
  GObject parent;
  ESourceRegistry *registry;
  GNetworkMonitor *network;
  GHashTable *sources,*accounts;
  guint timer,wake,running;
  guint64 generation;
  gboolean stopped,online,scan;
};
G_DEFINE_TYPE(CwcCollectionMonitor,cwc_collection_monitor,G_TYPE_OBJECT)
typedef struct { GWeakRef monitor; ESourceRegistry *registry; GCancellable *cancel; gchar *uid,*signature; guint64 generation; } Work;
typedef struct { gboolean changed; gint64 updated; } Result;
static void entry_free(gpointer data) { Entry *e=data; if(e->cancel) g_cancellable_cancel(e->cancel); g_clear_object(&e->cancel); g_clear_error(&e->error); g_free(e->signature); g_free(e->account); g_free(e); }
static void work_free(gpointer data) { Work *w=data; g_weak_ref_clear(&w->monitor); g_object_unref(w->registry); g_object_unref(w->cancel); g_free(w->uid); g_free(w->signature); g_free(w); }
static gboolean remote(ESource *source) {return cwc_dav_sync_source_kind(source)!=I_CAL_NO_COMPONENT && !cwc_source_authorization_pending_get(source);}
gchar *cwc_collection_monitor_account_id(ESourceRegistry *registry,ESource *source) {
  g_return_val_if_fail(E_IS_SOURCE_REGISTRY(registry) && E_IS_SOURCE(source),NULL);
  g_autoptr(ESource) current=g_object_ref(source);g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  for(guint depth=0;depth<64;depth++) {
    const gchar *uid=e_source_get_uid(current);if(!uid || !g_hash_table_add(seen,g_strdup(uid))) break;
    g_autofree gchar *parent=e_source_dup_parent(current);if(!parent || !*parent) break;
    ESource *next=e_source_registry_ref_source(registry,parent);if(!next) break;
    g_clear_object(&current);current=next;
  }
  return e_source_dup_uid(current);
}
guint cwc_collection_monitor_account_retry_seconds(guint failures) {if(!failures) return 0;return MIN(300u,5u << MIN(failures-1,6u));}
static gboolean account_retryable(const GError *error) {
  if(!error) return FALSE;
  if(error->domain==G_IO_ERROR) switch(error->code) {
    case G_IO_ERROR_TIMED_OUT:case G_IO_ERROR_HOST_NOT_FOUND:case G_IO_ERROR_HOST_UNREACHABLE:case G_IO_ERROR_NETWORK_UNREACHABLE:case G_IO_ERROR_CONNECTION_REFUSED:case G_IO_ERROR_CONNECTION_CLOSED:case G_IO_ERROR_NOT_CONNECTED:return TRUE;
    default:break;
  }
  if(g_error_matches(error,E_CLIENT_ERROR,E_CLIENT_ERROR_REPOSITORY_OFFLINE)) return TRUE;
  return error->domain==E_SOUP_SESSION_ERROR && (error->code==408 || error->code==429 || (error->code>=500 && error->code<600));
}
static gchar *signature(ESourceRegistry *registry,ESource *source,CwcSourceSettings *settings) {
  g_autoptr(CwcDavSyncContext) context=cwc_dav_sync_context_new(registry,source,NULL);
  if(!context) return NULL;
  g_autoptr(GChecksum) sum=g_checksum_new(G_CHECKSUM_SHA256);
  g_autofree gchar *flags=g_strdup_printf("%u:%u:%u:%u:%u:%u:%u:%u:%u:%u",settings->refresh_enabled,settings->refresh_minutes,settings->timeout,settings->proxy.mode,settings->proxy.policy_managed,settings->proxy.policy_follow,settings->proxy.policy_override,settings->proxy.http_port,settings->proxy.https_port,settings->proxy.socks_port);
  const gchar *fields[]={context->binding,flags,settings->proxy.uid,settings->proxy.http_host,settings->proxy.https_host,settings->proxy.socks_host,settings->proxy.pac_url,settings->proxy.ignore_hosts};
  for(guint i=0;i<G_N_ELEMENTS(fields);i++) {const gchar *value=fields[i] ?: "";gchar length[32];g_snprintf(length,sizeof length,"%zu:",strlen(value));g_checksum_update(sum,(const guchar *)length,strlen(length));g_checksum_update(sum,(const guchar *)value,strlen(value));}
  return g_strdup(g_checksum_get_string(sum));
}
static void run(GTask *task,gpointer object G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data;g_autoptr(GError) error=NULL;g_autoptr(CwcSourceSettings) settings=NULL;g_autofree gchar *key=NULL;g_autoptr(ESource) source=e_source_registry_ref_source(w->registry,w->uid);
  if(!source || !remote(source) || !e_source_registry_check_enabled(w->registry,source)) goto cancelled;
  settings=cwc_source_settings_read(w->registry,source);key=signature(w->registry,source,settings);
  if(g_strcmp0(key,w->signature)) goto cancelled;
  CwcDavSyncResult *sync=cwc_dav_sync_source(w->registry,source,cancel,&error);
  if(!sync) {if(!error) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_FAILED,_("Calendar is unavailable"));g_task_return_error(task,g_steal_pointer(&error));return;}
  Result *result=g_new0(Result,1);result->changed=sync->changed;result->updated=g_get_real_time()/G_USEC_PER_SEC;g_free(sync);g_task_return_pointer(task,result,g_free);return;
cancelled:
  g_task_return_new_error(task,G_IO_ERROR,G_IO_ERROR_CANCELLED,"%s",_("Operation was cancelled"));
}
static gboolean tick(gpointer);
static void finished(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  Work *w=g_task_get_task_data(G_TASK(result)); g_autoptr(CwcCollectionMonitor) self=g_weak_ref_get(&w->monitor); g_autoptr(GError) error=NULL; g_autofree Result *reply=g_task_propagate_pointer(G_TASK(result),&error);
  if(!self || self->stopped) return;
  self->running--; Entry *e=g_hash_table_lookup(self->sources,w->uid);
  if(e && e->cancel==w->cancel) g_clear_object(&e->cancel);
  if(e && e->generation==w->generation && !g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {
    g_clear_error(&e->error); e->manual=FALSE;
    gint64 now=g_get_monotonic_time();AccountThrottle *account=e->account ? g_hash_table_lookup(self->accounts,e->account):NULL;
    if(reply) { e->failures=0; e->updated=reply->updated; e->due=now+e->interval;if(account && account->due<=now) g_hash_table_remove(self->accounts,e->account); }
    else {
      e->error=g_error_copy(error); e->failures=MIN(e->failures+1,7u);
      gint64 delay=g_error_matches(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED) ? MAX(e->interval,300*G_TIME_SPAN_SECOND):MIN(300u,5u << (e->failures-1))*G_TIME_SPAN_SECOND;
      e->due=now+delay;
      if(account_retryable(error) && e->account) {
        account=g_hash_table_lookup(self->accounts,e->account);
        if(!account) {account=g_new0(AccountThrottle,1);g_hash_table_insert(self->accounts,g_strdup(e->account),account);}
        account->failures=MIN(account->failures+1,7u);
        gint64 shared_delay=cwc_collection_monitor_account_retry_seconds(account->failures)*G_TIME_SPAN_SECOND;
        account->due=MAX(account->due,now+shared_delay);e->due=MAX(e->due,account->due);
      }
    }
    g_signal_emit_by_name(self,"updated",w->uid,reply && reply->changed);
  }
  tick(self);
}
static void invalidate(CwcCollectionMonitor *self,Entry *e) { e->generation=++self->generation; if(e->cancel) g_cancellable_cancel(e->cancel); e->due=0; }
static void scan(CwcCollectionMonitor *self) {
  g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  g_autoptr(GHashTable) seen_accounts=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  GList *sources=e_source_registry_list_sources(self->registry,NULL);
  for(GList *it=sources;it;it=it->next) {
    ESource *source=it->data; if(!remote(source) || !e_source_registry_check_enabled(self->registry,source)) continue;
    const gchar *uid=e_source_get_uid(source);
    g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(self->registry,source); g_autofree gchar *key=signature(self->registry,source,settings),*account=cwc_collection_monitor_account_id(self->registry,source); if(!key || !account) continue; g_hash_table_add(seen,g_strdup(uid));g_hash_table_add(seen_accounts,g_strdup(account)); Entry *e=g_hash_table_lookup(self->sources,uid);
    if(!e) { e=g_new0(Entry,1); g_hash_table_insert(self->sources,g_strdup(uid),e); }
    if(g_strcmp0(e->signature,key) || g_strcmp0(e->account,account)) { invalidate(self,e); g_free(e->signature); e->signature=g_strdup(key);g_free(e->account);e->account=g_strdup(account); e->failures=0; e->manual=FALSE; g_clear_error(&e->error); }
    e->automatic=settings->refresh_enabled; e->interval=(gint64)MAX(1u,settings->refresh_minutes)*60*G_TIME_SPAN_SECOND;
  }
  g_list_free_full(sources,g_object_unref);
  GHashTableIter iter; gpointer key; g_hash_table_iter_init(&iter,self->sources); while(g_hash_table_iter_next(&iter,&key,NULL)) if(!g_hash_table_contains(seen,key)) g_hash_table_iter_remove(&iter);
  g_hash_table_iter_init(&iter,self->accounts);while(g_hash_table_iter_next(&iter,&key,NULL)) if(!g_hash_table_contains(seen_accounts,key)) g_hash_table_iter_remove(&iter);
  self->scan=FALSE;
}
static gboolean tick(gpointer data) {
  CwcCollectionMonitor *self=data; if(self->stopped) return G_SOURCE_REMOVE;
  if(self->scan) scan(self);
  if(!self->online) return G_SOURCE_CONTINUE;
  GHashTableIter iter; gpointer key,value; g_hash_table_iter_init(&iter,self->sources);
  while(self->running<4 && g_hash_table_iter_next(&iter,&key,&value)) {
    Entry *e=value;gint64 now=g_get_monotonic_time();AccountThrottle *account=e->account ? g_hash_table_lookup(self->accounts,e->account):NULL;
    if(account && account->due<=now) {account->due=0;account->failures=0;}
    if(e->cancel || (!e->automatic && !e->manual) || e->due>now || (account && account->due>now)) continue;
    e->cancel=g_cancellable_new(); e->generation=++self->generation; self->running++;
    Work *w=g_new0(Work,1); w->registry=g_object_ref(self->registry); w->cancel=g_object_ref(e->cancel); w->uid=g_strdup(key); w->signature=g_strdup(e->signature); w->generation=e->generation; g_weak_ref_init(&w->monitor,self);
    g_autoptr(GTask) task=g_task_new(NULL,e->cancel,finished,NULL); g_task_set_task_data(task,w,work_free); g_task_run_in_thread(task,run);
  }
  return G_SOURCE_CONTINUE;
}
static gboolean wake(gpointer data) { CwcCollectionMonitor *self=data; self->wake=0; tick(self); return G_SOURCE_REMOVE; }
static void schedule(CwcCollectionMonitor *self) { if(!self->stopped && !self->wake) self->wake=g_timeout_add(250,wake,self); }
static void source_changed(ESourceRegistry *registry G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED,CwcCollectionMonitor *self) {
  self->scan=TRUE;schedule(self);
}
static void network_changed(GNetworkMonitor *network G_GNUC_UNUSED,gboolean available,CwcCollectionMonitor *self) {
  self->online=available; GHashTableIter iter; gpointer value; g_hash_table_iter_init(&iter,self->sources); while(g_hash_table_iter_next(&iter,NULL,&value)) invalidate(self,value); schedule(self);
}
void cwc_collection_monitor_refresh(CwcCollectionMonitor *self) {
  if(self->stopped) return;
  scan(self); GHashTableIter iter; gpointer value; g_hash_table_iter_init(&iter,self->sources); while(g_hash_table_iter_next(&iter,NULL,&value)) { Entry *e=value; e->manual=TRUE; invalidate(self,e); } schedule(self);
}
GError *cwc_collection_monitor_dup_error(CwcCollectionMonitor *self,const gchar *uid) { Entry *e=g_hash_table_lookup(self->sources,uid); return e && e->error ? g_error_copy(e->error):NULL; }
gint64 cwc_collection_monitor_updated(CwcCollectionMonitor *self,const gchar *uid) { Entry *e=g_hash_table_lookup(self->sources,uid); return e ? e->updated:0; }
void cwc_collection_monitor_stop(CwcCollectionMonitor *self) {
  if(self->stopped) return;
  self->stopped=TRUE; if(self->timer) { g_source_remove(self->timer); self->timer=0; } if(self->wake) { g_source_remove(self->wake); self->wake=0; }
  g_signal_handlers_disconnect_by_data(self->registry,self); g_signal_handlers_disconnect_by_data(self->network,self); g_hash_table_remove_all(self->sources);
}
static void dispose(GObject *object) {
  CwcCollectionMonitor *self=CWC_COLLECTION_MONITOR(object); cwc_collection_monitor_stop(self); g_clear_object(&self->registry); g_clear_object(&self->network); g_clear_pointer(&self->sources,g_hash_table_unref);g_clear_pointer(&self->accounts,g_hash_table_unref); G_OBJECT_CLASS(cwc_collection_monitor_parent_class)->dispose(object);
}
static void cwc_collection_monitor_class_init(CwcCollectionMonitorClass *klass) { G_OBJECT_CLASS(klass)->dispose=dispose; g_signal_new("updated",G_TYPE_FROM_CLASS(klass),G_SIGNAL_RUN_LAST,0,NULL,NULL,NULL,G_TYPE_NONE,2,G_TYPE_STRING,G_TYPE_BOOLEAN); }
static void cwc_collection_monitor_init(CwcCollectionMonitor *self) { self->sources=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,entry_free);self->accounts=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free); }
CwcCollectionMonitor *cwc_collection_monitor_new(ESourceRegistry *registry) {
  CwcCollectionMonitor *self=g_object_new(CWC_TYPE_COLLECTION_MONITOR,NULL); self->registry=g_object_ref(registry); self->network=g_object_ref(g_network_monitor_get_default()); self->online=g_network_monitor_get_network_available(self->network); self->scan=TRUE;
  const gchar *signals[]={"source-added","source-removed","source-changed","source-enabled","source-disabled"}; for(guint i=0;i<G_N_ELEMENTS(signals);i++) g_signal_connect(registry,signals[i],G_CALLBACK(source_changed),self);
  g_signal_connect(self->network,"network-changed",G_CALLBACK(network_changed),self); self->timer=g_timeout_add_seconds(1,tick,self); g_source_set_name_by_id(self->timer,"cwc-collection-monitor"); schedule(self); return self;
}
