/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <gio/gunixsocketaddress.h>
#include "calendar/import.h"
#include "backends/import.h"
#include "backends/replay.h"
#include "backends/edit.h"
#include "import-fixture.h"
#include <string.h>
static const gchar *program;
static void pump(void) { gint64 end=g_get_monotonic_time()+100000; do { while(g_main_context_iteration(NULL,FALSE)); g_usleep(1000); } while(g_get_monotonic_time()<end); }
static gchar *replace(const gchar *input,const gchar *before,const gchar *after) { g_auto(GStrv) parts=g_strsplit(input,before,-1); return g_strjoinv(after,parts); }
static void parse(void) {
  g_autoptr(GError) error=NULL; g_autoptr(GPtrArray) resources=cwc_ical_import_parse(import_fixture,strlen(import_fixture),&error); g_assert_no_error(error); g_assert_cmpuint(resources->len,==,2);
  g_assert_cmpint(i_cal_component_count_components(resources->pdata[0],I_CAL_VEVENT_COMPONENT),==,2);
  g_assert_cmpint(i_cal_component_count_components(resources->pdata[1],I_CAL_VTIMEZONE_COMPONENT),==,0);
  g_autofree gchar *bom=g_strconcat("\357\273\277",import_fixture,NULL); g_autoptr(GPtrArray) unicode=cwc_ical_import_parse(bom,strlen(bom),&error); g_assert_no_error(error); g_assert_cmpuint(unicode->len,==,2);
  g_auto(GStrv) parts=g_strsplit(import_fixture,"\r",-1); g_autofree gchar *lf=g_strjoinv("",parts); g_autoptr(GPtrArray) unix_file=cwc_ical_import_parse(lf,strlen(lf),&error); g_assert_no_error(error); g_assert_cmpuint(unix_file->len,==,2);
  g_autofree gchar *without_prodid=replace(import_fixture,"PRODID:-//Import Test//EN\r\n",""); g_autofree gchar *without_stamp=replace(without_prodid,"DTSTAMP:20260101T000000Z\r\n","");
  g_autoptr(GPtrArray) normalized=cwc_ical_import_parse(without_stamp,strlen(without_stamp),&error); g_assert_no_error(error); g_assert_cmpuint(normalized->len,==,2); g_assert_cmpint(i_cal_component_count_properties(normalized->pdata[0],I_CAL_PRODID_PROPERTY),==,1);
  g_autoptr(ICalComponent) normalized_event=cwc_ical_resource_identity(normalized->pdata[0]); g_autoptr(ICalTime) stamp=i_cal_component_get_dtstamp(normalized_event); g_assert_true(i_cal_time_is_utc(stamp));
  g_autoptr(ICalComponent) copied=cwc_component_clone(resources->pdata[0]); cwc_ical_resource_set_uid(copied,"copied"); g_assert_true(cwc_ical_resource_validate(copied,"copied",&error)); g_assert_no_error(error);
  g_autoptr(ICalComponent) identity=cwc_ical_resource_identity(copied); i_cal_component_remove_component(copied,identity); g_assert_true(cwc_ical_resource_validate(copied,"copied",&error)); g_assert_no_error(error);
  g_autoptr(ICalComponent) detached=cwc_ical_resource_identity(copied); g_assert_true(e_cal_util_component_is_instance(detached));
}
static void malformed(void) {
  const gchar *cases[]={"", "BEGIN:VEVENT\nUID:bad\nEND:VEVENT\n", "BEGIN:VCALENDAR\nVERSION:2.0\nEND:VCALENDAR\n", "BEGIN:VCALENDAR\nVERSION:2.0\nBEGIN:VEVENT\nUID:bad\nDTSTART:20260301T090000Z\nEND:VCALENDAR\n", "garbage\nBEGIN:VCALENDAR\nEND:VCALENDAR\n", "BEGIN:VCALENDAR\nVERSION:2.0\nBEGIN:VTODO\nUID:todo\nEND:VTODO\nEND:VCALENDAR\n"};
  for(guint i=0;i<G_N_ELEMENTS(cases);i++) { g_autoptr(GError) error=NULL; g_autoptr(GPtrArray) parsed=cwc_ical_import_parse(cases[i],strlen(cases[i]),&error); g_assert_null(parsed); g_assert_nonnull(error); }
  const gchar *changes[][2]={{"VERSION:2.0","VERSION:3.0"},{"TZOFFSETFROM:+0530\r\n",""},{"TZID=Custom/Import","TZID=Missing/Import"},{"TZID:Custom/Import","TZID:Custom/Import\r\nTZID:Duplicate"},{"END:VCALENDAR","BEGIN:VJOURNAL\r\nUID:journal\r\nEND:VJOURNAL\r\nEND:VCALENDAR"}};
  for(guint i=0;i<G_N_ELEMENTS(changes);i++) { g_autofree gchar *text=replace(import_fixture,changes[i][0],changes[i][1]); g_autoptr(GError) error=NULL; g_autoptr(GPtrArray) parsed=cwc_ical_import_parse(text,strlen(text),&error); g_assert_null(parsed); g_assert_nonnull(error); }
  gchar nul[]={'B','E','G','I','N',0,'x'}; g_autoptr(GError) nul_error=NULL; g_autoptr(GPtrArray) nul_parsed=cwc_ical_import_parse(nul,sizeof(nul),&nul_error); g_assert_null(nul_parsed); g_assert_nonnull(nul_error);
  g_autofree gchar *two=g_strconcat(import_fixture,import_fixture,NULL); g_autoptr(GError) error=NULL; g_autoptr(GPtrArray) parsed=cwc_ical_import_parse(two,strlen(two),&error); g_assert_null(parsed); g_clear_error(&error);
  g_autofree gchar *truncated=g_strndup(import_fixture,strlen(import_fixture)-15); parsed=cwc_ical_import_parse(truncated,strlen(truncated),&error); g_assert_null(parsed); g_clear_error(&error);
  g_autoptr(ICalComponent) calendar=i_cal_component_new_from_string(import_fixture); g_autoptr(ICalComponent) first=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT), duplicate=cwc_component_clone(first); i_cal_component_add_component(calendar,duplicate);
  g_autofree gchar *text=cwc_component_serialize(calendar); parsed=cwc_ical_import_parse(text,strlen(text),&error); g_assert_null(parsed); g_clear_error(&error);
  g_clear_object(&calendar); calendar=i_cal_component_new_from_string(import_fixture); g_autoptr(ICalProperty) method=i_cal_property_new_method(I_CAL_METHOD_REQUEST); i_cal_component_add_property(calendar,method);
  g_free(text); text=cwc_component_serialize(calendar); parsed=cwc_ical_import_parse(text,strlen(text),&error); g_assert_null(parsed); g_clear_error(&error);
  i_cal_property_set_method(method,I_CAL_METHOD_PUBLISH); g_free(text); text=cwc_component_serialize(calendar); parsed=cwc_ical_import_parse(text,strlen(text),&error); g_assert_no_error(error); g_assert_nonnull(parsed);
  for(guint i=0;i<parsed->len;i++) g_assert_cmpint(i_cal_component_count_properties(parsed->pdata[i],I_CAL_METHOD_PROPERTY),==,0);
}
static void store(CwcPending *pending) { g_autoptr(GError) error=NULL; g_assert_true(cwc_outbox_store(NULL,pending,&error)); g_assert_no_error(error); }
static void replay(ESourceRegistry *registry, guint complete, guint failed) {
  pump(); g_autoptr(GError) error=NULL; CwcReplayResult *result=cwc_replay_batch(registry,NULL,NULL,&error); g_assert_no_error(error);
  if(result->completed!=complete) { g_autoptr(GPtrArray) all=cwc_outbox_list(NULL,&error); g_assert_no_error(error); for(guint i=0;i<all->len;i++) { CwcPending *pending=all->pdata[i]; g_test_message("Import result for %s: %s",i_cal_component_get_uid(pending->draft),pending->last_error ?: ""); } }
  g_assert_cmpuint(result->completed,==,complete); g_assert_cmpuint(result->failed,==,failed); g_free(result);
}
static void check(ECalClient *client, const gchar *uid, guint size) {
  g_autoptr(GError) error=NULL; g_autoptr(CwcFamily) family=cwc_calendar_family_read(client,uid,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(family->family->len,==,size);
}
static void integration(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); const gchar *url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source=url ? cwc_calendar_create_dav(registry,"Import test",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error) : cwc_calendar_create_local(registry,"Import test",NULL,&error); g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  g_autoptr(GPtrArray) resources=cwc_ical_import_parse(import_fixture,strlen(import_fixture),&error); g_assert_no_error(error);
  if(url) { g_autoptr(ICalComponent) master=cwc_ical_resource_identity(resources->pdata[0]); g_autoptr(ICalProperty) category=i_cal_property_new_categories("研究,讨论"); g_autoptr(ICalParameter) language=i_cal_parameter_new_language("zh"); i_cal_property_add_parameter(category,language); i_cal_component_add_property(master,category); }
  g_autoptr(CwcPending) pending=cwc_import_pending(e_source_get_uid(source),resources->pdata[0],&error); g_assert_no_error(error); store(pending);
  g_autofree gchar *record_name=g_strconcat(pending->id,".ini",NULL),*record_path=g_build_filename(g_get_user_data_dir(),"clock-with-caldav","outbox",record_name,NULL);
  g_autoptr(GKeyFile) key=g_key_file_new(); g_assert_true(g_key_file_load_from_file(key,record_path,G_KEY_FILE_NONE,&error)); g_assert_no_error(error); g_assert_cmpint(g_key_file_get_integer(key,"Operation","format",NULL),==,2);
  g_key_file_set_integer(key,"Operation","format",1); g_assert_true(g_key_file_save_to_file(key,record_path,&error)); g_assert_no_error(error);
  g_autoptr(CwcPending) wrong_format=cwc_outbox_read(NULL,pending->id,&error); g_assert_null(wrong_format); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA); g_clear_error(&error);
  g_key_file_set_integer(key,"Operation","format",2); g_assert_true(g_key_file_save_to_file(key,record_path,&error)); g_assert_no_error(error);
  g_autoptr(CwcPending) restored=cwc_outbox_read(NULL,pending->id,&error); g_assert_no_error(error); g_assert_nonnull(restored->resource);
  g_autoptr(GSubprocess) child=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,program,"--inspect",pending->id,NULL); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(child,NULL,&error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) operations=cwc_outbox_list(NULL,&error); g_assert_no_error(error);
  g_autoptr(GDateTime) from=g_date_time_new_utc(2026,3,1,0,0,0), to=g_date_time_add_days(from,6);
  g_autoptr(GPtrArray) preview=cwc_calendar_query_pending(client,g_date_time_to_unix(from),g_date_time_to_unix(to),operations,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(preview->len,==,3);
  g_autoptr(GDateTime) expected=g_date_time_new_utc(2026,3,1,3,30,0); CwcEvent *shown=preview->pdata[0]; g_assert_cmpint(shown->start,==,g_date_time_to_unix(expected)); g_assert_cmpstr(shown->pending_id,==,pending->id);
  replay(registry,1,0); check(client,"import-recurring",2);
  if(url) {
    g_autoptr(CwcFamily) imported=cwc_calendar_family_read(client,"import-recurring",NULL,&error); g_assert_no_error(error); g_autoptr(ICalComponent) master=cwc_ical_resource_identity(imported->calendar); g_autoptr(ICalProperty) category=i_cal_component_get_first_property(master,I_CAL_CATEGORIES_PROPERTY); g_assert_nonnull(category); g_assert_cmpstr(i_cal_property_get_categories(category),==,"研究,讨论");
  }
  g_autoptr(CwcFamily) before=cwc_calendar_family_read(client,"import-recurring",NULL,&error); g_assert_no_error(error);
  g_clear_pointer(&pending,cwc_pending_free); pending=cwc_import_pending(e_source_get_uid(source),resources->pdata[0],&error); g_assert_no_error(error); store(pending); replay(registry,1,0);
  g_autoptr(CwcFamily) same=cwc_calendar_family_read(client,"import-recurring",NULL,&error); g_assert_no_error(error); g_assert_cmpstr(same->revision,==,before->revision);
  g_autoptr(ICalComponent) changed=cwc_component_clone(same->calendar), identity=cwc_ical_resource_identity(changed); i_cal_component_set_summary(identity,"Existing calendar title");
  g_assert_true(cwc_calendar_family_write(client,"import-recurring",changed,same->revision,NULL,&error)); g_assert_no_error(error);
  g_clear_pointer(&pending,cwc_pending_free); pending=cwc_import_pending(e_source_get_uid(source),resources->pdata[0],&error); g_assert_no_error(error); store(pending); replay(registry,0,1);
  g_clear_pointer(&restored,cwc_pending_free); restored=cwc_outbox_read(NULL,pending->id,&error); g_assert_no_error(error); g_assert_true(restored->blocked);
  cwc_ical_resource_set_uid(restored->resource,"import-copy"); g_clear_object(&restored->draft); restored->draft=cwc_ical_resource_identity(restored->resource); restored->blocked=FALSE; restored->retry_at=0; store(restored); replay(registry,1,0); check(client,"import-copy",2);
  g_autoptr(CwcFamily) original=cwc_calendar_family_read(client,"import-recurring",NULL,&error); g_assert_no_error(error); g_autoptr(ICalComponent) existing=cwc_ical_resource_identity(original->calendar); g_assert_cmpstr(i_cal_component_get_summary(existing),==,"Existing calendar title");
  g_autoptr(ICalComponent) orphan=cwc_component_clone(resources->pdata[0]), orphan_master=cwc_ical_resource_identity(orphan);
  i_cal_component_remove_component(orphan,orphan_master); cwc_ical_resource_set_uid(orphan,"import-orphan");
  g_clear_pointer(&pending,cwc_pending_free); pending=cwc_import_pending(e_source_get_uid(source),orphan,&error); g_assert_no_error(error); store(pending); replay(registry,1,0); check(client,"import-orphan",1);
  g_autoptr(ICalComponent) special=cwc_component_clone(resources->pdata[0]); cwc_ical_resource_set_uid(special,"../imports/测试@example.com");
  g_clear_pointer(&pending,cwc_pending_free); pending=cwc_import_pending(e_source_get_uid(source),special,&error); g_assert_no_error(error); store(pending); replay(registry,1,0); check(client,"../imports/测试@example.com",2);
  if(url) {
    g_autoptr(ESource) readonly=cwc_calendar_create_dav(registry,"Read-only import",url,"readonly","calendar-test-password",NULL,&error); g_assert_no_error(error); g_autoptr(ECalClient) ro=cwc_calendar_connect(readonly,NULL,&error); g_assert_no_error(error);
    g_autoptr(ICalComponent) restricted=cwc_component_clone(resources->pdata[0]); cwc_ical_resource_set_uid(restricted,"read-only-import");
    g_clear_pointer(&pending,cwc_pending_free); pending=cwc_import_pending(e_source_get_uid(readonly),restricted,&error); g_assert_no_error(error); store(pending); replay(registry,0,1);
    g_clear_pointer(&restored,cwc_pending_free); restored=cwc_outbox_read(NULL,pending->id,&error); g_assert_no_error(error); g_assert_true(restored->blocked); check(ro,"read-only-import",0); g_assert_true(cwc_outbox_remove(NULL,restored->id,restored->generation,&error)); g_assert_no_error(error);
  }
  if(!url) {
    g_autofree gchar *wire=cwc_component_serialize(resources->pdata[0]); g_autofree gchar *different=replace(wire,"+0530","+0600"); g_autoptr(ICalComponent) collision=i_cal_component_new_from_string(different); cwc_ical_resource_set_uid(collision,"tz-collision");
    g_clear_pointer(&pending,cwc_pending_free); pending=cwc_import_pending(e_source_get_uid(source),collision,&error); g_assert_no_error(error); store(pending);
    g_autoptr(GPtrArray) all_pending=cwc_outbox_list(NULL,&error); g_assert_no_error(error); g_autoptr(GDateTime) day_end=g_date_time_add_days(from,1);
    g_autoptr(GPtrArray) collision_preview=cwc_calendar_query_pending(client,g_date_time_to_unix(from),g_date_time_to_unix(day_end),all_pending,NULL,&error); g_assert_no_error(error);
    gboolean imported_time=FALSE,existing_time=FALSE;
    for(guint i=0;i<collision_preview->len;i++) { CwcEvent *event=collision_preview->pdata[i]; const gchar *uid=i_cal_component_get_uid(event->component); if(!g_strcmp0(uid,"tz-collision")) { g_assert_cmpint(event->start,==,g_date_time_to_unix(from)+3*3600); imported_time=TRUE; } if(!g_strcmp0(uid,"import-recurring")) { g_assert_cmpint(event->start,==,g_date_time_to_unix(from)+3*3600+1800); existing_time=TRUE; } }
    g_assert_true(imported_time); g_assert_true(existing_time); replay(registry,0,1); check(client,"tz-collision",0);
    g_clear_pointer(&restored,cwc_pending_free); restored=cwc_outbox_read(NULL,pending->id,&error); g_assert_no_error(error); g_assert_true(restored->blocked); g_assert_true(cwc_outbox_remove(NULL,restored->id,restored->generation,&error)); g_assert_no_error(error);
    g_autoptr(ICalComponent) full=cwc_component_clone(resources->pdata[0]); cwc_ical_resource_set_uid(full,"partial-import"); g_autoptr(ICalComponent) master=cwc_ical_resource_identity(full);
    g_clear_pointer(&pending,cwc_pending_free); pending=cwc_import_pending(e_source_get_uid(source),full,&error); g_assert_no_error(error);
    g_assert_true(cwc_calendar_save(client,pending->draft,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error);
    store(pending); g_autoptr(GSubprocess) resume=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,program,"--resume",pending->id,NULL); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(resume,NULL,&error)); g_assert_no_error(error); check(client,"partial-import",2);
    cwc_ical_resource_set_uid(full,"unrelated-partial"); g_clear_object(&master); master=cwc_ical_resource_identity(full);
    g_assert_true(cwc_calendar_save(client,master,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error);
    g_clear_pointer(&pending,cwc_pending_free); pending=cwc_import_pending(e_source_get_uid(source),full,&error); g_assert_no_error(error); store(pending); replay(registry,0,1); check(client,"unrelated-partial",1);
    g_clear_pointer(&restored,cwc_pending_free); restored=cwc_outbox_read(NULL,pending->id,&error); g_assert_no_error(error); g_assert_true(restored->blocked); g_assert_true(cwc_outbox_remove(NULL,restored->id,restored->generation,&error)); g_assert_no_error(error);
  }
}
static void control(const gchar *command) {
  g_autoptr(GError) error=NULL; g_autoptr(GSocketClient) client=g_socket_client_new(); g_socket_client_set_timeout(client,15);
  g_autoptr(GSocketAddress) address=g_unix_socket_address_new(g_getenv("CWC_TEST_DAV_CONTROL")); g_autoptr(GSocketConnection) connection=g_socket_client_connect(client,G_SOCKET_CONNECTABLE(address),NULL,&error); g_assert_no_error(error);
  g_autofree gchar *request=g_strconcat(command,"\n",NULL); gsize written; g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),request,strlen(request),&written,NULL,&error)); g_assert_no_error(error);
  g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection))); g_autofree gchar *reply=g_data_input_stream_read_line(input,NULL,NULL,&error); g_assert_no_error(error); g_assert_cmpstr(reply,==,"OK");
}
static void offline(void) {
  if(!g_getenv("CWC_TEST_DAV_CONTROL") || !g_getenv("CWC_TEST_APP_BIN")) { g_test_skip("Requires controlled CalDAV and the application binary"); return; }
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_dav(registry,"Offline import",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error); g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error); pump();
  g_autoptr(GPtrArray) resources=cwc_ical_import_parse(import_fixture,strlen(import_fixture),&error); g_assert_no_error(error); cwc_ical_resource_set_uid(resources->pdata[0],"offline-import");
  control("stop"); g_autoptr(CwcPending) pending=cwc_import_pending(e_source_get_uid(source),resources->pdata[0],&error); g_assert_no_error(error); store(pending); replay(registry,0,1);
  g_autoptr(CwcPending) restored=cwc_outbox_read(NULL,pending->id,&error); g_assert_no_error(error); g_assert_false(restored->blocked); g_assert_cmpuint(restored->attempts,==,1);
  control("start"); restored->retry_at=0; store(restored);
  g_autoptr(GSubprocess) app=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,g_getenv("CWC_TEST_APP_BIN"),"--background",NULL); g_assert_no_error(error);
  gint64 until=g_get_monotonic_time()+25*G_TIME_SPAN_SECOND; gboolean complete=FALSE;
  while(g_get_monotonic_time()<until) { g_autoptr(GPtrArray) all=cwc_outbox_list(NULL,&error); g_assert_no_error(error); if(!all->len) { complete=TRUE; break; } pump(); }
  g_autoptr(GSubprocess) quit=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,g_getenv("CWC_TEST_APP_BIN"),"--quit",NULL); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(quit,NULL,&error)); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(app,NULL,&error)); g_assert_no_error(error);
  g_assert_true(complete); check(client,"offline-import",2);
}
int main(int argc,char **argv) {
  program=argv[0];
  if(argc==3 && (!g_strcmp0(argv[1],"--inspect") || !g_strcmp0(argv[1],"--resume"))) { g_autoptr(GError) error=NULL; g_autoptr(CwcPending) pending=cwc_outbox_read(NULL,argv[2],&error); g_assert_no_error(error); g_assert_nonnull(pending->resource); g_assert_cmpint(i_cal_component_count_components(pending->resource,I_CAL_VEVENT_COMPONENT),==,2);
    if(!g_strcmp0(argv[1],"--resume")) {
      g_autoptr(CwcOutboxLease) lease=cwc_outbox_claim(NULL,pending->id,&error); g_assert_no_error(error); g_assert_nonnull(lease);
      g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); g_autoptr(ESource) source=e_source_registry_ref_source(registry,pending->calendar_uid); g_assert_nonnull(source); g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
      g_assert_true(cwc_pending_apply(client,pending,NULL,&error)); g_assert_no_error(error); g_assert_true(cwc_outbox_remove(NULL,pending->id,pending->generation,&error)); g_assert_no_error(error);
    }
    return 0; }
  g_test_init(&argc,&argv,NULL); g_test_add_func("/import/parse-and-group",parse); g_test_add_func("/import/malformed-files",malformed); g_test_add_func("/import/persist-preview-replay",integration); g_test_add_func("/import/offline-background-recovery",offline); return g_test_run();
}
