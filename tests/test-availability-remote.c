/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/availability.h"
#include "backends/dav-collections.h"
#include "backends/attachment.h"
#include "backends/dav-lock.h"
#include "backends/availability-pending.h"
#include "calendar/revision.h"
#include <string.h>
#include <locale.h>
#include <libintl.h>

/* Fixture writes exercise an independent client changing the inbox property. */
static void fixture_property(EWebDAVSession *session,const gchar *url,const gchar *text) {
  g_autoptr(EXmlDocument) xml=e_xml_document_new(E_WEBDAV_NS_DAV,"propertyupdate");
  e_xml_document_add_namespaces(xml,"C",E_WEBDAV_NS_CALDAV,NULL);
  e_xml_document_start_element(xml,NULL,text ? "set":"remove");
  e_xml_document_start_element(xml,NULL,"prop");
  e_xml_document_start_element(xml,E_WEBDAV_NS_CALDAV,"calendar-availability");
  if(text) e_xml_document_write_string(xml,text);
  e_xml_document_end_element(xml);e_xml_document_end_element(xml);e_xml_document_end_element(xml);
  g_autoptr(GError) error=NULL;
  gsize length=0;g_autofree gchar *body=e_xml_document_get_content(xml,&length);
  g_autoptr(CwcHttpMessage) message=e_webdav_session_new_message(session,"PROPPATCH",url,&error);g_assert_no_error(error);cwc_attachment_http_single_request(message);
#if EDS_CHECK_VERSION(3,46,0)
  e_soup_session_util_set_message_request_body_from_data(message,TRUE,"application/xml; charset=utf-8",body,length,NULL);
#else
  soup_message_set_request(message,"application/xml; charset=utf-8",SOUP_MEMORY_COPY,body,length);
#endif
  g_autoptr(GByteArray) response=e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session),message,NULL,&error);g_assert_no_error(error);g_assert_nonnull(response);
#if EDS_CHECK_VERSION(3,46,0)
  guint status=soup_message_get_status(message);
#else
  guint status=message->status_code;
