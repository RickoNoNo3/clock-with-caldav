/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/watch.h"
#include "backends/records.h"
#include "backends/source-settings.h"
#include <glib/gi18n-lib.h>
#include <string.h>
typedef struct {
  CwcCalendarWatch *owner;
  gchar *uid,*binding;
  ECalClient *client;
  ESource *source;
  ECalClientView *view;
  GCancellable *cancel;
  guint64 generation;
  guint failures;
  gint64 retry_at;
  gboolean failed;
} Entry;
struct _CwcCalendarWatch {
  GObject parent;
  ICalComponentKind kind;
  ESourceRegistry *registry;
  GNetworkMonitor *network;
  GHashTable *sources;
  GCancellable *cancel;
  guint timer,wake,notify,running;
  guint64 generation;
  gboolean stopped,scan,opening; gint64 registry_retry; guint registry_failures;
};
G_DEFINE_TYPE(CwcCalendarWatch,cwc_calendar_watch,G_TYPE_OBJECT)
typedef struct { GWeakRef watch; ESourceRegistry *registry; gchar *uid,*binding; GCancellable *cancel; guint64 generation; ICalComponentKind kind; } Work;
typedef struct { ECalClient *client; ECalClientView *view; } Subscription;
static void subscription_free(gpointer data) { Subscription *s=data; g_clear_object(&s->view); g_clear_object(&s->client); g_free(s); }
static void close_view(Entry *e) {
  if(e->view) g_signal_handlers_disconnect_by_data(e->view,e);
  if(e->client) g_signal_handlers_disconnect_by_data(e->client,e);
  g_clear_object(&e->view); g_clear_object(&e->client);
}
static void entry_free(gpointer data) { Entry *e=data; if(e->cancel) g_cancellable_cancel(e->cancel); close_view(e); if(e->source) g_signal_handlers_disconnect_by_data(e->source,e); g_clear_object(&e->source); g_clear_object(&e->cancel); g_free(e->uid); g_free(e->binding); g_free(e); }
static void work_free(gpointer data) { Work *w=data; g_weak_ref_clear(&w->watch); g_clear_object(&w->registry); g_clear_object(&w->cancel); g_free(w->uid); g_free(w->binding); g_free(w); }
static gboolean notify(gpointer data) { CwcCalendarWatch *self=data; self->notify=0; if(!self->stopped) g_signal_emit_by_name(self,"changed"); return G_SOURCE_REMOVE; }
static void changed(CwcCalendarWatch *self) {
  if(self->stopped) return;
  g_signal_emit_by_name(self,"invalidated");
  if(!self->notify) self->notify=g_timeout_add(200,notify,self);
}
static gchar *source_binding(ESourceRegistry *registry,ESource *source,ICalComponentKind kind) {
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source); ESourceBackend *backend=e_source_get_extension(source,kind==I_CAL_VEVENT_COMPONENT ? E_SOURCE_EXTENSION_CALENDAR:cwc_record_extension(kind));
  g_autofree gchar *name=e_source_backend_dup_backend_name(backend),*parent=e_source_dup_parent(source),*method=NULL;
  if(e_source_has_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION)) method=e_source_authentication_dup_method(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION));
  g_autoptr(GChecksum) sum=g_checksum_new(G_CHECKSUM_SHA256); const gchar *values[]={name ?: "",parent ?: "",settings->url ?: "",settings->user ?: "",method ?: "",NULL};
  for(guint i=0;values[i];i++) g_checksum_update(sum,(const guchar *)values[i],strlen(values[i])+1);
  return g_strdup(g_checksum_get_string(sum));
}
static void connect_source(GTask *task,gpointer object G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Work *w=data; g_autoptr(GError) error=NULL; g_autoptr(ESource) source=e_source_registry_ref_source(w->registry,w->uid); Subscription *subscription=g_new0(Subscription,1);
  if(!source || !e_source_has_extension(source,w->kind==I_CAL_VEVENT_COMPONENT ? E_SOURCE_EXTENSION_CALENDAR:cwc_record_extension(w->kind)) || !e_source_registry_check_enabled(w->registry,source)) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_CANCELLED,_("Operation was cancelled"));
  g_autofree gchar *binding=source && !error ? source_binding(w->registry,source,w->kind):NULL;
  if(!error && g_strcmp0(binding,w->binding)) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_CANCELLED,_("Operation was cancelled"));
  if(!error) subscription->client=w->kind==I_CAL_VEVENT_COMPONENT ? cwc_calendar_connect(source,cancel,&error):cwc_records_connect(source,w->kind,cancel,&error);
  if(subscription->client && !error) e_cal_client_get_view_sync(subscription->client,"#t",&subscription->view,cancel,&error);
  if(subscription->view && !error) {
    GSList *fields=NULL; fields=g_slist_append(fields,(gpointer)"UID"); fields=g_slist_append(fields,(gpointer)"RECURRENCE-ID");
    e_cal_client_view_set_fields_of_interest(subscription->view,fields,&error); g_slist_free(fields);
    if(!error) e_cal_client_view_set_flags(subscription->view,E_CAL_CLIENT_VIEW_FLAGS_NONE,&error);
    if(!error && !g_cancellable_set_error_if_cancelled(cancel,&error)) e_cal_client_view_start(subscription->view,&error);
  }
  if(!error) g_cancellable_set_error_if_cancelled(cancel,&error);
  if(error) { subscription_free(subscription); g_task_return_error(task,g_steal_pointer(&error)); }
  else g_task_return_pointer(task,subscription,subscription_free);
}
static gboolean tick(gpointer);
static void start_registry(CwcCalendarWatch *);
static void failed(Entry *e) { e->failed=TRUE; e->retry_at=g_get_monotonic_time()+G_TIME_SPAN_SECOND; changed(e->owner); }
static void objects_changed(ECalClientView *view G_GNUC_UNUSED,const GSList *objects,Entry *e) { if(objects) changed(e->owner); }
static void complete(ECalClientView *view G_GNUC_UNUSED,const GError *error,Entry *e) { if(error) failed(e); else changed(e->owner); }
static void client_state(EClient *client G_GNUC_UNUSED,GParamSpec *spec G_GNUC_UNUSED,Entry *e) {changed(e->owner);}
static void backend_died(EClient *client G_GNUC_UNUSED,Entry *e) { failed(e); }
static void connected(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  Work *w=g_task_get_task_data(G_TASK(result)); g_autoptr(CwcCalendarWatch) self=g_weak_ref_get(&w->watch); g_autoptr(GError) error=NULL; Subscription *subscription=g_task_propagate_pointer(G_TASK(result),&error);
  if(self && !self->stopped) {
    self->running--; Entry *e=g_hash_table_lookup(self->sources,w->uid);
    if(e && e->cancel==w->cancel) g_clear_object(&e->cancel);
    if(e && e->generation==w->generation) {
      if(subscription) {
        e->client=g_steal_pointer(&subscription->client); e->view=g_steal_pointer(&subscription->view); e->failures=0; e->failed=FALSE;
        g_signal_connect(e->view,"objects-added",G_CALLBACK(objects_changed),e); g_signal_connect(e->view,"objects-modified",G_CALLBACK(objects_changed),e); g_signal_connect(e->view,"objects-removed",G_CALLBACK(objects_changed),e); g_signal_connect(e->view,"complete",G_CALLBACK(complete),e); g_signal_connect(e->client,"backend-died",G_CALLBACK(backend_died),e);g_signal_connect(e->client,"notify::readonly",G_CALLBACK(client_state),e);g_signal_connect(e->client,"notify::online",G_CALLBACK(client_state),e);
        /* Requery after subscribing to include changes made during connection. */
        changed(self);
      } else { e->failures=MIN(e->failures+1,10u); e->retry_at=g_get_monotonic_time()+(gint64)MIN(300u,1u << (e->failures-1))*G_TIME_SPAN_SECOND; }
    }
    tick(self);
  }
  if(subscription) subscription_free(subscription);
}
static void invalidate(CwcCalendarWatch *self,Entry *e) { e->generation=++self->generation; if(e->cancel) g_cancellable_cancel(e->cancel); close_view(e); e->failed=FALSE; e->retry_at=0; }
static void scan(CwcCalendarWatch *self) {
  g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL); GList *sources=e_source_registry_list_enabled(self->registry,self->kind==I_CAL_VEVENT_COMPONENT ? E_SOURCE_EXTENSION_CALENDAR:cwc_record_extension(self->kind));
  for(GList *it=sources;it;it=it->next) {
    ESource *source=it->data; if(!e_source_registry_check_enabled(self->registry,source)) continue;
    const gchar *uid=e_source_get_uid(source); g_hash_table_add(seen,g_strdup(uid)); g_autofree gchar *binding=source_binding(self->registry,source,self->kind); Entry *e=g_hash_table_lookup(self->sources,uid);
    if(!e) {
      e=g_new0(Entry,1);e->owner=self;e->uid=g_strdup(uid);e->source=g_object_ref(source);
      g_signal_connect(e->source,"notify::connection-status",G_CALLBACK(client_state),e);
      g_hash_table_insert(self->sources,g_strdup(uid),e);
    }
    if(g_strcmp0(e->binding,binding)) { invalidate(self,e); g_free(e->binding); e->binding=g_strdup(binding); }
  }
  g_list_free_full(sources,g_object_unref); GHashTableIter iter; gpointer key; g_hash_table_iter_init(&iter,self->sources); while(g_hash_table_iter_next(&iter,&key,NULL)) if(!g_hash_table_contains(seen,key)) g_hash_table_iter_remove(&iter);
  self->scan=FALSE;
}
static gboolean tick(gpointer data) {
  CwcCalendarWatch *self=data; if(self->stopped) return G_SOURCE_REMOVE;
  if(!self->registry) { if(!self->opening && self->registry_retry<=g_get_monotonic_time()) start_registry(self); return G_SOURCE_CONTINUE; }
  if(self->scan) scan(self);
  GHashTableIter iter; gpointer key,value; g_hash_table_iter_init(&iter,self->sources);
  while(self->running<4 && g_hash_table_iter_next(&iter,&key,&value)) {
    Entry *e=value;
    if(e->failed && e->retry_at<=g_get_monotonic_time()) { close_view(e); e->failed=FALSE; }
    if(e->cancel || e->view || e->retry_at>g_get_monotonic_time()) continue;
    e->cancel=g_cancellable_new(); e->generation=++self->generation; self->running++;
    Work *w=g_new0(Work,1); g_weak_ref_init(&w->watch,self); w->kind=self->kind; w->registry=g_object_ref(self->registry); w->uid=g_strdup(key); w->binding=g_strdup(e->binding); w->generation=e->generation; w->cancel=g_object_ref(e->cancel);
    g_autoptr(GTask) task=g_task_new(NULL,e->cancel,connected,NULL); g_task_set_task_data(task,w,work_free); g_task_run_in_thread(task,connect_source);
  }
  return G_SOURCE_CONTINUE;
}
static gboolean wake(gpointer data) { CwcCalendarWatch *self=data; self->wake=0; tick(self); return G_SOURCE_REMOVE; }
static void schedule(CwcCalendarWatch *self) { if(!self->stopped && !self->wake) self->wake=g_timeout_add(250,wake,self); }
static void source_changed(ESourceRegistry *registry G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED,CwcCalendarWatch *self) { self->scan=TRUE; changed(self); schedule(self); }
static void network_changed(GNetworkMonitor *network G_GNUC_UNUSED,gboolean available,CwcCalendarWatch *self) {
  changed(self);
  if(!available) return;
  GHashTableIter iter; gpointer value; g_hash_table_iter_init(&iter,self->sources); while(g_hash_table_iter_next(&iter,NULL,&value)) { Entry *e=value; if(!e->view && !e->cancel) e->retry_at=0; } schedule(self);
}
static void credentials_required(ESourceRegistry *registry G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED,
  ESourceCredentialsReason reason G_GNUC_UNUSED,const gchar *certificate G_GNUC_UNUSED,
  GTlsCertificateFlags flags G_GNUC_UNUSED,const GError *error G_GNUC_UNUSED,CwcCalendarWatch *self) {
  changed(self);
}
static void open_registry(GTask *task,gpointer object G_GNUC_UNUSED,gpointer data G_GNUC_UNUSED,GCancellable *cancel) { g_autoptr(GError) error=NULL; ESourceRegistry *registry=cwc_registry_open(cancel,&error); if(registry) g_task_return_pointer(task,registry,g_object_unref); else g_task_return_error(task,g_steal_pointer(&error)); }
static void registry_ready(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  Work *w=g_task_get_task_data(G_TASK(result)); g_autoptr(CwcCalendarWatch) self=g_weak_ref_get(&w->watch); g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=g_task_propagate_pointer(G_TASK(result),&error);
  if(!self || self->stopped) return;
  self->opening=FALSE;
  if(!registry) { self->registry_failures=MIN(self->registry_failures+1,6u); self->registry_retry=g_get_monotonic_time()+(gint64)MIN(30u,1u << (self->registry_failures-1))*G_TIME_SPAN_SECOND; return; }
  self->registry=g_steal_pointer(&registry); self->scan=TRUE;
  const gchar *signals[]={"source-added","source-removed","source-changed","source-enabled","source-disabled"}; for(guint i=0;i<G_N_ELEMENTS(signals);i++) g_signal_connect(self->registry,signals[i],G_CALLBACK(source_changed),self);
  g_signal_connect(self->registry,"credentials-required",G_CALLBACK(credentials_required),self);
  tick(self);
}
static void start_registry(CwcCalendarWatch *self) {
  self->opening=TRUE; Work *w=g_new0(Work,1); g_weak_ref_init(&w->watch,self); g_autoptr(GTask) task=g_task_new(NULL,self->cancel,registry_ready,NULL); g_task_set_task_data(task,w,work_free); g_task_run_in_thread(task,open_registry);
}
static void dispose(GObject *object) {
  CwcCalendarWatch *self=CWC_CALENDAR_WATCH(object);
  if(self->stopped) { G_OBJECT_CLASS(cwc_calendar_watch_parent_class)->dispose(object); return; }
  self->stopped=TRUE; g_cancellable_cancel(self->cancel);
  if(self->timer) { g_source_remove(self->timer); self->timer=0; } if(self->wake) { g_source_remove(self->wake); self->wake=0; } if(self->notify) { g_source_remove(self->notify); self->notify=0; }
  if(self->registry) g_signal_handlers_disconnect_by_data(self->registry,self);
  g_signal_handlers_disconnect_by_data(self->network,self); g_hash_table_remove_all(self->sources); g_clear_pointer(&self->sources,g_hash_table_unref); g_clear_object(&self->registry); g_clear_object(&self->cancel); g_clear_object(&self->network);
  G_OBJECT_CLASS(cwc_calendar_watch_parent_class)->dispose(object);
}
static void cwc_calendar_watch_class_init(CwcCalendarWatchClass *klass) { G_OBJECT_CLASS(klass)->dispose=dispose; g_signal_new("invalidated",G_TYPE_FROM_CLASS(klass),G_SIGNAL_RUN_LAST,0,NULL,NULL,NULL,G_TYPE_NONE,0); g_signal_new("changed",G_TYPE_FROM_CLASS(klass),G_SIGNAL_RUN_LAST,0,NULL,NULL,NULL,G_TYPE_NONE,0); }
static void cwc_calendar_watch_init(CwcCalendarWatch *self) {
  self->kind=I_CAL_VEVENT_COMPONENT; self->sources=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,entry_free); self->cancel=g_cancellable_new(); self->network=g_object_ref(g_network_monitor_get_default()); g_signal_connect(self->network,"network-changed",G_CALLBACK(network_changed),self); self->timer=g_timeout_add_seconds(1,tick,self);
  start_registry(self);
}
gboolean cwc_calendar_watch_ready(CwcCalendarWatch *self,const gchar *uid) { if(self->stopped) return FALSE; Entry *e=g_hash_table_lookup(self->sources,uid); return e && e->view && !e->failed && e_cal_client_view_is_running(e->view); }
CwcCalendarWatch *cwc_calendar_watch_new_for_kind(ICalComponentKind kind) {
  g_return_val_if_fail(kind==I_CAL_VEVENT_COMPONENT || cwc_record_extension(kind),NULL);
  static GWeakRef shared[3]; static gsize initialized=0;
  if(g_once_init_enter(&initialized)) { for(guint i=0;i<3;i++) g_weak_ref_init(&shared[i],NULL); g_once_init_leave(&initialized,1); }
  guint slot=kind==I_CAL_VEVENT_COMPONENT ? 0:kind==I_CAL_VTODO_COMPONENT ? 1:2;
  CwcCalendarWatch *self=g_weak_ref_get(&shared[slot]); if(self && self->stopped) { g_object_unref(self); self=NULL; }
  if(!self) { self=g_object_new(CWC_TYPE_CALENDAR_WATCH,NULL); self->kind=kind; g_weak_ref_set(&shared[slot],self); } return self;
}
CwcCalendarWatch *cwc_calendar_watch_new(void) {return cwc_calendar_watch_new_for_kind(I_CAL_VEVENT_COMPONENT);}
