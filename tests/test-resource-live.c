/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/edit.h"
#include <gio/gunixsocketaddress.h>
#include "backends/replay.h"
#include "backends/resource-cache.h"
#include "backends/source-settings.h"
#include "calendar/details.h"
static gchar *program;
static void control(const gchar *command) {
  g_autoptr(GError) error = NULL; g_autoptr(GSocketClient) client = g_socket_client_new(); g_socket_client_set_timeout(client, 15);
  g_autoptr(GSocketAddress) address = g_unix_socket_address_new(g_getenv("CWC_TEST_DAV_CONTROL"));
  g_autoptr(GSocketConnection) connection = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, &error); g_assert_no_error(error);
  g_autofree gchar *request = g_strconcat(command, "\n", NULL); gsize written;
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)), request, strlen(request), &written, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GDataInputStream) input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
  g_autofree gchar *response = g_data_input_stream_read_line(input, NULL, NULL, &error); g_assert_no_error(error); g_assert_cmpstr(response, ==, "OK");
}
static GPtrArray *query(ECalClient *client, gboolean saved, const gchar *title) {
  g_autoptr(GError) error = NULL; CwcQueryInfo info = {0};
  GPtrArray *events = cwc_calendar_query_pending_full(client, 1772323200, 1775001600, NULL, &info, NULL, &error); g_assert_no_error(error); g_assert_nonnull(events);
  g_assert_cmpuint(events->len, ==, 1); CwcEvent *event = events->pdata[0];
  g_assert_cmpstr(i_cal_component_get_summary(event->component), ==, title);
  g_autofree gchar *status = cwc_detail_value(event->component, I_CAL_STATUS_PROPERTY); g_assert_cmpstr(status, ==, "X-REVIEW");
  g_assert_cmpint(info.saved_copy, ==, saved); g_free(info.message); return events;
}
static GPtrArray *damaged(ECalClient *client) {
  g_autoptr(GError) error = NULL; GSList *list = NULL; g_assert_true(e_cal_client_get_object_list_sync(client, "#t", &list, NULL, &error)); g_assert_no_error(error);
  GPtrArray *objects = g_ptr_array_new_with_free_func(g_object_unref);
  for (GSList *it = list; it; it = it->next) { g_assert_cmpint(i_cal_component_count_errors(it->data), >, 0); e_cal_util_component_set_x_property(it->data, "X-EVOLUTION-CALDAV-ETAG", "not-the-saved-etag"); g_ptr_array_add(objects, it->data); }
  g_slist_free(list); g_assert_cmpuint(objects->len, ==, 1); return objects;
}
static void lifecycle(void) {
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = cwc_calendar_create_dav(registry, "Resource persistence", g_getenv("CWC_TEST_DAV_URL"), g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  g_autoptr(ICalComponent) event = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:resource-persistence\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nSUMMARY:Persisted 日程\r\nSTATUS;X-PARAM=preserve:X-REVIEW\r\nCATEGORIES;LANGUAGE=zh:研究\\nA\r\nX-KEEP:value\r\nEND:VEVENT\r\n");
  g_assert_true(cwc_calendar_save_revision(client, event, TRUE, E_CAL_OBJ_MOD_ALL, NULL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) online = query(client, FALSE, "Persisted 日程");
  g_autoptr(GPtrArray) second = query(client, TRUE, "Persisted 日程");
  control("stop");
  g_autoptr(GPtrArray) offline = query(client, TRUE, "Persisted 日程");
  g_autoptr(GPtrArray) stale = damaged(client); CwcQueryInfo info = {0};
  g_assert_true(cwc_calendar_recover_cached(client, stale, &info, NULL, &error)); g_assert_no_error(error); g_assert_true(info.saved_copy); g_assert_nonnull(info.message); g_free(info.message);
  gchar *argv[] = {program, "--read-source", (gchar *)e_source_get_uid(source), NULL}; gint exit_status;
  g_assert_true(g_spawn_sync(NULL, argv, NULL, 0, NULL, NULL, NULL, NULL, &exit_status, &error)); g_assert_no_error(error); g_assert_true(g_spawn_check_wait_status(exit_status, &error)); g_assert_no_error(error);
  /* Read recovery never turns a failed network write into a confirmed write. */
  CwcEvent *shown = offline->pdata[0]; i_cal_component_set_summary(shown->component, "Offline edit");
  g_assert_false(cwc_calendar_save_revision(client, shown->component, FALSE, E_CAL_OBJ_MOD_ALL, shown->revision, NULL, &error)); g_assert_nonnull(error); g_clear_error(&error);
  control("start");
  g_autoptr(CwcEditVersion) version = cwc_calendar_edit_version(client, event, E_CAL_OBJ_MOD_ALL, NULL, &error); g_assert_no_error(error);
  i_cal_component_set_summary(version->component, "Server changed");
  g_assert_true(cwc_calendar_save_revision(client, version->component, FALSE, E_CAL_OBJ_MOD_ALL, version->revision, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) fresh = query(client, FALSE, "Server changed"); g_autoptr(GPtrArray) saved_fresh = query(client, TRUE, "Server changed");
  g_clear_pointer(&stale, g_ptr_array_unref); stale = damaged(client);
  g_autoptr(CwcEditVersion) latest = cwc_calendar_edit_version(client, event, E_CAL_OBJ_MOD_ALL, NULL, &error); g_assert_no_error(error);
  g_assert_true(cwc_calendar_remove_revision(client, latest->component, E_CAL_OBJ_MOD_ALL, latest->revision, NULL, &error)); g_assert_no_error(error);
  info = (CwcQueryInfo){0}; g_assert_true(cwc_calendar_recover_cached(client, stale, &info, NULL, &error)); g_assert_no_error(error); g_assert_cmpuint(stale->len, ==, 0); g_free(info.message);
  g_autoptr(CwcSourceSettings) settings = cwc_source_settings_read(registry, source);
  g_autoptr(CwcResourceCache) cache = cwc_resource_cache_open(e_source_get_uid(source), settings->url, settings->user, "resource-persistence", NULL, &error); g_assert_no_error(error);
  g_autoptr(CwcSavedResource) removed = cwc_resource_cache_read(cache, NULL, &error); g_assert_no_error(error); g_assert_nonnull(removed); g_assert_true(removed->deleted);
  g_clear_pointer(&cache, cwc_resource_cache_close);
  gint64 until = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND; ESource *registered = NULL;
  while (!registered && g_get_monotonic_time() < until) {
    while (g_main_context_iteration(NULL, FALSE));
    registered = e_source_registry_ref_source(registry, e_source_get_uid(source));
    if (!registered) g_usleep(10000);
  }
  g_assert_nonnull(registered); g_assert_true(e_source_remove_sync(registered, NULL, &error)); g_assert_no_error(error); g_object_unref(registered);
}
static void categories_remote(void) {
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = cwc_calendar_create_dav(registry, "Category transport", g_getenv("CWC_TEST_DAV_URL"), g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  g_autoptr(ICalComponent) event = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:category-transport\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nSUMMARY:Category transport\r\nSTATUS:CONFIRMED\r\nCATEGORIES;LANGUAGE=zh;X-KEEP=category:研究\\,讨论\r\nEND:VEVENT\r\n");
  g_assert_true(cwc_calendar_save_revision(client, event, TRUE, E_CAL_OBJ_MOD_ALL, NULL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(CwcFamily) remote = cwc_calendar_family_read(client, "category-transport", NULL, &error); g_assert_no_error(error); g_assert_cmpuint(remote->family->len, ==, 1);
  ICalComponent *server = remote->family->pdata[0]; g_assert_cmpint(i_cal_component_count_properties(server, I_CAL_CATEGORIES_PROPERTY), ==, 1);
  g_autoptr(ICalProperty) property = i_cal_component_get_first_property(server, I_CAL_CATEGORIES_PROPERTY); g_assert_cmpstr(i_cal_property_get_categories(property), ==, "研究,讨论");
  CwcQueryInfo info = {0};
  g_autoptr(GPtrArray) events = cwc_calendar_query_pending_full(client, 1772323200, 1775001600, NULL, &info, NULL, &error); g_assert_no_error(error); g_assert_cmpuint(events->len, ==, 1); g_free(info.message);
  CwcEvent *shown = events->pdata[0]; g_assert_cmpint(i_cal_component_count_properties(shown->component, I_CAL_CATEGORIES_PROPERTY), ==, 1);
  g_clear_object(&property); property = i_cal_component_get_first_property(shown->component, I_CAL_CATEGORIES_PROPERTY); g_assert_cmpstr(i_cal_property_get_categories(property), ==, "研究,讨论");
  i_cal_component_set_summary(shown->component, "Edited with literal comma");
  g_assert_true(cwc_calendar_save_revision(client, shown->component, FALSE, E_CAL_OBJ_MOD_ALL, shown->revision, NULL, &error)); g_assert_no_error(error);
  g_clear_pointer(&remote, cwc_family_free); remote = cwc_calendar_family_read(client, "category-transport", NULL, &error); g_assert_no_error(error);
  server = remote->family->pdata[0]; g_assert_cmpstr(i_cal_component_get_summary(server), ==, "Edited with literal comma");
  g_assert_cmpint(i_cal_component_count_properties(server, I_CAL_CATEGORIES_PROPERTY), ==, 1); g_clear_object(&property); property = i_cal_component_get_first_property(server, I_CAL_CATEGORIES_PROPERTY);
  g_assert_cmpstr(i_cal_property_get_categories(property), ==, "研究,讨论");
  g_autoptr(ICalParameter) language = i_cal_property_get_first_parameter(property, I_CAL_LANGUAGE_PARAMETER); g_assert_cmpstr(i_cal_parameter_get_language(language), ==, "zh");
  /* A normal STATUS exercises category recovery independently of enum repair. */
  info = (CwcQueryInfo){0}; g_clear_pointer(&events, g_ptr_array_unref);
  events = cwc_calendar_query_pending_full(client, 1772323200, 1775001600, NULL, &info, NULL, &error); g_assert_no_error(error); g_free(info.message);
  g_assert_cmpuint(events->len, ==, 1); shown = events->pdata[0]; g_assert_cmpstr(i_cal_component_get_summary(shown->component), ==, "Edited with literal comma");
  control("stop"); info = (CwcQueryInfo){0}; g_clear_pointer(&events, g_ptr_array_unref);
  events = cwc_calendar_query_pending_full(client, 1772323200, 1775001600, NULL, &info, NULL, &error);
  g_assert_no_error(error); g_assert_true(info.saved_copy); g_assert_cmpuint(events->len, ==, 1); g_free(info.message);
  shown = events->pdata[0]; g_assert_cmpstr(i_cal_component_get_summary(shown->component), ==, "Edited with literal comma");
  g_assert_cmpint(i_cal_component_count_properties(shown->component, I_CAL_CATEGORIES_PROPERTY), ==, 1);
  control("start"); g_assert_true(cwc_calendar_remove_revision(client, server, E_CAL_OBJ_MOD_ALL, remote->revision, NULL, &error)); g_assert_no_error(error);
}
static GPtrArray *series_query(ECalClient *client, const gchar *uid) {
  g_autoptr(GError) error = NULL;
  g_autoptr(GPtrArray) all = cwc_calendar_query(client, 1772323200, 1775001600, NULL, &error); g_assert_no_error(error);
  GPtrArray *result = g_ptr_array_new_with_free_func((GDestroyNotify)cwc_event_free);
  for (guint i = 0; i < all->len; i++) { CwcEvent *event = all->pdata[i]; if (!g_strcmp0(i_cal_component_get_uid(event->component), uid)) g_ptr_array_add(result, cwc_event_copy(event)); }
  return result;
}
static CwcEvent *on_day(GPtrArray *events, gint day) {
  for (guint i = 0; i < events->len; i++) { CwcEvent *event = events->pdata[i]; g_autoptr(ICalTime) start = i_cal_component_get_dtstart(event->component); if (i_cal_time_get_day(start) == day) return event; }
  g_error("Missing series day %d", day); return NULL;
}
static void check_categories(ICalComponent *component) {
  g_assert_cmpint(i_cal_component_count_properties(component, I_CAL_CATEGORIES_PROPERTY), ==, 1);
  g_autoptr(ICalProperty) property = i_cal_component_get_first_property(component, I_CAL_CATEGORIES_PROPERTY);
  g_assert_cmpstr(i_cal_property_get_categories(property), ==, "研究,讨论");
  g_autoptr(ICalParameter) language = i_cal_property_get_first_parameter(property, I_CAL_LANGUAGE_PARAMETER); g_assert_nonnull(language); g_assert_cmpstr(i_cal_parameter_get_language(language), ==, "zh");
}
static void category_scopes(void) {
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = cwc_calendar_create_dav(registry, "Category scopes", g_getenv("CWC_TEST_DAV_URL"), g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  const gchar *uid = "category-scopes";
  g_autoptr(ICalComponent) root = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:category-scopes\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nSUMMARY:Series\r\nRRULE:FREQ=DAILY;COUNT=5\r\nCATEGORIES;LANGUAGE=zh:研究\\,讨论\r\nEND:VEVENT\r\n");
  g_assert_true(cwc_calendar_save_revision(client, root, TRUE, E_CAL_OBJ_MOD_ALL, NULL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) events = series_query(client, uid); g_assert_cmpuint(events->len, ==, 5);
  g_autoptr(CwcEditVersion) edit = cwc_calendar_edit_version(client, on_day(events, 2)->component, E_CAL_OBJ_MOD_THIS, NULL, &error); g_assert_no_error(error);
  i_cal_component_set_summary(edit->component, "Changed occurrence");
  g_assert_true(cwc_calendar_save_revision(client, edit->component, FALSE, E_CAL_OBJ_MOD_THIS, edit->revision, NULL, &error)); g_assert_no_error(error);
  g_autoptr(CwcFamily) family = cwc_calendar_family_read(client, uid, NULL, &error); g_assert_no_error(error); g_assert_cmpuint(family->family->len, ==, 2);
  for (guint i = 0; i < family->family->len; i++) check_categories(family->family->pdata[i]);
  g_clear_pointer(&events, g_ptr_array_unref); events = series_query(client, uid); g_assert_cmpuint(events->len, ==, 5);
  g_assert_cmpstr(i_cal_component_get_summary(on_day(events, 1)->component), ==, "Series"); g_assert_cmpstr(i_cal_component_get_summary(on_day(events, 2)->component), ==, "Changed occurrence");
  g_clear_pointer(&edit, cwc_edit_version_free); edit = cwc_calendar_edit_version(client, on_day(events, 3)->component, E_CAL_OBJ_MOD_THIS, NULL, &error); g_assert_no_error(error);
  g_assert_true(cwc_calendar_remove_revision(client, edit->component, E_CAL_OBJ_MOD_THIS, edit->revision, NULL, &error)); g_assert_no_error(error);
  g_clear_pointer(&events, g_ptr_array_unref); events = series_query(client, uid); g_assert_cmpuint(events->len, ==, 4);
  g_clear_pointer(&edit, cwc_edit_version_free); edit = cwc_calendar_edit_version(client, on_day(events, 2)->component, E_CAL_OBJ_MOD_THIS, NULL, &error); g_assert_no_error(error);
  g_assert_true(cwc_calendar_remove_revision(client, edit->component, E_CAL_OBJ_MOD_THIS, edit->revision, NULL, &error)); g_assert_no_error(error);
  g_clear_pointer(&events, g_ptr_array_unref); events = series_query(client, uid); g_assert_cmpuint(events->len, ==, 3);
  g_clear_pointer(&edit, cwc_edit_version_free); edit = cwc_calendar_edit_version(client, on_day(events, 4)->component, E_CAL_OBJ_MOD_THIS_AND_FUTURE, NULL, &error); g_assert_no_error(error);
  g_assert_true(cwc_calendar_remove_revision(client, edit->component, E_CAL_OBJ_MOD_THIS_AND_FUTURE, edit->revision, NULL, &error)); g_assert_no_error(error);
  g_clear_pointer(&events, g_ptr_array_unref); events = series_query(client, uid); g_assert_cmpuint(events->len, ==, 1); check_categories(on_day(events, 1)->component);
  g_clear_pointer(&family, cwc_family_free); family = cwc_calendar_family_read(client, uid, NULL, &error); g_assert_no_error(error); g_assert_cmpuint(family->family->len, ==, 1); check_categories(family->family->pdata[0]);
  g_assert_true(cwc_calendar_remove_revision(client, family->family->pdata[0], E_CAL_OBJ_MOD_ALL, family->revision, NULL, &error)); g_assert_no_error(error);
  /* Removing THIS from a singleton has an empty desired UID family. */
  i_cal_component_set_uid(root, "category-singleton"); cwc_component_remove_properties(root, I_CAL_RRULE_PROPERTY);
  g_autoptr(ICalTime) fixed_stamp = i_cal_time_new_from_string("20260301T000000Z"); i_cal_component_set_dtstamp(root, fixed_stamp);
  g_assert_true(cwc_calendar_save_revision(client, root, TRUE, E_CAL_OBJ_MOD_ALL, NULL, NULL, &error)); g_assert_no_error(error);
  g_clear_pointer(&edit, cwc_edit_version_free); edit = cwc_calendar_edit_version(client, root, E_CAL_OBJ_MOD_THIS, NULL, &error); g_assert_no_error(error);
  g_autoptr(CwcFamily) singleton = cwc_calendar_family_read(client, "category-singleton", NULL, &error); g_assert_no_error(error);
  gboolean removed = cwc_calendar_remove_revision(client, edit->component, E_CAL_OBJ_MOD_THIS, edit->revision, NULL, &error); g_assert_no_error(error); g_assert_true(removed);
  control("stop");
  g_clear_pointer(&events, g_ptr_array_unref); events = series_query(client, "category-singleton"); g_assert_cmpuint(events->len, ==, 0);
  control("start");
  /* A deleted UID can be recreated, even when its ETag is reused. */
  g_assert_true(cwc_calendar_save_revision(client, root, TRUE, E_CAL_OBJ_MOD_ALL, NULL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(CwcFamily) recreated = cwc_calendar_family_read(client, "category-singleton", NULL, &error); g_assert_no_error(error);
  g_assert_cmpstr(singleton->revision, ==, recreated->revision);
  g_clear_pointer(&events, g_ptr_array_unref); events = series_query(client, "category-singleton"); g_assert_cmpuint(events->len, ==, 1); check_categories(((CwcEvent *)events->pdata[0])->component);
  g_assert_true(cwc_calendar_remove_revision(client, recreated->family->pdata[0], E_CAL_OBJ_MOD_ALL, recreated->revision, NULL, &error)); g_assert_no_error(error);
  /* Deletion snapshots also protect events without any categories. */
  i_cal_component_set_uid(root, "plain-singleton"); cwc_component_remove_properties(root, I_CAL_CATEGORIES_PROPERTY);
  g_assert_true(cwc_calendar_save_revision(client, root, TRUE, E_CAL_OBJ_MOD_ALL, NULL, NULL, &error)); g_assert_no_error(error);
  g_clear_pointer(&edit, cwc_edit_version_free); edit = cwc_calendar_edit_version(client, root, E_CAL_OBJ_MOD_ALL, NULL, &error); g_assert_no_error(error);
  g_assert_true(cwc_calendar_remove_revision(client, edit->component, E_CAL_OBJ_MOD_ALL, edit->revision, NULL, &error)); g_assert_no_error(error);
  control("stop"); g_clear_pointer(&events, g_ptr_array_unref); events = series_query(client, "plain-singleton"); g_assert_cmpuint(events->len, ==, 0); control("start");
  /* Resume after the server DELETE completed before local confirmation. */
  i_cal_component_set_uid(root, "replay-singleton");
  g_assert_true(cwc_calendar_save_revision(client, root, TRUE, E_CAL_OBJ_MOD_ALL, NULL, NULL, &error)); g_assert_no_error(error);
  g_clear_pointer(&edit, cwc_edit_version_free); edit = cwc_calendar_edit_version(client, root, E_CAL_OBJ_MOD_ALL, NULL, &error); g_assert_no_error(error);
  g_autoptr(CwcPending) pending = g_new0(CwcPending, 1); pending->calendar_uid = g_strdup(e_source_get_uid(source)); pending->scope = E_CAL_OBJ_MOD_ALL; pending->remove = TRUE;
  pending->base = cwc_component_clone(edit->component); pending->draft = cwc_component_clone(edit->component); pending->revision = g_strdup(edit->revision);
  g_assert_true(cwc_outbox_store(NULL, pending, &error)); g_assert_no_error(error);
  g_assert_true(cwc_calendar_family_write(client, "replay-singleton", NULL, pending->revision, NULL, &error)); g_assert_no_error(error);
  g_assert_true(cwc_pending_apply(client, pending, NULL, &error)); g_assert_no_error(error);
  g_assert_true(cwc_pending_confirm(client, pending, NULL, &error)); g_assert_no_error(error);
  g_autoptr(CwcSourceSettings) settings = cwc_source_settings_read(registry, source);
  g_assert_true(cwc_resource_cache_deleted_hint(e_source_get_uid(source), settings->url, settings->user, "replay-singleton"));
  control("stop"); g_clear_pointer(&events, g_ptr_array_unref); events = series_query(client, "replay-singleton"); g_assert_cmpuint(events->len, ==, 0); control("start");
  g_autoptr(CwcPending) stored = cwc_outbox_read(NULL, pending->id, &error); g_assert_no_error(error);
  g_assert_true(cwc_outbox_remove(NULL, stored->id, stored->generation, &error)); g_assert_no_error(error);
}
int main(int argc, char **argv) {
  if (argc == 3 && !strcmp(argv[1], "--read-source")) {
    g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
    g_autoptr(ESource) source = e_source_registry_ref_source(registry, argv[2]); g_assert_nonnull(source);
    g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
    g_autoptr(GPtrArray) events = query(client, TRUE, "Persisted 日程"); return 0;
  }
  program = argv[0]; g_test_init(&argc, &argv, NULL); g_test_add_func("/resource-cache/radicale-offline-restart", lifecycle); g_test_add_func("/resource-cache/category-caldav-transport", categories_remote); g_test_add_func("/resource-cache/category-recurrence-scopes", category_scopes); return g_test_run();
}
