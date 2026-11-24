/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/future.h"
#include "backends/edit.h"
#include "backends/replay.h"
#include "calendar/revision.h"
typedef struct { ESourceRegistry *registry; ESource *source; ECalClient *client; ICalComponent *master; CwcPending *pending; } Fixture;
static void pump(void) { while (g_main_context_iteration(NULL, FALSE)); }
static void setup(Fixture *f, gconstpointer data) {
  g_autoptr(GError) error = NULL; f->registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  const gchar *url = g_getenv("CWC_TEST_DAV_URL");
  f->source = url ? cwc_calendar_create_dav(f->registry, "Future test", url, g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error) :
    cwc_calendar_create_local(f->registry, "Future test", NULL, &error); g_assert_no_error(error);
  f->client = cwc_calendar_connect(f->source, NULL, &error); g_assert_no_error(error);
  e_cal_client_set_default_timezone(f->client, i_cal_timezone_get_builtin_timezone("America/New_York"));
  f->master = i_cal_component_new_from_string(GPOINTER_TO_INT(data) == 1 ?
    "BEGIN:VEVENT\r\nUID:replace\r\nDTSTART;VALUE=DATE:20260307\r\nDTEND;VALUE=DATE:20260308\r\nSUMMARY:Series\r\nRRULE:FREQ=DAILY;COUNT=4\r\nX-KEEP:payload\r\nEND:VEVENT\r\n" :
    "BEGIN:VEVENT\r\nUID:replace\r\nDTSTART;TZID=America/New_York:20260301T090000\r\nDTEND;TZID=America/New_York:20260301T100000\r\nSUMMARY:Series\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\nX-KEEP:payload\r\nEND:VEVENT\r\n");
  g_autofree gchar *uid = g_uuid_string_random(); i_cal_component_set_uid(f->master, uid);
  if (GPOINTER_TO_INT(data) == 2) {
    g_autoptr(ICalProperty) category = i_cal_property_new_from_string("CATEGORIES;LANGUAGE=zh:研究\\,讨论"); i_cal_component_add_property(f->master, category);
    g_assert_true(cwc_calendar_save_revision(f->client, f->master, TRUE, E_CAL_OBJ_MOD_ALL, NULL, NULL, &error)); g_assert_no_error(error); return;
  }
  g_assert_true(cwc_calendar_save(f->client, f->master, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
}
static void teardown(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error = NULL;
  if (f->pending) {
    g_autoptr(CwcPending) stored = cwc_outbox_read(NULL, f->pending->id, NULL);
    if (stored) { g_assert_true(cwc_outbox_remove(NULL, stored->id, stored->generation, &error)); g_assert_no_error(error); }
  }
  cwc_pending_free(f->pending); g_object_unref(f->master); g_object_unref(f->client); g_object_unref(f->source); g_object_unref(f->registry);
}
static GPtrArray *query(Fixture *f) {
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 3, 1, 0, 0, 0), end = g_date_time_add_months(start, 1); g_autoptr(GError) error = NULL;
  GPtrArray *all = cwc_calendar_query(f->client, g_date_time_to_unix(start), g_date_time_to_unix(end), NULL, &error); g_assert_no_error(error);
  GPtrArray *result = g_ptr_array_new_with_free_func((GDestroyNotify)cwc_event_free);
  while (all->len) {
    CwcEvent *ev = g_ptr_array_steal_index(all, 0); const gchar *uid = i_cal_component_get_uid(ev->component);
    if (!g_strcmp0(uid, i_cal_component_get_uid(f->master)) || (f->pending && !g_strcmp0(uid, f->pending->id))) g_ptr_array_add(result, ev); else cwc_event_free(ev);
  }
  g_ptr_array_unref(all); return result;
}
static CwcEvent *day(GPtrArray *events, gint value) {
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *ev = events->pdata[i]; g_autoptr(ICalTime) start = i_cal_component_get_dtstart(ev->component); if (i_cal_time_get_day(start) == value) return ev;
  }
  g_error("Missing day %d", value); return NULL;
}
static CwcPending *prepare_pending(Fixture *f, gint value) {
  g_autoptr(GPtrArray) events = query(f); g_autoptr(GError) error = NULL;
  g_autoptr(ICalProperty) original_end=i_cal_component_get_first_property(f->master,I_CAL_DTEND_PROPERTY),selected_end=i_cal_component_get_first_property(day(events,value)->component,I_CAL_DTEND_PROPERTY);g_autoptr(ICalParameter) original_zone=original_end ? i_cal_property_get_first_parameter(original_end,I_CAL_TZID_PARAMETER):NULL,selected_zone=selected_end ? i_cal_property_get_first_parameter(selected_end,I_CAL_TZID_PARAMETER):NULL;
  if(original_zone) {g_assert_nonnull(selected_zone);g_assert_cmpstr(i_cal_parameter_get_tzid(selected_zone),==,i_cal_parameter_get_tzid(original_zone));}
  g_autoptr(CwcEditVersion) version = cwc_calendar_edit_version(f->client, day(events,value)->component, E_CAL_OBJ_MOD_THIS_AND_FUTURE, NULL, &error); g_assert_no_error(error);
  CwcPending *p = g_new0(CwcPending, 1); p->calendar_uid = e_source_dup_uid(f->source); p->scope = E_CAL_OBJ_MOD_THIS_AND_FUTURE;
  p->base = cwc_component_clone(version->component); p->draft = cwc_component_clone(version->component); p->revision = g_strdup(version->revision);
  i_cal_component_set_summary(p->draft, "Future"); gboolean stored=cwc_outbox_store(NULL,p,&error);g_assert_no_error(error);g_assert_true(stored); f->pending = p; return p;
}
static void apply(Fixture *f) {
  g_autoptr(GError) error = NULL; gboolean result = cwc_pending_apply(f->client, f->pending, NULL, &error); g_assert_no_error(error); g_assert_true(result);
  g_assert_nonnull(f->pending->split_plan); g_assert_true(cwc_future_confirm(f->client, f->pending, NULL, &error)); g_assert_no_error(error);
}
static void check_pending_snapshot(Fixture *f) {
  g_autoptr(GError) error = NULL; g_autoptr(GPtrArray) operations = g_ptr_array_new(); g_ptr_array_add(operations, f->pending);
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 3, 1, 0, 0, 0), end = g_date_time_add_months(start, 1);
  g_autoptr(GPtrArray) events = cwc_calendar_query_pending(f->client, g_date_time_to_unix(start), g_date_time_to_unix(end), operations, NULL, &error); g_assert_no_error(error);
  guint count = 0;
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *event = events->pdata[i]; const gchar *uid = i_cal_component_get_uid(event->component);
    if (g_strcmp0(uid, i_cal_component_get_uid(f->master)) && g_strcmp0(uid, f->pending->id)) continue;
    count++; g_assert_cmpstr(event->pending_id, ==, f->pending->id);
  }
  g_assert_cmpuint(count, ==, 4);
}
static void rule_change(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  if (g_getenv("CWC_TEST_DAV_URL")) {
    g_autoptr(GError) error = NULL; g_autoptr(CwcFamily) resource = cwc_calendar_family_read(f->client, i_cal_component_get_uid(f->master), NULL, &error); g_assert_no_error(error);
    g_autoptr(ICalProperty) property = i_cal_property_new_x("calendar-payload"); i_cal_property_set_x_name(property, "X-CALENDAR-KEEP"); i_cal_component_add_property(resource->calendar, property);
    g_assert_true(cwc_calendar_family_write(f->client, i_cal_component_get_uid(f->master), resource->calendar, resource->revision, NULL, &error)); g_assert_no_error(error);
  }
  CwcPending *p = prepare_pending(f, 8);
  cwc_component_remove_properties(p->draft, I_CAL_RRULE_PROPERTY);
  ICalRecurrence *rule = i_cal_recurrence_new_from_string("FREQ=DAILY;COUNT=3"); g_autoptr(ICalProperty) prop = i_cal_property_new_rrule(rule); g_object_unref(rule); i_cal_component_add_property(p->draft, prop);
  g_autoptr(GError) error = NULL; g_assert_true(cwc_component_set_times(p->draft, "2026-03-08 10:00:00", "2026-03-08 11:00:00", "America/New_York", FALSE, &error)); g_assert_no_error(error);
  apply(f); check_pending_snapshot(f); g_autoptr(GPtrArray) events = query(f); g_assert_cmpuint(events->len, ==, 4);
  g_assert_cmpstr(i_cal_component_get_summary(day(events, 1)->component), ==, "Series");
  for (gint value = 8; value <= 10; value++) {
    CwcEvent *ev = day(events, value); g_assert_cmpstr(i_cal_component_get_uid(ev->component), ==, p->id); g_assert_cmpstr(i_cal_component_get_summary(ev->component), ==, "Future");
    g_autoptr(ICalTime) start = i_cal_component_get_dtstart(ev->component); g_assert_cmpint(i_cal_time_get_hour(start), ==, 10);
    g_autofree gchar *text = i_cal_component_as_ical_string(ev->component); g_assert_nonnull(strstr(text, "X-KEEP:payload"));
  }
  g_autoptr(CwcFamily) future = cwc_calendar_family_read(f->client, p->id, NULL, &error); g_assert_no_error(error);
  g_autoptr(ICalProperty) recurrence = i_cal_component_get_first_property(future->family->pdata[0], I_CAL_RRULE_PROPERTY);
  ICalRecurrence *stored = i_cal_property_get_rrule(recurrence); g_assert_cmpint(i_cal_recurrence_get_count(stored), ==, 3); g_object_unref(stored);
  if (g_getenv("CWC_TEST_DAV_URL")) {
    g_autofree gchar *uri = g_strdup_printf("%s%s.ics", g_getenv("CWC_TEST_DAV_URL"), p->id);
    g_autoptr(SoupSession) session = soup_session_new(); g_autoptr(SoupMessage) message = soup_message_new("GET", uri);
    g_autofree gchar *pair = g_strdup_printf("%s:%s", g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD")), *encoded = g_base64_encode((const guchar *)pair, strlen(pair)), *auth = g_strconcat("Basic ", encoded, NULL);
#if EDS_CHECK_VERSION(3, 46, 0)
    soup_message_headers_replace(soup_message_get_request_headers(message), "Authorization", auth);
    g_autoptr(GBytes) body = soup_session_send_and_read(session, message, NULL, &error); g_assert_no_error(error); g_assert_cmpuint(soup_message_get_status(message), ==, 200);
    gsize size; const gchar *bytes = g_bytes_get_data(body, &size); g_autofree gchar *text = g_strndup(bytes, size);
#else
    soup_message_headers_replace(message->request_headers, "Authorization", auth); g_assert_cmpuint(soup_session_send_message(session, message), ==, 200);
    g_autofree gchar *text = g_strndup(message->response_body->data, message->response_body->length);
#endif
    g_assert_nonnull(strstr(text, "X-CALENDAR-KEEP:calendar-payload")); g_assert_nonnull(strstr(text, "BEGIN:VTIMEZONE"));
  }
}
static void first_part(Fixture *f);
static ICalComponent *planned_new(CwcPending *p);
static void exception_migration(Fixture *f, gconstpointer data) {
  gboolean all_day = GPOINTER_TO_INT(data); g_autoptr(GPtrArray) initial = query(f); g_autoptr(GError) error = NULL;
  g_autoptr(ICalComponent) exception = cwc_component_single_instance(day(initial, all_day ? 10 : 15)->component); i_cal_component_set_summary(exception, "Exception");
  g_assert_true(cwc_component_set_times(exception, all_day ? "2026-03-12" : "2026-03-16 14:00:00", all_day ? "2026-03-13" : "2026-03-16 15:00:00", "America/New_York", all_day, &error)); g_assert_no_error(error);
  g_assert_true(cwc_calendar_save(f->client, exception, FALSE, E_CAL_OBJ_MOD_THIS, NULL, &error)); g_assert_no_error(error);
  CwcPending *p = prepare_pending(f, 8);
  g_assert_true(cwc_component_set_times(p->draft, all_day ? "2026-03-09" : "2026-03-08 10:00:00", all_day ? "2026-03-10" : "2026-03-08 11:00:00", "America/New_York", all_day, &error)); g_assert_no_error(error);
  first_part(f); g_autoptr(ICalComponent) next = planned_new(p);
  g_assert_true(cwc_calendar_family_wait(f->client, p->id, next, NULL, &error)); g_assert_no_error(error); check_pending_snapshot(f);
  apply(f); check_pending_snapshot(f); g_autoptr(GPtrArray) events = query(f); g_assert_cmpuint(events->len, ==, 4);
  CwcEvent *moved = day(events, all_day ? 12 : 16); g_assert_cmpstr(i_cal_component_get_summary(moved->component), ==, "Exception"); g_assert_cmpstr(i_cal_component_get_uid(moved->component), ==, p->id);
  g_assert_cmpint(moved->all_day, ==, all_day);
  if (!all_day) { g_autoptr(ICalTime) time = i_cal_component_get_dtstart(moved->component); g_assert_cmpint(i_cal_time_get_hour(time), ==, 14); }
  g_autoptr(CwcFamily) old = cwc_calendar_family_read(f->client, i_cal_component_get_uid(f->master), NULL, &error); g_assert_no_error(error); g_assert_cmpuint(old->family->len, ==, 1);
}
static ICalComponent *planned_new(CwcPending *p) {
  g_autoptr(GError) error = NULL; g_autoptr(GKeyFile) key = g_key_file_new();
  g_assert_true(g_key_file_load_from_data(key, p->split_plan, -1, G_KEY_FILE_NONE, &error)); g_assert_no_error(error);
  g_autofree gchar *text = g_key_file_get_string(key, "Split", "new-desired", &error); g_assert_no_error(error);
  ICalComponent *comp = i_cal_component_new_from_string(text); g_assert_nonnull(comp); return comp;
}
static void first_part(Fixture *f) {
  g_autoptr(GError) error = NULL; g_assert_true(cwc_future_prepare(f->client, f->pending, NULL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(ICalComponent) next = planned_new(f->pending);
  g_assert_true(cwc_calendar_family_write(f->client, f->pending->id, next, NULL, NULL, &error)); g_assert_no_error(error);
}
static void partial_resume(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  CwcPending *p = prepare_pending(f, 8); first_part(f);
  g_autoptr(ICalComponent) next = planned_new(p); g_assert_true(cwc_calendar_family_wait(f->client, p->id, next, NULL, NULL)); check_pending_snapshot(f);
  g_autoptr(GError) error = NULL; g_autoptr(CwcPending) restored = cwc_outbox_read(NULL, p->id, &error); g_assert_no_error(error); g_assert_cmpstr(restored->split_plan, ==, p->split_plan);
  g_assert_true(cwc_pending_apply(f->client, restored, NULL, &error)); g_assert_no_error(error);
  check_pending_snapshot(f);
  g_autoptr(CwcFamily) before = cwc_calendar_family_read(f->client, p->id, NULL, &error); g_assert_no_error(error);
  g_assert_true(cwc_pending_apply(f->client, restored, NULL, &error)); g_assert_no_error(error);
  g_autoptr(CwcFamily) after = cwc_calendar_family_read(f->client, p->id, NULL, &error); g_assert_no_error(error); g_assert_cmpstr(before->revision, ==, after->revision);
  g_autoptr(GPtrArray) events = query(f); g_assert_cmpuint(events->len, ==, 4);
}
static void partial_conflict(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  CwcPending *p = prepare_pending(f, 8); first_part(f); g_autoptr(GError) error = NULL;
  g_autoptr(CwcFamily) original = cwc_calendar_family_read(f->client, i_cal_component_get_uid(f->master), NULL, &error); g_assert_no_error(error);
  i_cal_component_set_location(original->family->pdata[0], "External room");
  g_autoptr(ICalComponent) changed = cwc_calendar_family_calendar(f->client, original->calendar, original->family);
  g_assert_true(cwc_calendar_family_write(f->client, i_cal_component_get_uid(f->master), changed, original->revision, NULL, &error)); g_assert_no_error(error);
  g_assert_false(cwc_pending_apply(f->client, p, NULL, &error)); g_assert_error(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC); g_clear_error(&error);
  g_autoptr(CwcEditVersion) latest = cwc_calendar_edit_version(f->client, p->draft, p->scope, NULL, &error); g_assert_no_error(error); g_assert_nonnull(latest->component);
  ICalComponent *merged = cwc_component_merge_changes(p->base, p->draft, latest->component);
  g_clear_object(&p->draft); p->draft = merged; g_clear_object(&p->base); p->base = cwc_component_clone(latest->component); g_free(p->revision); p->revision = g_strdup(latest->revision);
  g_assert_true(cwc_outbox_store(NULL, p, &error)); g_assert_no_error(error); apply(f);
  g_autoptr(GPtrArray) events = query(f); g_assert_cmpuint(events->len, ==, 4); g_assert_cmpstr(i_cal_component_get_location(day(events, 8)->component), ==, "External room");
}
static void damaged_plan(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  CwcPending *p = prepare_pending(f, 8); g_free(p->split_plan); p->split_plan = g_strdup("[Split]\nversion=999\n");
  g_autoptr(GError) error = NULL; g_assert_true(cwc_outbox_store(NULL, p, &error)); g_assert_no_error(error);
  g_assert_false(cwc_pending_apply(f->client, p, NULL, &error)); g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA); g_clear_error(&error);
  g_assert_false(cwc_future_apply(f->client, p, NULL, NULL, NULL));
  g_autoptr(CwcFamily) next = cwc_calendar_family_read(f->client, p->id, NULL, &error); g_assert_no_error(error); g_assert_cmpuint(next->family->len, ==, 0);
  g_autoptr(GPtrArray) events = query(f); g_assert_cmpuint(events->len, ==, 4);
}
static void application_resume(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  const gchar *binary = g_getenv("CWC_TEST_APP_BIN"); if (!binary) { g_test_skip("Requires the application binary and a display"); return; }
  CwcPending *p = prepare_pending(f, 8); first_part(f); g_autoptr(GError) error = NULL;
  g_autoptr(GSubprocess) app = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, &error, binary, "--background", NULL); g_assert_no_error(error);
  gint64 until = g_get_monotonic_time() + 30*G_USEC_PER_SEC; gboolean completed = FALSE;
  while (g_get_monotonic_time() < until) {
    g_autoptr(GError) local = NULL; g_autoptr(CwcPending) stored = cwc_outbox_read(NULL, p->id, &local);
    if (!stored && g_error_matches(local, G_FILE_ERROR, G_FILE_ERROR_NOENT)) { completed = TRUE; break; }
    g_assert_no_error(local); pump(); g_usleep(10000);
  }
  g_autoptr(GSubprocess) quit = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, &error, binary, "--quit", NULL); g_assert_no_error(error);
  g_assert_true(g_subprocess_wait_check(quit, NULL, &error)); g_assert_no_error(error); g_assert_true(g_subprocess_wait_check(app, NULL, &error)); g_assert_no_error(error);
  g_assert_true(completed); g_assert_true(cwc_future_confirm(f->client, p, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) events = query(f); g_assert_cmpuint(events->len, ==, 4);
}
static void rdate_partition(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error = NULL; g_autoptr(CwcFamily) original = cwc_calendar_family_read(f->client, i_cal_component_get_uid(f->master), NULL, &error); g_assert_no_error(error);
  const gchar *dates[] = {"20260305T140000Z", "20260312T130000Z"};
  for (guint i = 0; i < G_N_ELEMENTS(dates); i++) {
    g_autofree gchar *text = g_strconcat("RDATE:", dates[i], NULL); g_autoptr(ICalProperty) property = i_cal_property_new_from_string(text); i_cal_component_add_property(original->family->pdata[0], property);
  }
  g_autoptr(ICalComponent) body = cwc_calendar_family_calendar(f->client, original->calendar, original->family);
  g_assert_true(cwc_calendar_family_write(f->client, i_cal_component_get_uid(f->master), body, original->revision, NULL, &error)); g_assert_no_error(error);
  g_assert_true(cwc_calendar_family_wait(f->client, i_cal_component_get_uid(f->master), body, NULL, &error)); g_assert_no_error(error);
  CwcPending *p = prepare_pending(f, 8); cwc_component_remove_properties(p->draft, I_CAL_RRULE_PROPERTY);
  ICalRecurrence *rule = i_cal_recurrence_new_from_string("FREQ=DAILY;COUNT=3"); g_autoptr(ICalProperty) property = i_cal_property_new_rrule(rule); g_object_unref(rule); i_cal_component_add_property(p->draft, property);
  apply(f); g_autoptr(GPtrArray) events = query(f); g_assert_cmpuint(events->len, ==, 6);
  g_assert_cmpstr(i_cal_component_get_uid(day(events, 5)->component), ==, i_cal_component_get_uid(f->master));
  g_assert_cmpstr(i_cal_component_get_uid(day(events, 12)->component), ==, p->id);
}
static void category_split(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  if (!g_getenv("CWC_TEST_DAV_URL")) { g_test_skip("Requires the CalDAV category transport"); return; }
  CwcPending *pending = prepare_pending(f, 8); first_part(f);
  g_autoptr(ICalComponent) next = planned_new(pending); g_autoptr(GError) error = NULL;
  g_assert_true(cwc_calendar_family_wait(f->client, pending->id, next, NULL, &error)); g_assert_no_error(error);
  g_autoptr(CwcPending) restored = cwc_outbox_read(NULL, pending->id, &error); g_assert_no_error(error); g_assert_nonnull(restored->split_plan);
  g_assert_true(cwc_pending_apply(f->client, restored, NULL, &error)); g_assert_no_error(error);
  g_assert_true(cwc_future_confirm(f->client, restored, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) events = query(f); g_assert_cmpuint(events->len, ==, 4);
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *event = events->pdata[i]; g_assert_cmpint(i_cal_component_count_properties(event->component, I_CAL_CATEGORIES_PROPERTY), ==, 1);
    g_autoptr(ICalProperty) category = i_cal_component_get_first_property(event->component, I_CAL_CATEGORIES_PROPERTY); g_assert_cmpstr(i_cal_property_get_categories(category), ==, "研究,讨论");
  }
  /* Confirmation checks current server content after a later edit. */
  g_autoptr(CwcFamily) current = cwc_calendar_family_read(f->client, pending->id, NULL, &error); g_assert_no_error(error);
  i_cal_component_set_summary(current->family->pdata[0], "External change");
  g_autoptr(ICalComponent) changed = cwc_calendar_family_calendar(f->client, current->calendar, current->family);
  g_assert_true(cwc_calendar_family_write(f->client, pending->id, changed, current->revision, NULL, &error)); g_assert_no_error(error);
  g_assert_false(cwc_calendar_family_wait(f->client, pending->id, next, NULL, &error)); g_assert_error(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC);
}
int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);
  if (g_getenv("CWC_TEST_DAV_URL")) g_test_add("/future/category-split-resume-and-confirm", Fixture, GINT_TO_POINTER(2), setup, category_split, teardown);
  g_test_add("/future/changed-recurrence", Fixture, NULL, setup, rule_change, teardown);
  g_test_add("/future/migrate-timed-exception", Fixture, NULL, setup, exception_migration, teardown);
  g_test_add("/future/migrate-all-day-across-dst", Fixture, GINT_TO_POINTER(1), setup, exception_migration, teardown);
  g_test_add("/future/resume-between-resources", Fixture, NULL, setup, partial_resume, teardown);
  g_test_add("/future/conflict-after-first-resource", Fixture, NULL, setup, partial_conflict, teardown);
  g_test_add("/future/damaged-plan-preserved", Fixture, NULL, setup, damaged_plan, teardown);
  g_test_add("/future/application-resumes-first-resource", Fixture, NULL, setup, application_resume, teardown);
  g_test_add("/future/rdate-partition-with-rule-change", Fixture, NULL, setup, rdate_partition, teardown);
  return g_test_run();
}
