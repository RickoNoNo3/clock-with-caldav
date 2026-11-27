/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "service/reminders.h"
#include "backends/reminder-current.h"
#include "calendar/watch.h"
#include <libnotify/notify.h>
#include <glib/gi18n-lib.h>
#include <glib/gstdio.h>
struct _CwcReminders {
  GObject parent;
  EReminderWatcher *watcher;
  CwcCalendarWatch *live;
  GCancellable *validation_cancel;
  /* Jobs are owned by the queue or GTask; this table indexes their keys. */
  GHashTable *checking;
  GQueue queue;
  guint running;
  guint64 generation;
  GKeyFile *ledger;
  gchar *ledger_path;
  GHashTable *active;
  guint notification_watch, retry, retry_delay, clock_watch, local_timer;
  GHashTable *local_alarms;
  gboolean local_loading;
  gint64 local_scanned;
  GCancellable *system_cancel;
  GDBusProxy *login1;
  GFileMonitor *timezone_monitor;
  gchar *timezone_id;
  gint64 last_real_time, last_monotonic_time;
  gboolean notifications_available, disposed;
};
G_DEFINE_TYPE(CwcReminders, cwc_reminders, G_TYPE_OBJECT)
typedef struct { GWeakRef manager; gchar *key,*title,*body; EReminderData *reminder; gboolean withdrawing,confirmed; } Notice;
static void notice_free(gpointer data) {
  Notice *notice = data; g_weak_ref_clear(&notice->manager);
  g_free(notice->key); g_free(notice->title); g_free(notice->body); e_reminder_data_free(notice->reminder); g_free(notice);
}
static gchar *key_for(const EReminderData *reminder) {
  ECalComponentAlarmInstance *instance = e_reminder_data_get_instance(reminder);
  ECalComponent *component = e_reminder_data_get_component(reminder);
  g_autofree gchar *text = g_strdup_printf("%s\n%s\n%s\n%s\n%" G_GINT64_FORMAT,
    e_reminder_data_get_source_uid(reminder), e_cal_component_get_uid(component),
    e_cal_component_alarm_instance_get_rid(instance) ?: "",
    e_cal_component_alarm_instance_get_uid(instance), (gint64)e_cal_component_alarm_instance_get_time(instance));
  return g_compute_checksum_for_string(G_CHECKSUM_SHA256, text, -1);
}
static void recover(CwcReminders *self);
static void scan_local(CwcReminders *self);
void cwc_reminders_recheck(CwcReminders *self);
static void stop_retry(CwcReminders *self) {
  if(self->retry) { g_source_remove(self->retry); self->retry=0; }
}
/* The timer borrows the manager; dispose removes it before finalization. */
static gboolean retry_delivery(gpointer data) {
  CwcReminders *self=data; self->retry=0;
  recover(self); return G_SOURCE_REMOVE;
}
static void schedule_retry(CwcReminders *self) {
  if(self->retry || self->disposed || !self->notifications_available) return;
  self->retry=g_timeout_add_seconds(self->retry_delay,retry_delivery,self);
  self->retry_delay=MIN(self->retry_delay*2,60);
}
static void save_ledger(CwcReminders *self) {
  g_autoptr(GError) error = NULL;
  g_autoptr(GFile) file=g_file_new_for_path(self->ledger_path);
  gsize length=0; g_autofree gchar *text=g_key_file_to_data(self->ledger,&length,&error);
  if(!text || !g_file_replace_contents(file,text,length,NULL,FALSE,G_FILE_CREATE_PRIVATE|G_FILE_CREATE_REPLACE_DESTINATION,NULL,NULL,&error))
    g_warning("Reminder state: %s", error->message);
}
static void dismissed(GObject *watcher, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error = NULL;
  if (!e_reminder_watcher_dismiss_finish(E_REMINDER_WATCHER(watcher), result, &error))
    g_warning("Reminder acknowledgement: %s", error->message);
}
static void finish_withdrawal(CwcReminders *self,NotifyNotification *notification,Notice *notice) {
  if(g_hash_table_lookup(self->active,notice->key)!=notification) return;
  g_key_file_set_int64(self->ledger,notice->key,"WithdrawnAt",g_get_real_time()/G_USEC_PER_SEC); save_ledger(self);
  g_hash_table_remove(self->active,notice->key);
}
static void acknowledge(CwcReminders *self,Notice *notice) {
  if(g_key_file_has_key(self->ledger,notice->key,"AcknowledgedAt",NULL)) return;
  e_reminder_watcher_dismiss(self->watcher,notice->reminder,NULL,dismissed,NULL);
  g_key_file_set_int64(self->ledger,notice->key,"AcknowledgedAt",g_get_real_time()/G_USEC_PER_SEC); save_ledger(self);
}
static void closed(NotifyNotification *notification, Notice *notice) {
  g_autoptr(CwcReminders) self = g_weak_ref_get(&notice->manager);
  if (!self || self->disposed || g_hash_table_lookup(self->active,notice->key)!=notification) return;
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(notification));
  if(notice->withdrawing) { finish_withdrawal(self,notification,notice); return; }
  if(!notice->confirmed) acknowledge(self,notice);
  g_hash_table_remove(self->active,notice->key);
}
static void request_close(CwcReminders *self,NotifyNotification *notification,gboolean retract) {
  Notice *notice=g_object_get_data(G_OBJECT(notification),"notice");
  if(!notice || g_hash_table_lookup(self->active,notice->key)!=notification) return;
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(notification));
  if(retract && !notice->confirmed) notice->withdrawing=TRUE;
  g_autoptr(GError) error=NULL;
  if(!notify_notification_close(notification,&error)) {
    g_debug("Notification close will be retried: %s",error ? error->message : "Close failed");
    if(g_hash_table_lookup(self->active,notice->key)==notification) schedule_retry(self);
    return;
  }
  self->retry_delay=1;
  if(notice->withdrawing) finish_withdrawal(self,notification,notice);
  else g_hash_table_remove(self->active,notice->key);
}
static void withdraw(CwcReminders *self,NotifyNotification *notification) { request_close(self,notification,TRUE); }
static GPtrArray *active_notifications(CwcReminders *self) {
  GPtrArray *items=g_ptr_array_new_with_free_func(g_object_unref); GHashTableIter iter; gpointer value;
  g_hash_table_iter_init(&iter,self->active);
  while(g_hash_table_iter_next(&iter,NULL,&value)) g_ptr_array_add(items,g_object_ref(value));
  return items;
}
static void confirmed(NotifyNotification *notification,char *action G_GNUC_UNUSED,gpointer data G_GNUC_UNUSED) {
  Notice *notice=g_object_get_data(G_OBJECT(notification),"notice");
  if(!notice) return;
  g_autoptr(CwcReminders) self=g_weak_ref_get(&notice->manager);
  if(!self || self->disposed || g_hash_table_lookup(self->active,notice->key)!=notification) return;
  g_autoptr(GObject) hold=G_OBJECT(g_object_ref(notification));
  if(!notice->confirmed) {
    notice->confirmed=TRUE;
    if(!notice->withdrawing) acknowledge(self,notice);
  }
  request_close(self,notification,FALSE);
}
static gboolean supports_actions(void) {
  GList *caps = notify_get_server_caps(); gboolean found = FALSE;
  for (GList *it = caps; it; it = it->next) if (!g_strcmp0(it->data, "actions")) found = TRUE;
  g_list_free_full(caps, g_free); return found;
}
static gboolean notification_alarm(const EReminderData *reminder) {
  ECalComponent *component=e_reminder_data_get_component(reminder);
  if(i_cal_component_isa(e_cal_component_get_icalcomponent(component))!=I_CAL_VEVENT_COMPONENT) return FALSE;
  const gchar *uid=e_cal_component_alarm_instance_get_uid(e_reminder_data_get_instance(reminder));
  ECalComponentAlarm *alarm=e_cal_component_get_alarm(component,uid);
  gboolean display=alarm && e_cal_component_alarm_get_action(alarm)==E_CAL_COMPONENT_ALARM_DISPLAY;
  if(alarm) e_cal_component_alarm_free(alarm);
  return display;
}
static gchar *describe(CwcReminders *self,const EReminderData *reminder) {
  ICalComponent *ical=e_cal_component_get_icalcomponent(e_reminder_data_get_component(reminder));
  g_autoptr(ICalTime) start=i_cal_component_get_dtstart(ical);
  if(!start || !i_cal_time_is_date(start))return e_reminder_watcher_describe_data(self->watcher,reminder,E_REMINDER_WATCHER_DESCRIBE_FLAG_NONE);
  const gchar *rid=e_cal_component_alarm_instance_get_rid(e_reminder_data_get_instance(reminder));
  if(rid && *rid && !e_cal_util_component_is_instance(ical)) {g_autoptr(ICalTime) occurrence=i_cal_time_new_from_string(rid);if(occurrence && i_cal_time_is_valid_time(occurrence) && i_cal_time_is_date(occurrence)) {g_object_unref(start);start=g_steal_pointer(&occurrence);}}
  g_autoptr(GDateTime) day=g_date_time_new_utc(i_cal_time_get_year(start),i_cal_time_get_month(start),i_cal_time_get_day(start),0,0,0);
  g_autofree gchar *date=g_date_time_format(day,"%a %x"),*location=g_markup_escape_text(i_cal_component_get_location(ical) ?: "",-1);
  return g_strdup_printf("%s · %s%s%s",date,_("All day"),*location ? "\n":"",location);
}
static void deliver_current(CwcReminders *self, const EReminderData *reminder) {
  if (self->disposed || !self->notifications_available) return;
  if(!notification_alarm(reminder)) return;
  g_autofree gchar *key = key_for(reminder);
  if (g_hash_table_contains(self->active, key) || g_key_file_has_key(self->ledger, key, "SentAt", NULL)) return;
  gint64 now = g_get_real_time()/G_USEC_PER_SEC;
  ECalComponentAlarmInstance *instance = e_reminder_data_get_instance(reminder);
  gint64 at = e_cal_component_alarm_instance_get_time(instance);
  /* Overdue reminders remain eligible for one day; allow timer rounding. */
  if (at < now - 86400 || at > now + 1) return;
  ECalComponent *component = e_reminder_data_get_component(reminder);
  ICalComponent *ical = e_cal_component_get_icalcomponent(component);
  if(i_cal_component_get_status(ical)==I_CAL_STATUS_CANCELLED) return;
  const gchar *title = i_cal_component_get_summary(ical) ?: _("Calendar reminder");
  g_autofree gchar *description = describe(self,reminder);
  NotifyNotification *notification = notify_notification_new(title, description, "x-office-calendar");
  notify_notification_set_category(notification, "appointment");
  notify_notification_set_timeout(notification, NOTIFY_EXPIRES_DEFAULT);
  if (supports_actions()) notify_notification_add_action(notification, "ok", _("OK"), confirmed, NULL, NULL);
  Notice *notice = g_new0(Notice, 1); g_weak_ref_init(&notice->manager, self);
  notice->key = g_strdup(key); notice->reminder = e_reminder_data_copy(reminder);
  notice->title=g_strdup(title); notice->body=g_strdup(description ?: "");
  g_object_set_data_full(G_OBJECT(notification), "notice", notice, notice_free);
  g_signal_connect(notification, "closed", G_CALLBACK(closed), notice);
  g_autoptr(GError) error = NULL;
  if (!notify_notification_show(notification, &error)) {
    g_debug("Calendar notification will be retried: %s", error->message); g_object_unref(notification); schedule_retry(self); return;
  }
  self->retry_delay=1;
  g_key_file_set_int64(self->ledger, key, "SentAt", now); save_ledger(self);
  g_hash_table_insert(self->active, g_strdup(key), notification);
}
static void update_active(CwcReminders *self,NotifyNotification *notification,const EReminderData *current) {
  Notice *notice=g_object_get_data(G_OBJECT(notification),"notice");
  if(!notice || g_hash_table_lookup(self->active,notice->key)!=notification) return;
  if(notice->confirmed) { request_close(self,notification,FALSE); return; }
  ICalComponent *ical=e_cal_component_get_icalcomponent(e_reminder_data_get_component(current));
  const gchar *title=i_cal_component_get_summary(ical) ?: _("Calendar reminder");
  g_autofree gchar *body=describe(self,current);
  notice->withdrawing=FALSE;
  if(g_strcmp0(title,notice->title) || g_strcmp0(body ?: "",notice->body)) {
    g_autoptr(GError) error=NULL;
    if(!notify_notification_update(notification,title,body,"x-office-calendar") || !notify_notification_show(notification,&error)) {
      g_debug("Notification update will be retried: %s",error ? error->message : "Update failed"); schedule_retry(self); return;
    }
    if(g_hash_table_lookup(self->active,notice->key)!=notification) return;
    g_free(notice->title); notice->title=g_strdup(title); g_free(notice->body); notice->body=g_strdup(body ?: "");
    self->retry_delay=1;
    g_key_file_set_int64(self->ledger,notice->key,"UpdatedAt",g_get_real_time()/G_USEC_PER_SEC); save_ledger(self);
  }
  EReminderData *copy=e_reminder_data_copy(current); e_reminder_data_free(notice->reminder); notice->reminder=copy;
}
typedef struct {
  GWeakRef manager;
  ESource *source;
  ECalClient *client;
  NotifyNotification *expected;
  ICalTimezone *zone;
  EReminderData *old;
  gchar *key;
  guint64 generation;
} Validation;
static void validation_free(gpointer data) {
  Validation *job=data; g_weak_ref_clear(&job->manager); g_object_unref(job->source);
  g_clear_object(&job->client); g_clear_object(&job->expected); g_clear_object(&job->zone); e_reminder_data_free(job->old); g_free(job->key); g_free(job);
}
static gboolean source_enabled(CwcReminders *self,const EReminderData *data) {
  ESourceRegistry *registry=e_reminder_watcher_get_registry(self->watcher);
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_reminder_data_get_source_uid(data));
  return source && e_source_has_extension(source,E_SOURCE_EXTENSION_CALENDAR) && e_source_registry_check_enabled(registry,source) &&
    (!e_source_has_extension(source,E_SOURCE_EXTENSION_ALARMS) || e_source_alarms_get_include_me(e_source_get_extension(source,E_SOURCE_EXTENSION_ALARMS)));
}
static void deliver(CwcReminders *,const EReminderData *);
static void pump_validations(CwcReminders *);
static void queue_validation(CwcReminders *,const EReminderData *,NotifyNotification *);
static void validate_thread(GTask *task,gpointer object G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  Validation *job=data; g_autoptr(GError) error=NULL;
  if(!job->client) {
    ECalClientSourceType type=i_cal_component_isa(e_cal_component_get_icalcomponent(e_reminder_data_get_component(job->old)))==I_CAL_VTODO_COMPONENT ? E_CAL_CLIENT_SOURCE_TYPE_TASKS : E_CAL_CLIENT_SOURCE_TYPE_EVENTS;
    job->client=E_CAL_CLIENT(e_cal_client_connect_sync(job->source,type,10,cancel,&error));
    if(!job->client) { g_task_return_error(task,g_steal_pointer(&error)); return; }
    e_cal_client_set_default_timezone(job->client,job->zone);
  }
  EReminderData *current=cwc_reminder_current(job->client,job->old,job->zone,cancel,&error);
  if(error) g_task_return_error(task,g_steal_pointer(&error));
  else g_task_return_pointer(task,current,e_reminder_data_free);
}
static void validation_done(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  GTask *task=G_TASK(result); Validation *job=g_task_get_task_data(task);
  g_autoptr(CwcReminders) self=g_weak_ref_get(&job->manager); g_autoptr(GError) error=NULL;
  EReminderData *current=g_task_propagate_pointer(task,&error);
  if(self && !self->disposed) {
    g_hash_table_remove(self->checking,job->key); self->running--;
    if(job->expected && g_hash_table_lookup(self->active,job->key)!=job->expected) { /* The user closed this notification while it was checked. */ }
    else if(job->generation!=self->generation) queue_validation(self,job->old,job->expected);
    else if(error) { g_debug("Reminder validation will be retried: %s",error->message); schedule_retry(self); }
    else if(job->expected) {
      if(!current || !source_enabled(self,current) || !notification_alarm(current)) withdraw(self,job->expected);
      else if(self->notifications_available) update_active(self,job->expected,current);
    } else if(current && source_enabled(self,current)) deliver_current(self,current);
    pump_validations(self);
  }
  if(current) e_reminder_data_free(current);
}
static void pump_validations(CwcReminders *self) {
  if(self->disposed || !self->notifications_available) return;
  while(self->running<4 && !g_queue_is_empty(&self->queue)) {
    Validation *job=g_queue_pop_head(&self->queue); self->running++; job->generation=self->generation;
    GTask *task=g_task_new(NULL,self->validation_cancel,validation_done,NULL);
    /* Process queued calendar invalidations before publishing a query. */
    g_task_set_priority(task,G_PRIORITY_DEFAULT_IDLE);
    g_task_set_task_data(task,job,validation_free); g_task_run_in_thread(task,validate_thread); g_object_unref(task);
  }
}
static void queue_validation(CwcReminders *self,const EReminderData *reminder,NotifyNotification *expected) {
  if(self->disposed || !self->notifications_available) return;
  if(!source_enabled(self,reminder)) { if(expected) withdraw(self,expected); return; }
  g_autofree gchar *key=key_for(reminder);
  if(g_hash_table_contains(self->checking,key)) return;
  g_autoptr(ESource) source=e_source_registry_ref_source(e_reminder_watcher_get_registry(self->watcher),e_reminder_data_get_source_uid(reminder));
  if(!source) return;
  Validation *job=g_new0(Validation,1); g_weak_ref_init(&job->manager,self); job->source=g_steal_pointer(&source);
  job->client=e_reminder_watcher_ref_opened_client(self->watcher,e_reminder_data_get_source_uid(reminder));
  job->zone=e_reminder_watcher_dup_default_zone(self->watcher);
  /* Each worker owns a component clone; libical iterators are mutable. */
  job->old=e_reminder_data_new(e_reminder_data_get_source_uid(reminder),e_reminder_data_get_component(reminder),e_reminder_data_get_instance(reminder));
  job->key=g_strdup(key); job->expected=expected ? g_object_ref(expected) : NULL;
  g_hash_table_insert(self->checking,g_steal_pointer(&key),job); g_queue_push_tail(&self->queue,job); pump_validations(self);
}
static void deliver(CwcReminders *self,const EReminderData *reminder) {
  if(self->disposed || !notification_alarm(reminder)) return;
  g_autofree gchar *key=key_for(reminder);
  if(g_hash_table_contains(self->active,key) || g_key_file_has_key(self->ledger,key,"SentAt",NULL)) return;
  gint64 at=e_cal_component_alarm_instance_get_time(e_reminder_data_get_instance(reminder)),now=g_get_real_time()/G_USEC_PER_SEC;
  ICalTimezone *zone=e_reminder_watcher_dup_default_zone(self->watcher);gint64 local_at;
  gboolean shifted=cwc_reminder_local_time(reminder,zone,&local_at) && local_at!=at;g_object_unref(zone);
  if(shifted)return;
  if(at<now-86400 || at>now+1) return;
  queue_validation(self,reminder,NULL);
}
/* Cached DATE alarms have their own civil-time timer.  Every delivery still
 * passes the same current-component validation and durable deduplication. */
