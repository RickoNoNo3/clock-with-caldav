/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "service/inbox-monitor.h"
#include "backends/inbox-cache.h"
#include "backends/source-settings.h"
#include <glib/gi18n-lib.h>
#include <string.h>
typedef struct {
  gchar *signature;
  GCancellable *cancel;
  GError *error;
  gint64 due,interval,updated;
  guint failures;
  guint64 generation;
  gboolean automatic,manual;
} Entry;
struct _CwcInboxMonitor {
  GObject parent;
  ESourceRegistry *registry;
  GNetworkMonitor *network;
  GHashTable *sources;
  guint timer,wake,running;
  guint64 generation;
  gboolean stopped,online,scan;
};
G_DEFINE_TYPE(CwcInboxMonitor,cwc_inbox_monitor,G_TYPE_OBJECT)
typedef struct { GWeakRef monitor; ESourceRegistry *registry; GCancellable *cancel; gchar *uid,*signature; guint64 generation; } Work;
typedef struct { gboolean changed; gint64 updated; } Result;
static void entry_free(gpointer data) { Entry *e=data; if(e->cancel) g_cancellable_cancel(e->cancel); g_clear_object(&e->cancel); g_clear_error(&e->error); g_free(e->signature); g_free(e); }
static void work_free(gpointer data) { Work *w=data; g_weak_ref_clear(&w->monitor); g_object_unref(w->registry); g_object_unref(w->cancel); g_free(w->uid); g_free(w->signature); g_free(w); }
static gboolean remote(ESource *source) {
  if(!e_source_has_extension(source,E_SOURCE_EXTENSION_CALENDAR) || !e_source_has_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND)) return FALSE;
  g_autofree gchar *backend=e_source_backend_dup_backend_name(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR));
  return !g_strcmp0(backend,"caldav");
}
static gchar *signature(ESource *source,CwcSourceSettings *settings) {
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);
  g_autofree gchar *parent=e_source_dup_parent(source),*method=e_source_authentication_dup_method(auth);
  g_autofree gchar *text=g_strdup_printf("%zu:%s%zu:%s%zu:%s%zu:%s:%u:%u:%u",strlen(settings->url ?: ""),settings->url ?: "",strlen(settings->user ?: ""),settings->user ?: "",strlen(parent ?: ""),parent ?: "",strlen(method ?: ""),method ?: "",settings->refresh_enabled,settings->refresh_minutes,settings->timeout);
  return g_compute_checksum_for_string(G_CHECKSUM_SHA256,text,-1);
}
static gboolean same_messages(CwcInboxCopy *a,CwcInboxCopy *b) {
  if(!a || !b || a->messages->len!=b->messages->len) return FALSE;
  g_autoptr(GHashTable) by_href=g_hash_table_new(g_str_hash,g_str_equal);
  for(guint i=0;i<a->messages->len;i++) { CwcInboxMessage *m=a->messages->pdata[i]; g_hash_table_insert(by_href,m->href,m); }
  for(guint i=0;i<b->messages->len;i++) {
    CwcInboxMessage *m=b->messages->pdata[i],*old=g_hash_table_lookup(by_href,m->href);
    if(!old || g_strcmp0(m->principal,old->principal) || g_strcmp0(m->inbox,old->inbox) || g_strcmp0(m->etag,old->etag) || g_strcmp0(m->text,old->text) || g_strcmp0(m->error ? m->error->message:NULL,old->error ? old->error->message:NULL)) return FALSE;
  }
  return TRUE;
}
static void run(GTask *task,gpointer object G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data; gint64 started=g_get_monotonic_time(); g_autoptr(GError) error=NULL;
  g_autoptr(ESource) source=NULL,current=NULL; g_autoptr(CwcSourceSettings) settings=NULL,latest=NULL;
  g_autofree gchar *initial=NULL,*now=NULL; g_autoptr(CwcInboxCopy) before=NULL,after=NULL;
  g_autoptr(ECalClient) client=NULL; g_autoptr(GPtrArray) messages=NULL;
  source=e_source_registry_ref_source(w->registry,w->uid);
  if(!source || !remote(source) || !e_source_registry_check_enabled(w->registry,source)) goto cancelled;
  settings=cwc_source_settings_read(w->registry,source); initial=signature(source,settings);
  if(g_strcmp0(initial,w->signature)) goto cancelled;
  before=cwc_inbox_cache_read(w->uid,settings->url,settings->user,cancel,NULL);
  client=cwc_calendar_connect(source,cancel,&error);
  messages=client ? cwc_inbox_read(client,cancel,&error):NULL;
  if(!messages) goto failed;
  current=e_source_registry_ref_source(w->registry,w->uid);
  if(!current || !remote(current) || !e_source_registry_check_enabled(w->registry,current)) goto cancelled;
  latest=cwc_source_settings_read(w->registry,current); now=signature(current,latest);
  if(g_strcmp0(now,w->signature) || g_cancellable_is_cancelled(cancel)) goto cancelled;
  if(!cwc_inbox_cache_store_started(w->uid,settings->url,settings->user,messages,started,cancel,&error)) goto failed;
  after=cwc_inbox_cache_read(w->uid,settings->url,settings->user,cancel,&error);
  if(!after) goto failed;
  Result *result=g_new0(Result,1); result->changed=!same_messages(before,after); result->updated=after->saved_at; g_task_return_pointer(task,result,g_free); return;
cancelled:
  g_clear_error(&error); g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_CANCELLED,_("Operation was cancelled"));
