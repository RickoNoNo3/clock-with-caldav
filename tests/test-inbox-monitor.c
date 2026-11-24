/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "service/inbox-monitor.h"
#include "backends/inbox-cache.h"
#include "backends/source-settings.h"
#include <glib/gstdio.h>
#include <string.h>
typedef struct { GHashTable *updates,*changes; } Seen;
static void pump(guint ms) { gint64 end=g_get_monotonic_time()+ms*1000; do { while(g_main_context_iteration(NULL,FALSE)); g_usleep(1000); } while(g_get_monotonic_time()<end); }
static void updated(CwcInboxMonitor *self G_GNUC_UNUSED,const gchar *uid,gboolean changed,Seen *seen) {
  guint count=GPOINTER_TO_UINT(g_hash_table_lookup(seen->updates,uid)); g_hash_table_replace(seen->updates,g_strdup(uid),GUINT_TO_POINTER(count+1));
  if(changed) { count=GPOINTER_TO_UINT(g_hash_table_lookup(seen->changes,uid)); g_hash_table_replace(seen->changes,g_strdup(uid),GUINT_TO_POINTER(count+1)); }
}
static guint count(Seen *seen,ESource *source) { return GPOINTER_TO_UINT(g_hash_table_lookup(seen->updates,e_source_get_uid(source))); }
static void wait_updates(Seen *seen,ESource *source,guint minimum,guint seconds) { gint64 end=g_get_monotonic_time()+seconds*G_USEC_PER_SEC; while(count(seen,source)<minimum && g_get_monotonic_time()<end) pump(10); g_assert_cmpuint(count(seen,source),>=,minimum); }
static void fault(const gchar *text) { g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_MEETING_FAULT"),text,-1,NULL)); }
static guint reports(void) { g_autofree gchar *text=NULL; g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_INBOX_REPORT_LOG"),&text,NULL,NULL)); guint n=0; for(gchar *p=text;*p;p++) if(*p=='\n') n++; return n; }
static ESource *remote(ESourceRegistry *registry,const gchar *name,gboolean enabled,gboolean automatic) {
  g_autoptr(GError) error=NULL; g_autoptr(ESource) created=cwc_calendar_create_dav(registry,name,g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error); g_assert_no_error(error);
  ESource *source=e_source_registry_ref_source(registry,e_source_get_uid(created)); g_assert_nonnull(source); e_source_set_enabled(source,enabled); ESourceRefresh *refresh=e_source_get_extension(source,E_SOURCE_EXTENSION_REFRESH); e_source_refresh_set_enabled(refresh,automatic); e_source_refresh_set_interval_minutes(refresh,1); g_assert_true(e_source_write_sync(source,NULL,&error)); g_assert_no_error(error); return source;
}
static CwcInboxCopy *copy(ESourceRegistry *registry,ESource *source,guint n) {
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source); g_autoptr(GError) error=NULL; CwcInboxCopy *saved=cwc_inbox_cache_read(e_source_get_uid(source),settings->url,settings->user,NULL,&error); g_assert_no_error(error); g_assert_nonnull(saved); g_assert_cmpuint(saved->messages->len,==,n); return saved;
}
static void finalized(gpointer data,GObject *object G_GNUC_UNUSED) { *(gboolean *)data=TRUE; }
static void lifecycle(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  g_autoptr(ESource) local=cwc_calendar_create_local(registry,"Monitor local",NULL,&error); g_assert_no_error(error);
  CwcInboxMonitor *monitor=cwc_inbox_monitor_new(registry); gboolean gone=FALSE; g_object_weak_ref(G_OBJECT(monitor),finalized,&gone); cwc_inbox_monitor_refresh(monitor); pump(350); g_assert_cmpint(cwc_inbox_monitor_updated(monitor,e_source_get_uid(local)),==,0);
  GSource *timer=g_main_context_find_source_by_user_data(NULL,monitor); g_assert_nonnull(timer); g_source_ref(timer); cwc_inbox_monitor_stop(monitor); cwc_inbox_monitor_stop(monitor); g_assert_true(g_source_is_destroyed(timer)); g_source_unref(timer); g_object_unref(monitor); g_assert_true(gone); pump(20);
}
static void private(void) {
  if(!g_getenv("CWC_TEST_INBOX_MODE")) { g_test_skip("Requires private inbox scheduling fixture"); return; }
  g_assert_true(g_str_has_prefix(g_getenv("CWC_TEST_DAV_URL") ?: "","http://127.0.0.1:"));
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  if(g_test_subprocess()) {
    GList *sources=e_source_registry_list_sources(registry,E_SOURCE_EXTENSION_CALENDAR); ESource *active=NULL;
    for(GList *it=sources;it;it=it->next) if(!g_strcmp0(e_source_get_display_name(it->data),"Monitor active")) active=it->data;
    g_assert_nonnull(active); g_autoptr(CwcInboxCopy) persisted=copy(registry,active,4); g_list_free_full(sources,g_object_unref); return;
  }
  fault("{}"); g_autoptr(ESource) active=remote(registry,"Monitor active",TRUE,TRUE),manual=remote(registry,"Monitor manual",TRUE,FALSE),disabled=remote(registry,"Monitor disabled",FALSE,TRUE);
  Seen seen={g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL),g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL)};
  CwcInboxMonitor *monitor=cwc_inbox_monitor_new(registry); g_signal_connect(monitor,"updated",G_CALLBACK(updated),&seen); wait_updates(&seen,active,1,15); g_assert_cmpuint(count(&seen,manual),==,0); g_assert_cmpuint(count(&seen,disabled),==,0); g_autoptr(CwcInboxCopy) first=copy(registry,active,4); g_assert_cmpuint(reports(),==,1);
  fault("{\"inbox_mode\":\"empty\"}"); wait_updates(&seen,active,2,72); g_autoptr(CwcInboxCopy) periodic=copy(registry,active,0); g_assert_cmpuint(reports(),==,2); g_assert_cmpuint(GPOINTER_TO_UINT(g_hash_table_lookup(seen.changes,e_source_get_uid(active))),==,2);
  cwc_inbox_monitor_refresh(monitor); wait_updates(&seen,active,3,15); wait_updates(&seen,manual,1,15); g_autoptr(CwcInboxCopy) empty_manual=copy(registry,manual,0); g_assert_cmpuint(GPOINTER_TO_UINT(g_hash_table_lookup(seen.changes,e_source_get_uid(active))),==,2);
  GNetworkMonitor *network=g_network_monitor_get_default(); guint previous_reports=reports(),a=count(&seen,active),m=count(&seen,manual); g_signal_emit_by_name(network,"network-changed",FALSE); fault("{\"inbox_mode\":\"denied\"}"); cwc_inbox_monitor_refresh(monitor); pump(350); g_assert_cmpuint(reports(),==,previous_reports); g_signal_emit_by_name(network,"network-changed",TRUE); wait_updates(&seen,active,a+1,15); wait_updates(&seen,manual,m+1,15); g_autoptr(GError) failure=cwc_inbox_monitor_dup_error(monitor,e_source_get_uid(active)); g_assert_nonnull(failure); g_autoptr(CwcInboxCopy) retained=copy(registry,active,0);
  fault("{}"); a=count(&seen,active); m=count(&seen,manual); cwc_inbox_monitor_refresh(monitor); wait_updates(&seen,active,a+1,15); wait_updates(&seen,manual,m+1,15); g_autoptr(GError) recovered=cwc_inbox_monitor_dup_error(monitor,e_source_get_uid(active)); g_assert_null(recovered); g_autoptr(CwcInboxCopy) fresh=copy(registry,active,4);
  e_source_set_enabled(active,FALSE); g_assert_true(e_source_write_sync(active,NULL,&error)); g_assert_no_error(error); pump(350); a=count(&seen,active); m=count(&seen,manual); cwc_inbox_monitor_refresh(monitor); wait_updates(&seen,manual,m+1,15); g_assert_cmpuint(count(&seen,active),==,a);
  e_source_set_enabled(active,TRUE); g_assert_true(e_source_write_sync(active,NULL,&error)); g_assert_no_error(error); wait_updates(&seen,active,a+1,15); cwc_inbox_monitor_stop(monitor); g_object_unref(monitor);
  g_test_trap_subprocess(NULL,10*G_USEC_PER_SEC,0); g_test_trap_assert_passed();
  a=count(&seen,active); fault("{\"inbox_mode\":\"empty\"}"); monitor=cwc_inbox_monitor_new(registry); g_signal_connect(monitor,"updated",G_CALLBACK(updated),&seen); wait_updates(&seen,active,a+1,15); g_autoptr(CwcInboxCopy) restarted=copy(registry,active,0); cwc_inbox_monitor_stop(monitor); g_object_unref(monitor);
  e_source_set_enabled(active,FALSE); g_assert_true(e_source_write_sync(active,NULL,&error)); g_assert_no_error(error); g_hash_table_unref(seen.updates); g_hash_table_unref(seen.changes); fault("{}");
}
static void limit_and_cancel(void) {
  if(!g_getenv("CWC_TEST_INBOX_MODE")) { g_test_skip("Requires private inbox scheduling fixture"); return; }
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); g_autoptr(GPtrArray) sources=g_ptr_array_new_with_free_func(g_object_unref);
  for(guint i=0;i<5;i++) { g_autofree gchar *name=g_strdup_printf("Monitor concurrent %u",i); g_ptr_array_add(sources,remote(registry,name,TRUE,TRUE)); }
  fault("{\"inbox_mode\":\"hold\"}"); guint before=reports(); CwcInboxMonitor *monitor=cwc_inbox_monitor_new(registry); gboolean gone=FALSE; g_object_weak_ref(G_OBJECT(monitor),finalized,&gone);
  gint64 deadline=g_get_monotonic_time()+15*G_USEC_PER_SEC; while(reports()<before+4 && g_get_monotonic_time()<deadline) pump(10); g_assert_cmpuint(reports(),==,before+4); pump(100); g_assert_cmpuint(reports(),==,before+4);
  for(guint i=0;i<sources->len;i++) { ESource *source=sources->pdata[i]; e_source_set_enabled(source,FALSE); g_assert_true(e_source_write_sync(source,NULL,&error)); g_assert_no_error(error); }
  pump(350); g_assert_cmpuint(reports(),==,before+4);
  for(guint i=0;i<sources->len;i++) { ESource *source=sources->pdata[i]; e_source_set_enabled(source,TRUE); g_assert_true(e_source_write_sync(source,NULL,&error)); g_assert_no_error(error); }
  deadline=g_get_monotonic_time()+15*G_USEC_PER_SEC; while(reports()<before+8 && g_get_monotonic_time()<deadline) pump(10); g_assert_cmpuint(reports(),==,before+8);
  cwc_inbox_monitor_stop(monitor); g_object_unref(monitor); g_assert_true(gone); pump(250);
  for(guint i=0;i<sources->len;i++) { ESource *source=sources->pdata[i]; g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source); g_autoptr(CwcInboxCopy) absent=cwc_inbox_cache_read(e_source_get_uid(source),settings->url,settings->user,NULL,&error); g_assert_null(absent); g_assert_error(error,G_FILE_ERROR,G_FILE_ERROR_NOENT); g_clear_error(&error); }
  fault("{}");
}
static CwcInboxCopy *wait_copy(ESourceRegistry *registry,ESource *source,guint size) {
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source); gint64 end=g_get_monotonic_time()+20*G_USEC_PER_SEC;
  while(g_get_monotonic_time()<end) { g_autoptr(CwcInboxCopy) saved=cwc_inbox_cache_read(e_source_get_uid(source),settings->url,settings->user,NULL,NULL); if(saved && saved->messages->len==size) return g_steal_pointer(&saved); pump(20); }
  g_assert_not_reached(); return NULL;
}
static void app_quit(GSubprocess *app) {
  g_autoptr(GError) error=NULL; g_autoptr(GSubprocess) quit=g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE|G_SUBPROCESS_FLAGS_STDERR_SILENCE,&error,g_getenv("CWC_TEST_APP_BIN"),"--quit",NULL); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(quit,NULL,&error)); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(app,NULL,&error)); g_assert_no_error(error);
}
static void application(void) {
  if(!g_getenv("CWC_TEST_INBOX_MODE") || !g_getenv("CWC_TEST_APP_BIN")) { g_test_skip("Requires private application and X11 test display"); return; }
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); g_autoptr(ESource) source=remote(registry,"Application inbox",TRUE,TRUE); fault("{}");
  g_autofree gchar *log=g_build_filename(g_getenv("CWC_TEST_ARTIFACTS"),"inbox-background-application.txt",NULL); g_autoptr(GSubprocessLauncher) launcher=g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDERR_MERGE); g_subprocess_launcher_set_stdout_file_path(launcher,log);
  g_autoptr(GSubprocess) app=g_subprocess_launcher_spawn(launcher,&error,g_getenv("CWC_TEST_APP_BIN"),"--date","2026-03-02",NULL); g_assert_no_error(error); g_autoptr(CwcInboxCopy) initial=wait_copy(registry,source,4);
  g_autoptr(GSubprocess) close=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&error,"/usr/bin/python3",g_getenv("CWC_TEST_CLOSE_HELPER"),g_subprocess_get_identifier(app),NULL); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(close,NULL,&error)); g_assert_no_error(error);
  fault("{\"inbox_mode\":\"empty\"}"); e_source_set_display_name(source,"Application inbox refreshed"); g_assert_true(e_source_write_sync(source,NULL,&error)); g_assert_no_error(error); g_autoptr(CwcInboxCopy) closed=wait_copy(registry,source,0); app_quit(app);
  fault("{}"); g_autofree gchar *restart_log=g_build_filename(g_getenv("CWC_TEST_ARTIFACTS"),"inbox-background-application-restart.txt",NULL); g_subprocess_launcher_set_stdout_file_path(launcher,restart_log);
  g_autoptr(GSubprocess) restarted=g_subprocess_launcher_spawn(launcher,&error,g_getenv("CWC_TEST_APP_BIN"),"--background",NULL); g_assert_no_error(error); g_autoptr(CwcInboxCopy) fresh=wait_copy(registry,source,4); app_quit(restarted);
}
int main(int argc,char **argv) { g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1"); g_test_init(&argc,&argv,NULL); g_test_add_func("/inbox-monitor/local-lifecycle",lifecycle); g_test_add_func("/inbox-monitor/private-refresh",private); g_test_add_func("/inbox-monitor/limit-and-cancel",limit_and_cancel); g_test_add_func("/inbox-monitor/application-background",application); return g_test_run(); }
