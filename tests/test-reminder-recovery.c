/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "reminder-notifications.h"
static void emit_sleep(gboolean sleeping) {
  g_autoptr(GError) error=NULL;
  g_assert_true(g_dbus_connection_emit_signal(connection,NULL,"/org/freedesktop/login1",
    "org.freedesktop.login1.Manager","PrepareForSleep",g_variant_new("(b)",sleeping),&error));
  g_assert_no_error(error);g_dbus_connection_flush_sync(connection,NULL,&error);g_assert_no_error(error);
}
static void wait_generation(CwcReminders *manager,guint64 previous) {
  gint64 until=g_get_monotonic_time()+5*G_USEC_PER_SEC;
  while(manager->generation<=previous && g_get_monotonic_time()<until) pump_for(20);
  g_assert_cmpuint(manager->generation,>,previous);
}
int main(int argc,char **argv) {
  g_assert_nonnull(g_getenv("CWC_TEST_ISOLATED"));
  if(argc==4 && !strcmp(argv[1],"--replay")) {
    g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,NULL); g_assert_nonnull(registry);
    g_autoptr(CwcReminders) manager=cwc_reminders_new(registry); wait_manager(manager,TRUE);
    EReminderData *data=sample(argv[2],"cross-process-replay",g_ascii_strtoll(argv[3],NULL,10)); deliver_current(manager,data); e_reminder_data_free(data);
    pump_for(250); return 0;
  }
  const gchar *session_bus=g_getenv("DBUS_SESSION_BUS_ADDRESS");g_assert_nonnull(session_bus);
  g_assert_true(g_setenv("DBUS_SYSTEM_BUS_ADDRESS",session_bus,TRUE));
  g_assert_true(g_setenv("TZ","UTC",TRUE));
  g_autofree gchar *localtime_path=g_build_filename(g_get_user_runtime_dir(),"test-localtime",NULL);
  g_assert_true(g_file_set_contents(localtime_path,"UTC\n",-1,NULL));
  g_assert_true(g_setenv("CWC_TEST_LOCALTIME_PATH",localtime_path,TRUE));
  g_test_init(&argc,&argv,NULL); g_assert_true(argc==2 || (argc==1 && g_getenv("CWC_TEST_NOTIFICATION_SERVER")));
  server_script=g_canonicalize_filename(argc==2 ? argv[1] : g_getenv("CWC_TEST_NOTIFICATION_SERVER"),NULL); test_program=g_canonicalize_filename(argv[0],NULL);
  log_path=g_build_filename(g_get_user_runtime_dir(),"recovery-notifications.jsonl",NULL);
  g_autoptr(GError) error=NULL;
  connection=g_bus_get_sync(G_BUS_TYPE_SESSION,NULL,&error); g_assert_no_error(error);
  guint login1_owner=g_bus_own_name_on_connection(connection,"org.freedesktop.login1",G_BUS_NAME_OWNER_FLAGS_NONE,NULL,NULL,NULL,NULL);
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  const gchar *url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source=url ? cwc_calendar_create_dav(registry,"Reminder recovery",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error) : cwc_calendar_create_local(registry,"Reminder recovery",NULL,&error); g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  guint initial_owner=g_bus_own_name_on_connection(connection,"org.gnome.Evolution-alarm-notify",G_BUS_NAME_OWNER_FLAGS_NONE,NULL,NULL,NULL,NULL);
  pump_for(100);
  start_server(TRUE,FALSE);
  CwcReminders *manager=cwc_reminders_new(registry); wait_manager(manager,TRUE);
  gint64 system_ready=g_get_monotonic_time()+5*G_USEC_PER_SEC;
  while(!manager->login1 && g_get_monotonic_time()<system_ready) pump_for(20);
  g_assert_nonnull(manager->login1);g_assert_cmpstr(manager->timezone_id,==,"UTC");
  g_assert_true(manager->other_provider); g_assert_false(e_reminder_watcher_get_timers_enabled(manager->watcher));
  gint64 at=g_get_real_time()/G_USEC_PER_SEC;
  EReminderData *data=sample(e_source_get_uid(source),"cross-process-replay",at);
  deliver_current(manager,data); g_assert_cmpuint(count("replay fixture"),==,0);
  g_bus_unown_name(initial_owner);
  gint64 ready=g_get_monotonic_time()+5*G_USEC_PER_SEC;
  while(manager->other_provider && g_get_monotonic_time()<ready) pump_for(20);
  g_assert_false(manager->other_provider);
  deliver_current(manager,data); deliver_current(manager,data); wait_count("replay fixture",1); e_reminder_data_free(data);
  guint64 before_recheck=manager->generation;emit_sleep(TRUE);pump_for(150);g_assert_cmpuint(manager->generation,==,before_recheck);
  emit_sleep(FALSE);wait_generation(manager,before_recheck);pump_for(500);g_assert_cmpuint(count("replay fixture"),==,1);
  guint64 before_timezone=manager->generation;g_assert_true(g_setenv("TZ","Asia/Singapore",TRUE));
  g_assert_true(g_file_set_contents(localtime_path,"Asia/Singapore\n",-1,&error));g_assert_no_error(error);
  wait_generation(manager,before_timezone);g_assert_cmpstr(manager->timezone_id,==,"Asia/Singapore");
  before_timezone=manager->generation;g_assert_true(g_setenv("TZ","UTC",TRUE));
  g_assert_true(g_file_set_contents(localtime_path,"UTC\n",-1,&error));g_assert_no_error(error);
  wait_generation(manager,before_timezone);g_assert_cmpstr(manager->timezone_id,==,"UTC");
  guint64 before_clock=manager->generation;manager->last_real_time-=5*G_USEC_PER_SEC;check_clock(manager);wait_generation(manager,before_clock);
  g_assert_cmpuint(count("replay fixture"),==,1);
  g_print("ok login1 resume, timezone file replacement and realtime drift revalidate reminders without duplicate delivery\n");
  guint before_actions=attempts_count();
  const ICalPropertyAction compatible_actions[]={I_CAL_ACTION_AUDIO,I_CAL_ACTION_EMAIL,I_CAL_ACTION_PROCEDURE};
  for(guint i=0;i<G_N_ELEMENTS(compatible_actions);i++) {
    EReminderData *original=sample(e_source_get_uid(source),"compatible-action",at);
    g_autoptr(ICalComponent) wire=cwc_component_clone(e_cal_component_get_icalcomponent(e_reminder_data_get_component(original)));
    g_autoptr(ICalComponent) alarm=i_cal_component_get_first_component(wire,I_CAL_VALARM_COMPONENT);g_autoptr(ICalProperty) action=i_cal_component_get_first_property(alarm,I_CAL_ACTION_PROPERTY);i_cal_property_set_action(action,compatible_actions[i]);
    if(compatible_actions[i]==I_CAL_ACTION_EMAIL) {i_cal_component_set_summary(alarm,"Compatibility subject");g_autoptr(ICalProperty) person=i_cal_property_new_attendee("mailto:fixture@example.invalid");i_cal_component_add_property(alarm,person);}
    ECalComponent *component=e_cal_component_new_from_icalcomponent(cwc_component_clone(wire));EReminderData *compatible=e_reminder_data_new(e_source_get_uid(source),component,e_reminder_data_get_instance(original));
    g_autofree gchar *key=key_for(compatible);g_assert_false(notification_alarm(compatible));deliver_current(manager,compatible);deliver(manager,compatible);
    g_assert_false(g_hash_table_contains(manager->checking,key));g_assert_false(g_key_file_has_key(manager->ledger,key,"SentAt",NULL));g_assert_false(g_key_file_has_key(manager->ledger,key,"AcknowledgedAt",NULL));
    e_reminder_data_free(compatible);g_object_unref(component);e_reminder_data_free(original);
  }
  pump_for(100);g_assert_cmpuint(attempts_count(),==,before_actions);g_print("ok non-display compatibility alarms stay outside notification delivery and acknowledgement\n");

  data=sample(e_source_get_uid(source),"stale",at-86405); deliver_current(manager,data); e_reminder_data_free(data);
  data=sample(e_source_get_uid(source),"future",at+60); deliver_current(manager,data); e_reminder_data_free(data);
  g_assert_cmpuint(count("replay fixture"),==,1);
  g_clear_object(&manager);
  g_autofree gchar *time_argument=g_strdup_printf("%"G_GINT64_FORMAT,at);
  g_autoptr(GSubprocess) child=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,test_program,"--replay",e_source_get_uid(source),time_argument,NULL); g_assert_no_error(error);
  g_assert_true(g_subprocess_wait_check(child,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(count("replay fixture"),==,1);
  g_print("ok successful delivery is private, bounded and deduplicated across processes\n");
  stop_server();
  manager=cwc_reminders_new(registry); wait_manager(manager,FALSE);
  g_autoptr(ICalComponent) missed=save_event(client,"outage fixture",2);
  g_autoptr(ICalComponent) deleted=save_event(client,"deleted fixture",2);
  g_autoptr(ICalComponent) cancelled=save_event(client,"cancelled fixture",2);
  g_assert_true(cwc_calendar_remove(client,deleted,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error);
  i_cal_component_set_status(cancelled,I_CAL_STATUS_CANCELLED);
  g_assert_true(reminder_save(client,cancelled,FALSE,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error);
  pump_for(3200); g_assert_cmpuint(count("outage fixture"),==,0);
  start_server(FALSE,TRUE); wait_manager(manager,TRUE); wait_count("outage fixture",1); pump_for(350);
  g_assert_cmpuint(count("deleted fixture"),==,0); g_assert_cmpuint(count("cancelled fixture"),==,0);
  g_autofree gchar *text=NULL; g_assert_true(g_file_get_contents(log_path,&text,NULL,NULL)); g_assert_nonnull(strstr(text,"\"actions\": []"));
  g_print("ok offline startup, overdue delivery, deletion and cancellation, passive notification fallback\n");
  g_autoptr(ICalComponent) moved=save_event(client,"rescheduled fixture",2);
  time_t moved_at=time(NULL)+6;
  g_autoptr(ICalTime) moved_start=i_cal_time_new_from_timet_with_zone(moved_at,FALSE,i_cal_timezone_get_utc_timezone());
  g_autoptr(ICalTime) moved_end=i_cal_time_new_from_timet_with_zone(moved_at+3600,FALSE,i_cal_timezone_get_utc_timezone());
  i_cal_component_set_dtstart(moved,moved_start); i_cal_component_set_dtend(moved,moved_end);
  g_assert_true(reminder_save(client,moved,FALSE,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error);
  pump_for(3200); g_assert_cmpuint(count("rescheduled fixture"),==,0);
  wait_count("rescheduled fixture",1); pump_for(350);
  g_print("ok event rescheduling withdraws the original trigger and delivers at the new time\n");
  g_autoptr(GVariant) reply=control("FailNext",g_variant_new("(u)",2),G_VARIANT_TYPE("()"));
  g_autoptr(ICalComponent) retried=save_event(client,"retry fixture",2);
  wait_count("retry fixture",1); pump_for(350); g_assert_cmpuint(manager->retry,==,0);
  g_autoptr(GVariant) attempts=control("GetAttempts",NULL,G_VARIANT_TYPE("(u)")); guint attempted; g_variant_get(attempts,"(u)",&attempted); g_assert_cmpuint(attempted,==,5);
  g_print("ok transient transport failures recover through bounded retry\n");
  guint owner=g_bus_own_name_on_connection(connection,"org.gnome.Evolution-alarm-notify",G_BUS_NAME_OWNER_FLAGS_NONE,NULL,NULL,NULL,NULL);
  gint64 until=g_get_monotonic_time()+5*G_USEC_PER_SEC;
  while(!manager->other_provider && g_get_monotonic_time()<until) pump_for(20);
  g_assert_true(manager->other_provider); g_assert_false(e_reminder_watcher_get_timers_enabled(manager->watcher));
  g_autoptr(ICalComponent) delegated=save_event(client,"delegated fixture",2);
  pump_for(3200); g_assert_cmpuint(count("delegated fixture"),==,0);
  g_bus_unown_name(owner); wait_count("delegated fixture",1); pump_for(350);
  g_assert_false(manager->other_provider); g_assert_true(e_reminder_watcher_get_timers_enabled(manager->watcher));
  g_print("ok reminder provider takeover pauses timers and release restores overdue delivery\n");
  stop_server(); wait_manager(manager,FALSE);
  start_server(FALSE,FALSE); wait_manager(manager,TRUE); pump_for(500);
  g_assert_cmpuint(count("outage fixture"),==,1); g_assert_cmpuint(count("retry fixture"),==,1); g_assert_cmpuint(count("delegated fixture"),==,1);
  g_autoptr(ICalComponent) after=save_event(client,"restart fixture",2); wait_count("restart fixture",1); pump_for(350);
  g_autofree gchar *path=g_build_filename(g_get_user_data_dir(),"clock-with-caldav","reminders.ini",NULL);
  struct stat st; g_assert_cmpint(g_stat(path,&st),==,0); g_assert_cmpint(st.st_mode&0777,==,0600);
  g_autoptr(GKeyFile) ledger=g_key_file_new(); g_assert_true(g_key_file_load_from_file(ledger,path,G_KEY_FILE_NONE,&error)); g_assert_no_error(error);
  gsize groups=0; g_auto(GStrv) keys=g_key_file_get_groups(ledger,&groups); g_assert_cmpuint(groups,==,6);
  guint acknowledged=0;
  for(guint i=0;i<groups;i++) { g_assert_true(g_key_file_has_key(ledger,keys[i],"SentAt",NULL)); if(g_key_file_has_key(ledger,keys[i],"AcknowledgedAt",NULL)) acknowledged++; }
  g_assert_cmpuint(acknowledged,==,5);
  const gchar *obsolete[]={"retry deleted fixture","retry cancelled fixture","retry removed-alarm fixture"};
  for(guint i=0;i<G_N_ELEMENTS(obsolete);i++) {
    g_test_message("pending change: %s",obsolete[i]);
    fail_next(100); guint previous=attempts_count();
    g_autoptr(ICalComponent) changed=save_event(client,obsolete[i],1); wait_attempt(previous);
    g_autoptr(ICalComponent) latest=read_event(client,changed);
    if(i==0) { g_assert_true(cwc_calendar_remove(client,latest,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error); }
    else {
      if(i==1) i_cal_component_set_status(latest,I_CAL_STATUS_CANCELLED);
      else {
        ICalComponent *alarm=i_cal_component_get_first_component(latest,I_CAL_VALARM_COMPONENT);
        while(alarm) { i_cal_component_remove_component(latest,alarm); g_object_unref(alarm); alarm=i_cal_component_get_first_component(latest,I_CAL_VALARM_COMPONENT); }
      }
      g_assert_true(reminder_save(client,latest,FALSE,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error);
    }
    fail_next(0); pump_for(2400); g_assert_cmpuint(count(obsolete[i]),==,0);
  }
  fail_next(100); guint previous=attempts_count();
  g_autoptr(ICalComponent) renamed=save_event(client,"retry old title",1); wait_attempt(previous);
  g_autoptr(ICalComponent) latest=read_event(client,renamed); i_cal_component_set_summary(latest,"retry current title");
  g_assert_true(reminder_save(client,latest,FALSE,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error);
  fail_next(0); wait_count("retry current title",1); g_assert_cmpuint(count("retry old title"),==,0);
  fail_next(100); previous=attempts_count();
  g_autoptr(ICalComponent) shifted=save_event(client,"retry moved fixture",1); wait_attempt(previous);
  g_autoptr(ICalComponent) shifted_latest=read_event(client,shifted);
  time_t shifted_at=time(NULL)+6;
  g_autoptr(ICalTime) shifted_start=i_cal_time_new_from_timet_with_zone(shifted_at,FALSE,i_cal_timezone_get_utc_timezone()),shifted_end=i_cal_time_new_from_timet_with_zone(shifted_at+3600,FALSE,i_cal_timezone_get_utc_timezone());
  i_cal_component_set_dtstart(shifted_latest,shifted_start); i_cal_component_set_dtend(shifted_latest,shifted_end);
  g_assert_true(reminder_save(client,shifted_latest,FALSE,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error);
  fail_next(0); pump_for(2400); g_assert_cmpuint(count("retry moved fixture"),==,0); wait_count("retry moved fixture",1);
  g_print("ok failed delivery rechecks current deletion, cancellation, alarms, title and trigger time\n");
  g_autoptr(GVariant) fail_again=control("FailNext",g_variant_new("(u)",10),G_VARIANT_TYPE("()"));
  data=sample(e_source_get_uid(source),"pending-during-outage",g_get_real_time()/G_USEC_PER_SEC); deliver_current(manager,data); e_reminder_data_free(data);
  guint retry_id=manager->retry; g_assert_cmpuint(retry_id,>,0);
  stop_server(); wait_manager(manager,FALSE);
  g_assert_cmpuint(manager->retry,==,0); g_assert_null(g_main_context_find_source_by_id(NULL,retry_id));
  start_server(TRUE,FALSE); wait_manager(manager,TRUE);
  g_autoptr(GVariant) fail_final=control("FailNext",g_variant_new("(u)",10),G_VARIANT_TYPE("()"));
  data=sample(e_source_get_uid(source),"pending-at-dispose",g_get_real_time()/G_USEC_PER_SEC); deliver_current(manager,data); e_reminder_data_free(data);
  retry_id=manager->retry; g_assert_cmpuint(retry_id,>,0);
  guint checking_before=g_hash_table_size(manager->checking);
  for(guint i=0;i<5;i++) {
    g_autofree gchar *uid=g_strdup_printf("validation-at-dispose-%u",i);
    data=sample(e_source_get_uid(source),uid,g_get_real_time()/G_USEC_PER_SEC); deliver(manager,data); deliver(manager,data);
    g_autofree gchar *key=key_for(data); Validation *job=g_hash_table_lookup(manager->checking,key); g_assert_nonnull(job);
    g_assert_true(e_reminder_data_get_component(job->old)!=e_reminder_data_get_component(data)); e_reminder_data_free(data);
  }
  g_assert_cmpuint(manager->running,==,4); g_assert_cmpuint(g_hash_table_size(manager->checking),==,checking_before+5);
  g_assert_cmpuint(g_queue_get_length(&manager->queue),==,g_hash_table_size(manager->checking)-manager->running); g_assert_cmpuint(g_queue_get_length(&manager->queue),>=,1);
  g_autoptr(GCancellable) cancellation=g_object_ref(manager->validation_cancel);
  GWeakRef weak; g_weak_ref_init(&weak,manager); g_clear_object(&manager); g_assert_null(g_weak_ref_get(&weak)); g_weak_ref_clear(&weak);
  g_assert_null(g_main_context_find_source_by_id(NULL,retry_id)); g_assert_true(g_cancellable_is_cancelled(cancellation)); pump_for(250); stop_server();
  g_print("ok daemon restart, OK confirmation, durable completion and manager teardown\n");
  g_bus_unown_name(login1_owner);g_remove(localtime_path);
  g_object_unref(connection); g_free(test_program); g_free(server_script); g_free(log_path); return 0;
}
