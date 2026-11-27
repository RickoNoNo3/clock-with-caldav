/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/reminder-current.h"
#include "calendar/recurrence.h"
gboolean cwc_reminder_local_time(const EReminderData *data,ICalTimezone *zone,gint64 *at) {
  ECalComponent *comp=e_reminder_data_get_component(data);ECalComponentAlarmInstance *instance=e_reminder_data_get_instance(data);
  ECalComponentAlarm *alarm=e_cal_component_get_alarm(comp,e_cal_component_alarm_instance_get_uid(instance));
  if(!alarm)return FALSE;
  ECalComponentAlarmTrigger *trigger=e_cal_component_alarm_get_trigger(alarm);ECalComponentAlarmRepeat *repeat=e_cal_component_alarm_get_repeat(alarm);
  ECalComponentAlarmTriggerKind kind=trigger ? e_cal_component_alarm_trigger_get_kind(trigger):E_CAL_COMPONENT_ALARM_TRIGGER_NONE;
  gboolean relative=kind==E_CAL_COMPONENT_ALARM_TRIGGER_RELATIVE_START || kind==E_CAL_COMPONENT_ALARM_TRIGGER_RELATIVE_END;
  ICalDuration *duration=relative ? e_cal_component_alarm_trigger_get_duration(trigger):NULL;
  gint offset=duration ? cwc_ical_duration_seconds(duration):-1;
  gboolean valid=e_cal_component_alarm_get_action(alarm)==E_CAL_COMPONENT_ALARM_DISPLAY && relative && offset>=0 && offset<86400 && (!repeat || !e_cal_component_alarm_repeat_get_repetitions(repeat));
  e_cal_component_alarm_free(alarm);if(!valid)return FALSE;
  ICalComponent *ical=e_cal_component_get_icalcomponent(comp);
  g_autoptr(ICalTime) start=i_cal_component_get_dtstart(ical),value=kind==E_CAL_COMPONENT_ALARM_TRIGGER_RELATIVE_END ? i_cal_component_get_dtend(ical):i_cal_component_get_dtstart(ical);
  if(!start || !value || !i_cal_time_is_date(start) || !i_cal_time_is_date(value))return FALSE;
  const gchar *rid=e_cal_component_alarm_instance_get_rid(instance);
  if(rid && *rid && !e_cal_util_component_is_instance(ical)) {
    g_autoptr(ICalTime) occurrence=i_cal_time_new_from_string(rid);
    if(!occurrence || !i_cal_time_is_valid_time(occurrence) || !i_cal_time_is_date(occurrence))return FALSE;
    gint64 days=(cwc_time_as_unix(value,i_cal_timezone_get_utc_timezone())-cwc_time_as_unix(start,i_cal_timezone_get_utc_timezone()))/86400;
    i_cal_time_set_year(value,i_cal_time_get_year(occurrence));i_cal_time_set_month(value,i_cal_time_get_month(occurrence));i_cal_time_set_day(value,i_cal_time_get_day(occurrence));i_cal_time_adjust(value,days,0,0,0);
  }
  i_cal_time_set_is_date(value,FALSE);i_cal_time_set_hour(value,offset/3600);i_cal_time_set_minute(value,offset%3600/60);i_cal_time_set_second(value,offset%60);
  *at=cwc_time_as_unix(value,zone);return TRUE;
}
/* Query cached occurrences around today, including hidden calendars.  DATE
 * values carry civil dates; their reminder clock belongs to the local zone. */
