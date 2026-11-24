#include "records-fixture.h"
/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/managed-attachments.h"
#include "backends/managed-attempt.h"
#include "backends/dav-collections.h"
#include "calendar/attachment.h"
#include "calendar/revision.h"
#include <glib/gstdio.h>
static void request(EWebDAVSession *session,const gchar *url) {
  g_autoptr(GError) error=NULL; g_autoptr(CwcHttpMessage) message=e_webdav_session_new_message(session,"GET",url,&error); g_assert_no_error(error);
  g_autoptr(GByteArray) body=e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session),message,NULL,&error); g_assert_no_error(error); g_assert_nonnull(body);
}
static gchar *attachment_id(CwcFamily *family) {
  g_assert_nonnull(family); g_assert_cmpuint(family->family->len,>,0); g_autoptr(ICalProperty) property=i_cal_component_get_first_property(family->family->pdata[0],I_CAL_ATTACH_PROPERTY); g_assert_nonnull(property); return cwc_attachment_parameter(property,I_CAL_MANAGEDID_PARAMETER);
}
static void applied(void) {
  g_autoptr(GError) error=NULL; const gchar *url=g_getenv("CWC_TEST_DAV_URL"),*gateway=g_getenv("CWC_TEST_MANAGED_URL"); g_assert_nonnull(gateway);
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_dav(registry,"Managed resource fixture",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error); g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  g_autoptr(CwcManagedAttachments) caps=cwc_managed_attachments_for_source(registry,source,NULL,&error); g_assert_no_error(error); g_assert_true(caps->supported); g_assert_false(caps->max_size_known); g_assert_false(caps->max_count_known);
  g_autoptr(EWebDAVSession) discovery=cwc_dav_session_open(registry,source,NULL,&error); g_assert_no_error(error); g_assert_true(cwc_managed_attachments_limits(discovery,caps,url,NULL,&error)); g_assert_no_error(error); g_assert_true(caps->max_size_known); g_assert_cmpuint(caps->max_size,==,16777216); g_assert_cmpuint(caps->max_count,==,20);
  g_autoptr(GDateTime) start=g_date_time_new_utc(2030,1,1,10,0,0),end=g_date_time_add_hours(start,1); g_autoptr(ICalComponent) event=cwc_event_build("Managed resource",start,end,FALSE,&error); g_assert_no_error(error);
  g_autoptr(ICalProperty) rule=i_cal_property_new_from_string("RRULE:FREQ=DAILY;COUNT=3"),extra=i_cal_property_new_from_string("X-MANAGED-TEST:preserved"); i_cal_component_add_property(event,rule); i_cal_component_add_property(event,extra);
  g_assert_true(cwc_calendar_save(client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error)); g_assert_no_error(error); const gchar *uid=i_cal_component_get_uid(event);
  g_autoptr(ICalComponent) exception=cwc_component_clone(event); cwc_component_remove_properties(exception,I_CAL_RRULE_PROPERTY); g_autoptr(ICalTime) occurrence=i_cal_time_new_from_string("20300102T100000Z"),finish=i_cal_time_new_from_string("20300102T110000Z"); i_cal_component_set_recurrenceid(exception,occurrence); i_cal_component_set_dtstart(exception,occurrence); i_cal_component_set_dtend(exception,finish); i_cal_component_set_summary(exception,"Stored exception");
  g_assert_true(cwc_calendar_save(client,exception,FALSE,E_CAL_OBJ_MOD_THIS,NULL,&error)); g_assert_no_error(error);
  g_autoptr(CwcFamily) before=cwc_calendar_family_read(client,uid,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(before->family->len,==,2); g_assert_nonnull(before->href); g_assert_nonnull(before->etag);
  g_autoptr(GBytes) bytes=g_bytes_new_static("abc\0def",7);
  g_autoptr(CwcManagedChange) added=cwc_managed_attachment_apply(client,uid,before->revision,CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"材料.bin","application/octet-stream",NULL,&error); g_assert_no_error(error); g_assert_nonnull(added); g_assert_no_error(added->problem); g_assert_true(added->request->committed); g_assert_false(added->request->indeterminate); g_assert_nonnull(added->current);
  g_autoptr(ICalProperty) uploaded=i_cal_component_get_first_property(added->current->family->pdata[0],I_CAL_ATTACH_PROPERTY); g_autofree gchar *uploaded_name=cwc_attachment_name(uploaded); g_assert_cmpstr(uploaded_name,==,"材料.bin");
  g_autofree gchar *id=attachment_id(added->current); g_assert_cmpstr(id,==,added->request->managed_id);
  g_assert_null(cwc_managed_attachment_apply(client,uid,before->revision,CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"duplicate.bin","application/octet-stream",NULL,&error)); g_assert_true(cwc_calendar_is_conflict(error)); g_clear_error(&error);
  g_autoptr(CwcManagedChange) updated=cwc_managed_attachment_apply(client,uid,added->current->revision,CWC_ATTACHMENT_UPDATE,id,NULL,bytes,"replacement.bin","application/octet-stream",NULL,&error); g_assert_no_error(error); g_assert_nonnull(updated); g_assert_no_error(updated->problem); g_assert_true(updated->request->committed);
  g_autofree gchar *new_id=attachment_id(updated->current); g_assert_cmpstr(new_id,!=,id);
  g_autoptr(CwcManagedChange) master_removed=cwc_managed_attachment_apply(client,uid,updated->current->revision,CWC_ATTACHMENT_REMOVE,new_id,"M",NULL,NULL,NULL,NULL,&error); g_assert_no_error(error); g_assert_nonnull(master_removed); g_assert_no_error(master_removed->problem);
  guint remaining=0; for(guint i=0;i<master_removed->current->family->len;i++) remaining+=i_cal_component_count_properties(master_removed->current->family->pdata[i],I_CAL_ATTACH_PROPERTY); g_assert_cmpuint(remaining,==,1);
  g_autoptr(CwcManagedChange) exception_updated=cwc_managed_attachment_apply(client,uid,master_removed->current->revision,CWC_ATTACHMENT_UPDATE,new_id,NULL,bytes,"exception.bin","application/octet-stream",NULL,&error); g_assert_no_error(error); g_assert_nonnull(exception_updated); g_assert_no_error(exception_updated->problem);
  g_autoptr(CwcManagedChange) removed=cwc_managed_attachment_apply(client,uid,exception_updated->current->revision,CWC_ATTACHMENT_REMOVE,exception_updated->request->managed_id,NULL,NULL,NULL,NULL,NULL,&error); g_assert_no_error(error); g_assert_nonnull(removed); g_assert_no_error(removed->problem);
  for(guint i=0;i<removed->current->family->len;i++) { g_assert_cmpint(i_cal_component_count_properties(removed->current->family->pdata[i],I_CAL_ATTACH_PROPERTY),==,0); g_autofree gchar *preserved=e_cal_util_component_dup_x_property(removed->current->family->pdata[i],"X-MANAGED-TEST"); g_assert_cmpstr(preserved,==,"preserved"); }
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,NULL,&error); g_assert_no_error(error); g_autofree gchar *drop=g_strconcat(gateway,"__managed/drop-next",NULL); request(session,drop);
  g_autoptr(CwcManagedChange) uncertain=cwc_managed_attachment_apply(client,uid,removed->current->revision,CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"once.bin","application/octet-stream",NULL,&error); g_assert_no_error(error); g_assert_nonnull(uncertain); g_assert_true(uncertain->request->indeterminate); g_assert_nonnull(uncertain->current); g_assert_cmpint(i_cal_component_count_properties(uncertain->current->family->pdata[0],I_CAL_ATTACH_PROPERTY),==,1);
  g_autoptr(CwcManagedAttempt) attempt=cwc_managed_attempt_read(e_source_get_uid(source),uid,&error); g_assert_no_error(error); g_assert_nonnull(attempt); g_assert_cmpuint(attempt->size,==,7); g_assert_cmpstr(attempt->filename,==,"once.bin"); g_assert_nonnull(attempt->base);
  g_autofree gchar *program=g_file_read_link("/proc/self/exe",&error); g_assert_no_error(error); gchar *argv[]={program,"--read-attempt",(gchar *)e_source_get_uid(source),(gchar *)uid,NULL}; gint status=0; g_assert_true(g_spawn_sync(NULL,argv,NULL,0,NULL,NULL,NULL,NULL,&status,&error)); g_assert_no_error(error); g_assert_true(g_spawn_check_wait_status(status,&error)); g_assert_no_error(error);
  g_autofree gchar *journal=g_build_filename(g_get_user_data_dir(),"clock-with-caldav","managed-attachments",NULL); g_autoptr(GDir) directory=g_dir_open(journal,0,&error); g_assert_no_error(error); const gchar *entry; guint records=0; while((entry=g_dir_read_name(directory))) if(g_str_has_suffix(entry,".ini")) { g_autofree gchar *path=g_build_filename(journal,entry,NULL); GStatBuf info; g_assert_cmpint(g_stat(path,&info),==,0); g_assert_cmpuint(info.st_mode & 077,==,0); records++; } g_assert_cmpuint(records,==,1);
  { g_autoptr(CwcOutboxLease) lease=cwc_managed_attempt_claim(e_source_get_uid(source),uid,&error); g_assert_no_error(error); g_assert_nonnull(lease); argv[1]="--claim-attempt"; g_assert_true(g_spawn_sync(NULL,argv,NULL,0,NULL,NULL,NULL,NULL,&status,&error)); g_assert_no_error(error); g_assert_true(g_spawn_check_wait_status(status,&error)); g_assert_no_error(error); }
  g_assert_null(cwc_managed_attachment_apply(client,uid,uncertain->current->revision,CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"duplicate.bin","application/octet-stream",NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_PENDING); g_clear_error(&error);
  g_assert_false(cwc_managed_attempt_acknowledge(e_source_get_uid(source),uid,"different-operation",&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_BUSY); g_clear_error(&error);
  g_assert_true(cwc_managed_attempt_acknowledge(e_source_get_uid(source),uid,attempt->id,&error)); g_assert_no_error(error);
  g_assert_null(cwc_managed_attempt_read(e_source_get_uid(source),uid,&error)); g_assert_error(error,G_FILE_ERROR,G_FILE_ERROR_NOENT); g_clear_error(&error);
  g_autoptr(CwcFamily) verified=cwc_calendar_family_read(client,uid,NULL,&error); g_assert_no_error(error); g_assert_cmpstr(verified->revision,==,uncertain->current->revision);
  g_autofree gchar *wrong=g_strconcat(gateway,"__managed/wrong-uid",NULL); request(session,wrong);
  g_autoptr(CwcManagedChange) unrelated=cwc_managed_attachment_apply(client,uid,verified->revision,CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"review.bin","application/octet-stream",NULL,&error); g_assert_no_error(error); g_assert_nonnull(unrelated); g_assert_true(unrelated->request->committed); g_assert_true(unrelated->request->reload); g_assert_nonnull(unrelated->request->problem); g_assert_null(unrelated->request->calendar); g_assert_nonnull(unrelated->current);
  g_autoptr(CwcManagedAttempt) review=cwc_managed_attempt_read(e_source_get_uid(source),uid,&error); g_assert_no_error(error); g_assert_nonnull(review); g_assert_true(cwc_managed_attempt_acknowledge(e_source_get_uid(source),uid,review->id,&error)); g_assert_no_error(error);
  g_assert_true(cwc_calendar_remove_revision(client,unrelated->current->family->pdata[0],E_CAL_OBJ_MOD_ALL,unrelated->current->revision,NULL,&error)); g_assert_no_error(error);
}
static void record_workflow(ICalComponentKind kind) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  g_autoptr(ESource) source=records_test_source(registry,kind,TRUE);
  g_autoptr(ECalClient) client=cwc_records_connect(source,kind,NULL,&error); g_assert_no_error(error);
  g_autoptr(ICalComponent) calendar=cwc_record_new(kind),master=cwc_record_primary(calendar,kind);
  g_autoptr(ICalTime) day=i_cal_time_new_from_string("20300101"),next=i_cal_time_new_from_string("20300102");
  i_cal_component_set_summary(master,"托管附件任务／日志"); i_cal_component_set_dtstart(master,day);
  g_autoptr(ICalProperty) rule=i_cal_property_new_from_string("RRULE:FREQ=DAILY;COUNT=3"),extra=i_cal_property_new_from_string("X-MANAGED-TEST:preserved"); i_cal_component_add_property(master,rule); i_cal_component_add_property(master,extra);
  g_autoptr(ICalComponent) exception=cwc_component_clone(master); cwc_component_remove_properties(exception,I_CAL_RRULE_PROPERTY); i_cal_component_set_recurrenceid(exception,next); i_cal_component_set_dtstart(exception,next); i_cal_component_add_component(calendar,exception);
  g_assert_true(cwc_records_write(client,kind,calendar,NULL,NULL,&error)); g_assert_no_error(error);
  const gchar *uid=i_cal_component_get_uid(master);
  g_autoptr(CwcFamily) before=cwc_managed_family_read(client,uid,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(before->family->len,==,2); g_assert_nonnull(before->etag); g_assert_cmpint(cwc_managed_calendar_kind(before->calendar),==,kind);
  g_autoptr(GBytes) bytes=g_bytes_new_static("abc\0def",7);
  g_autoptr(CwcManagedChange) added=cwc_managed_attachment_apply(client,uid,before->revision,CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"材料.bin","application/octet-stream",NULL,&error); g_assert_no_error(error); g_assert_nonnull(added); g_assert_no_error(added->problem); g_assert_false(added->request->reload);
  for(guint i=0;i<added->current->family->len;i++) g_assert_cmpint(i_cal_component_count_properties(added->current->family->pdata[i],I_CAL_ATTACH_PROPERTY),==,1);
  g_assert_null(cwc_managed_attachment_apply(client,uid,before->revision,CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"stale.bin","application/octet-stream",NULL,&error)); g_assert_true(cwc_calendar_is_conflict(error)); g_clear_error(&error);
  g_autofree gchar *id=attachment_id(added->current);
  g_autoptr(CwcManagedChange) updated=cwc_managed_attachment_apply(client,uid,added->current->revision,CWC_ATTACHMENT_UPDATE,id,NULL,bytes,"替换.bin","application/octet-stream",NULL,&error); g_assert_no_error(error); g_assert_nonnull(updated); g_assert_no_error(updated->problem); g_assert_false(updated->request->reload);
  g_autoptr(CwcManagedChange) removed=cwc_managed_attachment_apply(client,uid,updated->current->revision,CWC_ATTACHMENT_REMOVE,updated->request->managed_id,"M",NULL,NULL,NULL,NULL,&error); g_assert_no_error(error); g_assert_nonnull(removed); g_assert_no_error(removed->problem);
  guint attachments=0; for(guint i=0;i<removed->current->family->len;i++) attachments+=i_cal_component_count_properties(removed->current->family->pdata[i],I_CAL_ATTACH_PROPERTY); g_assert_cmpuint(attachments,==,1);
  g_autoptr(CwcManagedChange) empty=cwc_managed_attachment_apply(client,uid,removed->current->revision,CWC_ATTACHMENT_REMOVE,updated->request->managed_id,"20300102",NULL,NULL,NULL,NULL,&error); g_assert_no_error(error); g_assert_nonnull(empty); g_assert_no_error(empty->problem);
  for(guint i=0;i<empty->current->family->len;i++) { g_assert_cmpint(i_cal_component_count_properties(empty->current->family->pdata[i],I_CAL_ATTACH_PROPERTY),==,0); g_autofree gchar *value=e_cal_util_component_dup_x_property(empty->current->family->pdata[i],"X-MANAGED-TEST"); g_assert_cmpstr(value,==,"preserved"); }
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,NULL,&error); g_assert_no_error(error); g_autofree gchar *drop=g_strconcat(g_getenv("CWC_TEST_MANAGED_URL"),"__managed/drop-next",NULL); request(session,drop);
  g_autoptr(CwcManagedChange) uncertain=cwc_managed_attachment_apply(client,uid,empty->current->revision,CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"once.bin","application/octet-stream",NULL,&error); g_assert_no_error(error); g_assert_nonnull(uncertain); g_assert_true(uncertain->request->indeterminate); g_assert_nonnull(uncertain->current);
  g_autoptr(CwcManagedAttempt) attempt=cwc_managed_attempt_read(e_source_get_uid(source),uid,&error); g_assert_no_error(error); g_assert_cmpint(attempt->kind,==,kind);
  g_autoptr(GPtrArray) entries=cwc_managed_attempt_list(NULL,&error); g_assert_no_error(error); g_assert_cmpuint(entries->len,==,1); CwcManagedEntry *entry=entries->pdata[0]; g_assert_no_error(entry->problem); g_assert_cmpint(entry->kind,==,kind); g_assert_cmpstr(entry->title,==,"托管附件任务／日志");
  g_assert_null(cwc_managed_attachment_apply(client,uid,uncertain->current->revision,CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"duplicate.bin","application/octet-stream",NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_PENDING); g_clear_error(&error);
  g_assert_true(cwc_managed_attempt_acknowledge(e_source_get_uid(source),uid,attempt->id,&error)); g_assert_no_error(error);
  g_autofree gchar *wrong=g_strconcat(g_getenv("CWC_TEST_MANAGED_URL"),"__managed/wrong-uid",NULL); request(session,wrong);
  g_autoptr(CwcManagedChange) unrelated=cwc_managed_attachment_apply(client,uid,uncertain->current->revision,CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"review.bin","application/octet-stream",NULL,&error); g_assert_no_error(error); g_assert_nonnull(unrelated); g_assert_true(unrelated->request->reload); g_assert_nonnull(unrelated->request->problem); g_assert_null(unrelated->request->calendar);
  g_autoptr(CwcManagedAttempt) review=cwc_managed_attempt_read(e_source_get_uid(source),uid,&error); g_assert_no_error(error); g_assert_cmpint(review->kind,==,kind); g_assert_true(cwc_managed_attempt_acknowledge(e_source_get_uid(source),uid,review->id,&error)); g_assert_no_error(error);
  g_autofree gchar *wrong_kind=g_strconcat(g_getenv("CWC_TEST_MANAGED_URL"),"__managed/wrong-kind",NULL); request(session,wrong_kind);
  g_autoptr(CwcManagedChange) mistyped=cwc_managed_attachment_apply(client,uid,unrelated->current->revision,CWC_ATTACHMENT_ADD,NULL,NULL,bytes,"wrong-kind.bin","application/octet-stream",NULL,&error); g_assert_no_error(error); g_assert_nonnull(mistyped); g_assert_true(mistyped->request->reload); g_assert_nonnull(mistyped->request->problem); g_assert_null(mistyped->request->calendar); g_assert_cmpint(cwc_managed_calendar_kind(mistyped->current->calendar),==,kind);
  g_autoptr(CwcManagedAttempt) type_review=cwc_managed_attempt_read(e_source_get_uid(source),uid,&error); g_assert_no_error(error); g_assert_cmpint(type_review->kind,==,kind); g_assert_true(cwc_managed_attempt_acknowledge(e_source_get_uid(source),uid,type_review->id,&error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) current=cwc_records_load(client,kind,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(current->len,==,1); g_assert_true(cwc_records_write(client,kind,NULL,current->pdata[0],NULL,&error)); g_assert_no_error(error);
  g_autoptr(CwcFamily) missing=cwc_managed_family_read(client,uid,NULL,&error); g_assert_no_error(error); g_assert_cmpuint(missing->family->len,==,0); g_assert_nonnull(missing->revision);
}
static void managed_tasks(void) { record_workflow(I_CAL_VTODO_COMPONENT); }
static void managed_journals(void) { record_workflow(I_CAL_VJOURNAL_COMPONENT); }

int main(int argc,char **argv) {
  if(argc==4 && !g_strcmp0(argv[1],"--claim-attempt")) { g_autoptr(GError) error=NULL; g_autoptr(CwcOutboxLease) lease=cwc_managed_attempt_claim(argv[2],argv[3],&error); g_assert_null(lease); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_BUSY); return 0; }
  if(argc==4 && !g_strcmp0(argv[1],"--read-attempt")) { g_autoptr(GError) error=NULL; g_autoptr(CwcManagedAttempt) a=cwc_managed_attempt_read(argv[2],argv[3],&error); g_assert_no_error(error); g_assert_nonnull(a); g_assert_nonnull(a->digest); g_assert_cmpuint(a->size,==,7); return 0; }
  g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1"); g_test_init(&argc,&argv,NULL); g_test_add_func("/managed/apply-and-reload",applied); g_test_add_func("/managed/tasks",managed_tasks); g_test_add_func("/managed/journal",managed_journals); return g_test_run(); }