static gboolean dispatch_local(gpointer data) {
  CwcReminders *self=data;self->local_timer=0;
  if(self->disposed || !self->notifications_available)return G_SOURCE_REMOVE;
  gint64 now=g_get_real_time()/G_USEC_PER_SEC,next=now+60;
  GHashTableIter iter;gpointer value;g_hash_table_iter_init(&iter,self->local_alarms);
  while(g_hash_table_iter_next(&iter,NULL,&value)) {
    EReminderData *reminder=value;gint64 at=e_cal_component_alarm_instance_get_time(e_reminder_data_get_instance(reminder));
    if(at<now-86400) {g_hash_table_iter_remove(&iter);continue;}
    if(at<=now)deliver(self,reminder);else next=MIN(next,at);
  }
  self->local_timer=g_timeout_add_seconds(MAX((gint64)1,next-now),dispatch_local,self);
  return G_SOURCE_REMOVE;
}
typedef struct {GWeakRef manager;ESourceRegistry *registry;ICalTimezone *zone;guint64 generation;} LocalScan;
static void local_scan_free(gpointer data) {
  LocalScan *scan=data;g_weak_ref_clear(&scan->manager);g_object_unref(scan->registry);g_object_unref(scan->zone);g_free(scan);
}
static void local_scan_thread(GTask *task,gpointer object G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  LocalScan *scan=data;
  g_task_return_pointer(task,cwc_reminder_local_candidates(scan->registry,scan->zone,g_get_real_time()/G_USEC_PER_SEC,cancel),(GDestroyNotify)g_ptr_array_unref);
}
static void local_scan_done(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  LocalScan *scan=g_task_get_task_data(G_TASK(result));g_autoptr(CwcReminders) self=g_weak_ref_get(&scan->manager);
  g_autoptr(GError) error=NULL;g_autoptr(GPtrArray) items=g_task_propagate_pointer(G_TASK(result),&error);
  if(!self || self->disposed)return;
  self->local_loading=FALSE;
  if(scan->generation!=self->generation) {scan_local(self);return;}
  if(items)for(guint i=0;i<items->len;i++) {
    EReminderData *reminder=items->pdata[i];g_autofree gchar *key=key_for(reminder);
    g_hash_table_replace(self->local_alarms,g_steal_pointer(&key),e_reminder_data_copy(reminder));
  }
  if(self->local_timer) {g_source_remove(self->local_timer);self->local_timer=0;}
  dispatch_local(self);
}
static void scan_local(CwcReminders *self) {
  if(self->disposed || self->local_loading || !self->notifications_available)return;
  self->local_loading=TRUE;self->local_scanned=g_get_monotonic_time();
  LocalScan *scan=g_new0(LocalScan,1);g_weak_ref_init(&scan->manager,self);
  scan->registry=g_object_ref(e_reminder_watcher_get_registry(self->watcher));scan->zone=e_reminder_watcher_dup_default_zone(self->watcher);scan->generation=self->generation;
  GTask *task=g_task_new(NULL,self->validation_cancel,local_scan_done,NULL);g_task_set_task_data(task,scan,local_scan_free);
  g_task_run_in_thread(task,local_scan_thread);g_object_unref(task);
}
static void refresh_active(CwcReminders *self) {
  g_autoptr(GPtrArray) items=active_notifications(self);
  for(guint i=0;i<items->len;i++) {
    NotifyNotification *notification=items->pdata[i]; Notice *notice=g_object_get_data(G_OBJECT(notification),"notice");
    if(notice && g_hash_table_lookup(self->active,notice->key)==notification) {
      if(notice->confirmed) request_close(self,notification,FALSE);
      else queue_validation(self,notice->reminder,notification);
    }
  }
}
static void calendar_invalidated(CwcCalendarWatch *watch G_GNUC_UNUSED,CwcReminders *self) { self->generation++; }
static void calendar_changed(CwcCalendarWatch *watch G_GNUC_UNUSED,CwcReminders *self) { self->retry_delay=1;recover(self); }
static void triggered(EReminderWatcher *watcher G_GNUC_UNUSED, const GSList *reminders,
                       gboolean snoozed G_GNUC_UNUSED, CwcReminders *self) {
  for (const GSList *it = reminders; it; it = it->next) deliver(self, it->data);
}
static void recover(CwcReminders *self) {
  if (self->disposed || !self->notifications_available) return;
  stop_retry(self);
  refresh_active(self);
  scan_local(self);
  GSList *past = e_reminder_watcher_dup_past(self->watcher);
  for (GSList *it = past; it; it = it->next) deliver(self, it->data);
  g_slist_free_full(past, e_reminder_data_free);
  pump_validations(self);
}
void cwc_reminders_recheck(CwcReminders *self) {
  if(self->disposed) return;
  g_autoptr(GTimeZone) local=g_time_zone_new_local();
  const gchar *identifier=g_time_zone_get_identifier(local);
  if(g_strcmp0(identifier,self->timezone_id)) {
    ICalTimezone *zone=cwc_display_timezone(identifier);
    if(zone) e_reminder_watcher_set_default_zone(self->watcher,zone);
    g_free(self->timezone_id); self->timezone_id=g_strdup(identifier);
  }
  self->last_real_time=g_get_real_time(); self->last_monotonic_time=g_get_monotonic_time();
  self->generation++; recover(self);
}
static gboolean check_clock(gpointer data) {
  CwcReminders *self=data; gint64 real=g_get_real_time(),monotonic=g_get_monotonic_time();
  if(monotonic-self->local_scanned>=300*G_USEC_PER_SEC)scan_local(self);
  gint64 drift=(real-self->last_real_time)-(monotonic-self->last_monotonic_time);
  g_autoptr(GTimeZone) local=g_time_zone_new_local();
  if(llabs(drift)>2*G_USEC_PER_SEC || g_strcmp0(g_time_zone_get_identifier(local),self->timezone_id)) cwc_reminders_recheck(self);
  else { self->last_real_time=real; self->last_monotonic_time=monotonic; }
  return G_SOURCE_CONTINUE;
}
static void timezone_changed(GFileMonitor *monitor G_GNUC_UNUSED,GFile *file G_GNUC_UNUSED,GFile *other G_GNUC_UNUSED,GFileMonitorEvent event G_GNUC_UNUSED,CwcReminders *self) { cwc_reminders_recheck(self); }
static const gchar *localtime_path(void) {
  const gchar *path=g_getenv("CWC_TEST_LOCALTIME_PATH");
  if(g_getenv("CWC_TEST_ISOLATED") && path && g_path_is_absolute(path)) return path;
  return "/etc/localtime";
}
static void login1_signal(GDBusProxy *proxy G_GNUC_UNUSED,const gchar *sender G_GNUC_UNUSED,const gchar *signal,GVariant *parameters,CwcReminders *self) {
  if(!g_strcmp0(signal,"PrepareForSleep") && g_variant_is_of_type(parameters,G_VARIANT_TYPE("(b)"))) { gboolean sleeping=TRUE; g_variant_get(parameters,"(b)",&sleeping); if(!sleeping) cwc_reminders_recheck(self); }
}
static void login1_ready(GObject *source G_GNUC_UNUSED,GAsyncResult *result,gpointer data) {
  CwcReminders *self=data; g_autoptr(GError) error=NULL; GDBusProxy *proxy=g_dbus_proxy_new_for_bus_finish(result,&error);
  if(proxy && !self->disposed) { self->login1=proxy; g_signal_connect(proxy,"g-signal",G_CALLBACK(login1_signal),self); }
  else { g_clear_object(&proxy); if(error && !g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) g_debug("Sleep monitor unavailable: %s",error->message); }
  g_object_unref(self);
}
static void notification_appeared(GDBusConnection *bus G_GNUC_UNUSED, const gchar *name G_GNUC_UNUSED,
                                   const gchar *owner G_GNUC_UNUSED, gpointer data) {
  CwcReminders *self = data; self->notifications_available = TRUE;
  e_reminder_watcher_set_timers_enabled(self->watcher, TRUE); recover(self);
}
static void notification_vanished(GDBusConnection *bus G_GNUC_UNUSED, const gchar *name G_GNUC_UNUSED, gpointer data) {
  CwcReminders *self = data; self->notifications_available = FALSE;
  stop_retry(self); self->retry_delay=1;
  e_reminder_watcher_set_timers_enabled(self->watcher, FALSE);
  g_hash_table_remove_all(self->active);
}
static void dispose(GObject *object) {
  CwcReminders *self = CWC_REMINDERS(object); self->disposed = TRUE;
  stop_retry(self);
  if(self->local_timer) {g_source_remove(self->local_timer);self->local_timer=0;}
  if(self->clock_watch) { g_source_remove(self->clock_watch); self->clock_watch=0; }
  if(self->timezone_monitor) { g_file_monitor_cancel(self->timezone_monitor); g_signal_handlers_disconnect_by_data(self->timezone_monitor,self); g_clear_object(&self->timezone_monitor); }
  if(self->system_cancel) g_cancellable_cancel(self->system_cancel);
  if(self->login1) { g_signal_handlers_disconnect_by_data(self->login1,self); g_clear_object(&self->login1); }
  g_cancellable_cancel(self->validation_cancel);
  if(self->live) g_signal_handlers_disconnect_by_data(self->live,self);
  g_clear_object(&self->live);
  if (self->notification_watch) { g_bus_unwatch_name(self->notification_watch); self->notification_watch = 0; }
  if (self->watcher) g_signal_handlers_disconnect_by_data(self->watcher, self);
  g_clear_object(&self->watcher);
  while(!g_queue_is_empty(&self->queue)) validation_free(g_queue_pop_head(&self->queue));
  if (self->active) {
    GHashTableIter iter; gpointer notification; g_hash_table_iter_init(&iter,self->active);
    while(g_hash_table_iter_next(&iter,NULL,&notification)) notify_notification_close(notification,NULL);
    g_hash_table_remove_all(self->active);
  }
  G_OBJECT_CLASS(cwc_reminders_parent_class)->dispose(object);
}
static void finalize(GObject *object) {
  CwcReminders *self = CWC_REMINDERS(object); g_key_file_unref(self->ledger); g_hash_table_unref(self->local_alarms);g_hash_table_unref(self->active); g_hash_table_unref(self->checking); g_clear_object(&self->validation_cancel); g_clear_object(&self->system_cancel); g_free(self->timezone_id); g_free(self->ledger_path);
  G_OBJECT_CLASS(cwc_reminders_parent_class)->finalize(object);
}
static void cwc_reminders_class_init(CwcRemindersClass *klass) { G_OBJECT_CLASS(klass)->dispose = dispose; G_OBJECT_CLASS(klass)->finalize = finalize; }
static void cwc_reminders_init(CwcReminders *self) {
  self->retry_delay=1;
  self->local_alarms=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,e_reminder_data_free);
  self->validation_cancel=g_cancellable_new(); self->system_cancel=g_cancellable_new(); self->checking=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL); g_queue_init(&self->queue);
  self->ledger = g_key_file_new(); self->active = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
  g_autofree gchar *directory = g_build_filename(g_get_user_data_dir(), "clock-with-caldav", NULL);
  g_mkdir_with_parents(directory, 0700); self->ledger_path = g_build_filename(directory, "reminders.ini", NULL);
  g_key_file_load_from_file(self->ledger, self->ledger_path, G_KEY_FILE_NONE, NULL);
}
CwcReminders *cwc_reminders_new(ESourceRegistry *registry) {
  CwcReminders *self = g_object_new(CWC_TYPE_REMINDERS, NULL);
  notify_init("Clock with CalDAV");
  self->watcher = g_object_new(E_TYPE_REMINDER_WATCHER, "registry", registry, "timers-enabled", FALSE, NULL);
  g_autoptr(GTimeZone) local = g_time_zone_new_local();
  ICalTimezone *zone = cwc_display_timezone(g_time_zone_get_identifier(local));
  if (zone) e_reminder_watcher_set_default_zone(self->watcher, zone);
  self->timezone_id=g_strdup(g_time_zone_get_identifier(local));
  self->last_real_time=g_get_real_time(); self->last_monotonic_time=g_get_monotonic_time();
  self->clock_watch=g_timeout_add_seconds(60,check_clock,self);
  g_autoptr(GFile) timezone_file=g_file_new_for_path(localtime_path());
  self->timezone_monitor=g_file_monitor_file(timezone_file,G_FILE_MONITOR_WATCH_MOVES,NULL,NULL);
  if(self->timezone_monitor) g_signal_connect(self->timezone_monitor,"changed",G_CALLBACK(timezone_changed),self);
  g_dbus_proxy_new_for_bus(G_BUS_TYPE_SYSTEM,G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,NULL,"org.freedesktop.login1","/org/freedesktop/login1","org.freedesktop.login1.Manager",self->system_cancel,login1_ready,g_object_ref(self));
  self->live=cwc_calendar_watch_new(); g_signal_connect(self->live,"invalidated",G_CALLBACK(calendar_invalidated),self); g_signal_connect(self->live,"changed",G_CALLBACK(calendar_changed),self);
  g_signal_connect(self->watcher, "triggered", G_CALLBACK(triggered), self);
  g_signal_connect_swapped(self->watcher, "changed", G_CALLBACK(recover), self);
  self->notification_watch = g_bus_watch_name(G_BUS_TYPE_SESSION, "org.freedesktop.Notifications", G_BUS_NAME_WATCHER_FLAGS_AUTO_START,
    notification_appeared, notification_vanished, self, NULL);
  return self;
}
