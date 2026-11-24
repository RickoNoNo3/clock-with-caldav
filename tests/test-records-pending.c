/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/records-pending.h"
#include "backends/replay.h"
#include "records-fixture.h"
#include "calendar/snapshot.h"
static ESourceRegistry *registry;
static void batch(guint completed,guint blocked) {
  g_autoptr(GError) error=NULL;CwcReplayResult *result=cwc_replay_batch(registry,NULL,NULL,&error);g_assert_no_error(error);g_assert_nonnull(result);
  g_assert_cmpuint(result->completed,==,completed);g_assert_cmpuint(result->blocked,==,blocked);g_free(result);
}
static GPtrArray *load(ECalClient *client,ICalComponentKind kind) {
  g_autoptr(GError) error=NULL;GPtrArray *rows=cwc_records_load(client,kind,NULL,&error);g_assert_no_error(error);return rows;
}
static void workflow(ICalComponentKind kind,gboolean remote) {
  g_autoptr(GError) error=NULL;g_autoptr(ESource) source=records_test_source(registry,kind,remote);
  g_autoptr(ECalClient) client=cwc_records_connect(source,kind,NULL,&error);g_assert_no_error(error);
  g_autoptr(ICalComponent) resource=cwc_record_new(kind),primary=cwc_record_primary(resource,kind);i_cal_component_set_summary(primary,"Durable record ✓");
  g_autoptr(ICalProperty) extension=i_cal_property_new_x("persistent extension");i_cal_property_set_x_name(extension,"X-PENDING-RECORD");i_cal_component_add_property(primary,extension);
  g_autoptr(ICalTime) day=i_cal_time_new_from_string("20300101"),exception_day=i_cal_time_new_from_string("20300102");i_cal_component_set_dtstart(primary,day);
  g_autoptr(ICalProperty) rule=i_cal_property_new_from_string("RRULE:FREQ=DAILY;COUNT=3");i_cal_component_add_property(primary,rule);
  g_autoptr(ICalComponent) exception=cwc_component_clone(primary);cwc_component_remove_properties(exception,I_CAL_RRULE_PROPERTY);i_cal_component_set_recurrenceid(exception,exception_day);i_cal_component_set_dtstart(exception,exception_day);i_cal_component_set_summary(exception,"Pending exception");i_cal_component_add_component(resource,exception);
  g_autoptr(CwcPending) create=cwc_records_pending_new(client,kind,resource,NULL,&error);g_assert_no_error(error);g_assert_nonnull(create);
  g_assert_true(cwc_outbox_store(NULL,create,&error));g_assert_no_error(error);
  g_autoptr(CwcPending) persisted=cwc_outbox_read(NULL,create->id,&error);g_assert_no_error(error);g_assert_cmpint(persisted->record_kind,==,kind);g_assert_true(cwc_records_resource_equal(persisted->resource,resource));
  g_autoptr(CwcOutboxLease) lease=cwc_outbox_claim(NULL,create->id,&error);g_assert_no_error(error);
  CwcReplayResult *busy=cwc_replay_batch(registry,NULL,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(busy->busy,==,1);g_free(busy);g_clear_pointer(&lease,cwc_outbox_lease_unref);
  g_autoptr(GPtrArray) staged=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_record_free);
  g_assert_true(cwc_records_overlay(e_source_get_uid(source),kind,staged,&error));g_assert_no_error(error);g_assert_cmpuint(staged->len,==,1);
  batch(1,0);
  g_autoptr(ICalComponent) subsequent=cwc_component_clone(((CwcRecord *)staged->pdata[0])->calendar),subsequent_part=cwc_record_primary(subsequent,kind);i_cal_component_set_summary(subsequent_part,"Edited after acknowledgment");
  CwcRecordsSubmitInfo submitted={0};g_assert_true(cwc_records_submit(client,kind,subsequent,staged->pdata[0],&submitted,NULL,NULL));g_assert_no_error(error);g_assert_false(submitted.queued);cwc_records_submit_info_clear(&submitted);
  g_autoptr(GPtrArray) rows=load(client,kind);g_assert_cmpuint(rows->len,==,1);
  CwcRecord *original=rows->pdata[0];g_autoptr(ICalComponent) changed=cwc_component_clone(original->calendar),comp=cwc_record_primary(changed,kind);i_cal_component_set_summary(comp,"Acknowledged after response loss");
  g_autoptr(CwcPending) update=cwc_records_pending_new(client,kind,changed,original,&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(NULL,update,&error));g_assert_no_error(error);
  g_assert_true(cwc_pending_apply(client,update,NULL,&error));g_assert_no_error(error);g_assert_true(cwc_pending_confirm(client,update,NULL,&error));g_assert_no_error(error);
  g_autoptr(GPtrArray) before_ack=load(client,kind);g_autofree gchar *version=g_strdup(((CwcRecord *)before_ack->pdata[0])->version);
  batch(1,0);g_autoptr(GPtrArray) after_ack=load(client,kind);g_assert_cmpstr(((CwcRecord *)after_ack->pdata[0])->version,==,version);
  g_autoptr(ICalComponent) draft=cwc_component_clone(((CwcRecord *)after_ack->pdata[0])->calendar),draft_part=cwc_record_primary(draft,kind);i_cal_component_set_summary(draft_part,"Conflicting durable draft");
  g_autoptr(CwcPending) conflict=cwc_records_pending_new(client,kind,draft,after_ack->pdata[0],&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(NULL,conflict,&error));g_assert_no_error(error);
  g_autoptr(ICalComponent) external=cwc_component_clone(((CwcRecord *)after_ack->pdata[0])->calendar),external_part=cwc_record_primary(external,kind);i_cal_component_set_summary(external_part,"External record change");
  g_assert_true(cwc_records_write(client,kind,external,after_ack->pdata[0],NULL,&error));g_assert_no_error(error);batch(0,1);
  g_autoptr(CwcPending) blocked=cwc_outbox_read(NULL,conflict->id,&error);g_assert_no_error(error);g_assert_true(blocked->blocked);g_assert_true(cwc_records_resource_equal(blocked->resource,draft));
  g_autoptr(GPtrArray) current=load(client,kind);g_autoptr(ICalComponent) current_part=cwc_record_component(current->pdata[0],kind);g_assert_cmpstr(i_cal_component_get_summary(current_part),==,"External record change");
  g_autoptr(CwcPending) replacement=cwc_records_pending_new(client,kind,draft,current->pdata[0],&error);g_assert_no_error(error);g_free(replacement->id);replacement->id=g_strdup(blocked->id);replacement->generation=blocked->generation;
  g_assert_true(cwc_outbox_store(NULL,replacement,&error));g_assert_no_error(error);batch(1,0);
  g_clear_pointer(&current,g_ptr_array_unref);current=load(client,kind);g_autoptr(ICalComponent) applied=cwc_record_component(current->pdata[0],kind);g_assert_cmpstr(i_cal_component_get_summary(applied),==,"Conflicting durable draft");
  g_autofree gchar *extra=e_cal_util_component_dup_x_property(applied,"X-PENDING-RECORD");g_assert_cmpstr(extra,==,"persistent extension");
  g_autoptr(CwcPending) remove=cwc_records_pending_new(client,kind,NULL,current->pdata[0],&error);g_assert_no_error(error);g_assert_true(cwc_outbox_store(NULL,remove,&error));g_assert_no_error(error);
  g_autoptr(ESource) other=records_test_source(registry,kind,FALSE);g_autoptr(ECalClient) other_client=cwc_records_connect(other,kind,NULL,&error);g_assert_no_error(error);
  g_assert_false(cwc_pending_apply(other_client,remove,NULL,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG);g_clear_error(&error);
  batch(1,0);g_assert_true(cwc_pending_confirm(client,remove,NULL,&error));g_assert_no_error(error);
  g_clear_pointer(&current,g_ptr_array_unref);current=load(client,kind);g_assert_cmpuint(current->len,==,0);
}
static void tasks(void) {workflow(I_CAL_VTODO_COMPONENT,FALSE);}
static void journal(void) {workflow(I_CAL_VJOURNAL_COMPONENT,FALSE);}
static void caldav(void) {if(!g_getenv("CWC_TEST_DAV_URL")) {g_test_skip("Private CalDAV fixture required");return;}workflow(I_CAL_VTODO_COMPONENT,TRUE);workflow(I_CAL_VJOURNAL_COMPONENT,TRUE);}
static CwcSnapshot *snapshot;
static void snap_loaded(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {g_autoptr(GError) error=NULL;snapshot=cwc_snapshot_load_finish(result,&error);g_assert_no_error(error);}
static void mixed_types(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESource) events=cwc_calendar_create_local(registry,"Mixed events",NULL,&error);g_assert_no_error(error);
  g_autoptr(GDateTime) start=g_date_time_new_utc(2030,1,1,9,0,0),end=g_date_time_add_hours(start,1);
  g_autoptr(CwcPending) event=g_new0(CwcPending,1);event->calendar_uid=e_source_dup_uid(events);event->draft=cwc_event_build("Mixed pending event",start,end,FALSE,&error);g_assert_no_error(error);event->create=TRUE;event->scope=E_CAL_OBJ_MOD_ALL;
  g_assert_true(cwc_outbox_store(NULL,event,&error));g_assert_no_error(error);
  const ICalComponentKind kinds[]={I_CAL_VTODO_COMPONENT,I_CAL_VJOURNAL_COMPONENT};
  for(guint i=0;i<2;i++) {
    g_autoptr(ESource) source=records_test_source(registry,kinds[i],FALSE);g_autoptr(ECalClient) client=cwc_records_connect(source,kinds[i],NULL,&error);g_assert_no_error(error);
    g_autoptr(ICalComponent) resource=cwc_record_new(kinds[i]);g_autoptr(CwcPending) pending=cwc_records_pending_new(client,kinds[i],resource,NULL,&error);g_assert_no_error(error);
    g_assert_true(cwc_outbox_store(NULL,pending,&error));g_assert_no_error(error);
  }
  g_autoptr(GPtrArray) all=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(all->len,==,3);
  cwc_snapshot_load_async(g_date_time_to_unix(start),g_date_time_to_unix(end),"UTC",NULL,snap_loaded,NULL);
  gint64 until=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  while(!snapshot && g_get_monotonic_time()<until) {while(g_main_context_iteration(NULL,FALSE));g_usleep(1000);}
  g_assert_nonnull(snapshot);g_assert_cmpuint(snapshot->events->len,==,1);g_assert_cmpuint(snapshot->pending_count,==,1);cwc_snapshot_free(snapshot);snapshot=NULL;
  batch(3,0);g_clear_pointer(&all,g_ptr_array_unref);all=cwc_outbox_list(NULL,&error);g_assert_no_error(error);g_assert_cmpuint(all->len,==,0);
}
int main(int argc,char **argv) {
  g_test_init(&argc,&argv,NULL);g_autoptr(GError) error=NULL;registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_test_add_func("/records-pending/tasks",tasks);g_test_add_func("/records-pending/mixed",mixed_types);g_test_add_func("/records-pending/journal",journal);g_test_add_func("/records-pending/caldav",caldav);
  gint result=g_test_run();g_object_unref(registry);return result;
}
