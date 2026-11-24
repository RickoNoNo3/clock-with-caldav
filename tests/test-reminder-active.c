/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "reminder-notifications.h"
static GVariant *state(void) {
  g_autoptr(GVariant) reply=control("GetActive",NULL,G_VARIANT_TYPE("(a{u(ss)})"));
  GVariant *items=NULL; g_variant_get(reply,"(@a{u(ss)})",&items); return items;
}
static guint visible(const gchar *wanted,gchar **body) {
  g_autoptr(GVariant) items=state(); GVariantIter iter; guint id; const gchar *title,*text;
  g_variant_iter_init(&iter,items);
  while(g_variant_iter_next(&iter,"{u(&s&s)}",&id,&title,&text)) if(!g_strcmp0(title,wanted)) { if(body) *body=g_strdup(text); return id; }
  return 0;
}
static guint wait_visible(const gchar *title,gboolean expected) {
  gint64 until=g_get_monotonic_time()+12*G_USEC_PER_SEC; guint id;
  do { id=visible(title,NULL); if((id!=0)==expected) return id; pump_for(20); } while(g_get_monotonic_time()<until);
  g_error("Notification visibility mismatch for %s: expected %d, id %u",title,expected,id); return 0;
}
static void wait_empty(void) {
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  do { g_autoptr(GVariant) items=state(); if(!g_variant_n_children(items)) return; pump_for(20); } while(g_get_monotonic_time()<until);
  g_error("Notifications remained active");
}
static void confirm_id(guint id) { g_autoptr(GVariant) reply=control("Confirm",g_variant_new("(u)",id),G_VARIANT_TYPE("()")); }
static gchar *ledger_key(CwcReminders *manager,const gchar *title) {
  GHashTableIter iter; gpointer key,value; g_hash_table_iter_init(&iter,manager->active);
  while(g_hash_table_iter_next(&iter,&key,&value)) {
    Notice *notice=g_object_get_data(G_OBJECT(value),"notice"); if(!g_strcmp0(notice->title,title)) return g_strdup(key);
  }
  g_error("Missing active notice %s",title); return NULL;
}
static void commit(ECalClient *client,ICalComponent *comp) {
  g_autoptr(GError) error=NULL; g_assert_true(reminder_save(client,comp,FALSE,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error);
}
int main(int argc,char **argv) {
  g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1"); g_test_init(&argc,&argv,NULL);
  g_assert_true(argc==2 || (argc==1 && g_getenv("CWC_TEST_NOTIFICATION_SERVER")));
  server_script=g_canonicalize_filename(argc==2 ? argv[1] : g_getenv("CWC_TEST_NOTIFICATION_SERVER"),NULL);
  test_program=g_canonicalize_filename(argv[0],NULL); log_path=g_build_filename(g_get_user_runtime_dir(),"active-notifications.jsonl",NULL);
  g_autoptr(GError) error=NULL; connection=g_bus_get_sync(G_BUS_TYPE_SESSION,NULL,&error); g_assert_no_error(error);
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  const gchar *url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source=url ? cwc_calendar_create_dav(registry,"Active reminders",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error) : cwc_calendar_create_local(registry,"Active reminders",NULL,&error); g_assert_no_error(error);
  ESource *registered=e_source_registry_ref_source(registry,e_source_get_uid(source)); g_assert_nonnull(registered); g_clear_object(&source); source=registered;
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  start_server(TRUE,FALSE); CwcReminders *manager=cwc_reminders_new(registry); wait_manager(manager,TRUE);
  g_autoptr(ICalComponent) event=save_event(client,"active original",1); guint original=wait_visible("active original",TRUE);
  g_autofree gchar *key=ledger_key(manager,"active original"); gint64 sent=g_key_file_get_int64(manager->ledger,key,"SentAt",NULL);
  g_autoptr(ICalComponent) edit=read_event(client,event); i_cal_component_set_summary(edit,"active updated"); i_cal_component_set_location(edit,"Updated room"); commit(client,edit);
  g_assert_cmpuint(wait_visible("active updated",TRUE),==,original); g_assert_cmpuint(visible("active original",NULL),==,0);
  g_autofree gchar *body=NULL; visible("active updated",&body); g_assert_nonnull(strstr(body,"Updated room"));
  g_assert_cmpint(g_key_file_get_int64(manager->ledger,key,"SentAt",NULL),==,sent); g_assert_true(g_key_file_has_key(manager->ledger,key,"UpdatedAt",NULL));
  g_autoptr(ICalComponent) other=save_event(client,"independent active",1); guint independent=wait_visible("independent active",TRUE); g_assert_cmpuint(independent,!=,original);
  guint previous=attempts_count(); fail_next(2); i_cal_component_set_summary(edit,"active retry update"); commit(client,edit);
  g_assert_cmpuint(wait_visible("active retry update",TRUE),==,original); g_assert_cmpuint(attempts_count(),>=,previous+3); g_assert_cmpuint(visible("independent active",NULL),==,independent);
  g_print("ok content updates preserve the notification id and recover from update failure\n");
  /* Confirmation is delivered before idle-priority query completion. */
  i_cal_component_set_summary(edit,"confirmed during query"); commit(client,edit); recover(manager); g_assert_cmpuint(g_hash_table_size(manager->checking),>,0);
  confirm_id(original); wait_visible("active retry update",FALSE); pump_for(700); g_assert_cmpuint(visible("confirmed during query",NULL),==,0);
  g_assert_true(g_key_file_has_key(manager->ledger,key,"AcknowledgedAt",NULL)); confirm_id(independent); wait_empty();
  g_print("ok user confirmation wins over an in-flight update and preserves other reminders\n");
  g_autoptr(ICalComponent) confirmed_close=save_event(client,"confirmation close failure",1);
  guint confirmed_id=wait_visible("confirmation close failure",TRUE);
  g_autofree gchar *confirmed_key=ledger_key(manager,"confirmation close failure");
  g_autoptr(GVariant) fail_confirm_close=control("FailNextClose",g_variant_new("(u)",10),G_VARIANT_TYPE("()"));
  confirm_id(confirmed_id); pump_for(150);
  g_assert_true(g_key_file_has_key(manager->ledger,confirmed_key,"AcknowledgedAt",NULL));
  g_assert_false(g_key_file_has_key(manager->ledger,confirmed_key,"WithdrawnAt",NULL));
  guint before_confirm_update=attempts_count();
  /* A queued refresh after confirmation must only retry closing the notice. */
  recover(manager); pump_for(200);
  g_assert_cmpuint(attempts_count(),==,before_confirm_update);
  g_autoptr(GVariant) reset_confirm_close=control("FailNextClose",g_variant_new("(u)",0),G_VARIANT_TYPE("()"));
  recover(manager); wait_empty();
  g_print("ok confirmation is durable while notification closure retries without re-showing\n");
  const gchar *titles[]={"delete active","cancel active","remove alarm active"};
  for(guint i=0;i<G_N_ELEMENTS(titles);i++) {
    g_autoptr(ICalComponent) item=save_event(client,titles[i],1); wait_visible(titles[i],TRUE); g_autofree gchar *item_key=ledger_key(manager,titles[i]);
    g_autoptr(ICalComponent) latest=read_event(client,item);
    if(i==0) { g_assert_true(cwc_calendar_remove(client,latest,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error); }
    else {
      if(i==1) i_cal_component_set_status(latest,I_CAL_STATUS_CANCELLED);
      else { ICalComponent *alarm=i_cal_component_get_first_component(latest,I_CAL_VALARM_COMPONENT); g_assert_nonnull(alarm); i_cal_component_remove_component(latest,alarm); g_object_unref(alarm); }
      commit(client,latest);
    }
    wait_visible(titles[i],FALSE); g_assert_true(g_key_file_has_key(manager->ledger,item_key,"WithdrawnAt",NULL)); g_assert_false(g_key_file_has_key(manager->ledger,item_key,"AcknowledgedAt",NULL));
  }
  g_print("ok deletion, cancellation and alarm removal withdraw visible notifications without acknowledgement\n");
  g_autoptr(ICalComponent) compatible=save_event(client,"compatible action active",1);wait_visible("compatible action active",TRUE);g_autofree gchar *compatible_key=ledger_key(manager,"compatible action active");
  g_autoptr(ICalComponent) compatible_latest=read_event(client,compatible);g_autoptr(ICalComponent) compatible_alarm=i_cal_component_get_first_component(compatible_latest,I_CAL_VALARM_COMPONENT);g_autoptr(ICalProperty) compatible_action=i_cal_component_get_first_property(compatible_alarm,I_CAL_ACTION_PROPERTY);i_cal_property_set_action(compatible_action,I_CAL_ACTION_AUDIO);commit(client,compatible_latest);
  wait_visible("compatible action active",FALSE);g_assert_true(g_key_file_has_key(manager->ledger,compatible_key,"WithdrawnAt",NULL));g_assert_false(g_key_file_has_key(manager->ledger,compatible_key,"AcknowledgedAt",NULL));
  g_print("ok a changed action withdraws its desktop notification while preserving compatibility data\n");

  g_autoptr(ICalComponent) moved=save_event(client,"move active",1); guint old_id=wait_visible("move active",TRUE); g_autofree gchar *move_key=ledger_key(manager,"move active");
  g_autoptr(ICalComponent) moved_latest=read_event(client,moved); time_t when=time(NULL)+6;
  g_autoptr(ICalTime) start=i_cal_time_new_from_timet_with_zone(when,FALSE,i_cal_timezone_get_utc_timezone()),end=i_cal_time_new_from_timet_with_zone(when+3600,FALSE,i_cal_timezone_get_utc_timezone());
  i_cal_component_set_dtstart(moved_latest,start); i_cal_component_set_dtend(moved_latest,end); commit(client,moved_latest);
  wait_visible("move active",FALSE); g_assert_false(g_key_file_has_key(manager->ledger,move_key,"AcknowledgedAt",NULL));
  guint new_id=wait_visible("move active",TRUE); g_assert_cmpuint(new_id,!=,old_id); confirm_id(new_id); wait_empty();
  g_print("ok rescheduling withdraws the old notification and preserves the future trigger\n");
  g_autoptr(ICalComponent) closing=save_event(client,"close retry active",1); wait_visible("close retry active",TRUE);
  g_autoptr(GVariant) fail_close=control("FailNextClose",g_variant_new("(u)",1),G_VARIANT_TYPE("()"));
  g_assert_true(cwc_calendar_remove(client,closing,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error); wait_visible("close retry active",FALSE);
  g_autoptr(ICalComponent) delegated=save_event(client,"handoff active",1); wait_visible("handoff active",TRUE);
  g_autoptr(GVariant) fail_handoff_close=control("FailNextClose",g_variant_new("(u)",1),G_VARIANT_TYPE("()"));
  guint owner=g_bus_own_name_on_connection(connection,"org.gnome.Evolution-alarm-notify",G_BUS_NAME_OWNER_FLAGS_NONE,NULL,NULL,NULL,NULL);
  wait_empty(); g_bus_unown_name(owner); pump_for(600); g_assert_cmpuint(visible("handoff active",NULL),==,0);
  g_print("ok close failure is retried and provider handoff retracts owned notifications\n");
  g_autoptr(ICalComponent) external=save_event(client,"external acknowledgement",1); wait_visible("external acknowledgement",TRUE);
  g_autoptr(ICalComponent) external_current=read_event(client,external);
  ECalComponent *external_comp=e_cal_component_new_from_icalcomponent(cwc_component_clone(external_current)); GSList *ids=e_cal_component_get_alarm_uids(external_comp); g_assert_nonnull(ids);
  g_assert_true(e_cal_client_discard_alarm_sync(client,i_cal_component_get_uid(external),NULL,ids->data,E_CAL_OPERATION_FLAG_NONE,NULL,&error)); g_assert_no_error(error);
  g_slist_free_full(ids,g_free); g_object_unref(external_comp); wait_empty();
  g_print("ok another client acknowledgement retracts an already visible reminder\n");
  g_autoptr(ICalComponent) disabled=save_event(client,"disabled active",1); wait_visible("disabled active",TRUE);
  e_source_set_enabled(source,FALSE); g_assert_true(e_source_write_sync(source,NULL,&error)); g_assert_no_error(error); wait_empty();
  e_source_set_enabled(source,TRUE); g_assert_true(e_source_write_sync(source,NULL,&error)); g_assert_no_error(error); pump_for(600); g_assert_cmpuint(visible("disabled active",NULL),==,0);
  g_autoptr(ICalComponent) shutdown=save_event(client,"shutdown active",1); wait_visible("shutdown active",TRUE);
  g_object_unref(manager); wait_empty(); stop_server(); g_object_unref(connection);
  g_free(server_script); g_free(test_program); g_free(log_path); g_print("ok disabled sources and shutdown remove owned notifications\n"); return 0;
}