failed:
  if(!error) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_FAILED,_("Calendar is unavailable"));
  g_task_return_error(task,g_steal_pointer(&error));
}
static gboolean tick(gpointer);
static void finished(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  Work *w=g_task_get_task_data(G_TASK(result)); g_autoptr(CwcInboxMonitor) self=g_weak_ref_get(&w->monitor); g_autoptr(GError) error=NULL; g_autofree Result *reply=g_task_propagate_pointer(G_TASK(result),&error);
  if(!self || self->stopped) return;
  self->running--; Entry *e=g_hash_table_lookup(self->sources,w->uid);
  if(e && e->cancel==w->cancel) g_clear_object(&e->cancel);
  if(e && e->generation==w->generation && !g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {
    g_clear_error(&e->error); e->manual=FALSE;
    if(reply) { e->failures=0; e->updated=reply->updated; e->due=g_get_monotonic_time()+e->interval; }
    else {
      e->error=g_error_copy(error); e->failures=MIN(e->failures+1,7u);
      gint64 delay=g_error_matches(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED) ? MAX(e->interval,300*G_TIME_SPAN_SECOND):MIN(300u,5u << (e->failures-1))*G_TIME_SPAN_SECOND;
      e->due=g_get_monotonic_time()+delay;
    }
    g_signal_emit_by_name(self,"updated",w->uid,reply && reply->changed);
  }
  tick(self);
}
static void invalidate(CwcInboxMonitor *self,Entry *e) { e->generation=++self->generation; if(e->cancel) g_cancellable_cancel(e->cancel); e->due=0; }
static void scan(CwcInboxMonitor *self) {
  g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  GList *sources=e_source_registry_list_enabled(self->registry,E_SOURCE_EXTENSION_CALENDAR);
  for(GList *it=sources;it;it=it->next) {
    ESource *source=it->data; if(!remote(source) || !e_source_registry_check_enabled(self->registry,source)) continue;
    const gchar *uid=e_source_get_uid(source); g_hash_table_add(seen,g_strdup(uid));
    g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(self->registry,source); g_autofree gchar *key=signature(source,settings); Entry *e=g_hash_table_lookup(self->sources,uid);
    if(!e) { e=g_new0(Entry,1); g_hash_table_insert(self->sources,g_strdup(uid),e); }
    if(g_strcmp0(e->signature,key)) { invalidate(self,e); g_free(e->signature); e->signature=g_strdup(key); e->failures=0; e->manual=FALSE; g_clear_error(&e->error); }
    e->automatic=settings->refresh_enabled; e->interval=(gint64)MAX(1u,settings->refresh_minutes)*60*G_TIME_SPAN_SECOND;
  }
  g_list_free_full(sources,g_object_unref);
  GHashTableIter iter; gpointer key; g_hash_table_iter_init(&iter,self->sources); while(g_hash_table_iter_next(&iter,&key,NULL)) if(!g_hash_table_contains(seen,key)) g_hash_table_iter_remove(&iter);
  self->scan=FALSE;
}
static gboolean tick(gpointer data) {
  CwcInboxMonitor *self=data; if(self->stopped) return G_SOURCE_REMOVE;
  if(self->scan) scan(self);
  if(!self->online) return G_SOURCE_CONTINUE;
  GHashTableIter iter; gpointer key,value; g_hash_table_iter_init(&iter,self->sources);
  while(self->running<4 && g_hash_table_iter_next(&iter,&key,&value)) {
    Entry *e=value; if(e->cancel || (!e->automatic && !e->manual) || e->due>g_get_monotonic_time()) continue;
    e->cancel=g_cancellable_new(); e->generation=++self->generation; self->running++;
    Work *w=g_new0(Work,1); w->registry=g_object_ref(self->registry); w->cancel=g_object_ref(e->cancel); w->uid=g_strdup(key); w->signature=g_strdup(e->signature); w->generation=e->generation; g_weak_ref_init(&w->monitor,self);
    g_autoptr(GTask) task=g_task_new(NULL,e->cancel,finished,NULL); g_task_set_task_data(task,w,work_free); g_task_run_in_thread(task,run);
  }
  return G_SOURCE_CONTINUE;
}
static gboolean wake(gpointer data) { CwcInboxMonitor *self=data; self->wake=0; tick(self); return G_SOURCE_REMOVE; }
static void schedule(CwcInboxMonitor *self) { if(!self->stopped && !self->wake) self->wake=g_timeout_add(250,wake,self); }
static gboolean related(CwcInboxMonitor *self,const gchar *uid,ESource *ancestor) {
  g_autoptr(ESource) source=e_source_registry_ref_source(self->registry,uid);
  while(source) { if(e_source_equal(source,ancestor)) return TRUE; g_autofree gchar *parent=e_source_dup_parent(source); ESource *next=parent && *parent ? e_source_registry_ref_source(self->registry,parent):NULL; g_object_unref(g_steal_pointer(&source)); source=next; }
  return FALSE;
}
static void source_changed(ESourceRegistry *registry G_GNUC_UNUSED,ESource *source,CwcInboxMonitor *self) {
  GHashTableIter iter; gpointer key,value; g_hash_table_iter_init(&iter,self->sources); while(g_hash_table_iter_next(&iter,&key,&value)) if(!g_strcmp0(key,e_source_get_uid(source)) || related(self,key,source)) invalidate(self,value);
  self->scan=TRUE; schedule(self);
}
static void network_changed(GNetworkMonitor *network G_GNUC_UNUSED,gboolean available,CwcInboxMonitor *self) {
  self->online=available; GHashTableIter iter; gpointer value; g_hash_table_iter_init(&iter,self->sources); while(g_hash_table_iter_next(&iter,NULL,&value)) invalidate(self,value); schedule(self);
}
void cwc_inbox_monitor_refresh(CwcInboxMonitor *self) {
  if(self->stopped) return;
  scan(self); GHashTableIter iter; gpointer value; g_hash_table_iter_init(&iter,self->sources); while(g_hash_table_iter_next(&iter,NULL,&value)) { Entry *e=value; e->manual=TRUE; invalidate(self,e); } schedule(self);
}
GError *cwc_inbox_monitor_dup_error(CwcInboxMonitor *self,const gchar *uid) { Entry *e=g_hash_table_lookup(self->sources,uid); return e && e->error ? g_error_copy(e->error):NULL; }
gint64 cwc_inbox_monitor_updated(CwcInboxMonitor *self,const gchar *uid) { Entry *e=g_hash_table_lookup(self->sources,uid); return e ? e->updated:0; }
void cwc_inbox_monitor_stop(CwcInboxMonitor *self) {
  if(self->stopped) return;
  self->stopped=TRUE; if(self->timer) { g_source_remove(self->timer); self->timer=0; } if(self->wake) { g_source_remove(self->wake); self->wake=0; }
  g_signal_handlers_disconnect_by_data(self->registry,self); g_signal_handlers_disconnect_by_data(self->network,self); g_hash_table_remove_all(self->sources);
}
static void dispose(GObject *object) {
  CwcInboxMonitor *self=CWC_INBOX_MONITOR(object); cwc_inbox_monitor_stop(self); g_clear_object(&self->registry); g_clear_object(&self->network); g_clear_pointer(&self->sources,g_hash_table_unref); G_OBJECT_CLASS(cwc_inbox_monitor_parent_class)->dispose(object);
}
static void cwc_inbox_monitor_class_init(CwcInboxMonitorClass *klass) { G_OBJECT_CLASS(klass)->dispose=dispose; g_signal_new("updated",G_TYPE_FROM_CLASS(klass),G_SIGNAL_RUN_LAST,0,NULL,NULL,NULL,G_TYPE_NONE,2,G_TYPE_STRING,G_TYPE_BOOLEAN); }
static void cwc_inbox_monitor_init(CwcInboxMonitor *self) { self->sources=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,entry_free); }
CwcInboxMonitor *cwc_inbox_monitor_new(ESourceRegistry *registry) {
  CwcInboxMonitor *self=g_object_new(CWC_TYPE_INBOX_MONITOR,NULL); self->registry=g_object_ref(registry); self->network=g_object_ref(g_network_monitor_get_default()); self->online=g_network_monitor_get_network_available(self->network); self->scan=TRUE;
  const gchar *signals[]={"source-added","source-removed","source-changed","source-enabled","source-disabled"}; for(guint i=0;i<G_N_ELEMENTS(signals);i++) g_signal_connect(registry,signals[i],G_CALLBACK(source_changed),self);
  g_signal_connect(self->network,"network-changed",G_CALLBACK(network_changed),self); self->timer=g_timeout_add_seconds(1,tick,self); g_source_set_name_by_id(self->timer,"cwc-inbox-monitor"); schedule(self); return self;
}