GPtrArray *cwc_reminder_local_candidates(ESourceRegistry *registry,ICalTimezone *zone,gint64 now,GCancellable *cancel) {
  GPtrArray *items=g_ptr_array_new_with_free_func(e_reminder_data_free);
  g_autoptr(ICalTime) today=cwc_time_from_unix(now,FALSE,zone);
  g_autoptr(GDateTime) midnight=g_date_time_new_utc(i_cal_time_get_year(today),i_cal_time_get_month(today),i_cal_time_get_day(today),0,0,0);
  gint64 from=g_date_time_to_unix(midnight)-2*86400,to=from+5*86400;
  GList *sources=e_source_registry_list_enabled(registry,E_SOURCE_EXTENSION_CALENDAR);
  for(GList *it=sources;it && !g_cancellable_is_cancelled(cancel);it=it->next) {
    ESource *source=it->data;
    if(e_source_has_extension(source,E_SOURCE_EXTENSION_ALARMS) && !e_source_alarms_get_include_me(e_source_get_extension(source,E_SOURCE_EXTENSION_ALARMS)))continue;
    g_autoptr(GError) error=NULL;
    g_autoptr(ECalClient) client=cwc_calendar_connect_cached(source,cancel,&error);
    if(!client)continue;
    e_cal_client_set_default_timezone(client,zone);
    g_autoptr(GPtrArray) events=cwc_calendar_query_cached(client,from,to,NULL,cancel,&error);
    if(!events)continue;
    for(guint n=0;n<events->len;n++) {
      CwcEvent *event=events->pdata[n];if(!event->all_day || i_cal_component_get_status(event->component)==I_CAL_STATUS_CANCELLED)continue;
      ECalComponent *comp=e_cal_component_new_from_icalcomponent(cwc_component_clone(event->component));
      GSList *uids=e_cal_component_get_alarm_uids(comp);
      g_autofree gchar *rid=cwc_component_rid(event->component);
      for(GSList *a=uids;a;a=a->next) {
        ECalComponentAlarmInstance *instance=e_cal_component_alarm_instance_new(a->data,0,event->start,event->end);
        if(rid && *rid)e_cal_component_alarm_instance_set_rid(instance,rid);
        EReminderData *data=e_reminder_data_new(e_source_get_uid(source),comp,instance);
        e_cal_component_alarm_instance_free(instance);
        gint64 at=0;
        if(cwc_reminder_local_time(data,zone,&at) && at>=now-86400 && at<=now+2*86400) {
          e_cal_component_alarm_instance_set_time(e_reminder_data_get_instance(data),at);g_ptr_array_add(items,data);
        } else e_reminder_data_free(data);
      }
      g_slist_free_full(uids,g_free);g_object_unref(comp);
    }
  }
  g_list_free_full(sources,g_object_unref);return items;
}
static EReminderData *match(const EReminderData *old,ECalComponentAlarms *alarms) {
  if(!alarms) return NULL;
  ECalComponentAlarmInstance *wanted=e_reminder_data_get_instance(old);
  const gchar *uid=e_cal_component_get_uid(e_reminder_data_get_component(old));
  for(GSList *it=e_cal_component_alarms_get_instances(alarms);it;it=it->next) {
    ECalComponentAlarmInstance *instance=it->data;
    ECalComponent *comp=NULL;
#if EDS_CHECK_VERSION(3,48,0)
    comp=e_cal_component_alarm_instance_get_component(instance);
#endif
    if(!comp) comp=e_cal_component_alarms_get_component(alarms);
    if(!comp || g_strcmp0(uid,e_cal_component_get_uid(comp)) ||
       i_cal_component_get_status(e_cal_component_get_icalcomponent(comp))==I_CAL_STATUS_CANCELLED) continue;
    if(e_cal_component_alarm_instance_get_time(instance)!=e_cal_component_alarm_instance_get_time(wanted) ||
       g_strcmp0(e_cal_component_alarm_instance_get_uid(instance),e_cal_component_alarm_instance_get_uid(wanted)) ||
       g_strcmp0(e_cal_component_alarm_instance_get_rid(instance) ?: "",e_cal_component_alarm_instance_get_rid(wanted) ?: "")) continue;
    ECalComponentAlarm *alarm=e_cal_component_get_alarm(comp,e_cal_component_alarm_instance_get_uid(instance));
    ICalTime *ack=alarm ? e_cal_component_alarm_get_acknowledged(alarm) : NULL;
    gboolean acknowledged=ack && !i_cal_time_is_null_time(ack) && e_cal_component_alarm_instance_get_time(instance)<=i_cal_time_as_timet(ack);
    if(alarm) e_cal_component_alarm_free(alarm);
    if(acknowledged) continue;
    return e_reminder_data_new(e_reminder_data_get_source_uid(old),comp,instance);
  }
  return NULL;
}
static gboolean missing(GError **error) {
  if(error && *error && g_error_matches(*error,E_CAL_CLIENT_ERROR,E_CAL_CLIENT_ERROR_OBJECT_NOT_FOUND)) { g_clear_error(error); return TRUE; }
  return FALSE;
}
typedef struct {
  ECalClient *client;
  const EReminderData *old;
  ICalTimezone *zone;
  EReminderData *found;
} Search;
static void search_component(Search *search,ICalComponent *ical,gboolean absolute) {
  if(search->found || i_cal_component_get_status(ical)==I_CAL_STATUS_CANCELLED) return;
  ECalComponent *comp=e_cal_component_new_from_icalcomponent(cwc_component_clone(ical));
  GSList *ids=e_cal_component_get_alarm_uids(comp);
  for(GSList *it=ids;it;it=it->next) {
    ECalComponentAlarm *alarm=e_cal_component_get_alarm(comp,it->data);
    ECalComponentAlarmTrigger *trigger=alarm ? e_cal_component_alarm_get_trigger(alarm) : NULL;
    gboolean is_absolute=trigger && e_cal_component_alarm_trigger_get_kind(trigger)==E_CAL_COMPONENT_ALARM_TRIGGER_ABSOLUTE;
    if(!trigger || is_absolute!=absolute) e_cal_component_remove_alarm(comp,it->data);
    if(alarm) e_cal_component_alarm_free(alarm);
  }
  g_slist_free_full(ids,g_free);
  /* Normalize civil-time DATE alarms only in this validation copy. */
  if(!absolute) {
    EReminderData *candidate=e_reminder_data_new(e_reminder_data_get_source_uid(search->old),comp,e_reminder_data_get_instance(search->old));
    gint64 clock_time;
    if(cwc_reminder_local_time(candidate,search->zone,&clock_time)) {
      const gchar *uid=e_cal_component_alarm_instance_get_uid(e_reminder_data_get_instance(candidate));
      ECalComponentAlarm *alarm=e_cal_component_get_alarm(comp,uid);
      g_autoptr(ICalTime) time=i_cal_time_new_from_timet_with_zone(clock_time,FALSE,i_cal_timezone_get_utc_timezone());
      ECalComponentAlarmTrigger *trigger=e_cal_component_alarm_trigger_new_absolute(time);e_cal_component_alarm_set_trigger(alarm,trigger);e_cal_component_alarm_trigger_free(trigger);
      e_cal_component_remove_alarm(comp,uid);e_cal_component_add_alarm(comp,alarm);e_cal_component_alarm_free(alarm);
    }
    e_reminder_data_free(candidate);
  }
  time_t at=e_cal_component_alarm_instance_get_time(e_reminder_data_get_instance(search->old));
  ECalComponentAlarmAction omit[]={-1};
  ECalComponentAlarms *alarms=e_cal_util_generate_alarms_for_comp(comp,at,at+1,omit,e_cal_client_tzlookup_cb,search->client,search->zone);
  search->found=match(search->old,alarms);
  if(alarms) e_cal_component_alarms_free(alarms);
  g_object_unref(comp);
}
static ICalComponent *identity(const EReminderData *old) {
  ICalComponent *comp=cwc_component_clone(e_cal_component_get_icalcomponent(e_reminder_data_get_component(old)));
  const gchar *value=e_cal_component_alarm_instance_get_rid(e_reminder_data_get_instance(old));
  if(value && *value) {
    g_autoptr(ICalTime) rid=i_cal_time_new_from_string(value);
    g_autoptr(ICalProperty) previous=i_cal_component_get_first_property(comp,I_CAL_RECURRENCEID_PROPERTY);
    if(!previous) previous=i_cal_component_get_first_property(comp,I_CAL_DTSTART_PROPERTY);
    g_autoptr(ICalParameter) zone=previous ? i_cal_property_get_first_parameter(previous,I_CAL_TZID_PARAMETER) : NULL;
    cwc_component_remove_properties(comp,I_CAL_RECURRENCEID_PROPERTY);
    g_autoptr(ICalProperty) property=i_cal_property_new_recurrenceid(rid);
    if(zone && !i_cal_time_is_utc(rid) && !i_cal_time_is_date(rid)) i_cal_property_add_parameter(property,zone);
    i_cal_component_add_property(comp,property);
  }
  return comp;
}
EReminderData *cwc_reminder_current(ECalClient *client,const EReminderData *old,ICalTimezone *zone,GCancellable *cancel,GError **error) {
  const gchar *uid=e_cal_component_get_uid(e_reminder_data_get_component(old)); GSList *objects=NULL;
  if(!e_cal_client_get_objects_for_uid_sync(client,uid,&objects,cancel,error)) { missing(error); return NULL; }
  g_autoptr(GPtrArray) family=g_ptr_array_new_with_free_func(g_object_unref); gboolean recurring=FALSE;
  for(GSList *it=objects;it;it=it->next) {
    ICalComponent *comp=e_cal_component_get_icalcomponent(it->data);
    recurring|=e_cal_util_component_has_recurrences(comp) || e_cal_util_component_is_instance(comp);
    g_ptr_array_add(family,cwc_component_clone(comp));
  }
  g_slist_free_full(objects,g_object_unref);
  Search search={client,old,zone,NULL};
  /* Absolute triggers belong to the stored component, independently of an
   * occurrence's start. Relative triggers follow the complete UID family. */
  for(guint i=0;i<family->len && !search.found;i++) search_component(&search,family->pdata[i],TRUE);
  if(!search.found && recurring) {
    g_autoptr(ICalComponent) wanted=identity(old);
    g_autoptr(ICalComponent) current=cwc_recurrence_find(client,family,wanted,cancel,error);
    if(current) {
      cwc_component_remove_properties(current,I_CAL_RRULE_PROPERTY); cwc_component_remove_properties(current,I_CAL_RDATE_PROPERTY);
      cwc_component_remove_properties(current,I_CAL_EXRULE_PROPERTY); cwc_component_remove_properties(current,I_CAL_EXDATE_PROPERTY);
      search_component(&search,current,FALSE);
    }
  } else if(!search.found) {
    for(guint i=0;i<family->len && !search.found;i++) search_component(&search,family->pdata[i],FALSE);
  }
  if(cancel && g_cancellable_is_cancelled(cancel)) {
    if(!error || !*error) g_cancellable_set_error_if_cancelled(cancel,error);
    if(search.found) e_reminder_data_free(search.found);
    return NULL;
  }
  return search.found;
}
