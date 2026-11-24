/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "backends/eds.h"
#include "backends/source-settings.h"
#include "backends/dav-collections.h"
#include <libxml/xpathInternals.h>
static void collection_property(const gchar *url, const gchar *property, const gchar *expected, guint status) {
  g_autoptr(SoupSession) session = soup_session_new();
  g_autoptr(SoupMessage) message = soup_message_new("PROPFIND", url);
  g_autofree gchar *pair = g_strdup_printf("%s:%s", g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"));
  g_autofree gchar *encoded = g_base64_encode((const guchar *)pair, strlen(pair));
  g_autofree gchar *authorization = g_strconcat("Basic ", encoded, NULL);
  const gchar *xml = "<D:propfind xmlns:D=\"DAV:\"><D:allprop/></D:propfind>";
#if EDS_CHECK_VERSION(3, 46, 0)
  SoupMessageHeaders *headers = soup_message_get_request_headers(message);
  soup_message_headers_append(headers, "Authorization", authorization); soup_message_headers_append(headers, "Depth", "0");
  g_autoptr(GBytes) request = g_bytes_new_static(xml, strlen(xml)); soup_message_set_request_body_from_bytes(message, "application/xml", request);
  g_autoptr(GError) error = NULL; g_autoptr(GBytes) bytes = soup_session_send_and_read(session, message, NULL, &error); g_assert_no_error(error);
  g_assert_cmpuint(soup_message_get_status(message), ==, status);
  gsize size; const gchar *body = g_bytes_get_data(bytes, &size);
#else
  soup_message_headers_append(message->request_headers, "Authorization", authorization); soup_message_headers_append(message->request_headers, "Depth", "0");
  soup_message_set_request(message, "application/xml", SOUP_MEMORY_COPY, xml, strlen(xml));
  g_assert_cmpuint(soup_session_send_message(session, message), ==, status);
  const gchar *body = message->response_body->data; gsize size = message->response_body->length;
#endif
  if (!property) return;
  xmlDoc *doc = xmlReadMemory(body, size, "response.xml", NULL, XML_PARSE_NONET); g_assert_nonnull(doc);
  xmlXPathContext *context = xmlXPathNewContext(doc);
  xmlXPathRegisterNs(context, BAD_CAST "D", BAD_CAST "DAV:");
  xmlXPathRegisterNs(context, BAD_CAST "C", BAD_CAST E_WEBDAV_NS_CALDAV);
  xmlXPathRegisterNs(context, BAD_CAST "I", BAD_CAST E_WEBDAV_NS_ICAL);
  g_autofree gchar *xpath = g_strdup_printf("//D:propstat/D:prop/%s", property);
  xmlXPathObject *value = xmlXPathEvalExpression(BAD_CAST xpath, context); g_assert_nonnull(value); g_assert_nonnull(value->nodesetval);
  g_assert_cmpint(value->nodesetval->nodeNr, ==, 1);
  xmlChar *text = xmlNodeGetContent(value->nodesetval->nodeTab[0]); g_assert_cmpstr((const gchar *)text, ==, expected);
  xmlFree(text); xmlXPathFreeObject(value); xmlXPathFreeContext(context); xmlFreeDoc(doc);
}
static void collections(void) {
  const gchar *url = g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(GError) error = NULL;
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) account = cwc_account_create(registry, "Collection management", url,
    g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error); g_assert_no_error(error);
  g_autoptr(CwcDavCatalog) catalog = cwc_dav_catalog_load(registry, account, NULL, &error); g_assert_no_error(error); g_assert_nonnull(catalog);
  g_assert_cmpuint(catalog->homes->len, ==, 1); g_assert_cmpuint(catalog->calendars->len, ==, 1);
  g_autofree gchar *home = g_strdup(catalog->homes->pdata[0]);
  g_autofree gchar *created = cwc_dav_collection_create(registry, account, home, "团队 <日历>", "说明 & details\n第二行", "#a13d52ff",
    E_WEBDAV_RESOURCE_SUPPORTS_EVENTS, NULL, &error); g_assert_no_error(error); g_assert_nonnull(created);
  collection_property(created, "D:displayname", "团队 <日历>", 207);
  collection_property(created, "C:calendar-description", "说明 & details\n第二行", 207);
  collection_property(created, "I:calendar-color", "#a13d52ff", 207);
  g_assert_true(cwc_dav_collection_update(registry, account, created, "Changed 日历", "Updated description", "#12ab34ff", NULL, &error)); g_assert_no_error(error);
  collection_property(created, "D:displayname", "Changed 日历", 207);
  collection_property(created, "C:calendar-description", "Updated description", 207);
  collection_property(created, "I:calendar-color", "#12ab34ff", 207);
  g_assert_true(cwc_dav_sources_refresh(registry, account, NULL, &error)); g_assert_no_error(error);
  gboolean subscribed = FALSE;
  for (guint attempt = 0; attempt < 100 && !subscribed; attempt++) {
    GList *sources = e_source_registry_list_sources(registry, E_SOURCE_EXTENSION_CALENDAR);
    for (GList *it = sources; it; it = it->next) if (!g_strcmp0(e_source_get_parent(it->data), e_source_get_uid(account))) {
      g_autoptr(CwcSourceSettings) settings = cwc_source_settings_read(registry, it->data);
      if (!g_strcmp0(settings->url, created)) subscribed = TRUE;
    }
    g_list_free_full(sources, g_object_unref); if (!subscribed) g_usleep(100000);
  }
  g_assert_true(subscribed);
  g_clear_pointer(&catalog, cwc_dav_catalog_free); catalog = cwc_dav_catalog_load(registry, account, NULL, &error);
  g_assert_no_error(error); g_assert_cmpuint(catalog->calendars->len, ==, 2);
  g_autoptr(ESource) readonly = cwc_calendar_create_dav(registry, "Read-only", url, "readonly", "calendar-test-password", NULL, &error); g_assert_no_error(error);
  g_autoptr(CwcDavCatalog) readonly_catalog = cwc_dav_catalog_load(registry, readonly, NULL, &error); g_assert_no_error(error);
  const CwcDavAccess *home_access = cwc_dav_catalog_access(readonly_catalog, home), *access = cwc_dav_catalog_access(readonly_catalog, created);
  g_assert_nonnull(home_access); g_assert_true(home_access->known); g_assert_false(home_access->bind);
  g_assert_nonnull(access); g_assert_true(access->known); g_assert_false(access->write_properties);
  g_assert_true(access->delete_known); g_assert_false(access->remove);
  g_assert_false(cwc_dav_collection_update(registry, readonly, created, "Forbidden", "Forbidden", "#000000ff", NULL, &error)); g_assert_nonnull(error); g_clear_error(&error);
  g_assert_false(cwc_dav_collection_delete(registry, readonly, created, NULL, &error)); g_assert_nonnull(error); g_clear_error(&error);
  g_autofree gchar *denied = cwc_dav_collection_create(registry, readonly, home, "Forbidden", "", "#000000ff", E_WEBDAV_RESOURCE_SUPPORTS_EVENTS, NULL, &error);
  g_assert_null(denied); g_assert_nonnull(error); g_clear_error(&error);
  collection_property(created, "D:displayname", "Changed 日历", 207);
  g_assert_false(cwc_dav_collection_delete(registry, account, home, NULL, &error)); g_assert_nonnull(error); g_clear_error(&error);
  collection_property(home, NULL, NULL, 207);
  g_autoptr(ESource) direct = cwc_calendar_create_dav(registry, "Direct collection", created,
    g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error); g_assert_no_error(error);
  g_assert_true(cwc_dav_collection_delete(registry, account, created, NULL, &error)); g_assert_no_error(error);
  collection_property(created, NULL, NULL, 404);
  g_autoptr(CwcDavCatalog) after_delete = cwc_dav_catalog_load(registry, direct, NULL, &error);
  g_assert_no_error(error); g_assert_nonnull(after_delete); g_assert_cmpuint(after_delete->calendars->len, ==, 1);
  const guint32 components[] = {E_WEBDAV_RESOURCE_SUPPORTS_TASKS, E_WEBDAV_RESOURCE_SUPPORTS_MEMOS};
  const gchar *names[] = {"VTODO", "VJOURNAL"};
  for (guint i = 0; i < G_N_ELEMENTS(components); i++) {
    g_autofree gchar *other = cwc_dav_collection_create(registry, account, home, names[i], "", "#123456ff", components[i], NULL, &error);
    g_assert_no_error(error); g_assert_nonnull(other);
    collection_property(other, "C:supported-calendar-component-set/C:comp/@name", names[i], 207);
    g_assert_true(cwc_dav_collection_delete(registry, account, other, NULL, &error)); g_assert_no_error(error);
  }
}
#include "calendar/recurrence.h"
static void remote_contains(const gchar *url, const gchar *text, gboolean expected) {
  if (!url) return;
  g_autoptr(SoupSession) session = soup_session_new();
  g_autoptr(SoupMessage) message = soup_message_new("REPORT", url);
  const gchar *query="<C:calendar-query xmlns:C=\"urn:ietf:params:xml:ns:caldav\" xmlns:D=\"DAV:\"><D:prop><C:calendar-data/></D:prop><C:filter><C:comp-filter name=\"VCALENDAR\"><C:comp-filter name=\"VEVENT\"/></C:comp-filter></C:filter></C:calendar-query>";
  g_autofree gchar *pair = g_strdup_printf("%s:%s", g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"));
  g_autofree gchar *encoded = g_base64_encode((const guchar *)pair, strlen(pair));
  g_autofree gchar *authorization = g_strconcat("Basic ", encoded, NULL);
#if EDS_CHECK_VERSION(3, 46, 0)
  soup_message_headers_append(soup_message_get_request_headers(message), "Authorization", authorization);
  soup_message_headers_append(soup_message_get_request_headers(message), "Depth", "1");
  g_autoptr(GBytes) request=g_bytes_new_static(query,strlen(query));soup_message_set_request_body_from_bytes(message,"application/xml",request);
  g_autoptr(GError) error = NULL;
  g_autoptr(GBytes) bytes = soup_session_send_and_read(session, message, NULL, &error);
  g_assert_no_error(error); g_assert_cmpuint(soup_message_get_status(message), ==, 207);
  gsize size;
  const gchar *data = g_bytes_get_data(bytes, &size);
  g_autofree gchar *body = g_strndup(data, size);
#else
  soup_message_headers_append(message->request_headers, "Authorization", authorization);
  soup_message_headers_append(message->request_headers, "Depth", "1");
  soup_message_set_request(message,"application/xml",SOUP_MEMORY_COPY,query,strlen(query));
  g_assert_cmpuint(soup_session_send_message(session, message), ==, 207);
  g_autofree gchar *body = g_strndup(message->response_body->data, message->response_body->length);
#endif
  g_assert_cmpint(strstr(body, text) != NULL, ==, expected);
}
static void crud(void) {
  g_autoptr(GError) error = NULL;
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error);
  g_assert_no_error(error);
  const gchar *url = g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source = url ? cwc_calendar_create_dav(registry, "CWC DAV test", url, g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error)
    : cwc_calendar_create_local(registry, "CWC isolated test", NULL, &error);
  g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error);
  g_assert_no_error(error); g_assert_nonnull(client);
  if (url) { g_assert_true(e_client_refresh_sync(E_CLIENT(client), NULL, &error)); g_assert_no_error(error); }
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 11, 19, 9, 0, 0), end = g_date_time_add_hours(start, 1);
  g_autoptr(ICalComponent) comp = cwc_event_build("CRUD 测试", start, end, FALSE, &error);
  g_assert_true(cwc_calendar_save(client, comp, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error));
  g_assert_no_error(error);
  gint64 from = g_date_time_to_unix(start) - 3600, to = g_date_time_to_unix(end) + 3600;
  remote_contains(url, i_cal_component_get_uid(comp), TRUE);
  g_autoptr(GPtrArray) events = cwc_calendar_query(client, from, to, NULL, &error);
  g_assert_no_error(error); g_assert_cmpuint(events->len, ==, 1);
  /* Editors work from the canonical resource including its server revision. */
  g_clear_object(&comp);
  comp = i_cal_component_clone(((CwcEvent *)events->pdata[0])->component);
  i_cal_component_set_summary(comp, "Edited");
  g_assert_true(cwc_calendar_save(client, comp, FALSE, E_CAL_OBJ_MOD_ALL, NULL, &error));
  g_assert_no_error(error);
  remote_contains(url, "SUMMARY:Edited", TRUE);
  if (url) {
    g_autoptr(ICalComponent) stale = i_cal_component_clone(comp);
    i_cal_component_set_summary(stale, "Stale overwrite");
    gboolean ok = cwc_calendar_save(client, stale, FALSE, E_CAL_OBJ_MOD_ALL, NULL, &error);
    g_assert_false(ok); g_assert_nonnull(error); g_clear_error(&error);
    remote_contains(url, "SUMMARY:Edited", TRUE);
    remote_contains(url, "SUMMARY:Stale overwrite", FALSE);
  }
  g_clear_pointer(&events, g_ptr_array_unref);
  events = cwc_calendar_query(client, from, to, NULL, &error);
  g_assert_no_error(error);
  g_assert_cmpstr(i_cal_component_get_summary(((CwcEvent *)events->pdata[0])->component), ==, "Edited");
  g_clear_object(&comp);
  comp = i_cal_component_clone(((CwcEvent *)events->pdata[0])->component);
  g_assert_true(cwc_calendar_remove(client, comp, E_CAL_OBJ_MOD_ALL, NULL, &error));
  g_assert_no_error(error);
  remote_contains(url, i_cal_component_get_uid(comp), FALSE);
  g_clear_pointer(&events, g_ptr_array_unref);
  events = cwc_calendar_query(client, from, to, NULL, &error);
  g_assert_no_error(error); g_assert_cmpuint(events->len, ==, 0);
}
static void discovery(void) {
  const gchar *url = g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(GError) error = NULL;
  const gchar *user = g_getenv("CWC_TEST_DAV_USER"), *password = g_getenv("CWC_TEST_DAV_PASSWORD");
  g_autoptr(GPtrArray) found = cwc_account_discover(url, user, password, NULL, &error);
  g_assert_no_error(error); g_assert_cmpuint(found->len, ==, 1);
  EWebDAVDiscoveredSource *discovered = found->pdata[0];
  g_assert_cmpstr(discovered->href, ==, url);
  g_assert_true(discovered->supports & E_WEBDAV_DISCOVER_SUPPORTS_EVENTS);
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) account = cwc_account_create(registry, "Test account", url, user, password, NULL, &error);
  g_assert_no_error(error); g_assert_nonnull(account);
  g_autoptr(CwcSourceSettings) settings = cwc_source_settings_read(registry, account);
  g_assert_true(settings->connection_editable);
  g_free(settings->name); settings->name = g_strdup("Renamed account");
  settings->refresh_enabled = TRUE; settings->refresh_minutes = 17; settings->timeout = 45;
  settings->password = g_strdup(password);
  g_assert_true(cwc_source_settings_save(registry, account, settings, NULL, &error)); g_assert_no_error(error);
  g_autofree gchar *stored = NULL;
  g_assert_true(e_source_lookup_password_sync(account, NULL, &stored, &error)); g_assert_no_error(error); g_assert_cmpstr(stored, ==, password);
  g_clear_pointer(&settings->password, g_free);
  g_assert_true(cwc_source_settings_save(registry, account, settings, NULL, &error)); g_assert_no_error(error);
  g_autofree gchar *retained = NULL;
  g_assert_true(e_source_lookup_password_sync(account, NULL, &retained, &error)); g_assert_no_error(error); g_assert_cmpstr(retained, ==, password);
  g_free(settings->url); settings->url = g_strdup("file:///tmp/calendar");
  g_assert_false(cwc_source_settings_save(registry, account, settings, NULL, &error)); g_assert_nonnull(error); g_clear_error(&error);
  g_autoptr(ESourceRegistry) reread_registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) reread = e_source_registry_ref_source(reread_registry, e_source_get_uid(account)); g_assert_nonnull(reread);
  g_autoptr(CwcSourceSettings) actual = cwc_source_settings_read(reread_registry, reread);
  g_assert_cmpstr(actual->name, ==, "Renamed account"); g_assert_cmpstr(actual->url, ==, url);
  g_assert_cmpuint(actual->refresh_minutes, ==, 17); g_assert_cmpuint(actual->timeout, ==, 45);
  gboolean child_found = FALSE;
  for (guint attempt = 0; attempt < 100 && !child_found; attempt++) {
    GList *sources = e_source_registry_list_sources(registry, E_SOURCE_EXTENSION_CALENDAR);
    for (GList *it = sources; it; it = it->next)
      if (!g_strcmp0(e_source_get_parent(it->data), e_source_get_uid(account))) child_found = TRUE;
    g_list_free_full(sources, g_object_unref);
    if (!child_found) g_usleep(100000);
  }
  g_assert_true(child_found);
}
static ECalClient *recurrence_client(GError **error) {
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, error);
  if (!registry) return NULL;
  const gchar *url = g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source = url ? cwc_calendar_create_dav(registry, "Recurrence test", url,
    g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, error)
    : cwc_calendar_create_local(registry, "Recurrence test", NULL, error);
  if (!source) return NULL;
  ECalClient *client = cwc_calendar_connect(source, NULL, error);
  if (client) {
    ICalTimezone *zone = i_cal_timezone_get_builtin_timezone("America/New_York");
    e_cal_client_set_default_timezone(client, zone);
    if (!e_cal_client_add_timezone_sync(client, zone, NULL, error) ||
        (url && !e_client_refresh_sync(E_CLIENT(client), NULL, error))) g_clear_object(&client);
  }
  return client;
}
static GPtrArray *recurrence_query(ECalClient *client) {
  g_autoptr(GError) error = NULL;
  g_autoptr(GDateTime) from = g_date_time_new_utc(2026, 3, 1, 0, 0, 0), to = g_date_time_new_utc(2026, 4, 1, 0, 0, 0);
  GPtrArray *events = cwc_calendar_query(client, g_date_time_to_unix(from), g_date_time_to_unix(to), NULL, &error);
  g_assert_no_error(error); g_assert_nonnull(events); return events;
}
static GTimeZone *new_york(void) {
#if GLIB_CHECK_VERSION(2, 68, 0)
  return g_time_zone_new_identifier("America/New_York");
#else
  return g_time_zone_new("America/New_York");
#endif
}
static CwcEvent *on_day(GPtrArray *events, gint day) {
  g_autoptr(GTimeZone) zone = new_york();
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *ev = events->pdata[i];
    g_autoptr(GDateTime) utc = g_date_time_new_from_unix_utc(ev->start), local = g_date_time_to_timezone(utc, zone);
    if (g_date_time_get_day_of_month(local) == day) return ev;
  }
  g_error("Missing recurring occurrence on March %d", day); return NULL;
}
static void clear_collection(ECalClient *client) {
  g_autoptr(GError) error = NULL;
  GSList *objects = NULL;
  g_assert_true(e_cal_client_get_object_list_sync(client, "#t", &objects, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (GSList *it = objects; it; it = it->next) {
    const gchar *uid = i_cal_component_get_uid(it->data);
    if (g_hash_table_contains(seen, uid)) continue;
    g_hash_table_add(seen, g_strdup(uid));
    g_assert_true(cwc_calendar_remove(client, it->data, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  }
  g_slist_free_full(objects, g_object_unref);
}
static void recurrence(gconstpointer data) {
  ECalObjModType scope = GPOINTER_TO_INT(data);
  g_autoptr(GError) error = NULL;
  g_autoptr(ECalClient) client = recurrence_client(&error); g_assert_no_error(error);
  g_autofree gchar *uid = g_uuid_string_random();
  g_autofree gchar *ics = g_strdup_printf("BEGIN:VEVENT\r\nUID:%s\r\nDTSTART;TZID=America/New_York:20260301T090000\r\nDTEND;TZID=America/New_York:20260301T100000\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\nSUMMARY:Series base\r\nX-UNTOUCHED:payload\r\nEND:VEVENT\r\n", uid);
  g_autoptr(ICalComponent) comp = i_cal_component_new_from_string(ics);
  g_assert_true(cwc_calendar_save(client, comp, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) events = recurrence_query(client); g_assert_cmpuint(events->len, ==, 4);
  g_assert_cmpint(on_day(events, 8)->start - on_day(events, 1)->start, ==, 167*3600);
  CwcEvent *selected = on_day(events, 8);
  g_autoptr(ICalComponent) target = cwc_calendar_prepare_edit(client, selected->component, scope, NULL, &error);
  g_assert_no_error(error); g_assert_nonnull(target);
  g_autofree gchar *rid = cwc_component_rid(target);
  if (scope == E_CAL_OBJ_MOD_ALL) {
    g_assert_null(rid);
    g_autofree gchar *start = cwc_component_time_text(target, FALSE);
    g_assert_cmpstr(start, ==, "2026-03-01 09:00:00");
  } else {
    g_assert_nonnull(rid);
    g_assert_true(cwc_component_set_times(target, "2026-03-08 10:00:00", "2026-03-08 11:00:00", "America/New_York", FALSE, &error));
    g_assert_no_error(error);
    if (scope == E_CAL_OBJ_MOD_THIS) g_assert_false(e_cal_util_component_has_recurrences(target));
  }
  i_cal_component_set_summary(target, "Scope edited");
  gboolean saved = cwc_calendar_save(client, target, FALSE, scope, NULL, &error);
  g_assert_no_error(error); g_assert_true(saved);
  g_clear_pointer(&events, g_ptr_array_unref); events = recurrence_query(client);
  g_assert_cmpuint(events->len, ==, 4);
  g_autoptr(GTimeZone) zone = new_york();
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *ev = events->pdata[i];
    g_autoptr(GDateTime) utc = g_date_time_new_from_unix_utc(ev->start), local = g_date_time_to_timezone(utc, zone);
    gint day = g_date_time_get_day_of_month(local);
    gboolean changed = scope == E_CAL_OBJ_MOD_ALL || (scope == E_CAL_OBJ_MOD_THIS ? day == 8 : day >= 8);
    g_assert_cmpstr(i_cal_component_get_summary(ev->component), ==, changed ? "Scope edited" : "Series base");
    g_assert_cmpint(g_date_time_get_hour(local), ==, changed && scope != E_CAL_OBJ_MOD_ALL ? 10 : 9);
    g_autofree gchar *raw = i_cal_component_as_ical_string(ev->component); g_assert_nonnull(strstr(raw, "X-UNTOUCHED:payload"));
  }
  CwcEvent *remove = on_day(events, 15);
  saved = cwc_calendar_remove(client, remove->component, scope, NULL, &error);
  g_assert_no_error(error); g_assert_true(saved);
  g_clear_pointer(&events, g_ptr_array_unref); events = recurrence_query(client);
  g_assert_cmpuint(events->len, ==, scope == E_CAL_OBJ_MOD_ALL ? 0 : scope == E_CAL_OBJ_MOD_THIS ? 3 : 2);
  clear_collection(client);
}
static void moved_occurrence(void) {
  g_autoptr(GError) error = NULL;
  g_autoptr(ECalClient) client = recurrence_client(&error); g_assert_no_error(error);
  g_autofree gchar *uid = g_uuid_string_random();
  g_autofree gchar *text = g_strdup_printf("BEGIN:VEVENT\r\nUID:%s\r\nDTSTART;TZID=America/New_York:20260301T090000\r\nDTEND;TZID=America/New_York:20260301T100000\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\nSUMMARY:Before move\r\nEND:VEVENT\r\n", uid);
  g_autoptr(ICalComponent) comp = i_cal_component_new_from_string(text);
  g_assert_true(cwc_calendar_save(client, comp, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) march = recurrence_query(client); g_assert_cmpuint(march->len, ==, 4);
  g_autoptr(ICalComponent) moved = cwc_calendar_prepare_edit(client, on_day(march, 8)->component, E_CAL_OBJ_MOD_THIS, NULL, &error); g_assert_no_error(error);
  g_assert_true(cwc_component_set_times(moved, "2026-04-10 10:00:00", "2026-04-10 11:00:00", "America/New_York", FALSE, &error)); g_assert_no_error(error);
  i_cal_component_set_summary(moved, "Moved across month");
  g_assert_true(cwc_calendar_save(client, moved, FALSE, E_CAL_OBJ_MOD_THIS, NULL, &error)); g_assert_no_error(error);
  g_clear_pointer(&march, g_ptr_array_unref); march = recurrence_query(client); g_assert_cmpuint(march->len, ==, 3);
  g_autoptr(GDateTime) from = g_date_time_new_utc(2026, 4, 10, 0, 0, 0), to = g_date_time_add_days(from, 1);
  g_autoptr(GPtrArray) april = cwc_calendar_query(client, g_date_time_to_unix(from), g_date_time_to_unix(to), NULL, &error);
  g_assert_no_error(error); g_assert_cmpuint(april->len, ==, 1);
  g_assert_cmpstr(i_cal_component_get_summary(((CwcEvent *)april->pdata[0])->component), ==, "Moved across month");
  clear_collection(client);
}
static void date_set(void) {
  g_autoptr(GError) error = NULL;
  g_autoptr(ECalClient) client = recurrence_client(&error); g_assert_no_error(error);
  g_autofree gchar *uid = g_uuid_string_random();
  g_autofree gchar *text = g_strdup_printf("BEGIN:VEVENT\r\nUID:%s\r\nDTSTART;TZID=America/New_York:20260301T090000\r\nDTEND;TZID=America/New_York:20260301T100000\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\nEXDATE;TZID=America/New_York:20260308T090000\r\nRDATE;TZID=America/New_York:20260310T090000\r\nSUMMARY:Date set\r\nEND:VEVENT\r\n", uid);
  g_autoptr(ICalComponent) comp = i_cal_component_new_from_string(text);
  g_assert_true(cwc_calendar_save(client, comp, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) events = recurrence_query(client); g_assert_cmpuint(events->len, ==, 4);
  const gint days[] = {1, 10, 15, 22};
  for (guint i = 0; i < G_N_ELEMENTS(days); i++) g_assert_nonnull(on_day(events, days[i]));
  clear_collection(client);
}
static void floating_and_historical(void) {
  g_autoptr(GError) error = NULL;
  g_autoptr(ECalClient) client = recurrence_client(&error); g_assert_no_error(error);
  e_cal_client_set_default_timezone(client, cwc_display_timezone("Asia/Singapore"));
  g_autofree gchar *uid = g_uuid_string_random();
  g_autofree gchar *text = g_strdup_printf("BEGIN:VEVENT\r\nUID:%s\r\nDTSTART:20261119T090000\r\nDTEND:20261119T100000\r\nSUMMARY:Floating\r\nRRULE:FREQ=DAILY;COUNT=2\r\nEND:VEVENT\r\n", uid);
  g_autoptr(ICalComponent) comp = i_cal_component_new_from_string(text);
  g_assert_true(cwc_calendar_save(client, comp, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GDateTime) from = g_date_time_new_utc(2026, 11, 19, 0, 0, 0), to = g_date_time_add_days(from, 1);
  g_autoptr(GPtrArray) events = cwc_calendar_query(client, g_date_time_to_unix(from), g_date_time_to_unix(to), NULL, &error);
  g_assert_no_error(error); g_assert_cmpuint(events->len, ==, 1);
  g_assert_cmpint(((CwcEvent *)events->pdata[0])->start - g_date_time_to_unix(from), ==, 3600);
  CwcEvent *floating=events->pdata[0];g_autofree gchar *start_zone=cwc_component_timezone(floating->component),*end_zone=cwc_component_end_timezone(floating->component);g_assert_cmpstr(start_zone,==,"floating");g_assert_cmpstr(end_zone,==,"floating");g_assert_true(cwc_component_validate(floating->component,&error));g_assert_no_error(error);
  clear_collection(client);
  g_clear_object(&comp);
  comp = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:historical-fixture\r\nDTSTART:19650101T090000Z\r\nDTEND:19650101T100000Z\r\nRRULE:FREQ=WEEKLY;COUNT=2\r\nSUMMARY:Historical\r\nEND:VEVENT\r\n");
  g_assert_true(cwc_calendar_save(client, comp, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_clear_pointer(&from, g_date_time_unref); g_clear_pointer(&to, g_date_time_unref);
  from = g_date_time_new_utc(1965, 1, 1, 0, 0, 0); to = g_date_time_add_days(from, 14);
  g_clear_pointer(&events, g_ptr_array_unref); events = cwc_calendar_query(client, g_date_time_to_unix(from), g_date_time_to_unix(to), NULL, &error);
  g_assert_no_error(error); g_assert_cmpuint(events->len, ==, 2);
  clear_collection(client);
}
static void range_families(void) {
  g_autoptr(GError) error = NULL;
  g_autoptr(ECalClient) client = recurrence_client(&error); g_assert_no_error(error);
  g_autoptr(GPtrArray) family = g_ptr_array_new_with_free_func(g_object_unref);
  g_ptr_array_add(family, i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:range-fixture\r\nDTSTART;TZID=America/New_York:20260301T090000\r\nDTEND;TZID=America/New_York:20260301T100000\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\nSUMMARY:Base\r\nEND:VEVENT\r\n"));
  g_ptr_array_add(family, i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:range-fixture\r\nRECURRENCE-ID;RANGE=THISANDFUTURE:20260308T130000Z\r\nDTSTART;TZID=America/New_York:20260308T100000\r\nDTEND;TZID=America/New_York:20260308T110000\r\nSUMMARY:Range shifted\r\nEND:VEVENT\r\n"));
  g_ptr_array_add(family, i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:range-fixture\r\nRECURRENCE-ID:20260315T130000Z\r\nDTSTART;TZID=America/New_York:20260315T120000\r\nDTEND;TZID=America/New_York:20260315T130000\r\nSUMMARY:Exact override\r\nEND:VEVENT\r\n"));
  g_autoptr(GDateTime) from = g_date_time_new_utc(2026, 3, 1, 0, 0, 0), to = g_date_time_add_months(from, 1);
  g_autoptr(GPtrArray) events = g_ptr_array_new_with_free_func((GDestroyNotify)cwc_event_free);
  g_assert_true(cwc_recurrence_expand(client, family, g_date_time_to_unix(from), g_date_time_to_unix(to), events, NULL, &error)); g_assert_no_error(error);
  g_assert_cmpuint(events->len, ==, 4);
  g_assert_cmpstr(i_cal_component_get_summary(on_day(events, 8)->component), ==, "Range shifted");
  g_assert_cmpstr(i_cal_component_get_summary(on_day(events, 15)->component), ==, "Exact override");
  g_autofree gchar *time = cwc_component_time_text(on_day(events, 22)->component, FALSE);
  g_assert_cmpstr(time, ==, "2026-03-22 10:00:00");
  g_ptr_array_set_size(family, 0); g_ptr_array_set_size(events, 0);
  g_ptr_array_add(family, i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:date-range\r\nDTSTART;VALUE=DATE:20260301\r\nDTEND;VALUE=DATE:20260302\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\nSUMMARY:All-day base\r\nEND:VEVENT\r\n"));
  g_ptr_array_add(family, i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:date-range\r\nRECURRENCE-ID;VALUE=DATE;RANGE=THISANDFUTURE:20260308\r\nDTSTART;VALUE=DATE:20260309\r\nDTEND;VALUE=DATE:20260311\r\nSUMMARY:All-day shifted\r\nEND:VEVENT\r\n"));
  g_assert_true(cwc_recurrence_expand(client, family, g_date_time_to_unix(from), g_date_time_to_unix(to), events, NULL, &error)); g_assert_no_error(error);
  g_assert_cmpuint(events->len, ==, 4);
  CwcEvent *ev = on_day(events, 16); g_assert_true(ev->all_day);
  g_clear_pointer(&time, g_free); time = cwc_component_time_text(ev->component, TRUE);
  g_assert_cmpstr(time, ==, "2026-03-18 00:00:00");
}
static void skipped_date_recurrence(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ECalClient) client=recurrence_client(&error);g_assert_no_error(error);
  e_cal_client_set_default_timezone(client,i_cal_timezone_get_builtin_timezone("Pacific/Apia"));
  g_autoptr(GPtrArray) family=g_ptr_array_new_with_free_func(g_object_unref),events=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_event_free);
  g_ptr_array_add(family,i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:skipped-date-family\r\nDTSTART;VALUE=DATE:20111229\r\nDTEND;VALUE=DATE:20111230\r\nRRULE:FREQ=DAILY;COUNT=3\r\nSUMMARY:Base\r\nEND:VEVENT\r\n"));
  g_autoptr(GDateTime) from=g_date_time_new_utc(2011,12,28,0,0,0),to=g_date_time_new_utc(2012,1,5,0,0,0);
  for(guint scenario=0;scenario<3;scenario++) {
    if(scenario) {
      g_ptr_array_set_size(family,1);
      g_ptr_array_add(family,i_cal_component_new_from_string(scenario==1 ?
        "BEGIN:VEVENT\r\nUID:skipped-date-family\r\nRECURRENCE-ID;VALUE=DATE:20111230\r\nDTSTART;VALUE=DATE:20120102\r\nDTEND;VALUE=DATE:20120103\r\nSUMMARY:Exact\r\nEND:VEVENT\r\n":
        "BEGIN:VEVENT\r\nUID:skipped-date-family\r\nRECURRENCE-ID;VALUE=DATE;RANGE=THISANDFUTURE:20111230\r\nDTSTART;VALUE=DATE:20111229\r\nDTEND;VALUE=DATE:20111230\r\nSUMMARY:Range\r\nEND:VEVENT\r\n"));
    }
    g_ptr_array_set_size(events,0);g_assert_true(cwc_recurrence_expand(client,family,g_date_time_to_unix(from),g_date_time_to_unix(to),events,NULL,&error));g_assert_no_error(error);g_assert_cmpuint(events->len,==,3);
    gboolean seen[3]={FALSE,FALSE,FALSE};
    for(guint i=0;i<events->len;i++) {
      CwcEvent *event=events->pdata[i];g_assert_true(event->all_day);g_autoptr(ICalTime) rid=i_cal_component_get_recurrenceid(event->component),start=i_cal_component_get_dtstart(event->component),end=i_cal_component_get_dtend(event->component);g_assert_true(i_cal_time_is_date(rid));
      gint slot=i_cal_time_get_day(rid)-29;g_assert_cmpint(slot,>=,0);g_assert_cmpint(slot,<,3);g_assert_false(seen[slot]);seen[slot]=TRUE;
      const gchar *expected_start=scenario==1 && slot==1 ? "20120102":scenario==2 && slot==2 ? "20111230":scenario==2 && slot==1 ? "20111229":slot==0 ? "20111229":slot==1 ? "20111230":"20111231";
      const gchar *expected_end=scenario==1 && slot==1 ? "20120103":scenario==2 && slot==2 ? "20111231":scenario==2 && slot==1 ? "20111230":slot==0 ? "20111230":slot==1 ? "20111231":"20120101";
      g_autofree gchar *actual_start=i_cal_time_as_ical_string(start),*actual_end=i_cal_time_as_ical_string(end);g_assert_cmpstr(actual_start,==,expected_start);g_assert_cmpstr(actual_end,==,expected_end);
    }
  }
}
int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);
  g_test_add_func(g_getenv("CWC_TEST_DAV_URL") ? "/eds/caldav-crud" : "/eds/local-crud", crud);
  if (g_getenv("CWC_TEST_DAV_URL")) {
    g_test_add_func("/eds/account-discovery", discovery);
    g_test_add_func("/eds/server-collection-crud-and-permissions", collections);
  }
  g_test_add_data_func("/eds/recurrence/this", GINT_TO_POINTER(E_CAL_OBJ_MOD_THIS), recurrence);
  g_test_add_data_func("/eds/recurrence/all", GINT_TO_POINTER(E_CAL_OBJ_MOD_ALL), recurrence);
  g_test_add_data_func("/eds/recurrence/future", GINT_TO_POINTER(E_CAL_OBJ_MOD_THIS_AND_FUTURE), recurrence);
  g_test_add_func("/eds/recurrence/moved-outside-range", moved_occurrence);
  g_test_add_func("/eds/recurrence/date-set", date_set);
  g_test_add_func("/eds/recurrence/floating-and-historical", floating_and_historical);
  g_test_add_func("/eds/recurrence/range-families", range_families);
  g_test_add_func("/eds/recurrence/skipped-date",skipped_date_recurrence);
  return g_test_run();
}
