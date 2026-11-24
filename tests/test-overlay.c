/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "calendar/overlay.h"
#include "backends/edit.h"
#include "calendar/snapshot.h"
typedef struct { ESourceRegistry *registry; ESource *source; ECalClient *client; ICalComponent *master; GPtrArray *pending; } Fixture;
static void setup(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error = NULL; f->registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  f->source = cwc_calendar_create_local(f->registry, "Overlay test", NULL, &error); g_assert_no_error(error);
  f->client = cwc_calendar_connect(f->source, NULL, &error); g_assert_no_error(error); e_cal_client_set_default_timezone(f->client, i_cal_timezone_get_builtin_timezone("America/New_York"));
  f->pending = g_ptr_array_new_with_free_func((GDestroyNotify)cwc_pending_free);
  f->master = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:overlay-series\r\nDTSTART;TZID=America/New_York:20260301T090000\r\nDTEND;TZID=America/New_York:20260301T100000\r\nSUMMARY:Series\r\nLOCATION:Old room\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\nX-KEEP:payload\r\nEND:VEVENT\r\n");
  g_assert_true(cwc_calendar_save(f->client, f->master, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
}
static void teardown(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  g_ptr_array_unref(f->pending); g_object_unref(f->master); g_object_unref(f->client); g_object_unref(f->source); g_object_unref(f->registry);
}
static GPtrArray *query(Fixture *f, guint month, gboolean overlay) {
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, month, 1, 0, 0, 0), end = g_date_time_add_months(start, 1); g_autoptr(GError) error = NULL;
  GPtrArray *result = cwc_calendar_query_pending(f->client, g_date_time_to_unix(start), g_date_time_to_unix(end), overlay ? f->pending : NULL, NULL, &error);
  g_assert_no_error(error); g_assert_nonnull(result); return result;
}
static CwcEvent *on_day(GPtrArray *events, guint day) {
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *ev = events->pdata[i]; g_autoptr(ICalTime) start = i_cal_component_get_dtstart(ev->component);
    if (i_cal_time_get_day(start) == (gint)day) return ev;
  }
  g_error("Missing day %u", day); return NULL;
}
static CwcPending *edit(Fixture *f, guint day, ECalObjModType scope) {
  g_autoptr(GPtrArray) events = query(f, 3, FALSE); CwcEvent *ev = on_day(events, day);
  g_autoptr(GError) error = NULL; g_autoptr(CwcEditVersion) version = cwc_calendar_edit_version(f->client, ev->component, scope, NULL, &error); g_assert_no_error(error);
  CwcPending *pending = g_new0(CwcPending, 1); pending->id = g_uuid_string_random(); pending->calendar_uid = e_source_dup_uid(f->source); pending->scope = scope;
  pending->base = i_cal_component_clone(version->component); pending->draft = i_cal_component_clone(version->component); pending->revision = g_strdup(version->revision);
  g_ptr_array_add(f->pending, pending); return pending;
}
static void moved_instance(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  CwcPending *p = edit(f, 8, E_CAL_OBJ_MOD_THIS); i_cal_component_set_summary(p->draft, "Moved draft"); p->blocked = TRUE;
  g_autoptr(GError) error = NULL; g_assert_true(cwc_component_set_times(p->draft, "2026-05-04 11:00:00", "2026-05-04 12:00:00", "America/New_York", FALSE, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) march = query(f, 3, TRUE), may = query(f, 5, TRUE), raw = query(f, 3, FALSE);
  g_assert_cmpuint(march->len, ==, 3); g_assert_cmpuint(raw->len, ==, 4); g_assert_cmpuint(may->len, ==, 1);
  CwcEvent *ev = may->pdata[0]; g_assert_cmpstr(ev->pending_id, ==, p->id); g_assert_true(ev->pending_blocked);
  g_assert_false(e_cal_util_component_has_x_property(ev->component, "X-CWC-PENDING-ID"));
  g_autoptr(CwcEvent) copy = cwc_event_copy(ev); g_assert_cmpstr(copy->pending_id, ==, p->id);
}
static void all_and_deletions(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  CwcPending *p = edit(f, 8, E_CAL_OBJ_MOD_ALL); i_cal_component_set_summary(p->draft, "Whole draft");
  g_autoptr(GError) error = NULL; g_autoptr(ICalComponent) server = i_cal_component_clone(f->master); i_cal_component_set_location(server, "Remote room");
  g_assert_true(cwc_calendar_save(f->client, server, FALSE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) events = query(f, 3, TRUE), raw = query(f, 3, FALSE);
  g_assert_cmpuint(events->len, ==, 4);
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *ev = events->pdata[i]; g_assert_cmpstr(i_cal_component_get_summary(ev->component), ==, "Whole draft");
    g_assert_cmpstr(i_cal_component_get_location(ev->component), ==, "Remote room"); g_assert_cmpstr(ev->revision, ==, ((CwcEvent *)raw->pdata[0])->revision);
  }
  g_ptr_array_set_size(f->pending, 0); p = edit(f, 15, E_CAL_OBJ_MOD_THIS); p->remove = TRUE;
  g_clear_pointer(&events, g_ptr_array_unref); events = query(f, 3, TRUE); g_assert_cmpuint(events->len, ==, 3);
  p->scope = E_CAL_OBJ_MOD_THIS_AND_FUTURE;
  g_clear_pointer(&events, g_ptr_array_unref); events = query(f, 3, TRUE); g_assert_cmpuint(events->len, ==, 2);
  p->scope = E_CAL_OBJ_MOD_ALL;
  g_clear_pointer(&events, g_ptr_array_unref); events = query(f, 3, TRUE); g_assert_cmpuint(events->len, ==, 0);
  g_clear_pointer(&raw, g_ptr_array_unref); raw = query(f, 3, FALSE); g_assert_cmpuint(raw->len, ==, 4);
}
static void future_rules(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  CwcPending *p = edit(f, 8, E_CAL_OBJ_MOD_THIS_AND_FUTURE); i_cal_component_set_summary(p->draft, "Future draft");
  g_autoptr(GError) error = NULL; g_assert_true(cwc_component_set_times(p->draft, "2026-03-08 10:00:00", "2026-03-08 11:00:00", "America/New_York", FALSE, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) events = query(f, 3, TRUE); g_assert_cmpuint(events->len, ==, 4);
  for (guint day = 8; day <= 22; day += 7) {
    CwcEvent *ev = on_day(events, day); g_assert_cmpstr(ev->pending_id, ==, p->id);
    g_autoptr(ICalTime) time = i_cal_component_get_dtstart(ev->component); g_assert_cmpint(i_cal_time_get_hour(time), ==, 10);
  }
  g_assert_null(on_day(events, 1)->pending_id);
  cwc_component_remove_properties(p->draft, I_CAL_RRULE_PROPERTY);
  ICalRecurrence *rule = i_cal_recurrence_new_from_string("FREQ=DAILY;COUNT=3"); g_autoptr(ICalProperty) prop = i_cal_property_new_rrule(rule); g_object_unref(rule); i_cal_component_add_property(p->draft, prop);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(f, 3, TRUE); g_assert_cmpuint(events->len, ==, 4);
  g_assert_nonnull(on_day(events, 9)->pending_id); g_assert_nonnull(on_day(events, 10)->pending_id);
}
static void creation_and_calendar_filter(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  CwcPending *p = g_new0(CwcPending, 1); p->id = g_uuid_string_random(); p->calendar_uid = e_source_dup_uid(f->source); p->create = TRUE; p->scope = E_CAL_OBJ_MOD_ALL;
  p->draft = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:all-day-draft\r\nDTSTART;VALUE=DATE:20260307\r\nDTEND;VALUE=DATE:20260308\r\nSUMMARY:All day draft\r\nRRULE:FREQ=DAILY;COUNT=3\r\nEND:VEVENT\r\n"); g_ptr_array_add(f->pending, p);
  g_autoptr(GPtrArray) events = query(f, 3, TRUE); g_assert_cmpuint(events->len, ==, 7); guint count = 0;
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *ev = events->pdata[i]; if (!ev->pending_id) continue;
    count++; g_assert_true(ev->all_day); g_assert_cmpstr(ev->pending_id, ==, p->id);
    g_autoptr(ICalTime) start = i_cal_component_get_dtstart(ev->component); g_assert_cmpint(i_cal_time_get_hour(start), ==, 0);
  }
  g_assert_cmpuint(count, ==, 3); g_free(p->calendar_uid); p->calendar_uid = g_strdup("another-calendar");
  g_clear_pointer(&events, g_ptr_array_unref); events = query(f, 3, TRUE); g_assert_cmpuint(events->len, ==, 4);
}
typedef struct { gboolean done; CwcSnapshot *snapshot; GError *error; } Load;
static void loaded(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data) {
  Load *load = data; load->snapshot = cwc_snapshot_load_finish(result, &load->error); load->done = TRUE;
}
static CwcSnapshot *snapshot(void) {
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 3, 1, 0, 0, 0), end = g_date_time_add_months(start, 1);
  Load load = {0}; cwc_snapshot_load_async(g_date_time_to_unix(start), g_date_time_to_unix(end), "America/New_York", NULL, loaded, &load);
  while (!load.done) g_main_context_iteration(NULL, TRUE);
  g_assert_no_error(load.error); return load.snapshot;
}
static guint count_calendar(CwcSnapshot *s, const gchar *uid) {
  guint count = 0; for (guint i = 0; i < s->events->len; i++) if (!g_strcmp0(((CwcEvent *)s->events->pdata[i])->calendar_uid, uid)) count++;
  return count;
}
static void snapshot_filter(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  CwcPending *p = edit(f, 8, E_CAL_OBJ_MOD_THIS); i_cal_component_set_summary(p->draft, "Snapshot draft");
  g_autoptr(GError) error = NULL; g_assert_true(cwc_outbox_store(NULL, p, &error)); g_assert_no_error(error);
  g_autoptr(CwcSnapshot) s = snapshot(); g_assert_cmpuint(s->pending_count, ==, 1); g_assert_cmpuint(count_calendar(s, p->calendar_uid), ==, 4);
  gboolean found = FALSE;
  for (guint i = 0; i < s->events->len; i++) { CwcEvent *ev = s->events->pdata[i]; if (!g_strcmp0(ev->pending_id, p->id)) found = TRUE; }
  g_assert_true(found);
  g_autoptr(ESource) registered = e_source_registry_ref_source(f->registry, p->calendar_uid); g_assert_nonnull(registered);
  e_source_selectable_set_selected(e_source_get_extension(registered, E_SOURCE_EXTENSION_CALENDAR), FALSE);
  g_assert_true(e_source_write_sync(registered, NULL, &error)); g_assert_no_error(error);
  g_clear_pointer(&s, cwc_snapshot_free); s = snapshot(); g_assert_cmpuint(s->pending_count, ==, 0); g_assert_cmpuint(count_calendar(s, p->calendar_uid), ==, 0);
  e_source_selectable_set_selected(e_source_get_extension(registered, E_SOURCE_EXTENSION_CALENDAR), TRUE);
  g_assert_true(e_source_write_sync(registered, NULL, &error)); g_assert_no_error(error);
  g_assert_true(cwc_outbox_remove(NULL, p->id, p->generation, &error)); g_assert_no_error(error);
  g_clear_pointer(&s, cwc_snapshot_free); s = snapshot(); g_assert_cmpuint(s->pending_count, ==, 0); g_assert_cmpuint(count_calendar(s, p->calendar_uid), ==, 4);
}
static void range_boundary(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GPtrArray) raw = query(f, 3, FALSE); g_autoptr(ICalComponent) range = cwc_component_single_instance(on_day(raw, 8)->component);
  g_autoptr(ICalProperty) rid = i_cal_component_get_first_property(range, I_CAL_RECURRENCEID_PROPERTY);
  g_autoptr(ICalParameter) parameter = i_cal_parameter_new_range(I_CAL_RANGE_THISANDFUTURE); i_cal_property_add_parameter(rid, parameter);
  i_cal_component_set_summary(range, "Range version"); g_autoptr(GError) error = NULL;
  g_assert_true(cwc_component_set_times(range, "2026-03-08 10:00:00", "2026-03-08 11:00:00", "America/New_York", FALSE, &error)); g_assert_no_error(error);
  g_assert_true(cwc_calendar_save(f->client, range, FALSE, E_CAL_OBJ_MOD_THIS, NULL, &error)); g_assert_no_error(error);
  CwcPending *p = edit(f, 8, E_CAL_OBJ_MOD_THIS); i_cal_component_set_summary(p->draft, "Boundary draft");
  g_autoptr(GPtrArray) events = query(f, 3, TRUE); g_assert_cmpuint(events->len, ==, 4);
  g_assert_cmpstr(i_cal_component_get_summary(on_day(events, 8)->component), ==, "Boundary draft");
  g_assert_cmpstr(i_cal_component_get_summary(on_day(events, 15)->component), ==, "Range version");
  g_assert_null(on_day(events, 15)->pending_id);
  p->remove = TRUE; g_clear_pointer(&events, g_ptr_array_unref); events = query(f, 3, TRUE); g_assert_cmpuint(events->len, ==, 3);
  g_assert_cmpstr(i_cal_component_get_summary(on_day(events, 15)->component), ==, "Range version");
}
static void future_exception(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GPtrArray) raw = query(f, 3, FALSE); g_autoptr(ICalComponent) exception = cwc_component_single_instance(on_day(raw, 15)->component);
  i_cal_component_set_summary(exception, "Detached exception"); g_autoptr(GError) error = NULL;
  g_assert_true(cwc_component_set_times(exception, "2026-03-16 14:00:00", "2026-03-16 15:00:00", "America/New_York", FALSE, &error)); g_assert_no_error(error);
  g_assert_true(cwc_calendar_save(f->client, exception, FALSE, E_CAL_OBJ_MOD_THIS, NULL, &error)); g_assert_no_error(error);
  CwcPending *p = edit(f, 8, E_CAL_OBJ_MOD_THIS_AND_FUTURE); i_cal_component_set_summary(p->draft, "Future draft");
  g_assert_true(cwc_component_set_times(p->draft, "2026-03-08 10:00:00", "2026-03-08 11:00:00", "America/New_York", FALSE, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) events = query(f, 3, TRUE); g_assert_cmpuint(events->len, ==, 4);
  g_assert_cmpstr(i_cal_component_get_summary(on_day(events, 16)->component), ==, "Detached exception");
  g_assert_cmpstr(on_day(events, 16)->pending_id, ==, p->id);
  for (guint i = 0; i < events->len; i++) { g_autoptr(ICalTime) start = i_cal_component_get_dtstart(((CwcEvent *)events->pdata[i])->component); g_assert_cmpint(i_cal_time_get_day(start), !=, 15); }
}
int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);
  g_test_add("/overlay/moved-instance", Fixture, NULL, setup, moved_instance, teardown);
  g_test_add("/overlay/whole-series-and-deletions", Fixture, NULL, setup, all_and_deletions, teardown);
  g_test_add("/overlay/future-time-and-rules", Fixture, NULL, setup, future_rules, teardown);
  g_test_add("/overlay/creation-all-day-and-filter", Fixture, NULL, setup, creation_and_calendar_filter, teardown);
  g_test_add("/overlay/snapshot-selection-and-completion", Fixture, NULL, setup, snapshot_filter, teardown);
  g_test_add("/overlay/range-boundary-single-edit-and-delete", Fixture, NULL, setup, range_boundary, teardown);
  g_test_add("/overlay/future-preserves-detached-exception", Fixture, NULL, setup, future_exception, teardown);
  return g_test_run();
}
