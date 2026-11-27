/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/reminder-current.h"
#include "calendar/alarm.h"
#include "reminder-fixture.h"
static ECalClient *client;
static const gchar *source_uid;
static ICalComponent *event(const gchar *title,gboolean repeat,gboolean absolute,gint64 at) {
  g_autoptr(GDateTime) start=g_date_time_new_from_unix_utc(at),end=g_date_time_add_hours(start,1);
  g_autoptr(GError) error=NULL; ICalComponent *comp=cwc_event_build(title,start,end,FALSE,&error); g_assert_no_error(error);
  if(repeat) { g_autoptr(ICalProperty) rule=i_cal_property_new_from_string("RRULE:FREQ=DAILY;COUNT=3"); i_cal_component_add_property(comp,rule); }
  g_autofree gchar *stamp=g_date_time_format(start,"%Y-%m-%d %H:%M:%S");
  CwcAlarm spec={.anchor=absolute ? CWC_ALARM_ABSOLUTE : CWC_ALARM_START,.absolute=stamp,.description="Current state"};
  g_autoptr(ICalComponent) alarm=cwc_alarm_write(NULL,&spec,&error); g_assert_no_error(error);
  g_autoptr(ICalProperty) legacy=i_cal_property_new_x(i_cal_component_get_uid(alarm)); i_cal_property_set_x_name(legacy,"X-EVOLUTION-ALARM-UID"); i_cal_component_add_property(alarm,legacy);
  i_cal_component_add_component(comp,alarm);
  return comp;
}
static void save(ICalComponent *comp,gboolean create,ECalObjModType mode) {
  g_autoptr(GError) error=NULL; g_assert_true(reminder_save(client,comp,create,mode,NULL,&error)); g_assert_no_error(error);
}
static EReminderData *reference(ICalComponent *ical,gint64 at) {
  ECalComponent *comp=e_cal_component_new_from_icalcomponent(cwc_component_clone(ical));
  ECalComponentAlarmAction omit[]={-1};
  ECalComponentAlarms *alarms=e_cal_util_generate_alarms_for_comp(comp,at,at+1,omit,e_cal_client_tzlookup_cb,client,i_cal_timezone_get_utc_timezone());
  g_assert_nonnull(alarms); GSList *instances=e_cal_component_alarms_get_instances(alarms); g_assert_nonnull(instances);
  EReminderData *data=e_reminder_data_new(source_uid,comp,instances->data);
  e_cal_component_alarms_free(alarms); g_object_unref(comp); return data;
}
static void check(const EReminderData *old,const gchar *title) {
  g_autoptr(GError) error=NULL;
  EReminderData *current=cwc_reminder_current(client,old,i_cal_timezone_get_utc_timezone(),NULL,&error); g_assert_no_error(error);
  if(title) { g_assert_nonnull(current); g_assert_cmpstr(i_cal_component_get_summary(e_cal_component_get_icalcomponent(e_reminder_data_get_component(current))),==,title); e_reminder_data_free(current); }
  else g_assert_null(current);
}
static void move(ICalComponent *comp,gint64 at) {
  g_autoptr(ICalTime) start=i_cal_time_new_from_timet_with_zone(at,FALSE,i_cal_timezone_get_utc_timezone()),end=i_cal_time_new_from_timet_with_zone(at+3600,FALSE,i_cal_timezone_get_utc_timezone());
  i_cal_component_set_dtstart(comp,start); i_cal_component_set_dtend(comp,end);
}
typedef struct {ESourceRegistry *registry;ICalTimezone *zone;gint64 now;GPtrArray *items;gint done;} DateQuery;
static gpointer date_query(gpointer data) {DateQuery *q=data;g_autoptr(GCancellable) cancel=g_cancellable_new();q->items=cwc_reminder_local_candidates(q->registry,q->zone,q->now,cancel);g_atomic_int_set(&q->done,1);return NULL;}
static void local_dates(ESourceRegistry *registry) {
  g_autoptr(GError) error=NULL;
  g_autoptr(ICalComponent) comp=i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:local-morning\r\nSUMMARY:Local morning\r\nDTSTART;VALUE=DATE:20260307\r\nDTEND;VALUE=DATE:20260308\r\nRRULE:FREQ=DAILY;COUNT=3\r\nEND:VEVENT\r\n");
  g_autoptr(ICalComponent) alarm=cwc_alarm_default(TRUE,15,540);i_cal_component_add_component(comp,alarm);save(comp,TRUE,E_CAL_OBJ_MOD_ALL);
  ICalTimezone *zone=i_cal_timezone_get_builtin_timezone("America/New_York");
  g_autoptr(GDateTime) now=g_date_time_new_from_iso8601("2026-03-08T12:00:00Z",NULL);
  DateQuery query={registry,zone,g_date_time_to_unix(now),NULL,0};GThread *worker=g_thread_new("date-query",date_query,&query);
  while(!g_atomic_int_get(&query.done)) {while(g_main_context_iteration(NULL,FALSE));g_usleep(1000);}
  g_thread_join(worker);g_autoptr(GPtrArray) items=query.items;
  guint matched=0;
  for(guint i=0;i<items->len;i++) {
    EReminderData *data=items->pdata[i];if(g_strcmp0(e_cal_component_get_uid(e_reminder_data_get_component(data)),"local-morning"))continue;
    EReminderData *current=cwc_reminder_current(client,data,zone,NULL,&error);g_assert_no_error(error);g_assert_nonnull(current);
    g_assert_cmpint(e_cal_component_alarm_instance_get_time(e_reminder_data_get_instance(current)),==,e_cal_component_alarm_instance_get_time(e_reminder_data_get_instance(data)));
    e_reminder_data_free(current);matched++;
  }
  g_assert_cmpuint(matched,==,3);
  cwc_component_remove_properties(comp,I_CAL_RRULE_PROPERTY);
  g_assert_true(cwc_calendar_remove(client,comp,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  for(guint i=0;i<items->len;i++) {
    EReminderData *data=items->pdata[i];if(g_strcmp0(e_cal_component_get_uid(e_reminder_data_get_component(data)),"local-morning"))continue;
    EReminderData *current=cwc_reminder_current(client,data,zone,NULL,&error);g_assert_no_error(error);g_assert_null(current);
  }
  g_print("ok local 09:00 all-day recurrence across DST, fresh validation and deletion\n");
}
int main(int argc,char **argv) {
  g_test_init(&argc,&argv,NULL); g_autoptr(GError) error=NULL;
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  const gchar *url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source=url ? cwc_calendar_create_dav(registry,"Current reminder validation",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error) : cwc_calendar_create_local(registry,"Current reminder validation",NULL,&error); g_assert_no_error(error); source_uid=e_source_get_uid(source);
  client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  gint64 at=g_get_real_time()/G_USEC_PER_SEC+3600;
  g_autoptr(ICalComponent) single=event("Original",FALSE,FALSE,at); save(single,TRUE,E_CAL_OBJ_MOD_ALL);
  EReminderData *old=reference(single,at); check(old,"Original");
  i_cal_component_set_summary(single,"Updated details"); save(single,FALSE,E_CAL_OBJ_MOD_ALL); check(old,"Updated details");
  i_cal_component_set_status(single,I_CAL_STATUS_CANCELLED); save(single,FALSE,E_CAL_OBJ_MOD_ALL); check(old,NULL);
  i_cal_component_set_status(single,I_CAL_STATUS_CONFIRMED); move(single,at+7200); save(single,FALSE,E_CAL_OBJ_MOD_ALL); check(old,NULL);
  move(single,at); save(single,FALSE,E_CAL_OBJ_MOD_ALL); check(old,"Updated details");
  g_assert_true(cwc_calendar_remove(client,single,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error); check(old,NULL); e_reminder_data_free(old);
  g_print("ok current details, cancellation, move, restoration and deletion\n");
  g_autoptr(ICalComponent) removed=event("Alarm removed",FALSE,FALSE,at); save(removed,TRUE,E_CAL_OBJ_MOD_ALL); old=reference(removed,at);
  ICalComponent *alarm=i_cal_component_get_first_component(removed,I_CAL_VALARM_COMPONENT); g_assert_nonnull(alarm); i_cal_component_remove_component(removed,alarm); g_object_unref(alarm);
  save(removed,FALSE,E_CAL_OBJ_MOD_ALL); check(old,NULL); e_reminder_data_free(old);
  g_autoptr(ICalComponent) absolute=event("Absolute current",FALSE,TRUE,at); save(absolute,TRUE,E_CAL_OBJ_MOD_ALL); old=reference(absolute,at);
  move(absolute,at+86400); save(absolute,FALSE,E_CAL_OBJ_MOD_ALL); check(old,"Absolute current"); e_reminder_data_free(old);
  g_print("ok removed alarms and absolute trigger retained across event moves\n");
  g_autoptr(ICalComponent) series=event("Recurring current",TRUE,FALSE,at); save(series,TRUE,E_CAL_OBJ_MOD_ALL); old=reference(series,at+86400); check(old,"Recurring current");
  g_autoptr(ICalTime) exclusion=i_cal_time_new_from_timet_with_zone(at+86400,FALSE,i_cal_timezone_get_utc_timezone());
  g_autoptr(ICalProperty) exdate=i_cal_property_new_exdate(exclusion); i_cal_component_add_property(series,exdate); save(series,FALSE,E_CAL_OBJ_MOD_ALL); check(old,NULL);
  cwc_component_remove_properties(series,I_CAL_EXDATE_PROPERTY); save(series,FALSE,E_CAL_OBJ_MOD_ALL);
  g_autoptr(ICalComponent) detached=cwc_component_clone(series);
  cwc_component_remove_properties(detached,I_CAL_RRULE_PROPERTY); i_cal_component_set_recurrenceid(detached,exclusion); move(detached,at+86400); i_cal_component_set_summary(detached,"Detached current");
  save(detached,FALSE,E_CAL_OBJ_MOD_THIS); check(old,"Detached current");
  i_cal_component_set_status(detached,I_CAL_STATUS_CANCELLED); save(detached,FALSE,E_CAL_OBJ_MOD_THIS); check(old,NULL);
  i_cal_component_set_status(detached,I_CAL_STATUS_CONFIRMED); move(detached,at+2*86400+7200); save(detached,FALSE,E_CAL_OBJ_MOD_THIS);
  check(old,NULL);
  e_reminder_data_free(old); g_print("ok recurrence exclusion and detached instance changes\n");
  old=reference(series,at+2*86400);
  move(detached,at+86400+7200);
  g_autoptr(ICalProperty) rid_property=i_cal_component_get_first_property(detached,I_CAL_RECURRENCEID_PROPERTY);
  g_autoptr(ICalParameter) range=i_cal_parameter_new_range(I_CAL_RANGE_THISANDFUTURE); i_cal_property_add_parameter(rid_property,range);
  save(detached,FALSE,E_CAL_OBJ_MOD_THIS); check(old,NULL); e_reminder_data_free(old);
  g_print("ok future range changes invalidate later original trigger times\n");
  g_autoptr(ICalComponent) acknowledged=event("Acknowledged series",TRUE,FALSE,at); save(acknowledged,TRUE,E_CAL_OBJ_MOD_ALL);
  old=reference(acknowledged,at);
  ECalComponent *ack_comp=e_cal_component_new_from_icalcomponent(cwc_component_clone(acknowledged)); GSList *alarm_ids=e_cal_component_get_alarm_uids(ack_comp); g_assert_nonnull(alarm_ids);
  ECalComponentAlarm *ack_alarm=e_cal_component_get_alarm(ack_comp,alarm_ids->data);
  g_autoptr(ICalTime) ack_time=i_cal_time_new_from_timet_with_zone(at,FALSE,i_cal_timezone_get_utc_timezone()); e_cal_component_alarm_set_acknowledged(ack_alarm,ack_time); e_cal_component_remove_alarm(ack_comp,alarm_ids->data); e_cal_component_add_alarm(ack_comp,ack_alarm);
  e_cal_component_alarm_free(ack_alarm); g_slist_free_full(alarm_ids,g_free);
  g_autoptr(ICalComponent) ack_write=cwc_component_clone(e_cal_component_get_icalcomponent(ack_comp)); g_object_unref(ack_comp); save(ack_write,FALSE,E_CAL_OBJ_MOD_ALL);
  check(old,NULL); e_reminder_data_free(old); old=reference(acknowledged,at+86400); check(old,"Acknowledged series"); e_reminder_data_free(old);
  g_print("ok acknowledgement suppresses covered triggers and preserves later instances\n");
  local_dates(registry);
  g_object_unref(client); return 0;
}
