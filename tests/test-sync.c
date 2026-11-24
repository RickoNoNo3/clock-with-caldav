/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/eds.h"
#include "backends/dav-sync.h"
#include "backends/dav-sync-state.h"
#include "backends/dav-sync-source.h"
#include "backends/proxy.h"
#include "service/collection-monitor.h"
#include "service/synchronization.h"
#include <gio/gunixsocketaddress.h>
#include <signal.h>
#include <unistd.h>
static gchar *program;
#include "sync-fixture.h"
static void account_identity(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) root=e_source_new(NULL,NULL,&error);g_assert_no_error(error);e_source_set_display_name(root,"Monitor account identity");g_assert_true(e_source_registry_commit_source_sync(registry,root,NULL,&error));g_assert_no_error(error);
  g_autoptr(ESource) first=e_source_new(NULL,NULL,&error);g_assert_no_error(error);e_source_set_parent(first,e_source_get_uid(root));
  g_autoptr(ESource) second=e_source_new(NULL,NULL,&error);g_assert_no_error(error);e_source_set_parent(second,e_source_get_uid(root));
  g_autofree gchar *a=cwc_collection_monitor_account_id(registry,first),*b=cwc_collection_monitor_account_id(registry,second);
  g_assert_cmpstr(a,==,e_source_get_uid(root));g_assert_cmpstr(a,==,b);
  const guint expected[]={0,5,10,20,40,80,160,300,300};for(guint i=0;i<G_N_ELEMENTS(expected);i++) g_assert_cmpuint(cwc_collection_monitor_account_retry_seconds(i),==,expected[i]);
  g_autoptr(ESource) standalone=e_source_new(NULL,NULL,&error);g_assert_no_error(error);g_autofree gchar *own=cwc_collection_monitor_account_id(registry,standalone);g_assert_cmpstr(own,==,e_source_get_uid(standalone));
}
static gchar *event(const gchar *uid,const gchar *title) {
  return g_strdup_printf("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//CWC//Sync Test//EN\r\nBEGIN:VEVENT\r\nUID:%s\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nSUMMARY:%s\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",uid,title);
}
static GPtrArray *cached(ECalClient *client) {
  GSList *list=NULL;g_autoptr(GError) error=NULL;g_assert_true(e_cal_client_get_object_list_sync(client,"#t",&list,NULL,&error));g_assert_no_error(error);
  GPtrArray *array=g_ptr_array_new_with_free_func(g_object_unref);for(GSList *it=list;it;it=it->next) g_ptr_array_add(array,it->data);g_slist_free(list);return array;
}
static ICalComponent *find(GPtrArray *array,const gchar *uid) {for(guint i=0;i<array->len;i++) {ICalComponent *c=array->pdata[i];if(!g_strcmp0(i_cal_component_get_uid(c),uid)) return c;}return NULL;}
static GPtrArray *wait_cache(ECalClient *client,const gchar *title,gboolean replacement) {
  gint64 until=g_get_monotonic_time()+20*G_USEC_PER_SEC;
  do {pump();GPtrArray *array=cached(client);ICalComponent *a=find(array,"sync-a"),*b=find(array,"sync-b"),*c=find(array,"sync-c");
    if(array->len==2 && a && !g_strcmp0(i_cal_component_get_summary(a),title) && (replacement ? c && !b:b && !c)) return array;
    g_ptr_array_unref(array);g_usleep(20000);
  }while(g_get_monotonic_time()<until);g_error("EDS cache did not reach the expected external HTTP state");return NULL;
}
static void refresh(ECalClient *client) {g_autoptr(GError) error=NULL;g_assert_true(e_client_refresh_sync(E_CLIENT(client),NULL,&error));g_assert_no_error(error);}
static void restart_factory(void) {
  g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1");
  g_autoptr(GError) error=NULL;g_autoptr(GDBusConnection) bus=g_bus_get_sync(G_BUS_TYPE_SESSION,NULL,&error);g_assert_no_error(error);
  const gchar *name="org.gnome.evolution.dataserver.Calendar8";
  g_autoptr(GVariant) owner=g_dbus_connection_call_sync(bus,"org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus","GetConnectionUnixProcessID",g_variant_new("(s)",name),G_VARIANT_TYPE("(u)"),G_DBUS_CALL_FLAGS_NONE,5000,NULL,&error);g_assert_no_error(error);
  guint pid;g_variant_get(owner,"(u)",&pid);g_assert_cmpuint(pid,>,1);
  /* The service must belong to this test's private data directory. */
  g_autofree gchar *path=g_strdup_printf("/proc/%u/environ",pid),*environment=NULL,*expected=g_strconcat("XDG_DATA_HOME=",g_get_user_data_dir(),NULL);gsize size=0;
  g_assert_true(g_file_get_contents(path,&environment,&size,&error));g_assert_no_error(error);gboolean isolated=FALSE;
  for(gsize offset=0;offset<size;) {const gchar *entry=environment+offset;gsize length=strnlen(entry,size-offset);if(!g_strcmp0(entry,expected)) isolated=TRUE;offset+=length+1;}
  g_assert_true(isolated);g_assert_cmpint(kill(pid,SIGTERM),==,0);
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;gboolean owned=TRUE;
  while(owned && g_get_monotonic_time()<until) {pump();g_autoptr(GVariant) reply=g_dbus_connection_call_sync(bus,"org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus","NameHasOwner",g_variant_new("(s)",name),G_VARIANT_TYPE("(b)"),G_DBUS_CALL_FLAGS_NONE,5000,NULL,&error);g_assert_no_error(error);g_variant_get(reply,"(b)",&owned);g_usleep(10000);}
  g_assert_false(owned);
}
static CwcDavSyncState *sync_state(const gchar *source) {
  g_autofree gchar *identity=g_strdup_printf("%s:%s",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER")),*binding=g_compute_checksum_for_string(G_CHECKSUM_SHA256,identity,-1);
  g_autoptr(GError) error=NULL;CwcDavSyncState *state=cwc_dav_sync_state_open(source,binding,g_getenv("CWC_TEST_DAV_URL"),NULL,&error);g_assert_no_error(error);g_assert_nonnull(state);return state;
}
static void commit_delta(CwcDavSyncState *state,CwcDavDelta *delta,EWebDAVSession *session,ECalClient *client) {
  g_autoptr(GError) error=NULL;g_autoptr(CwcDavDelta) inventory=cwc_dav_delta_apply(cwc_dav_sync_state_snapshot(state),delta,&error);g_assert_no_error(error);g_assert_nonnull(inventory);
  g_assert_true(cwc_dav_sync_identify(session,g_getenv("CWC_TEST_DAV_URL"),inventory,NULL,&error));g_assert_no_error(error);
  gboolean matches=FALSE;g_assert_true(cwc_dav_sync_cache_matches(inventory,client,NULL,&matches,&error));g_assert_no_error(error);g_assert_true(matches);
  g_assert_true(cwc_dav_sync_state_commit(state,inventory,NULL,&error));g_assert_no_error(error);
}
static void proxy_mode(const gchar *value) {g_autoptr(GError) error=NULL;g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_SYNC_MODE"),value,-1,&error));g_assert_no_error(error);}
static void wait_hold(gboolean present) {
  gint64 deadline=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS)!=present && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}
  g_assert_cmpint(g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS),==,present);
}
static void wait_source_settings(ESourceRegistry *registry,const gchar *uid,const gchar *user,gboolean enabled) {
  gint64 deadline=g_get_monotonic_time()+5*G_USEC_PER_SEC,stable=0;
  while(g_get_monotonic_time()<deadline) {
    pump();g_autoptr(ESource) source=e_source_registry_ref_source(registry,uid);g_autofree gchar *actual=source ? e_source_authentication_dup_user(e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION)):NULL;
    if(source && e_source_get_enabled(source)==enabled && !g_strcmp0(actual,user)) {if(!stable) stable=g_get_monotonic_time();if(g_get_monotonic_time()-stable>=100000) return;}else stable=0;
    g_usleep(1000);
  }
  g_error("Registered source settings did not settle at the expected user/enabled state");
}
static void finalized(gpointer data,GObject *object G_GNUC_UNUSED) {*(gboolean *)data=TRUE;}
static void fault_workflow(void) {
  g_autofree gchar *a_url=g_strconcat(g_getenv("CWC_TEST_DAV_URL"),"sync-a.ics",NULL),*b_url=g_strconcat(g_getenv("CWC_TEST_DAV_URL"),"sync-b.ics",NULL),*a=event("sync-a","Fallback original"),*b=event("sync-b","Unchanged resource");
  g_autofree gchar *etag=http("PUT",a_url,a,NULL,201),*b_etag=http("PUT",b_url,b,NULL,201);g_assert_nonnull(etag);g_assert_nonnull(b_etag);
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=cwc_calendar_create_dav(registry,"Sync fallback",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error);g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);g_autofree CwcDavSyncResult *fallback=source_sync(registry,source);g_assert_true(fallback->fallback);g_autoptr(GPtrArray) initial=wait_cache(client,"Fallback original",FALSE);
  g_autoptr(CwcDavSyncContext) context=cwc_dav_sync_context_new(registry,source,&error);g_assert_no_error(error);g_autoptr(CwcDavSyncState) state=cwc_dav_sync_state_open(context->source,context->binding,context->collection,NULL,&error);g_assert_no_error(error);g_assert_null(cwc_dav_sync_state_snapshot(state)->token);g_clear_pointer(&state,cwc_dav_sync_state_free);
  proxy_mode("forbidden");SyncWork rejected={.registry=registry,.source=source};GThread *thread=g_thread_new("sync-forbidden",source_worker,&rejected);while(!g_atomic_int_get(&rejected.done)) {pump();g_usleep(1000);}g_thread_join(thread);g_assert_null(rejected.result);g_assert_error(rejected.error,E_SOUP_SESSION_ERROR,403);g_clear_error(&rejected.error);
  proxy_mode("normal");g_autofree CwcDavSyncResult *normal=source_sync(registry,source);g_assert_false(normal->fallback);g_assert_cmpuint(normal->resources,==,2);
  state=cwc_dav_sync_state_open(context->source,context->binding,context->collection,NULL,&error);g_assert_no_error(error);g_autofree gchar *cursor=g_strdup(cwc_dav_sync_state_snapshot(state)->token);g_assert_nonnull(cursor);g_clear_pointer(&state,cwc_dav_sync_state_free);
  proxy_mode("unsupported");g_autofree gchar *updated_wire=event("sync-a","Fallback updated"),*updated=http("PUT",a_url,updated_wire,etag,204);g_autofree CwcDavSyncResult *second=source_sync(registry,source);g_assert_true(second->fallback);g_autoptr(GPtrArray) changed=wait_cache(client,"Fallback updated",FALSE);
  state=cwc_dav_sync_state_open(context->source,context->binding,context->collection,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(cwc_dav_sync_state_snapshot(state)->token,==,cursor);g_clear_pointer(&state,cwc_dav_sync_state_free);
  proxy_mode("hold");g_autoptr(GCancellable) cancel=g_cancellable_new();SyncWork cancelled={.registry=registry,.source=source,.cancel=cancel};thread=g_thread_new("sync-cancelled",source_worker,&cancelled);wait_hold(TRUE);g_cancellable_cancel(cancel);gint64 deadline=g_get_monotonic_time()+5*G_USEC_PER_SEC;while(!g_atomic_int_get(&cancelled.done) && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}g_assert_true(g_atomic_int_get(&cancelled.done));g_thread_join(thread);g_assert_null(cancelled.result);g_assert_error(cancelled.error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&cancelled.error);proxy_mode("normal");wait_hold(FALSE);
  proxy_mode("hold");g_autoptr(CwcCollectionMonitor) monitor=cwc_collection_monitor_new(registry);cwc_collection_monitor_refresh(monitor);wait_hold(TRUE);gboolean gone=FALSE;g_object_weak_ref(G_OBJECT(monitor),finalized,&gone);cwc_collection_monitor_stop(monitor);g_clear_object(&monitor);g_assert_true(gone);proxy_mode("normal");wait_hold(FALSE);
  state=cwc_dav_sync_state_open(context->source,context->binding,context->collection,NULL,&error);g_assert_no_error(error);g_assert_nonnull(state);g_assert_cmpstr(cwc_dav_sync_state_snapshot(state)->token,==,cursor);g_clear_pointer(&state,cwc_dav_sync_state_free);
  g_autofree CwcDavSyncResult *recovered=source_sync(registry,source);g_assert_false(recovered->fallback);g_assert_cmpuint(recovered->downloaded,==,1);
  state=cwc_dav_sync_state_open(context->source,context->binding,context->collection,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(g_hash_table_lookup(cwc_dav_sync_state_snapshot(state)->changes,a_url),==,updated);
  g_clear_pointer(&state,cwc_dav_sync_state_free);
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(registered);
  ESourceAuthentication *auth=e_source_get_extension(registered,E_SOURCE_EXTENSION_AUTHENTICATION);g_autofree gchar *original_user=e_source_authentication_dup_user(auth);
  e_source_authentication_set_user(auth,"other-identity");g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);wait_source_settings(registry,context->source,"other-identity",TRUE);
  g_assert_false(cwc_dav_sync_context_check(registry,context,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_WRONG_ETAG);g_clear_error(&error);
  e_source_authentication_set_user(auth,original_user);g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);wait_source_settings(registry,context->source,original_user,TRUE);g_assert_true(cwc_dav_sync_context_check(registry,context,&error));g_assert_no_error(error);
  e_source_set_enabled(registered,FALSE);g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);wait_source_settings(registry,context->source,original_user,FALSE);g_assert_false(cwc_dav_sync_context_check(registry,context,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED);g_clear_error(&error);
  e_source_set_enabled(registered,TRUE);g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);wait_source_settings(registry,context->source,original_user,TRUE);g_assert_true(cwc_dav_sync_context_check(registry,context,&error));g_assert_no_error(error);
  proxy_mode("throttle-429");g_autoptr(CwcCollectionMonitor) throttled=cwc_collection_monitor_new(registry);gint64 retry_deadline=g_get_monotonic_time()+15*G_USEC_PER_SEC;g_autoptr(GError) monitor_error=NULL;
  while(!monitor_error && g_get_monotonic_time()<retry_deadline) {pump();g_clear_error(&monitor_error);monitor_error=cwc_collection_monitor_dup_error(throttled,e_source_get_uid(source));g_usleep(1000);}
  g_assert_nonnull(monitor_error);g_assert_true(g_error_matches(monitor_error,E_SOUP_SESSION_ERROR,429));g_autofree gchar *stats_path=g_strdup(g_getenv("CWC_TEST_WRITE_STATS"));g_autoptr(GKeyFile) stats=g_key_file_new();g_assert_true(g_key_file_load_from_file(stats,stats_path,G_KEY_FILE_NONE,&error));g_assert_no_error(error);guint first_reports=g_key_file_get_integer(stats,"fault","reports",&error);g_assert_no_error(error);g_assert_cmpuint(first_reports,>,0);
  proxy_mode("normal");gint64 quiet=g_get_monotonic_time()+2*G_USEC_PER_SEC;while(g_get_monotonic_time()<quiet) {pump();g_usleep(1000);}g_assert_true(g_key_file_load_from_file(stats,stats_path,G_KEY_FILE_NONE,&error));g_assert_no_error(error);g_assert_cmpuint(g_key_file_get_integer(stats,"fault","reports",&error),==,first_reports);g_assert_no_error(error);
  retry_deadline=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(!cwc_collection_monitor_updated(throttled,e_source_get_uid(source)) && g_get_monotonic_time()<retry_deadline) {pump();g_usleep(1000);}g_assert_cmpint(cwc_collection_monitor_updated(throttled,e_source_get_uid(source)),>,0);g_assert_null(cwc_collection_monitor_dup_error(throttled,e_source_get_uid(source)));g_assert_true(g_key_file_load_from_file(stats,stats_path,G_KEY_FILE_NONE,&error));g_assert_no_error(error);g_assert_cmpuint(g_key_file_get_integer(stats,"fault","reports",&error),>,first_reports);g_assert_no_error(error);cwc_collection_monitor_stop(throttled);
  g_test_message("Capability fallback, permission rejection, request cancellation, monitor disposal, cursor recovery and retry gating verified");
}
static ESource *monitor_account_child(ESourceRegistry *registry,ESource *account,const gchar *name) {
  g_autoptr(GError) error=NULL;const gchar *url=g_getenv("CWC_TEST_DAV_URL"),*user=g_getenv("CWC_TEST_DAV_USER");
  g_autoptr(ESource) child=cwc_dav_source(name,url,user,&error);g_assert_no_error(error);g_assert_nonnull(child);e_source_set_parent(child,e_source_get_uid(account));
  GList child_sources={.data=child};if(!e_source_registry_create_sources_sync(registry,&child_sources,NULL,&error)) g_error("Could not register account calendar: %s",error->message);g_assert_no_error(error);return g_steal_pointer(&child);
}
static void account_shared_throttle(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) prepared=cwc_account_prepare(registry,"Shared throttle account",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER"),NULL,&error);g_assert_no_error(error);g_assert_nonnull(prepared);
  g_autoptr(ESource) account=cwc_account_commit(registry,prepared,g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error);g_assert_no_error(error);g_assert_nonnull(account);
  proxy_mode("throttle-429");g_autoptr(ESource) first=monitor_account_child(registry,account,"Shared throttle calendar one");
  g_autoptr(CwcCollectionMonitor) monitor=cwc_collection_monitor_new(registry);gint64 deadline=g_get_monotonic_time()+15*G_USEC_PER_SEC;g_autoptr(GError) first_error=NULL;
  while(!first_error && g_get_monotonic_time()<deadline) {pump();g_clear_error(&first_error);first_error=cwc_collection_monitor_dup_error(monitor,e_source_get_uid(first));g_usleep(1000);}
  g_assert_nonnull(first_error);g_assert_true(g_error_matches(first_error,E_SOUP_SESSION_ERROR,429));
  g_autofree gchar *stats_path=g_strdup(g_getenv("CWC_TEST_WRITE_STATS"));g_autoptr(GKeyFile) stats=g_key_file_new();g_assert_true(g_key_file_load_from_file(stats,stats_path,G_KEY_FILE_NONE,&error));g_assert_no_error(error);guint before=g_key_file_get_integer(stats,"fault","reports",&error);g_assert_no_error(error);g_assert_cmpuint(before,>,0);
  g_autoptr(ESource) second=monitor_account_child(registry,account,"Shared throttle calendar two");gint64 quiet=g_get_monotonic_time()+2*G_USEC_PER_SEC;
  while(g_get_monotonic_time()<quiet) {pump();g_usleep(1000);}g_assert_true(g_key_file_load_from_file(stats,stats_path,G_KEY_FILE_NONE,&error));g_assert_no_error(error);g_assert_cmpuint(g_key_file_get_integer(stats,"fault","reports",&error),==,before);g_assert_no_error(error);
  proxy_mode("normal");deadline=g_get_monotonic_time()+12*G_USEC_PER_SEC;
  while((!cwc_collection_monitor_updated(monitor,e_source_get_uid(first)) || !cwc_collection_monitor_updated(monitor,e_source_get_uid(second))) && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}
  g_assert_cmpint(cwc_collection_monitor_updated(monitor,e_source_get_uid(first)),>,0);g_assert_cmpint(cwc_collection_monitor_updated(monitor,e_source_get_uid(second)),>,0);
  g_assert_null(cwc_collection_monitor_dup_error(monitor,e_source_get_uid(first)));g_assert_null(cwc_collection_monitor_dup_error(monitor,e_source_get_uid(second)));
  cwc_collection_monitor_stop(monitor);g_test_message("Sibling calendars share the account throttle; a newly discovered sibling waits for the retry deadline and both recover");
}
static void read_deadline_workflow(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_dav(registry,"Read deadline test",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error);g_assert_no_error(error);g_assert_nonnull(source);
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(registered);cwc_source_timeout_set(registered,5);if(!e_source_write_sync(registered,NULL,&error)) g_error("Could not set five-second DAV timeout: %s",error->message);g_assert_no_error(error);pump();
  proxy_mode("hold");g_autoptr(CwcCollectionMonitor) monitor=cwc_collection_monitor_new(registry);wait_hold(TRUE);gint64 started=g_get_monotonic_time(),deadline=started+9*G_USEC_PER_SEC;g_autoptr(GError) request_error=NULL;
  while(!request_error && g_get_monotonic_time()<deadline) {pump();g_clear_error(&request_error);request_error=cwc_collection_monitor_dup_error(monitor,e_source_get_uid(registered));g_usleep(1000);}
  g_assert_nonnull(request_error);gint64 elapsed=g_get_monotonic_time()-started;g_assert_cmpint(elapsed,>=,4*G_USEC_PER_SEC);g_assert_cmpint(elapsed,<,9*G_USEC_PER_SEC);
  proxy_mode("normal");wait_hold(FALSE);proxy_mode("hold");wait_hold(TRUE);g_assert_cmpint(g_get_monotonic_time()-started,>=,8*G_USEC_PER_SEC);
  proxy_mode("normal");wait_hold(FALSE);deadline=g_get_monotonic_time()+5*G_USEC_PER_SEC;
  while(g_get_monotonic_time()<deadline) {pump();g_autoptr(GError) current=cwc_collection_monitor_dup_error(monitor,e_source_get_uid(registered));if(current && current->domain==E_SOUP_SESSION_ERROR && current->code==503) break;g_usleep(1000);}
  g_autoptr(GError) server_error=cwc_collection_monitor_dup_error(monitor,e_source_get_uid(registered));g_assert_nonnull(server_error);g_assert_true(g_error_matches(server_error,E_SOUP_SESSION_ERROR,503));
  gint64 second_failure=g_get_monotonic_time();proxy_mode("hold");deadline=second_failure+16*G_USEC_PER_SEC;while(!g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS) && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}g_assert_true(g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS));g_assert_cmpint(g_get_monotonic_time()-second_failure,>=,9*G_USEC_PER_SEC);
  proxy_mode("normal");wait_hold(FALSE);gint64 quiet=g_get_monotonic_time()+2*G_USEC_PER_SEC;while(g_get_monotonic_time()<quiet) {pump();g_usleep(1000);}g_assert_false(g_file_test(g_getenv("CWC_TEST_SYNC_HOLD"),G_FILE_TEST_EXISTS));
  cwc_collection_monitor_stop(monitor);g_test_message("Five-second read deadline bounds a stalled REPORT; repeated HTTP 503 failures back off for five then ten seconds");
}
static guint monitor_updates,service_changes;
static void monitor_updated(CwcCollectionMonitor *monitor G_GNUC_UNUSED,const gchar *uid G_GNUC_UNUSED,gboolean changed G_GNUC_UNUSED,gpointer data G_GNUC_UNUSED) {monitor_updates++;}
static void service_changed(CwcSynchronization *service G_GNUC_UNUSED,gpointer data G_GNUC_UNUSED) {service_changes++;}
static void workflow(void) {
  g_autofree gchar *a_url=g_strconcat(g_getenv("CWC_TEST_DAV_URL"),"sync-a.ics",NULL),*b_url=g_strconcat(g_getenv("CWC_TEST_DAV_URL"),"sync-b.ics",NULL),*c_url=g_strconcat(g_getenv("CWC_TEST_DAV_URL"),"sync-c.ics",NULL);
  g_autofree gchar *a=event("sync-a","External original"),*b=event("sync-b","Unchanged resource"),*c=event("sync-c","Added resource");
  g_autofree gchar *etag=http("PUT",a_url,a,NULL,201),*b_etag=http("PUT",b_url,b,NULL,201);g_assert_nonnull(etag);g_assert_nonnull(b_etag);
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_dav(registry,"External sync",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error);g_assert_no_error(error);
  g_autoptr(EWebDAVSession) dav=cwc_dav_session_open(registry,source,NULL,&error);g_assert_no_error(error);g_assert_nonnull(dav);
  const gchar *collection=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(CwcDavDelta) inventory=cwc_dav_delta_fetch(dav,collection,NULL,NULL,&error);g_assert_no_error(error);g_assert_nonnull(inventory);g_assert_true(inventory->reset);g_assert_cmpuint(g_hash_table_size(inventory->changes),==,2);
  g_assert_cmpstr(g_hash_table_lookup(inventory->changes,a_url),==,etag);g_assert_cmpstr(g_hash_table_lookup(inventory->changes,b_url),==,b_etag);
  g_autofree gchar *cursor=g_strdup(inventory->token);
  g_autoptr(CwcDavSyncState) state=sync_state(e_source_get_uid(source));g_assert_null(cwc_dav_sync_state_snapshot(state)->token);
  g_autoptr(CwcDavDelta) unchanged_delta=cwc_dav_delta_fetch(dav,collection,cursor,NULL,&error);g_assert_no_error(error);g_assert_nonnull(unchanged_delta);g_assert_false(unchanged_delta->reset);g_assert_cmpuint(g_hash_table_size(unchanged_delta->changes),==,0);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);refresh(client);
  g_autoptr(GPtrArray) initial=wait_cache(client,"External original",FALSE);g_autofree gchar *cached_a=e_cal_util_component_dup_x_property(find(initial,"sync-a"),"X-EVOLUTION-CALDAV-ETAG"),*cached_b=e_cal_util_component_dup_x_property(find(initial,"sync-b"),"X-EVOLUTION-CALDAV-ETAG");g_assert_nonnull(cached_a);g_assert_nonnull(cached_b);commit_delta(state,inventory,dav,client);
  for(guint cycle=0;cycle<3;cycle++) {
    g_autofree gchar *title=g_strdup_printf("External updated %u · 中文",cycle),*wire=event("sync-a",title),*next=http("PUT",a_url,wire,etag,204);g_assert_nonnull(next);g_assert_cmpstr(next,!=,etag);
    g_autofree gchar *rejected=http("PUT",a_url,a,etag,412);g_free(etag);etag=g_strdup(next);refresh(client);
    g_autoptr(CwcDavDelta) updated=cwc_dav_delta_fetch(dav,collection,cursor,NULL,&error);g_assert_no_error(error);g_assert_nonnull(updated);g_assert_false(updated->reset);g_assert_cmpstr(g_hash_table_lookup(updated->changes,a_url),==,etag);if (!g_strcmp0(g_getenv("CWC_TEST_DAV_PROVIDER"), "davical")) { const gchar *unchanged_etag=g_hash_table_lookup(updated->changes,b_url);g_assert_cmpuint(g_hash_table_size(updated->changes),<=,2);if(unchanged_etag) g_assert_cmpstr(unchanged_etag,==,b_etag); } else g_assert_cmpuint(g_hash_table_size(updated->changes),==,1);g_assert_cmpstr(cwc_dav_sync_state_snapshot(state)->token,==,cursor);g_free(cursor);cursor=g_strdup(updated->token);
    g_autoptr(GPtrArray) changed=wait_cache(client,title,cycle>0);g_autofree gchar *current=e_cal_util_component_dup_x_property(find(changed,"sync-a"),"X-EVOLUTION-CALDAV-ETAG");g_assert_nonnull(current);g_assert_cmpstr(current,!=,cached_a);g_free(cached_a);cached_a=g_strdup(current);commit_delta(state,updated,dav,client);
    if(cycle==0) {
      g_autofree gchar *unchanged=e_cal_util_component_dup_x_property(find(changed,"sync-b"),"X-EVOLUTION-CALDAV-ETAG");g_assert_cmpstr(unchanged,==,cached_b);
      g_autofree gchar *removed=http("DELETE",b_url,NULL,b_etag,204),*added=http("PUT",c_url,c,NULL,201);refresh(client);
      g_autoptr(GPtrArray) replaced=wait_cache(client,title,TRUE);
      g_autoptr(CwcDavDelta) replacement=cwc_dav_delta_fetch(dav,collection,cursor,NULL,&error);g_assert_no_error(error);g_assert_nonnull(replacement);g_assert_cmpuint(g_hash_table_size(replacement->changes),==,2);g_assert_true(g_hash_table_contains(replacement->changes,b_url));g_assert_null(g_hash_table_lookup(replacement->changes,b_url));g_assert_nonnull(g_hash_table_lookup(replacement->changes,c_url));g_free(cursor);cursor=g_strdup(replacement->token);commit_delta(state,replacement,dav,client);
      if (g_strcmp0(g_getenv("CWC_TEST_DAV_PROVIDER"), "davical")) {
        g_autoptr(CwcDavDelta) reset=cwc_dav_delta_fetch(dav,collection,"http://radicale.org/ns/sync/0000000000000000000000000000000000000000000000000000000000000000",NULL,&error);g_assert_no_error(error);g_assert_nonnull(reset);g_assert_true(reset->reset);g_assert_cmpuint(g_hash_table_size(reset->changes),==,2);g_assert_false(g_hash_table_contains(reset->changes,b_url));commit_delta(state,reset,dav,client);
      }
    }
    g_clear_pointer(&state,cwc_dav_sync_state_free);
    control("stop");g_autoptr(GPtrArray) offline=wait_cache(client,title,TRUE);
    gchar *argv[]={program,"--read-source",(gchar *)e_source_get_uid(source),title,NULL};gint status;
    g_assert_true(g_spawn_sync(NULL,argv,NULL,0,NULL,NULL,NULL,NULL,&status,&error));g_assert_no_error(error);g_assert_true(g_spawn_check_wait_status(status,&error));g_assert_no_error(error);
    gchar *state_argv[]={program,"--read-sync-state",(gchar *)e_source_get_uid(source),cursor,NULL};
    g_assert_true(g_spawn_sync(NULL,state_argv,NULL,0,NULL,NULL,NULL,NULL,&status,&error));g_assert_no_error(error);g_assert_true(g_spawn_check_wait_status(status,&error));g_assert_no_error(error);
    state=sync_state(e_source_get_uid(source));g_assert_cmpstr(cwc_dav_sync_state_snapshot(state)->token,==,cursor);
    control("start");refresh(client);g_autoptr(GPtrArray) restored=wait_cache(client,title,TRUE);
  }
  g_clear_object(&client);restart_factory();
  client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);
  g_autoptr(GPtrArray) recovered=wait_cache(client,"External updated 2 · 中文",TRUE);
  g_autofree gchar *wire=event("sync-a","After EDS restart"),*updated=http("PUT",a_url,wire,etag,204);g_assert_nonnull(updated);
  refresh(client);g_autoptr(GPtrArray) final=wait_cache(client,"After EDS restart",TRUE);
  g_autoptr(CwcDavDelta) final_delta=cwc_dav_delta_fetch(dav,collection,cursor,NULL,&error);g_assert_no_error(error);g_assert_nonnull(final_delta);commit_delta(state,final_delta,dav,client);
  g_assert_cmpstr(g_hash_table_lookup(cwc_dav_sync_state_snapshot(state)->changes,a_url),==,updated);
  g_clear_pointer(&state,cwc_dav_sync_state_free);
  g_autofree CwcDavSyncResult *first_sync=source_sync(registry,source);g_assert_cmpuint(first_sync->resources,==,2);g_assert_cmpuint(first_sync->downloaded,==,2);g_assert_false(first_sync->fallback);
  g_autofree CwcDavSyncResult *idle_sync=source_sync(registry,source);g_assert_cmpuint(idle_sync->downloaded,==,0);g_assert_false(idle_sync->changed);
  g_autofree gchar *new_wire=event("sync-a","Transaction cache confirmation"),*new_tag=http("PUT",a_url,new_wire,updated,204);
  g_autofree CwcDavSyncResult *next_sync=source_sync(registry,source);g_assert_cmpuint(next_sync->resources,==,2);g_assert_cmpuint(next_sync->downloaded,==,1);g_assert_true(next_sync->changed);
  g_autoptr(GPtrArray) confirmed=wait_cache(client,"Transaction cache confirmation",TRUE);
  g_autoptr(CwcDavSyncContext) context=cwc_dav_sync_context_new(registry,source,&error);g_assert_no_error(error);g_assert_nonnull(context);
  state=cwc_dav_sync_state_open(context->source,context->binding,context->collection,NULL,&error);g_assert_no_error(error);g_assert_nonnull(state);
  g_assert_cmpstr(g_hash_table_lookup(cwc_dav_sync_state_snapshot(state)->changes,a_url),==,new_tag);g_assert_cmpuint(g_hash_table_size(cwc_dav_sync_state_snapshot(state)->identities),==,2);
  g_clear_pointer(&state,cwc_dav_sync_state_free);
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(registered);
  ESourceRefresh *refresh_settings=e_source_get_extension(registered,E_SOURCE_EXTENSION_REFRESH);e_source_refresh_set_enabled(refresh_settings,FALSE);g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);pump();
  g_autoptr(CwcCollectionMonitor) monitor=cwc_collection_monitor_new(registry);g_signal_connect(monitor,"updated",G_CALLBACK(monitor_updated),NULL);
  gint64 deadline=g_get_monotonic_time()+500000;while(g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}g_assert_cmpuint(monitor_updates,==,0);
  cwc_collection_monitor_refresh(monitor);deadline=g_get_monotonic_time()+15*G_USEC_PER_SEC;while(!monitor_updates && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}g_assert_cmpuint(monitor_updates,==,1);g_autoptr(GError) monitor_error=cwc_collection_monitor_dup_error(monitor,e_source_get_uid(source));g_assert_no_error(monitor_error);cwc_collection_monitor_stop(monitor);g_clear_object(&monitor);
  e_source_refresh_set_enabled(refresh_settings,TRUE);e_source_refresh_set_interval_minutes(refresh_settings,1);g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);pump();
  g_autoptr(CwcSynchronization) service=cwc_synchronization_new(registry);g_signal_connect(service,"changed",G_CALLBACK(service_changed),NULL);
  deadline=g_get_monotonic_time()+15*G_USEC_PER_SEC;gint64 before=0;
  while(!(before=cwc_synchronization_collection_updated(service,e_source_get_uid(source))) && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}g_assert_cmpint(before,>,0);
  gint64 external_write_started=g_get_monotonic_time();
  g_autofree gchar *automatic_wire=event("sync-a","Automatic interval confirmation"),*automatic_tag=http("PUT",a_url,automatic_wire,new_tag,204);
  gint64 interval_started=g_get_monotonic_time();e_source_set_display_name(registered,"Cosmetic label change");g_assert_true(e_source_write_sync(registered,NULL,&error));g_assert_no_error(error);
  g_test_message("Waiting for the configured one-minute background refresh interval");deadline=g_get_monotonic_time()+75*G_USEC_PER_SEC;
  while(cwc_synchronization_collection_updated(service,e_source_get_uid(source))<=before && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}
  g_assert_cmpint(cwc_synchronization_collection_updated(service,e_source_get_uid(source)),>,before);g_assert_cmpint(g_get_monotonic_time()-interval_started,>=,55*G_USEC_PER_SEC);g_autoptr(GError) sync_error=cwc_synchronization_collection_error(service,e_source_get_uid(source));g_assert_no_error(sync_error);g_assert_cmpuint(service_changes,>,0);
  g_autoptr(GPtrArray) automatic=wait_cache(client,"Automatic interval confirmation",TRUE);
  gint64 external_refresh_latency=g_get_monotonic_time()-external_write_started;
  g_assert_cmpint(external_refresh_latency,<,95*G_USEC_PER_SEC);
  g_test_message("External HTTP write to automatic cache confirmation: %.3f seconds (configured interval: 60 seconds)",(gdouble)external_refresh_latency/G_USEC_PER_SEC);
  cwc_synchronization_stop(service);g_clear_object(&service);
  state=cwc_dav_sync_state_open(context->source,context->binding,context->collection,NULL,&error);g_assert_no_error(error);g_assert_nonnull(state);g_assert_cmpstr(g_hash_table_lookup(cwc_dav_sync_state_snapshot(state)->changes,a_url),==,automatic_tag);


}
int main(int argc,char **argv) {
  if(g_strcmp0(g_getenv("CWC_TEST_ISOLATED"),"1") || !g_getenv("CWC_TEST_DAV_URL")) return 77;
  program=argv[0];
  if(argc==4 && !g_strcmp0(argv[1],"--read-sync-state")) {
    g_autoptr(CwcDavSyncState) state=sync_state(argv[2]);const CwcDavDelta *snapshot=cwc_dav_sync_state_snapshot(state);g_assert_cmpstr(snapshot->token,==,argv[3]);g_assert_cmpuint(g_hash_table_size(snapshot->changes),==,2);g_assert_nonnull(snapshot->identities);g_assert_cmpuint(g_hash_table_size(snapshot->identities),==,2);return 0;
  }
  if(argc==4 && !g_strcmp0(argv[1],"--read-source")) {
    g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=e_source_registry_ref_source(registry,argv[2]);g_assert_nonnull(source);g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);g_autoptr(GPtrArray) array=wait_cache(client,argv[3],TRUE);return 0;
  }
  if(argc==2 && !g_strcmp0(argv[1],"--deadline-workflow")) {argc=1;g_test_init(&argc,&argv,NULL);g_test_add_func("/sync/read-deadline-and-server-backoff",read_deadline_workflow);return g_test_run();}
  if(argc==2 && !g_strcmp0(argv[1],"--account-workflow")) {argc=1;g_test_init(&argc,&argv,NULL);g_test_add_func("/sync/account-shared-throttle",account_shared_throttle);return g_test_run();}
  if(argc==2 && !g_strcmp0(argv[1],"--fault-workflow")) {argc=1;g_test_init(&argc,&argv,NULL);g_test_add_func("/sync/capability-and-cancellation",fault_workflow);return g_test_run();}
  g_test_init(&argc,&argv,NULL);g_test_add_func("/sync/account-identity",account_identity);g_test_add_func("/sync/external-http-refresh-and-reconnect",workflow);return g_test_run();
}
