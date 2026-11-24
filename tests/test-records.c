/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/records.h"
#include "records-fixture.h"
#include "backends/records-cache.h"
#include <gio/gunixsocketaddress.h>
#include <glib/gstdio.h>
#include <sys/stat.h>
static ESourceRegistry *registry;
static void workflow(ICalComponentKind kind,gboolean remote) {
  g_autoptr(GError) error=NULL; g_autoptr(ESource) source=records_test_source(registry,kind,remote);
  g_assert_true(e_source_has_extension(source,cwc_record_extension(kind))); g_assert_false(e_source_has_extension(source,E_SOURCE_EXTENSION_CALENDAR));
  g_autoptr(ECalClient) client=cwc_records_connect(source,kind,NULL,&error); g_assert_no_error(error); g_assert_nonnull(client);
  g_autoptr(ICalComponent) calendar=cwc_record_new(kind); g_autoptr(ICalComponent) comp=i_cal_component_get_first_component(calendar,kind);
  i_cal_component_set_summary(comp,"任务／日志 ✓"); i_cal_component_set_description(comp,"First line\n第二行");
  g_autoptr(ICalProperty) custom=i_cal_property_new_x("preserved"); i_cal_property_set_x_name(custom,"X-RECORD-TEST"); i_cal_component_add_property(comp,custom);
  gboolean created=cwc_records_write(client,kind,calendar,NULL,NULL,&error);if(!created) {g_autofree gchar *wire=cwc_component_serialize(calendar);g_test_message("Initial record payload: %s",wire);}g_assert_no_error(error);g_assert_true(created);
  g_autoptr(GPtrArray) rows=cwc_records_load(client,kind,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(rows->len,==,1);
  CwcRecord *old=rows->pdata[0]; g_autoptr(ICalComponent) read=cwc_record_component(old,kind); g_assert_cmpstr(i_cal_component_get_summary(read),==,"任务／日志 ✓");
  g_autoptr(ICalComponent) changed=cwc_component_clone(old->calendar),changed_comp=i_cal_component_get_first_component(changed,kind); i_cal_component_set_summary(changed_comp,"Updated record");
  gboolean saved=cwc_records_write(client,kind,changed,old,NULL,&error); g_assert_no_error(error); g_assert_true(saved);
  g_assert_false(cwc_records_write(client,kind,calendar,old,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG); g_clear_error(&error);
  g_assert_false(cwc_records_write(client,kind,NULL,old,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG); g_clear_error(&error);
  g_autoptr(GPtrArray) latest=cwc_records_load(client,kind,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(latest->len,==,1);
  CwcRecord *current=latest->pdata[0]; g_autoptr(ICalComponent) latest_comp=cwc_record_component(current,kind); g_assert_cmpstr(i_cal_component_get_summary(latest_comp),==,"Updated record");
  g_autofree gchar *extra=e_cal_util_component_dup_x_property(latest_comp,"X-RECORD-TEST"); g_assert_cmpstr(extra,==,"preserved");
  g_autoptr(ICalComponent) series=cwc_component_clone(current->calendar),master=i_cal_component_get_first_component(series,kind);
  g_autoptr(ICalTime) day=i_cal_time_new_from_string("20300101"),rid=i_cal_time_new_from_string("20300102"); i_cal_component_set_dtstart(master,day);
  g_autoptr(ICalProperty) rule=i_cal_property_new_from_string("RRULE:FREQ=DAILY;COUNT=3"); i_cal_component_add_property(master,rule);
  g_autoptr(ICalComponent) exception=cwc_component_clone(master); cwc_component_remove_properties(exception,I_CAL_RRULE_PROPERTY); i_cal_component_set_recurrenceid(exception,rid); i_cal_component_set_dtstart(exception,rid); i_cal_component_set_summary(exception,"Exception entry"); i_cal_component_add_component(series,exception);
  g_autoptr(ICalTime) kept_rid=i_cal_time_new_from_string("20300103");
  g_autoptr(ICalComponent) kept=cwc_component_clone(master);cwc_component_remove_properties(kept,I_CAL_RRULE_PROPERTY);
  i_cal_component_set_recurrenceid(kept,kept_rid);i_cal_component_set_dtstart(kept,kept_rid);i_cal_component_set_summary(kept,"Retained exception");i_cal_component_add_component(series,kept);
  g_assert_true(cwc_records_write(client,kind,series,current,NULL,&error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) repeated=cwc_records_load(client,kind,NULL,&error); g_assert_no_error(error); CwcRecord *family=repeated->pdata[0]; g_assert_cmpint(i_cal_component_count_components(family->calendar,kind),==,3);
  g_autoptr(ICalComponent) reduced=cwc_component_clone(family->calendar); ICalComponent *part=i_cal_component_get_first_component(reduced,kind); while(part) { g_autofree gchar *id=cwc_component_rid(part); if(!g_strcmp0(id,"20300102")) { i_cal_component_remove_component(reduced,part); g_object_unref(part); break; } g_object_unref(part); part=i_cal_component_get_next_component(reduced,kind); }
  g_assert_true(cwc_records_write(client,kind,reduced,family,NULL,&error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) restored=cwc_records_load(client,kind,NULL,&error); g_assert_no_error(error); current=restored->pdata[0]; g_assert_cmpint(i_cal_component_count_components(current->calendar,kind),==,2);
  g_autoptr(ICalComponent) remaining=cwc_record_component(current,kind); g_assert_cmpint(i_cal_component_count_properties(remaining,I_CAL_EXDATE_PROPERTY),==,0);
  guint masters=0,exceptions=0;part=i_cal_component_get_first_component(current->calendar,kind);
  while(part) {g_autofree gchar *id=cwc_component_rid(part);
    if(id && *id) {exceptions++;g_assert_cmpstr(id,==,"20300103");g_assert_cmpstr(i_cal_component_get_summary(part),==,"Retained exception");}
    else {masters++;g_assert_cmpint(i_cal_component_count_properties(part,I_CAL_EXDATE_PROPERTY),==,0);g_assert_cmpint(i_cal_component_count_properties(part,I_CAL_RRULE_PROPERTY),==,1);}
    g_object_unref(part);part=i_cal_component_get_next_component(current->calendar,kind);
  }
  g_assert_cmpuint(masters,==,1);g_assert_cmpuint(exceptions,==,1);
  g_assert_true(cwc_records_write(client,kind,NULL,current,NULL,&error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) empty=cwc_records_load(client,kind,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(empty->len,==,0);
  g_autoptr(GCancellable) cancel=g_cancellable_new(); g_cancellable_cancel(cancel); g_assert_null(cwc_records_load(client,kind,cancel,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED); g_clear_error(&error);
}
static void validation(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ICalComponent) calendar=cwc_record_new(I_CAL_VTODO_COMPONENT),comp=cwc_record_primary(calendar,I_CAL_VTODO_COMPONENT);
  g_autoptr(ICalProperty) start=i_cal_property_new_from_string("DTSTART;TZID=Asia/Singapore:20300102T100000"),due=i_cal_property_new_from_string("DUE:20300102T010000Z"); i_cal_component_add_property(comp,start); i_cal_component_add_property(comp,due);
  g_assert_false(cwc_record_validate(calendar,I_CAL_VTODO_COMPONENT,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA); g_clear_error(&error);
  g_autoptr(ICalTime) later=i_cal_time_new_from_string("20300102T030000Z"); i_cal_property_set_due(due,later); g_assert_true(cwc_record_validate(calendar,I_CAL_VTODO_COMPONENT,&error)); g_assert_no_error(error);
  cwc_component_remove_properties(comp,I_CAL_DTSTART_PROPERTY); g_autoptr(ICalProperty) custom=i_cal_property_new_from_string("DTSTART;TZID=Cwc/Fixed:20300102T100000"); i_cal_component_add_property(comp,custom);
  g_autoptr(ICalComponent) zone=i_cal_component_new_from_string("BEGIN:VTIMEZONE\r\nTZID:Cwc/Fixed\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:+0200\r\nTZOFFSETTO:+0200\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n"); i_cal_component_add_component(calendar,zone);
  g_autoptr(ICalTime) custom_later=i_cal_time_new_from_string("20300102T090000Z"); i_cal_property_set_due(due,custom_later); g_assert_true(cwc_record_validate(calendar,I_CAL_VTODO_COMPONENT,&error)); g_assert_no_error(error);
  g_autoptr(ICalTime) custom_earlier=i_cal_time_new_from_string("20300102T070000Z"); i_cal_property_set_due(due,custom_earlier); g_assert_false(cwc_record_validate(calendar,I_CAL_VTODO_COMPONENT,&error)); g_clear_error(&error);
}
static void control(const gchar *command) {
  g_autoptr(GError) error = NULL; g_autoptr(GSocketClient) client = g_socket_client_new(); g_socket_client_set_timeout(client, 15);
  g_autoptr(GSocketAddress) address = g_unix_socket_address_new(g_getenv("CWC_TEST_DAV_CONTROL"));
  g_autoptr(GSocketConnection) connection = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, &error); g_assert_no_error(error);
  g_autofree gchar *request = g_strconcat(command, "\n", NULL); gsize written;
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)), request, strlen(request), &written, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GDataInputStream) input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
  g_autofree gchar *response = g_data_input_stream_read_line(input, NULL, NULL, &error); g_assert_no_error(error); g_assert_cmpstr(response, ==, "OK");
}
static void cache_child(void) {
  if(!g_test_subprocess()) {g_test_skip("Separate-process saved-copy reader");return;}
  g_autoptr(GError) error=NULL;
  g_autoptr(CwcRecordsCopy) copy=cwc_records_cache_read("records-cache-fixture","https://records.invalid/list/","private-source-identity",I_CAL_VTODO_COMPONENT,NULL,&error);
  g_assert_no_error(error);g_assert_nonnull(copy);g_assert_cmpuint(copy->records->len,==,1);g_assert_true(copy->readonly);
  g_autoptr(ICalComponent) comp=cwc_record_component(copy->records->pdata[0],I_CAL_VTODO_COMPONENT);
  g_assert_cmpstr(i_cal_component_get_summary(comp),==,"Saved task ✓");
}
static void cache_roundtrip(void) {
  const gchar *uid="records-cache-fixture",*url="https://records.invalid/list/",*user="private-source-identity";
  g_autoptr(GError) error=NULL;g_autoptr(GPtrArray) rows=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_record_free);
  CwcRecord *record=g_new0(CwcRecord,1);record->calendar=cwc_record_new(I_CAL_VTODO_COMPONENT);
  g_autoptr(ICalComponent) comp=cwc_record_component(record,I_CAL_VTODO_COMPONENT);i_cal_component_set_summary(comp,"Saved task ✓");
  record->uid=g_strdup(i_cal_component_get_uid(comp));record->href=g_strdup("https://records.invalid/list/item.ics");record->version=g_strdup("\"first\"");g_ptr_array_add(rows,record);
  g_assert_true(cwc_records_cache_store(uid,url,user,I_CAL_VTODO_COMPONENT,rows,TRUE,200,NULL,&error));g_assert_no_error(error);
  g_autoptr(CwcRecordsCopy) copy=cwc_records_cache_read(uid,url,user,I_CAL_VTODO_COMPONENT,NULL,&error);g_assert_no_error(error);g_assert_nonnull(copy);
  g_assert_cmpuint(copy->records->len,==,1);g_assert_cmpint(copy->requested_at,==,200);g_assert_true(copy->readonly);
  g_test_trap_subprocess("/records/cache-read-child",15*G_USEC_PER_SEC,0);g_test_trap_assert_passed();
  const gchar *other_urls[]={"https://other.invalid/list/",url};const gchar *other_users[]={user,"different-user"};
  for(guint i=0;i<2;i++) {g_autoptr(CwcRecordsCopy) absent=cwc_records_cache_read(uid,other_urls[i],other_users[i],I_CAL_VTODO_COMPONENT,NULL,&error);g_assert_null(absent);g_assert_nonnull(error);g_clear_error(&error);}
  i_cal_component_set_summary(comp,"An older response");g_assert_true(cwc_records_cache_store(uid,url,user,I_CAL_VTODO_COMPONENT,rows,FALSE,100,NULL,&error));g_assert_no_error(error);
  g_clear_pointer(&copy,cwc_records_copy_free);copy=cwc_records_cache_read(uid,url,user,I_CAL_VTODO_COMPONENT,NULL,&error);g_assert_no_error(error);g_assert_true(copy->readonly);
  g_autoptr(ICalComponent) retained=cwc_record_component(copy->records->pdata[0],I_CAL_VTODO_COMPONENT);g_assert_cmpstr(i_cal_component_get_summary(retained),==,"Saved task ✓");
  g_ptr_array_add(rows,record);g_assert_false(cwc_records_cache_store(uid,url,user,I_CAL_VTODO_COMPONENT,rows,FALSE,300,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);g_clear_error(&error);g_ptr_array_steal_index(rows,1);
  g_autoptr(GPtrArray) empty=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_record_free);
  g_assert_true(cwc_records_cache_store(uid,url,user,I_CAL_VJOURNAL_COMPONENT,empty,FALSE,300,NULL,&error));g_assert_no_error(error);
  g_autoptr(CwcRecordsCopy) journal=cwc_records_cache_read(uid,url,user,I_CAL_VJOURNAL_COMPONENT,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(journal->records->len,==,0);
  g_autoptr(GCancellable) cancelled=g_cancellable_new();g_cancellable_cancel(cancelled);
  g_assert_null(cwc_records_cache_read(uid,url,user,I_CAL_VTODO_COMPONENT,cancelled,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&error);
  g_autofree gchar *hash=g_compute_checksum_for_string(G_CHECKSUM_SHA256,uid,-1),*folder=g_build_filename(g_get_user_cache_dir(),"clock-with-caldav","records-v1",hash,NULL);
  g_autoptr(GDir) dir=g_dir_open(folder,0,&error);g_assert_no_error(error);const gchar *name;
  while((name=g_dir_read_name(dir))) {
    g_autofree gchar *path=g_build_filename(folder,name,NULL),*text=NULL;g_assert_true(g_file_get_contents(path,&text,NULL,&error));g_assert_no_error(error);g_assert_null(strstr(text,user));
    GStatBuf file_stat;g_assert_cmpint(g_stat(path,&file_stat),==,0);g_assert_cmpint(file_stat.st_mode&0777,==,0600);
    g_assert_true(g_file_set_contents(path,"[Copy]\npayload=corrupted\nsha256=wrong\n",-1,&error));g_assert_no_error(error);
  }
  g_assert_null(cwc_records_cache_read(uid,url,user,I_CAL_VTODO_COMPONENT,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA);g_clear_error(&error);
  g_assert_true(cwc_records_cache_forget(uid,NULL,&error));g_assert_no_error(error);
  g_assert_false(cwc_records_cache_store(uid,url,user,I_CAL_VTODO_COMPONENT,rows,FALSE,400,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND);g_clear_error(&error);
}
static void offline_records(void) {
  if(!g_getenv("CWC_TEST_DAV_CONTROL")) {g_test_skip("Controlled private CalDAV fixture required");return;}
  const ICalComponentKind kinds[]={I_CAL_VTODO_COMPONENT,I_CAL_VJOURNAL_COMPONENT};
  for(guint i=0;i<G_N_ELEMENTS(kinds);i++) {
    ICalComponentKind kind=kinds[i];g_autoptr(GError) error=NULL;
    g_autoptr(ESource) source=records_test_source(registry,kind,TRUE);g_autoptr(ECalClient) client=cwc_records_connect(source,kind,NULL,&error);g_assert_no_error(error);
    g_autoptr(ICalComponent) calendar=cwc_record_new(kind);g_autoptr(ICalComponent) comp=cwc_record_primary(calendar,kind);i_cal_component_set_summary(comp,"Offline resource ✓");
    g_assert_true(cwc_records_write(client,kind,calendar,NULL,NULL,&error));g_assert_no_error(error);
    CwcRecordsLoadInfo info={0};g_autoptr(GPtrArray) rows=cwc_records_load_for_display(client,kind,TRUE,&info,NULL,&error);g_assert_no_error(error);g_assert_false(info.saved_copy);g_assert_null(info.message);g_assert_cmpuint(rows->len,==,1);
    g_assert_true(e_source_store_password_sync(source,"invalid-password",TRUE,NULL,&error));g_assert_no_error(error);
    g_assert_null(cwc_records_load_for_display(client,kind,TRUE,&info,NULL,&error));g_assert_nonnull(error);g_assert_false(info.saved_copy);g_clear_error(&error);
    g_assert_true(e_source_store_password_sync(source,g_getenv("CWC_TEST_DAV_PASSWORD"),TRUE,NULL,&error));g_assert_no_error(error);
    control("stop");g_clear_pointer(&rows,g_ptr_array_unref);rows=cwc_records_load_for_display(client,kind,TRUE,&info,NULL,&error);g_assert_no_error(error);g_assert_true(info.saved_copy);g_assert_nonnull(info.message);g_assert_cmpuint(rows->len,==,1);
    g_autoptr(ICalComponent) read=cwc_record_component(rows->pdata[0],kind);g_assert_cmpstr(i_cal_component_get_summary(read),==,"Offline resource ✓");cwc_records_load_info_clear(&info);
    g_assert_null(cwc_records_load(client,kind,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);
    g_assert_null(cwc_records_load_for_display(client,kind,FALSE,&info,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);
    g_autoptr(GCancellable) cancel=g_cancellable_new();g_cancellable_cancel(cancel);g_assert_null(cwc_records_load_for_display(client,kind,TRUE,&info,cancel,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&error);
    g_assert_false(cwc_records_write(client,kind,NULL,rows->pdata[0],NULL,&error));g_assert_nonnull(error);g_clear_error(&error);
    control("start");g_assert_true(cwc_records_write(client,kind,NULL,rows->pdata[0],NULL,&error));g_assert_no_error(error);g_clear_pointer(&rows,g_ptr_array_unref);
    rows=cwc_records_load_for_display(client,kind,TRUE,&info,NULL,&error);g_assert_no_error(error);g_assert_false(info.saved_copy);g_assert_cmpuint(rows->len,==,0);cwc_records_load_info_clear(&info);
    control("stop");g_clear_pointer(&rows,g_ptr_array_unref);rows=cwc_records_load_for_display(client,kind,TRUE,&info,NULL,&error);g_assert_no_error(error);g_assert_true(info.saved_copy);g_assert_cmpuint(rows->len,==,0);cwc_records_load_info_clear(&info);control("start");
  }
}
static void local_tasks(void) { workflow(I_CAL_VTODO_COMPONENT,FALSE); }
static void local_journal(void) { workflow(I_CAL_VJOURNAL_COMPONENT,FALSE); }
static void remote_tasks(void) { if(!g_getenv("CWC_TEST_DAV_URL")) {g_test_skip("Private CalDAV fixture required");return;} workflow(I_CAL_VTODO_COMPONENT,TRUE); }
static void remote_records(void) { if(!g_getenv("CWC_TEST_DAV_URL")) { g_test_skip("Private CalDAV fixture required"); return; } workflow(I_CAL_VTODO_COMPONENT,TRUE); workflow(I_CAL_VJOURNAL_COMPONENT,TRUE); }
int main(int argc,char **argv) { g_test_init(&argc,&argv,NULL); g_autoptr(GError) error=NULL; registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); g_test_add_func("/records/validation",validation);g_test_add_func("/records/cache-read-child",cache_child);g_test_add_func("/records/cache-roundtrip",cache_roundtrip);g_test_add_func("/records/offline",offline_records); g_test_add_func("/records/local-tasks",local_tasks); g_test_add_func("/records/local-journal",local_journal); g_test_add_func("/records/caldav",remote_records);g_test_add_func("/records/caldav-tasks",remote_tasks); gint result=g_test_run(); g_object_unref(registry); return result; }