#endif
  g_assert_true(status==204 || status==207);
}
static CwcAvailabilityRemote *load(ESourceRegistry *registry,ESource *source) {
  g_autoptr(GError) error=NULL;
  CwcAvailabilityRemote *r=cwc_availability_remote_load(registry,source,NULL,NULL,&error);
  g_assert_no_error(error);g_assert_nonnull(r);return r;
}
static void recover_child(void) {
  const gchar *uid=g_getenv("CWC_TEST_AVAIL_SOURCE");if(!uid) {g_test_skip("Recovery subprocess entry");return;}
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,uid);g_assert_nonnull(source);
  g_autoptr(CwcAvailabilityRemote) current=load(registry,source);
  g_assert_true(cwc_dav_lock_recover(registry,source,g_getenv("CWC_TEST_LOCK_TARGET"),current->binding,NULL,&error));g_assert_no_error(error);
}
static void real_property_workflow(ESourceRegistry *registry,ESource *source,CwcAvailabilityRemote *base,ICalComponent *calendar) {
  g_autoptr(GError) error=NULL;g_assert_true(base->property_known);g_assert_true(base->locking);
  g_autoptr(CwcAvailabilityPropertyWrite) created=cwc_availability_property_write(registry,source,base,calendar,NULL,&error);g_assert_no_error(error);g_assert_nonnull(created);g_test_message("Property submission=%d acknowledgement=%d lock=%d",created->submitted,created->acknowledged,created->locked);g_assert_no_error(created->problem);g_assert_true(created->submitted);g_assert_true(created->acknowledged);g_assert_true(created->verified);g_assert_cmpint(created->locked,==,base->inbox_write_content);g_assert_no_error(created->problem);g_assert_no_error(created->unlock_problem);g_assert_false(cwc_dav_lock_saved(base->inbox));
  g_autoptr(CwcAvailabilityPropertyWrite) unchanged=cwc_availability_property_write(registry,source,created->current,calendar,NULL,&error);g_assert_no_error(error);g_assert_true(unchanged->verified);g_assert_false(unchanged->submitted);
  g_autoptr(ICalComponent) draft=cwc_component_clone(calendar),top=i_cal_component_get_first_component(draft,I_CAL_VAVAILABILITY_COMPONENT);i_cal_component_set_summary(top,"Changed availability ✓");
  g_autoptr(CwcAvailabilityPropertyWrite) conflict=cwc_availability_property_write(registry,source,base,draft,NULL,&error);g_assert_no_error(error);g_assert_false(conflict->submitted);g_assert_false(conflict->verified);g_assert_error(conflict->problem,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG);
  g_autoptr(CwcAvailabilityPropertyWrite) edited=cwc_availability_property_write(registry,source,created->current,draft,NULL,&error);g_assert_no_error(error);g_assert_true(edited->verified);g_assert_no_error(edited->problem);g_assert_no_error(edited->unlock_problem);
  g_autoptr(CwcDavLock) held=cwc_dav_lock_acquire(registry,source,base->collection,base->binding,NULL,&error);g_assert_no_error(error);g_assert_nonnull(held);g_assert_true(cwc_dav_lock_saved(base->collection));
  g_autoptr(CwcDavLock) blocked=cwc_dav_lock_acquire(registry,source,base->collection,base->binding,NULL,&error);g_assert_null(blocked);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_BUSY);g_clear_error(&error);
  cwc_dav_lock_free(g_steal_pointer(&held));
  g_autoptr(GSubprocessLauncher) launcher=g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE|G_SUBPROCESS_FLAGS_STDERR_PIPE);g_subprocess_launcher_setenv(launcher,"CWC_TEST_AVAIL_SOURCE",e_source_get_uid(source),TRUE);g_subprocess_launcher_setenv(launcher,"CWC_TEST_LOCK_TARGET",base->collection,TRUE);
  g_autofree gchar *binary=g_file_read_link("/proc/self/exe",&error);g_assert_no_error(error);g_autoptr(GSubprocess) child=g_subprocess_launcher_spawn(launcher,&error,binary,"-p","/availability-remote/recover-child",NULL);g_assert_no_error(error);
  g_autofree gchar *out=NULL,*err=NULL;g_assert_true(g_subprocess_communicate_utf8(child,NULL,NULL,&out,&err,&error));g_assert_no_error(error);if(!g_subprocess_get_successful(child)) g_test_message("Recovery output: %s\n%s",out,err);g_assert_true(g_subprocess_get_successful(child));g_assert_false(cwc_dav_lock_saved(base->collection));
  g_assert_true(cwc_availability_property_unlock(registry,source,base,NULL,&error));g_assert_no_error(error);
  g_autoptr(CwcAvailabilityPropertyWrite) removed=cwc_availability_property_write(registry,source,edited->current,NULL,NULL,&error);g_assert_no_error(error);g_assert_true(removed->verified);g_assert_no_error(removed->problem);g_assert_no_error(removed->unlock_problem);g_assert_true(removed->current->property_known);g_assert_false(removed->current->present);
}
void availability_queue_replay_child(const gchar *,const gchar *);
static void real_queue(ESourceRegistry *registry,ESource *source,ICalComponent *calendar) {
  g_autoptr(GError) error=NULL;g_autofree gchar *directory=g_build_filename(g_get_user_cache_dir(),"cwc-sabre-queue-XXXXXX",NULL);g_assert_nonnull(g_mkdtemp(directory));
  g_autoptr(CwcAvailabilityRemote) empty=load(registry,source);g_assert_false(empty->present);g_autoptr(CwcPending) create=cwc_availability_pending_new(registry,source,empty,NULL,TRUE,calendar,&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(directory,create,&error));g_assert_no_error(error);availability_queue_replay_child(directory,create->id);
  g_autoptr(CwcAvailabilityRemote) current=load(registry,source);g_assert_nonnull(current->calendar);g_assert_true(cwc_component_content_equal(current->calendar,calendar));g_autoptr(CwcPending) remove=cwc_availability_pending_new(registry,source,current,NULL,TRUE,NULL,&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(directory,remove,&error));g_assert_no_error(error);availability_queue_replay_child(directory,remove->id);
  g_autoptr(CwcAvailabilityRemote) removed=load(registry,source);g_assert_false(removed->present);g_autoptr(GPtrArray) pending=cwc_outbox_list(directory,&error);g_assert_no_error(error);g_assert_cmpuint(pending->len,==,0);
}
static void real_server(void) {
  const gchar *url=g_getenv("CWC_TEST_AVAIL_URL"),*inbox=g_getenv("CWC_TEST_AVAIL_INBOX");
  if(!url || !inbox) {g_test_skip("Run with tests/run-sabre.py and the locked SDK");return;}
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_dav(registry,"Availability integration",url,g_getenv("CWC_TEST_AVAIL_USER"),g_getenv("CWC_TEST_AVAIL_PASSWORD"),NULL,&error);g_assert_no_error(error);g_assert_nonnull(source);
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,NULL,&error);g_assert_no_error(error);
  g_autoptr(CwcAvailabilityRemote) empty=load(registry,source);
  g_assert_false(empty->resource_storage);g_assert_cmpstr(empty->inbox,==,inbox);g_assert_false(empty->present);g_assert_null(empty->property_error);
  g_assert_true(empty->privileges_known);g_assert_true(empty->bind);g_assert_true(empty->unbind);g_assert_true(empty->inbox_privileges_known);g_assert_true(empty->inbox_write_properties);
  g_autoptr(ICalComponent) calendar=cwc_availability_weekly("America/New_York","2030-01-01",31,9*60,17*60,&error);g_assert_no_error(error);
  g_autoptr(ICalComponent) top=i_cal_component_get_first_component(calendar,I_CAL_VAVAILABILITY_COMPONENT);
  i_cal_component_set_summary(top,"工作时间 <&> ✓");g_autoptr(ICalProperty) custom=i_cal_property_new_from_string("X-CWC-ROUNDTRIP;X-PARAM=unchanged:opaque-value");i_cal_component_add_property(top,custom);
  real_property_workflow(registry,source,empty,calendar);
  g_autofree gchar *text=cwc_component_serialize(calendar);fixture_property(session,inbox,text);
  g_autoptr(CwcAvailabilityRemote) stored=load(registry,source);g_assert_true(stored->present);g_assert_no_error(stored->property_error);g_assert_nonnull(stored->calendar);
  g_autoptr(ICalComponent) actual=i_cal_component_get_first_component(stored->calendar,I_CAL_VAVAILABILITY_COMPONENT);
  g_assert_cmpstr(i_cal_component_get_summary(actual),==,"工作时间 <&> ✓");g_assert_nonnull(strstr(stored->text,"X-CWC-ROUNDTRIP;X-PARAM=unchanged:opaque-value"));
  g_autoptr(GDateTime) from=g_date_time_new_from_iso8601("2030-01-07T00:00:00Z",NULL),to=g_date_time_new_from_iso8601("2030-01-08T00:00:00Z",NULL);
  g_autoptr(GArray) preview=cwc_availability_periods(stored->calendar,g_date_time_to_unix(from),g_date_time_to_unix(to),NULL,&error);g_assert_no_error(error);g_assert_cmpuint(preview->len,==,3);
  CwcBusyPeriod working=g_array_index(preview,CwcBusyPeriod,1);g_assert_cmpint(working.kind,==,CWC_BUSY_FREE);g_assert_cmpint(working.end-working.start,==,8*3600);
  fixture_property(session,inbox,"broken calendar data");g_autoptr(CwcAvailabilityRemote) damaged=load(registry,source);g_assert_true(damaged->present);g_assert_null(damaged->calendar);g_assert_nonnull(damaged->property_error);g_assert_cmpstr(damaged->text,==,"broken calendar data");
  g_autoptr(CwcAvailabilityPropertyWrite) repaired=cwc_availability_property_write(registry,source,damaged,calendar,NULL,&error);g_assert_no_error(error);g_assert_true(repaired->verified);g_assert_no_error(repaired->problem);g_assert_no_error(repaired->unlock_problem);
  g_autoptr(CwcAvailabilityPropertyWrite) cleared=cwc_availability_property_write(registry,source,repaired->current,NULL,NULL,&error);g_assert_no_error(error);g_assert_true(cleared->verified);g_assert_no_error(cleared->problem);g_assert_no_error(cleared->unlock_problem);
  g_autoptr(CwcAvailabilityRemote) removed=load(registry,source);g_assert_false(removed->present);
  real_queue(registry,source,calendar);
  g_assert_null(cwc_availability_remote_load(registry,source,"https://other.invalid/cal/",NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_clear_error(&error);
  g_autoptr(GCancellable) cancel=g_cancellable_new();g_cancellable_cancel(cancel);
  g_assert_null(cwc_availability_remote_load(registry,source,NULL,cancel,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);
}
/* SabreDAV accepts component metadata independently of object validation. */
static void real_collections(void) {
  const gchar *url=g_getenv("CWC_TEST_AVAIL_URL");
  if(!url) {g_test_skip("Run with tests/run-sabre.py and the locked SDK");return;}
  g_autoptr(GError) error=NULL;
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_dav(registry,"Collection metadata",url,g_getenv("CWC_TEST_AVAIL_USER"),g_getenv("CWC_TEST_AVAIL_PASSWORD"),NULL,&error);g_assert_no_error(error);
  g_autoptr(CwcDavCatalog) before=cwc_dav_catalog_load(registry,source,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(before->homes->len,>,0);
  g_autofree gchar *created=cwc_dav_collection_create(registry,source,before->homes->pdata[0],"工作时间 <&> ✓","Availability metadata","#3584e4",CWC_DAV_SUPPORTS_AVAILABILITY,NULL,&error);g_assert_no_error(error);g_assert_nonnull(created);
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,NULL,&error);g_assert_no_error(error);
  CwcDavComponents components;g_assert_true(cwc_dav_components_read(session,created,&components,NULL,&error));g_assert_no_error(error);g_assert_true(components.calendar);g_assert_true(components.known);g_assert_cmpuint(components.supports,==,CWC_DAV_SUPPORTS_AVAILABILITY);
  g_autoptr(CwcDavCatalog) after=cwc_dav_catalog_load(registry,source,NULL,&error);g_assert_no_error(error);
  gboolean present=FALSE;for(guint i=0;i<after->calendars->len;i++) {EWebDAVDiscoveredSource *item=after->calendars->pdata[i];if(!g_strcmp0(item->href,created)) {present=TRUE;g_assert_cmpuint(item->supports & CWC_DAV_SUPPORTS_AVAILABILITY,!=,0);g_assert_cmpstr(item->display_name,==,"工作时间 <&> ✓");}}
  g_assert_true(present);
  /* Direct discovery exercises an account whose target has no VEVENT support. */
  g_autoptr(GPtrArray) discovered=cwc_account_discover(created,g_getenv("CWC_TEST_AVAIL_USER"),g_getenv("CWC_TEST_AVAIL_PASSWORD"),NULL,&error);g_assert_no_error(error);g_assert_nonnull(discovered);
  present=FALSE;for(guint i=0;i<discovered->len;i++) {EWebDAVDiscoveredSource *item=discovered->pdata[i];if(!g_strcmp0(item->href,created)) {present=TRUE;g_assert_cmpuint(item->supports & CWC_DAV_SUPPORTS_AVAILABILITY,!=,0);}}
  g_assert_true(present);
  g_assert_true(cwc_dav_collection_update(registry,source,created,"Available ✓","Updated metadata","#e66100",NULL,&error));g_assert_no_error(error);
  g_assert_true(cwc_dav_collection_delete(registry,source,created,NULL,&error));g_assert_no_error(error);
  g_autoptr(CwcDavCatalog) final=cwc_dav_catalog_load(registry,source,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(final->calendars->len,==,before->calendars->len);
  for(guint i=0;i<final->calendars->len;i++) g_assert_cmpstr(((EWebDAVDiscoveredSource *)final->calendars->pdata[i])->href,!=,created);
}
void availability_protocol_register(void);
void availability_resources_register(void);
int main(int argc,char **argv) {
  g_test_init(&argc,&argv,NULL);
  if(g_strcmp0(g_getenv("CWC_TEST_ISOLATED"),"1")) {g_printerr("Run with tests/run-isolated.sh or tests/run-sabre.py\n");return 77;}
  const gchar *locale=g_getenv("CWC_TEST_LOCALEDIR");
  if(locale) {
    g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain(GETTEXT_PACKAGE,locale);bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");
    g_assert_cmpstr(g_dgettext(GETTEXT_PACKAGE,"The server returned invalid lock information"),==,"服务器返回的锁信息无效");
    g_assert_cmpstr(g_dgettext(GETTEXT_PACKAGE,"The availability account was removed. Keep the draft for review."),==,"可用时间所属账号已移除，请保留草稿以便核对。");
  }
  availability_protocol_register();availability_resources_register();g_test_add_func("/availability-remote/sabre-collections",real_collections);g_test_add_func("/availability-remote/recover-child",recover_child);g_test_add_func("/availability-remote/sabre-discovery-and-read",real_server);return g_test_run();}
