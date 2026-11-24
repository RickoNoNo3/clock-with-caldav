/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/watch.h"
static void pump(guint ms) { gint64 end=g_get_monotonic_time()+ms*1000; do { while(g_main_context_iteration(NULL,FALSE)); g_usleep(1000); } while(g_get_monotonic_time()<end); }
static void gone(gpointer data,GObject *object G_GNUC_UNUSED) { *(gboolean *)data=TRUE; }
static void shared_lifecycle(void) {
  CwcCalendarWatch *a=cwc_calendar_watch_new(),*b=cwc_calendar_watch_new(); g_assert_true(a==b); gboolean finalized=FALSE; g_object_weak_ref(G_OBJECT(a),gone,&finalized); g_object_unref(a); g_assert_false(finalized); g_object_unref(b); g_assert_true(finalized); pump(300);
  a=cwc_calendar_watch_new(); g_object_run_dispose(G_OBJECT(a)); g_object_run_dispose(G_OBJECT(a)); b=cwc_calendar_watch_new(); g_assert_true(a!=b); g_object_unref(a); g_object_unref(b); pump(100);
}
static ESource *source_new(ESourceRegistry *registry,const gchar *name) {
  g_autoptr(GError) error=NULL; g_autoptr(ESource) created=cwc_calendar_create_local(registry,name,NULL,&error); g_assert_no_error(error); ESource *source=e_source_registry_ref_source(registry,e_source_get_uid(created)); g_assert_nonnull(source); return source;
}
static void ready(CwcCalendarWatch *watch,ESource *source,gboolean expected) { gint64 end=g_get_monotonic_time()+10*G_USEC_PER_SEC; while(cwc_calendar_watch_ready(watch,e_source_get_uid(source))!=expected && g_get_monotonic_time()<end) pump(10); g_assert_cmpint(cwc_calendar_watch_ready(watch,e_source_get_uid(source)),==,expected); pump(300); }
static void changed(CwcCalendarWatch *watch G_GNUC_UNUSED,guint *count) { (*count)++; }
static void notified(guint *count,guint previous) { gint64 end=g_get_monotonic_time()+5*G_USEC_PER_SEC; while(*count<=previous && g_get_monotonic_time()<end) pump(10); g_assert_cmpuint(*count,>,previous); pump(250); }
static ICalComponent *event(void) { g_autoptr(GError) error=NULL; g_autoptr(GDateTime) start=g_date_time_new_local(2026,3,1,9,0,0),end=g_date_time_add_hours(start,1); ICalComponent *event=cwc_event_build("External event",start,end,FALSE,&error); g_assert_no_error(error); return event; }
static void create(ECalClient *client,ICalComponent *event) { g_autoptr(GError) error=NULL; g_autofree gchar *uid=NULL; g_assert_true(e_cal_client_create_object_sync(client,event,E_CAL_OPERATION_FLAG_NONE,&uid,NULL,&error)); g_assert_no_error(error); i_cal_component_set_uid(event,uid); }
typedef struct { guint count; guint *changes; guint before; } Order;
static void invalidated(CwcCalendarWatch *watch G_GNUC_UNUSED,Order *order) { if(!order->count) g_assert_cmpuint(*order->changes,==,order->before); order->count++; }
static void updates(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); g_autoptr(ESource) source=source_new(registry,"Watched local"); g_autoptr(ECalClient) writer=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  g_autoptr(CwcCalendarWatch) watch=cwc_calendar_watch_new(); guint changes=0; g_signal_connect(watch,"changed",G_CALLBACK(changed),&changes); ready(watch,source,TRUE);
  g_autoptr(ICalComponent) component=event(); guint before=changes; Order order={0,&changes,before};
  g_signal_connect(watch,"invalidated",G_CALLBACK(invalidated),&order); create(writer,component); notified(&changes,before);
  g_assert_cmpuint(order.count,>,0); g_signal_handlers_disconnect_by_data(watch,&order);
  before=changes; i_cal_component_set_summary(component,"Modified externally"); g_assert_true(e_cal_client_modify_object_sync(writer,component,E_CAL_OBJ_MOD_ALL,E_CAL_OPERATION_FLAG_NONE,NULL,&error)); g_assert_no_error(error); notified(&changes,before);
  before=changes; g_assert_true(e_cal_client_remove_object_sync(writer,i_cal_component_get_uid(component),NULL,E_CAL_OBJ_MOD_ALL,E_CAL_OPERATION_FLAG_NONE,NULL,&error)); g_assert_no_error(error); notified(&changes,before);
  e_source_set_enabled(source,FALSE); g_assert_true(e_source_write_sync(source,NULL,&error)); g_assert_no_error(error); ready(watch,source,FALSE); before=changes; create(writer,component); pump(700); g_assert_cmpuint(changes,==,before);
  e_source_set_enabled(source,TRUE); g_assert_true(e_source_write_sync(source,NULL,&error)); g_assert_no_error(error); ready(watch,source,TRUE); before=changes; i_cal_component_set_summary(component,"After re-enabling"); g_assert_true(e_cal_client_modify_object_sync(writer,component,E_CAL_OBJ_MOD_ALL,E_CAL_OPERATION_FLAG_NONE,NULL,&error)); g_assert_no_error(error); notified(&changes,before);
  g_assert_true(e_source_remove_sync(source,NULL,&error)); g_assert_no_error(error); ready(watch,source,FALSE); g_signal_handlers_disconnect_by_data(watch,&changes);
}
static void repair(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); g_autoptr(ESource) source=source_new(registry,"Repair subscription"); ESourceBackend *backend=e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR); e_source_backend_set_backend_name(backend,"cwc-missing-backend"); g_assert_true(e_source_write_sync(source,NULL,&error)); g_assert_no_error(error);
  g_autoptr(CwcCalendarWatch) watch=cwc_calendar_watch_new(); pump(500); g_assert_false(cwc_calendar_watch_ready(watch,e_source_get_uid(source))); e_source_backend_set_backend_name(backend,"local"); g_assert_true(e_source_write_sync(source,NULL,&error)); g_assert_no_error(error); ready(watch,source,TRUE);
  g_assert_true(e_source_remove_sync(source,NULL,&error)); g_assert_no_error(error); ready(watch,source,FALSE);
}
int main(int argc,char **argv) { g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1"); g_test_init(&argc,&argv,NULL); g_test_add_func("/calendar-watch/shared-lifecycle",shared_lifecycle); g_test_add_func("/calendar-watch/native-updates-and-source-state",updates); g_test_add_func("/calendar-watch/connection-repair",repair); return g_test_run(); }
