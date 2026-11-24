/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Private native EDS and D-Bus fixtures for reminder lifetime and updates. */
#pragma once
#include "backends/eds.h"
#include "../src/service/reminders.c"
#include "calendar/alarm.h"
#include "reminder-fixture.h"
#include <signal.h>
#include <sys/stat.h>
static gchar *log_path,*server_script,*test_program;
static GSubprocess *server;
static GDBusConnection *connection;
static inline void pump_for(guint milliseconds) {
  gint64 end=g_get_monotonic_time()+(gint64)milliseconds*1000;
  do { while(g_main_context_iteration(NULL,FALSE)); g_usleep(1000); } while(g_get_monotonic_time()<end);
}
static inline guint count(const gchar *title) {
  g_autofree gchar *text=NULL,*needle=g_strdup_printf("\"summary\": \"%s\"",title); guint result=0;
  if(g_file_get_contents(log_path,&text,NULL,NULL)) for(const gchar *p=text;(p=strstr(p,needle));p+=strlen(needle)) result++;
  return result;
}
static inline void wait_count(const gchar *title,guint expected) {
  gint64 end=g_get_monotonic_time()+12*G_USEC_PER_SEC;
  while(count(title)<expected && g_get_monotonic_time()<end) pump_for(20);
  g_assert_cmpuint(count(title),==,expected);
}
static inline void wait_manager(CwcReminders *manager,gboolean available) {
  gint64 end=g_get_monotonic_time()+30*G_USEC_PER_SEC;
  while((!manager->provider_known || manager->notifications_available!=available) && g_get_monotonic_time()<end) pump_for(20);
  g_assert_true(manager->provider_known); g_assert_cmpint(manager->notifications_available,==,available);
}
static inline void start_server(gboolean manual,gboolean no_actions) {
  g_autoptr(GError) error=NULL;
  GPtrArray *args=g_ptr_array_new();
  g_ptr_array_add(args,"/usr/bin/python3"); g_ptr_array_add(args,server_script); g_ptr_array_add(args,log_path);
  if(manual) g_ptr_array_add(args,"--manual");
  if(no_actions) g_ptr_array_add(args,"--no-actions");
  g_ptr_array_add(args,NULL);
  server=g_subprocess_newv((const gchar * const *)args->pdata,G_SUBPROCESS_FLAGS_STDOUT_SILENCE,&error);
  g_ptr_array_unref(args); g_assert_no_error(error); g_assert_nonnull(server);
}
static inline void stop_server(void) {
  g_subprocess_send_signal(server,SIGTERM); g_assert_true(g_subprocess_wait(server,NULL,NULL)); g_clear_object(&server);
}
static inline GVariant *control(const gchar *method,GVariant *parameters,const GVariantType *type) {
  g_autoptr(GError) error=NULL;
  GVariant *result=g_dbus_connection_call_sync(connection,"org.freedesktop.Notifications","/org/freedesktop/Notifications","org.xfce.ClockWithCalDAV.TestNotifications",method,parameters,type,G_DBUS_CALL_FLAGS_NONE,5000,NULL,&error);
  g_assert_no_error(error); g_assert_nonnull(result); return result;
}
static inline guint attempts_count(void) {
  g_autoptr(GVariant) result=control("GetAttempts",NULL,G_VARIANT_TYPE("(u)")); guint value=0; g_variant_get(result,"(u)",&value); return value;
}
static inline void fail_next(guint n) { g_autoptr(GVariant) result=control("FailNext",g_variant_new("(u)",n),G_VARIANT_TYPE("()")); }
static inline void wait_attempt(guint previous) {
  gint64 until=g_get_monotonic_time()+8*G_USEC_PER_SEC;
  while(attempts_count()<=previous && g_get_monotonic_time()<until) pump_for(20);
  g_assert_cmpuint(attempts_count(),>,previous);
}
static inline ICalComponent *read_event(ECalClient *client,ICalComponent *event) {
  ICalComponent *current=NULL; g_autoptr(GError) error=NULL;
  g_assert_true(e_cal_client_get_object_sync(client,i_cal_component_get_uid(event),NULL,&current,NULL,&error)); g_assert_no_error(error); return current;
}
static inline ICalComponent *save_event(ECalClient *client,const gchar *title,gint delay) {
  g_autoptr(GDateTime) now=g_date_time_new_now_utc(),start=g_date_time_add_seconds(now,delay),end=g_date_time_add_hours(start,1);
  g_autoptr(GError) error=NULL; ICalComponent *event=cwc_event_build(title,start,end,FALSE,&error); g_assert_no_error(error);
  CwcAlarm spec={.anchor=CWC_ALARM_START,.description="Recovery fixture"};
  g_autoptr(ICalComponent) alarm=cwc_alarm_write(NULL,&spec,&error); g_assert_no_error(error); i_cal_component_add_component(event,alarm);
  g_assert_true(reminder_save(client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error); return event;
}
static inline EReminderData *sample(const gchar *source_uid,const gchar *uid,gint64 at) {
  g_autoptr(GDateTime) start=g_date_time_new_from_unix_utc(at),end=g_date_time_add_hours(start,1);
  g_autofree gchar *a=g_date_time_format(start,"%Y%m%dT%H%M%SZ"),*b=g_date_time_format(end,"%Y%m%dT%H%M%SZ");
  g_autofree gchar *text=g_strdup_printf("BEGIN:VEVENT\r\nUID:%s\r\nSUMMARY:replay fixture\r\nDTSTART:%s\r\nDTEND:%s\r\nBEGIN:VALARM\r\nUID:replay-alarm\r\nX-EVOLUTION-ALARM-UID:replay-alarm\r\nACTION:DISPLAY\r\nTRIGGER:PT0S\r\nDESCRIPTION:Recovery\r\nEND:VALARM\r\nEND:VEVENT\r\n",uid,a,b);
  ECalComponent *component=e_cal_component_new_from_string(text); g_assert_nonnull(component);
  ECalComponentAlarmInstance *instance=e_cal_component_alarm_instance_new("replay-alarm",at,at,at+3600);
  EReminderData *data=e_reminder_data_new(source_uid,component,instance);
  e_cal_component_alarm_instance_free(instance); g_object_unref(component); return data;
}
