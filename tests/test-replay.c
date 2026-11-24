/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <gio/gunixsocketaddress.h>
#include "backends/replay.h"
#include "backends/edit.h"
#include "calendar/revision.h"
static void pump(void) { while (g_main_context_iteration(NULL, FALSE)); }
static void pause_ms(guint ms) { gint64 until = g_get_monotonic_time() + ms*1000; while (g_get_monotonic_time() < until) { pump(); g_usleep(1000); } }
static ESource *source_new(ESourceRegistry *registry) {
  g_autoptr(GError) error = NULL; const gchar *url = g_getenv("CWC_TEST_DAV_URL");
  ESource *source = url ? cwc_calendar_create_dav(registry, "Replay test", url, g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error) :
    cwc_calendar_create_local(registry, "Replay test", NULL, &error);
  g_assert_no_error(error); return source;
}
static ICalComponent *event(const gchar *title) {
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 3, 1, 9, 0, 0), end = g_date_time_add_hours(start, 1);
  g_autoptr(GError) error = NULL; ICalComponent *comp = cwc_event_build(title, start, end, FALSE, &error); g_assert_no_error(error); return comp;
}
static void save(ECalClient *client, ICalComponent *comp, gboolean create) {
  g_autoptr(GError) error = NULL;
  if (!create) {
    g_autoptr(CwcEditVersion) latest = cwc_calendar_edit_version(client, comp, E_CAL_OBJ_MOD_ALL, NULL, &error); g_assert_no_error(error); g_assert_nonnull(latest->component);
    g_autofree gchar *etag = e_cal_util_component_dup_x_property(latest->component, "X-EVOLUTION-CALDAV-ETAG");
    if (etag) e_cal_util_component_set_x_property(comp, "X-EVOLUTION-CALDAV-ETAG", etag);
  }
  gboolean ok = cwc_calendar_save(client, comp, create, E_CAL_OBJ_MOD_ALL, NULL, &error); g_assert_no_error(error); g_assert_true(ok);
}
static CwcPending *pending(ECalClient *client, ICalComponent *comp, gboolean create, gboolean remove) {
  CwcPending *p = g_new0(CwcPending, 1); p->calendar_uid = e_source_dup_uid(e_client_get_source(E_CLIENT(client)));
  p->scope = E_CAL_OBJ_MOD_ALL; p->create = create; p->remove = remove;
  if (!create) {
    g_autoptr(GError) error = NULL; g_autoptr(CwcEditVersion) version = cwc_calendar_edit_version(client, comp, p->scope, NULL, &error); g_assert_no_error(error); g_assert_nonnull(version->component);
    p->base = i_cal_component_clone(version->component); p->revision = g_strdup(version->revision); p->draft = i_cal_component_clone(version->component);
  } else p->draft = i_cal_component_clone(comp);
  return p;
}
static void store(CwcPending *p) { g_autoptr(GError) error = NULL; g_assert_true(cwc_outbox_store(NULL, p, &error)); g_assert_no_error(error); }
static GPtrArray *records(void) { g_autoptr(GError) error = NULL; GPtrArray *list = cwc_outbox_list(NULL, &error); g_assert_no_error(error); return list; }
static void clear_records(void) {
  g_autoptr(GPtrArray) list = records();
  for (guint i = 0; i < list->len; i++) { CwcPending *p = list->pdata[i]; g_autoptr(GError) error = NULL; g_assert_true(cwc_outbox_remove(NULL, p->id, p->generation, &error)); g_assert_no_error(error); }
}
static void batch_semantics(void) {
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = source_new(registry); g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  g_autoptr(ICalComponent) created = event("Already created"); save(client, created, TRUE);
  g_autoptr(CwcPending) create = pending(client, created, TRUE, FALSE); store(create);
  g_autoptr(ICalComponent) updated = event("Before update"); save(client, updated, TRUE);
  g_autoptr(CwcPending) update = pending(client, updated, FALSE, FALSE); i_cal_component_set_summary(update->draft, "Already updated"); store(update); save(client, update->draft, FALSE);
  g_autoptr(ICalComponent) removed = event("Before deletion"); save(client, removed, TRUE);
  g_autoptr(CwcPending) remove = pending(client, removed, FALSE, TRUE); store(remove);
  g_assert_true(cwc_calendar_remove(client, removed, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(ICalComponent) original = event("Conflict base"); save(client, original, TRUE);
  g_autoptr(CwcPending) conflict = pending(client, original, FALSE, FALSE); i_cal_component_set_summary(conflict->draft, "User title"); store(conflict);
  g_autoptr(CwcPending) later = pending(client, original, FALSE, FALSE); i_cal_component_set_summary(later->draft, "Later user title"); store(later);
  i_cal_component_set_summary(original, "Remote title"); save(client, original, FALSE);
  g_autoptr(ICalComponent) waiting = event("Leased event"); g_autoptr(CwcPending) leased = pending(client, waiting, TRUE, FALSE);
  leased->id = g_uuid_string_random(); g_autoptr(CwcOutboxLease) lease = cwc_outbox_claim(NULL, leased->id, &error); g_assert_no_error(error); store(leased);
  CwcReplayResult *result = cwc_replay_batch(registry, NULL, NULL, &error); g_assert_no_error(error); g_assert_nonnull(result);
  g_assert_cmpuint(result->completed, ==, 3); g_assert_cmpuint(result->failed, ==, 1); g_assert_cmpuint(result->busy, ==, 1); g_free(result);
  g_autoptr(GPtrArray) list = records(); g_assert_cmpuint(list->len, ==, 3);
  g_autoptr(CwcPending) saved_conflict = cwc_outbox_read(NULL, conflict->id, &error); g_assert_no_error(error); g_assert_true(saved_conflict->blocked);
  g_autoptr(CwcPending) saved_later = cwc_outbox_read(NULL, later->id, &error); g_assert_no_error(error); g_assert_cmpuint(saved_later->attempts, ==, 0);
  g_autoptr(CwcEditVersion) latest = cwc_calendar_edit_version(client, original, E_CAL_OBJ_MOD_ALL, NULL, &error); g_assert_no_error(error);
  g_assert_cmpstr(i_cal_component_get_summary(latest->component), ==, "Remote title");
  g_clear_pointer(&lease, cwc_outbox_lease_unref);
  result = cwc_replay_batch(registry, NULL, NULL, &error); g_assert_no_error(error); g_assert_cmpuint(result->completed, ==, 1); g_assert_cmpuint(result->blocked, ==, 1); g_free(result);
  clear_records();
}
static void retry_policy(void) {
  CwcPending p = {0};
  g_autoptr(GError) network = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_CONNECTION_REFUSED, "Unavailable");
  gint64 now = g_get_real_time()/G_USEC_PER_SEC; cwc_pending_set_failure(&p, network);
  g_assert_false(p.blocked); g_assert_cmpuint(p.attempts, ==, 1); g_assert_cmpint(p.retry_at, >=, now + 5); g_assert_cmpint(p.retry_at, <=, now + 6);
  for (guint i = 0; i < 40; i++) cwc_pending_set_failure(&p, network);
  g_assert_cmpuint(p.attempts, ==, 31); g_assert_cmpint(p.retry_at, <=, g_get_real_time()/G_USEC_PER_SEC + 300);
  g_autoptr(GError) denied = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED, "Denied"); cwc_pending_set_failure(&p, denied); g_assert_true(p.blocked);
  g_free(p.last_error);
}
static void retry_after(void) {
  const gint64 now=784111700;
  g_assert_cmpint(cwc_retry_after("120",now),==,now+120);
  g_assert_cmpint(cwc_retry_after(" \t20 ",now),==,now+20);
  g_assert_cmpint(cwc_retry_after("0",now),==,now);
  g_assert_cmpint(cwc_retry_after("Sun, 06 Nov 1994 08:49:37 GMT",now),==,784111777);
  g_assert_cmpint(cwc_retry_after("Sun, 06 Nov 1994 08:49:37 GMT",now+100),==,now+100);
  const gchar *invalid[]={NULL,"","-1","1.5","+20","20 seconds","garbage"};
  for(guint i=0;i<G_N_ELEMENTS(invalid);i++) g_assert_cmpint(cwc_retry_after(invalid[i],now),==,0);
  g_assert_cmpint(cwc_retry_after("9999999999999999999999999999999",now),==,G_MAXINT64);
  CwcPending p={.retry_at=g_get_real_time()/G_USEC_PER_SEC+600};gint64 deadline=p.retry_at;
  g_autoptr(GError) limited=g_error_new_literal(E_SOUP_SESSION_ERROR,429,"Too Many Requests");
  cwc_pending_set_failure(&p,limited);g_assert_false(p.blocked);g_assert_cmpint(p.retry_at,==,deadline);g_free(p.last_error);
}
static GPtrArray *query_month(ECalClient *client) {
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 3, 1, 0, 0, 0), end = g_date_time_add_months(start, 1);
  g_autoptr(GError) error = NULL; GPtrArray *events = cwc_calendar_query(client, g_date_time_to_unix(start), g_date_time_to_unix(end), NULL, &error); g_assert_no_error(error); return events;
}
static void future_receipt(void) {
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = source_new(registry); g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  g_autoptr(ICalComponent) master = event("Receipt series");
  ICalRecurrence *rule = i_cal_recurrence_new_from_string("FREQ=WEEKLY;COUNT=4");
  g_autoptr(ICalProperty) property = i_cal_property_new_rrule(rule); i_cal_component_add_property(master, property); g_object_unref(rule); save(client, master, TRUE);
  g_autoptr(GPtrArray) events = query_month(client); CwcEvent *second = NULL;
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *ev = events->pdata[i]; g_autofree gchar *time = cwc_component_time_text(ev->component, FALSE);
    if (!g_strcmp0(i_cal_component_get_uid(ev->component), i_cal_component_get_uid(master)) && g_str_has_prefix(time, "2026-03-08")) second = ev;
  }
  g_assert_nonnull(second);
  g_autoptr(CwcEditVersion) version = cwc_calendar_edit_version(client, second->component, E_CAL_OBJ_MOD_THIS_AND_FUTURE, NULL, &error); g_assert_no_error(error);
  g_autoptr(CwcPending) p = g_new0(CwcPending, 1); p->calendar_uid = e_source_dup_uid(source); p->revision = g_strdup(version->revision); p->scope = E_CAL_OBJ_MOD_THIS_AND_FUTURE;
  p->base = i_cal_component_clone(version->component); p->draft = i_cal_component_clone(version->component); i_cal_component_set_summary(p->draft, "Receipt future"); store(p);
  CwcReplayResult *result = cwc_replay_batch(registry, NULL, NULL, &error); g_assert_no_error(error); g_assert_cmpuint(result->completed, ==, 1); g_assert_cmpuint(result->failed, ==, 0); g_free(result);
  g_clear_pointer(&events, g_ptr_array_unref); events = query_month(client); guint count = events->len, future = 0;
  for (guint i = 0; i < events->len; i++) if (!g_strcmp0(i_cal_component_get_summary(((CwcEvent *)events->pdata[i])->component), "Receipt future")) future++;
  g_assert_cmpuint(future, ==, 3);
  p->generation = 0; store(p);
  result = cwc_replay_batch(registry, NULL, NULL, &error); g_assert_no_error(error); g_assert_cmpuint(result->completed, ==, 1); g_assert_cmpuint(result->failed, ==, 0); g_free(result);
  g_clear_pointer(&events, g_ptr_array_unref); events = query_month(client); g_assert_cmpuint(events->len, ==, count);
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
static gboolean owns_name(void) {
  g_autoptr(GError) error = NULL; g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &error); g_assert_no_error(error);
  g_autoptr(GVariant) reply = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
    g_variant_new("(s)", "org.xfce.ClockWithCalDAV"), G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, 1000, NULL, &error); g_assert_no_error(error);
  gboolean owner; g_variant_get(reply, "(b)", &owner); return owner;
}
static GSubprocess *start_app(void) {
  g_autoptr(GError) error = NULL; g_assert_false(owns_name());
  GSubprocess *app = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, &error, g_getenv("CWC_TEST_APP_BIN"), "--background", NULL); g_assert_no_error(error);
  gint64 until = g_get_monotonic_time() + 10*G_USEC_PER_SEC;
  while (!owns_name() && g_get_monotonic_time() < until) pause_ms(10);
  g_assert_true(owns_name()); return app;
}
static void stop_app(GSubprocess *app) {
  g_autoptr(GError) error = NULL; g_autoptr(GSubprocess) quit = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, &error, g_getenv("CWC_TEST_APP_BIN"), "--quit", NULL); g_assert_no_error(error);
  g_assert_true(g_subprocess_wait_check(quit, NULL, &error)); g_assert_no_error(error);
  g_assert_true(g_subprocess_wait_check(app, NULL, &error)); g_assert_no_error(error); g_object_unref(app); g_assert_false(owns_name());
}
static void wait_records(guint count, gboolean attempted) {
  gint64 until = g_get_monotonic_time() + 30*G_USEC_PER_SEC;
  do {
    g_autoptr(GPtrArray) list = records(); gboolean ready = list->len == count;
    if (attempted) for (guint i = 0; i < list->len; i++) ready &= ((CwcPending *)list->pdata[i])->attempts > 0;
    if (ready) return;
    pause_ms(20);
  } while (g_get_monotonic_time() < until);
  g_error("Replay did not reach %u records, attempted=%d", count, attempted);
}
static void background_recovery(void) {
  if (!g_getenv("CWC_TEST_DAV_CONTROL") || !g_getenv("CWC_TEST_APP_BIN")) { g_test_skip("Requires controlled CalDAV and the application binary"); return; }
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = source_new(registry); g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  g_autoptr(ICalComponent) a = event("Created after restart"), b = event("Before offline edit"), c = event("Removed after restart"); save(client, b, TRUE); save(client, c, TRUE);
  g_autoptr(CwcPending) create = pending(client, a, TRUE, FALSE), update = pending(client, b, FALSE, FALSE), remove = pending(client, c, FALSE, TRUE);
  i_cal_component_set_summary(update->draft, "Edited after restart"); control("stop"); store(create); store(update); store(remove);
  GSubprocess *app = start_app(); wait_records(3, TRUE); stop_app(app);
  g_autoptr(GPtrArray) list = records(); gint64 ready = 0;
  for (guint i = 0; i < list->len; i++) { CwcPending *p = list->pdata[i]; g_assert_false(p->blocked); ready = MAX(ready, p->retry_at); }
  control("start");
  /* A separate backend write changes an unrelated field while the app is down. */
  g_autoptr(CwcEditVersion) before = cwc_calendar_edit_version(client, b, E_CAL_OBJ_MOD_ALL, NULL, &error); g_assert_no_error(error);
  i_cal_component_set_location(before->component, "Remote location"); save(client, before->component, FALSE);
  while (g_get_real_time()/G_USEC_PER_SEC < ready) pause_ms(20);
  app = start_app(); wait_records(0, FALSE);
  g_autoptr(CwcEditVersion) changed = cwc_calendar_edit_version(client, b, E_CAL_OBJ_MOD_ALL, NULL, &error); g_assert_no_error(error);
  g_assert_cmpstr(i_cal_component_get_summary(changed->component), ==, "Edited after restart"); g_assert_cmpstr(i_cal_component_get_location(changed->component), ==, "Remote location");
  g_autoptr(CwcEditVersion) gone = cwc_calendar_edit_version(client, c, E_CAL_OBJ_MOD_ALL, NULL, &error); g_assert_no_error(error); g_assert_null(gone->component);
  g_autoptr(CwcEditVersion) new_event = cwc_calendar_edit_version(client, a, E_CAL_OBJ_MOD_ALL, NULL, &error); g_assert_no_error(error); g_assert_nonnull(new_event->component);
  /* A live file change wakes the service, and a lease keeps it out of an editor's record. */
  g_autoptr(ICalComponent) d = event("Watched pending record"); g_autoptr(CwcPending) watched = pending(client, d, TRUE, FALSE); watched->id = g_uuid_string_random();
  g_autoptr(CwcOutboxLease) lease = cwc_outbox_claim(NULL, watched->id, &error); g_assert_no_error(error); store(watched); pause_ms(800);
  g_autoptr(CwcPending) still = cwc_outbox_read(NULL, watched->id, &error); g_assert_no_error(error); g_assert_cmpuint(still->attempts, ==, 0);
  g_clear_pointer(&lease, cwc_outbox_lease_unref); store(watched); wait_records(0, FALSE);
  g_autoptr(ESource) registered = e_source_registry_ref_source(registry, e_source_get_uid(source)); g_assert_nonnull(registered);
  e_source_set_enabled(registered, FALSE); gboolean written = e_source_write_sync(registered, NULL, &error); g_assert_no_error(error); g_assert_true(written); pause_ms(500);
  g_autoptr(ICalComponent) e = event("Disabled calendar"); g_autoptr(CwcPending) disabled = pending(client, e, TRUE, FALSE); store(disabled); pause_ms(800);
  g_autoptr(CwcPending) untouched = cwc_outbox_read(NULL, disabled->id, &error); g_assert_no_error(error); g_assert_cmpuint(untouched->attempts, ==, 0);
  e_source_set_enabled(registered, TRUE); written = e_source_write_sync(registered, NULL, &error); g_assert_no_error(error); g_assert_true(written); wait_records(0, FALSE); stop_app(app);
}
int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/replay/idempotency-conflicts-and-leases", batch_semantics);
  g_test_add_func("/replay/background-restart-and-wakeup", background_recovery);
  g_test_add_func("/replay/retry-policy", retry_policy);
  g_test_add_func("/replay/retry-after",retry_after);
  g_test_add_func("/replay/future-series-receipt", future_receipt);
  return g_test_run();
}
