/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <gio/gunixsocketaddress.h>
#include "backends/edit.h"
#include "calendar/people.h"
#include "calendar/import.h"
#include "backends/import.h"
#include "backends/outbox.h"
#include "backends/ical-file.h"
#include <glib/gstdio.h>
#include <string.h>
static const gchar *program;
static gchar *name(const gchar *prefix) { GString *text=g_string_new(prefix); for(guint k=0;k<35;k++) g_string_append(text,"研究😀; \"A\" ^ "); g_string_append(text,"   "); return g_string_free(text,FALSE); }
static ICalComponent *fixture(void) {
  ICalComponent *calendar=i_cal_component_new_from_string("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//People Transport//EN\r\nBEGIN:VEVENT\r\nUID:people-transport\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nRRULE:FREQ=DAILY;COUNT=3\r\nSUMMARY:Master\r\nORGANIZER;CN=Org:mailto:organizer@example.test\r\nATTENDEE;CN=Person;ROLE=REQ-PARTICIPANT;X-KEEP=attendee:mailto:attendee@example.test\r\nEND:VEVENT\r\nBEGIN:VEVENT\r\nUID:people-transport\r\nDTSTAMP:20260101T000000Z\r\nRECURRENCE-ID:20260302T090000Z\r\nDTSTART:20260302T140000Z\r\nDTEND:20260302T150000Z\r\nSUMMARY:Exception\r\nORGANIZER;CN=Org:mailto:organizer@example.test\r\nATTENDEE;CN=Person;ROLE=OPT-PARTICIPANT;X-KEEP=exception:mailto:attendee@example.test\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");
  ICalComponent *event=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT);
  while(event) { const ICalPropertyKind kinds[]={I_CAL_ORGANIZER_PROPERTY,I_CAL_ATTENDEE_PROPERTY}; for(guint k=0;k<2;k++) { g_autoptr(ICalProperty) person=i_cal_component_get_first_property(event,kinds[k]); g_autoptr(ICalParameter) cn=i_cal_property_get_first_parameter(person,I_CAL_CN_PARAMETER); g_autofree gchar *text=name(k ? "Person: " : "Org: "); i_cal_parameter_set_cn(cn,text); } g_object_unref(event); event=i_cal_component_get_next_component(calendar,I_CAL_VEVENT_COMPONENT); }
  return calendar;
}
static void check(ICalComponent *event) {
  const ICalPropertyKind kinds[]={I_CAL_ORGANIZER_PROPERTY,I_CAL_ATTENDEE_PROPERTY};
  for(guint k=0;k<2;k++) { g_autoptr(ICalProperty) person=i_cal_component_get_first_property(event,kinds[k]); g_assert_nonnull(person); g_autofree gchar *expected=name(k ? "Person: " : "Org: "),*actual=cwc_person_value(person,CWC_PERSON_NAME); if(g_strcmp0(actual,expected)) g_test_message("%s CN bytes %zu/%zu",k ? "Attendee" : "Organizer",actual ? strlen(actual) : 0,strlen(expected)); g_assert_true(!g_strcmp0(actual,expected)); }
}
static void control(const gchar *command) {
  g_autoptr(GError) error=NULL; g_autoptr(GSocketClient) client=g_socket_client_new(); g_socket_client_set_timeout(client,15);
  g_autoptr(GSocketAddress) address=g_unix_socket_address_new(g_getenv("CWC_TEST_DAV_CONTROL")); g_autoptr(GSocketConnection) connection=g_socket_client_connect(client,G_SOCKET_CONNECTABLE(address),NULL,&error); g_assert_no_error(error);
  g_autofree gchar *request=g_strconcat(command,"\n",NULL); gsize written; g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),request,strlen(request),&written,NULL,&error)); g_assert_no_error(error);
  g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection))); g_autofree gchar *response=g_data_input_stream_read_line(input,NULL,NULL,&error); g_assert_no_error(error); g_assert_cmpstr(response,==,"OK");
}
static void query(ECalClient *client) {
  g_autoptr(GError) error=NULL; CwcQueryInfo info={0}; g_autoptr(GPtrArray) events=cwc_calendar_query_pending_full(client,1772323200,1772668800,NULL,&info,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(events->len,==,3); for(guint k=0;k<events->len;k++) check(((CwcEvent *)events->pdata[k])->component); g_free(info.message);
}
static void pending_records(void) {
  g_autoptr(GError) error=NULL; g_autofree gchar *directory=g_dir_make_tmp("cwc-people-pending-XXXXXX",&error); g_assert_no_error(error); g_autoptr(ICalComponent) calendar=fixture();
  g_autofree gchar *file_text=cwc_component_serialize(calendar); g_autoptr(GPtrArray) imported_file=cwc_ical_import_parse(file_text,strlen(file_text),&error); g_assert_no_error(error); g_assert_cmpuint(imported_file->len,==,1);
  ICalComponent *file_event=i_cal_component_get_first_component(imported_file->pdata[0],I_CAL_VEVENT_COMPONENT); while(file_event) { check(file_event); g_object_unref(file_event); file_event=i_cal_component_get_next_component(imported_file->pdata[0],I_CAL_VEVENT_COMPONENT); }
  g_autoptr(CwcPending) imported=cwc_import_pending("source",calendar,&error); g_assert_no_error(error); g_assert_true(cwc_outbox_store(directory,imported,&error)); g_assert_no_error(error);
  g_autoptr(CwcPending) read=cwc_outbox_read(directory,imported->id,&error); g_assert_no_error(error); check(read->draft); ICalComponent *event=i_cal_component_get_first_component(read->resource,I_CAL_VEVENT_COMPONENT); while(event) { check(event); g_object_unref(event); event=i_cal_component_get_next_component(read->resource,I_CAL_VEVENT_COMPONENT); }
  g_autoptr(CwcPending) edited=g_new0(CwcPending,1); edited->calendar_uid=g_strdup("source"); edited->revision=g_strdup("revision"); edited->scope=E_CAL_OBJ_MOD_ALL; edited->base=cwc_component_clone(imported->draft); edited->draft=cwc_component_clone(imported->draft); g_assert_true(cwc_outbox_store(directory,edited,&error)); g_assert_no_error(error);
  g_clear_pointer(&read,cwc_pending_free); read=cwc_outbox_read(directory,edited->id,&error); g_assert_no_error(error); check(read->base); check(read->draft);
  g_autoptr(GDir) dir=g_dir_open(directory,0,&error); g_assert_no_error(error); const gchar *entry; while((entry=g_dir_read_name(dir))) { g_autofree gchar *path=g_build_filename(directory,entry,NULL); g_assert_cmpint(g_unlink(path),==,0); } g_clear_pointer(&dir,g_dir_close); g_assert_cmpint(g_rmdir(directory),==,0);
}
static void backend(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); const gchar *url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source=url ? cwc_calendar_create_dav(registry,"People wire",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error) : cwc_calendar_create_local(registry,"People wire",NULL,&error); g_assert_no_error(error); g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  g_autoptr(ICalComponent) calendar=fixture(); g_assert_true(cwc_calendar_family_write(client,"people-transport",calendar,NULL,NULL,&error)); g_assert_no_error(error);
  g_autoptr(CwcFamily) family=cwc_calendar_family_read(client,"people-transport",NULL,&error); g_assert_no_error(error); g_assert_cmpuint(family->family->len,==,2); for(guint k=0;k<family->family->len;k++) check(family->family->pdata[k]);
  g_assert_true(cwc_calendar_family_wait(client,"people-transport",calendar,NULL,&error)); g_assert_no_error(error);
  query(client); query(client);
  g_autofree gchar *directory=g_dir_make_tmp("cwc-people-export-XXXXXX",&error); g_assert_no_error(error); g_autofree gchar *path=g_build_filename(directory,"people.ics",NULL); g_autoptr(GFile) file=g_file_new_for_path(path); guint count=0; g_assert_true(cwc_calendar_export_all(client,file,&count,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(count,==,1); g_autofree gchar *wire=NULL; g_assert_true(g_file_get_contents(path,&wire,NULL,&error)); g_assert_no_error(error); g_assert_null(strstr(wire,"X-CWC-CN-TAIL-1")); g_autoptr(ICalComponent) exported=i_cal_component_new_from_string(wire); cwc_people_restore_resource(exported,wire); ICalComponent *event=i_cal_component_get_first_component(exported,I_CAL_VEVENT_COMPONENT); while(event) { check(event); g_object_unref(event); event=i_cal_component_get_next_component(exported,I_CAL_VEVENT_COMPONENT); } g_unlink(path); g_rmdir(directory);
  g_autoptr(ICalComponent) identity=NULL; for(guint k=0;k<family->family->len;k++) if(!e_cal_util_component_is_instance(family->family->pdata[k])) identity=g_object_ref(family->family->pdata[k]); g_assert_nonnull(identity);
  g_autoptr(CwcEditVersion) latest=cwc_calendar_edit_version(client,identity,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error); i_cal_component_set_summary(latest->component,"Updated master");
  g_assert_true(cwc_calendar_save_revision(client,latest->component,FALSE,E_CAL_OBJ_MOD_ALL,latest->revision,NULL,&error)); g_assert_no_error(error); query(client);
  g_autoptr(CwcFamily) updated=cwc_calendar_family_read(client,"people-transport",NULL,&error); g_assert_no_error(error); g_assert_cmpuint(updated->family->len,==,2); for(guint k=0;k<updated->family->len;k++) { check(updated->family->pdata[k]); if(!e_cal_util_component_is_instance(updated->family->pdata[k])) g_assert_cmpstr(i_cal_component_get_summary(updated->family->pdata[k]),==,"Updated master"); }
  g_assert_false(cwc_calendar_save_revision(client,identity,FALSE,E_CAL_OBJ_MOD_ALL,family->revision,NULL,&error)); g_assert_true(cwc_calendar_is_conflict(error)); g_clear_error(&error);
  if(g_getenv("CWC_TEST_DAV_CONTROL")) { control("stop"); query(client); g_autoptr(GSubprocess) child=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,program,"--read-source",e_source_get_uid(source),NULL); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(child,NULL,&error)); g_assert_no_error(error); control("start"); }
  else { g_autoptr(GSubprocess) child=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,program,"--read-source",e_source_get_uid(source),NULL); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(child,NULL,&error)); g_assert_no_error(error); }
  if(!url) {
    ICalComponent *raw=NULL; g_assert_true(e_cal_client_get_object_sync(client,"people-transport",NULL,&raw,NULL,&error)); g_assert_no_error(error); g_autoptr(ICalComponent) native=raw; g_autofree gchar *stored_text=i_cal_component_as_ical_string(native);
    g_autoptr(ICalProperty) stored_person=i_cal_component_get_first_property(native,I_CAL_ATTENDEE_PROPERTY); g_autofree gchar *stored_name=cwc_person_value(stored_person,CWC_PERSON_NAME),*complete_name=name("Person: "); if(g_strcmp0(stored_name,complete_name)) g_assert_nonnull(strstr(stored_text,"X-CWC-CN-TAIL-1"));
    g_autoptr(ICalProperty) native_person=i_cal_component_get_first_property(native,I_CAL_ATTENDEE_PROPERTY); g_autoptr(ICalParameter) cn=i_cal_property_get_first_parameter(native_person,I_CAL_CN_PARAMETER); i_cal_parameter_set_cn(cn,"External name"); g_assert_true(e_cal_client_modify_object_sync(client,native,E_CAL_OBJ_MOD_ALL,E_CAL_OPERATION_FLAG_CONFLICT_FAIL,NULL,&error)); g_assert_no_error(error);
    g_autoptr(CwcEditVersion) external=cwc_calendar_edit_version(client,identity,E_CAL_OBJ_MOD_ALL,NULL,&error); g_assert_no_error(error); g_autoptr(ICalProperty) external_person=i_cal_component_get_first_property(external->component,I_CAL_ATTENDEE_PROPERTY); g_autofree gchar *external_name=cwc_person_value(external_person,CWC_PERSON_NAME); g_assert_cmpstr(external_name,==,"External name");
    g_autoptr(ICalParameter) external_cn=i_cal_property_get_first_parameter(external_person,I_CAL_CN_PARAMETER); g_autofree gchar *restored_name=name("Person: "); i_cal_parameter_set_cn(external_cn,restored_name); g_assert_true(cwc_calendar_save_revision(client,external->component,FALSE,E_CAL_OBJ_MOD_ALL,external->revision,NULL,&error)); g_assert_no_error(error); query(client);
    g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1"); g_autofree gchar *disk_path=g_build_filename(e_get_user_data_dir(),"calendar",e_source_get_uid(source),"calendar.ics",NULL); gboolean persisted=FALSE; gint64 until=g_get_monotonic_time()+5*G_TIME_SPAN_SECOND;
    while(g_get_monotonic_time()<until) { g_autofree gchar *contents=NULL; if(g_file_get_contents(disk_path,&contents,NULL,NULL) && strstr(contents,"SUMMARY:Updated master")) { persisted=TRUE; break; } g_usleep(20000); } g_assert_true(persisted);
    g_autoptr(GSubprocess) disk_reader=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,program,"--read-file",disk_path,NULL); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(disk_reader,NULL,&error)); g_assert_no_error(error);

  }

}
int main(int argc,char **argv) {
  program=argv[0];
  if(argc==3 && !g_strcmp0(argv[1],"--read-file")) { g_autoptr(GError) error=NULL; g_autofree gchar *text=NULL; g_assert_true(g_file_get_contents(argv[2],&text,NULL,&error)); g_assert_no_error(error); g_autoptr(ICalComponent) calendar=i_cal_component_new_from_string(text); g_assert_nonnull(calendar); g_assert_cmpint(i_cal_component_count_errors(calendar),==,0); cwc_people_restore_local(calendar); guint count=0; ICalComponent *event=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT); while(event) { check(event); count++; g_object_unref(event); event=i_cal_component_get_next_component(calendar,I_CAL_VEVENT_COMPONENT); } g_assert_cmpuint(count,==,2); return 0; }
  if(argc==3 && !g_strcmp0(argv[1],"--read-source")) { g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); g_autoptr(ESource) source=e_source_registry_ref_source(registry,argv[2]); g_assert_nonnull(source); g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error); query(client); return 0; }
  g_test_init(&argc,&argv,NULL); g_test_add_func("/people-transport/backend",backend); g_test_add_func("/people-transport/pending-records",pending_records); return g_test_run();
}
