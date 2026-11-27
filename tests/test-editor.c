/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/date-calendar.h"
#include "screenshot.h"
#include <gio/gunixsocketaddress.h>
#include "app/editor.h"
#include "app/window.h"
#include "app/pending.h"
#include "backends/edit.h"
#include "backends/future.h"
#include "app/alarm-editor.h"
#include "calendar/preferences.h"
#include "app/repeat-editor.h"
#include "app/details-editor.h"
#include <stdio.h>
#include <locale.h>
#include <libintl.h>

static guint saves;
static GtkApplication *test_application;
static void saved(gpointer data G_GNUC_UNUSED) { saves++; }
static GtkWidget *named(GtkWidget *root, const gchar *name) {
  if (!g_strcmp0(gtk_widget_get_name(root), name)) return root;
  if (GTK_IS_CONTAINER(root)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *found = NULL;
    for (GList *it = children; it && !found; it = it->next) found = named(it->data, name);
    g_list_free(children); return found;
  }
  return NULL;
}
static GtkWidget *widget(GtkWidget *dialog, const gchar *name) {
  GtkWidget *result = named(dialog, name); g_assert_nonnull(result); return result;
}
static void set(GtkWidget *dialog, const gchar *name, const gchar *text) {
  gtk_entry_set_text(GTK_ENTRY(widget(dialog, name)), text);
}
static const gchar *get(GtkWidget *dialog, const gchar *name) {
  return gtk_entry_get_text(GTK_ENTRY(widget(dialog, name)));
}
static void pump(void) { while (g_main_context_iteration(NULL, FALSE)); }
static void wait_saved(GtkWidget *dialog, guint count) {
  gint64 until = g_get_monotonic_time() + 15*G_USEC_PER_SEC;
  while (saves < count && g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  if (saves != count) {
    GList *windows = gtk_window_list_toplevels();
    for (GList *it = windows; it; it = it->next) {
      const gchar *names[] = {"conflict-original", "conflict-draft", "conflict-current"};
      for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        GtkWidget *view = named(it->data, names[i]); if (!view) continue;
        GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)); GtkTextIter a, b; gtk_text_buffer_get_bounds(buffer, &a, &b);
        g_autofree gchar *text = gtk_text_buffer_get_text(buffer, &a, &b, FALSE); g_test_message("%s: %s", names[i], text);
      }
    }
    g_list_free(windows);
    g_autoptr(GError) debug_error = NULL;
    g_autoptr(ESourceRegistry) debug_registry = cwc_registry_open(NULL, &debug_error);
    g_autoptr(GPtrArray) debug_records = cwc_outbox_list(NULL, NULL);
    for (guint i = 0; debug_registry && debug_records && i < debug_records->len; i++) {
      CwcPending *pending = debug_records->pdata[i];
      g_autoptr(ESource) source = e_source_registry_ref_source(debug_registry, pending->calendar_uid);
      g_autoptr(ECalClient) client = source ? cwc_calendar_connect(source, NULL, NULL) : NULL;
      g_autoptr(CwcEditVersion) receipt = client ? cwc_calendar_receipt(client, pending->id, NULL, NULL) : NULL;
      g_autofree gchar *text = receipt && receipt->component ? i_cal_component_as_ical_string(receipt->component) : g_strdup("No receipt");
      g_test_message("Receipt: %s", text);
    }
    g_error("Editor save %u failed: %s", count, gtk_label_get_text(GTK_LABEL(widget(dialog, "event-error"))));
  }
  g_assert_false(gtk_widget_get_visible(dialog));
}
static void wait_scope(GtkWidget *dialog) {
  GtkWidget *pages = widget(dialog, "event-pages");
  gint64 until = g_get_monotonic_time() + 15*G_USEC_PER_SEC;
  while (!gtk_widget_get_sensitive(pages) && g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  g_assert_true(gtk_widget_get_sensitive(pages));
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog, "event-error"))), ==, "");
}
static gchar *raw(GtkWidget *dialog) {
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog, "event-icalendar")));
  GtkTextIter a, b; gtk_text_buffer_get_bounds(buffer, &a, &b);
  return gtk_text_buffer_get_text(buffer, &a, &b, FALSE);
}
static void set_raw(GtkWidget *dialog, const gchar *text) {
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog, "event-icalendar"))), text, -1);
}
static GPtrArray *query(ECalClient *client) {
  g_autoptr(GError) error = NULL;
  g_autoptr(GDateTime) from = g_date_time_new_utc(2026, 3, 1, 0, 0, 0), to = g_date_time_new_utc(2026, 4, 1, 0, 0, 0);
  GPtrArray *events = cwc_calendar_query(client, g_date_time_to_unix(from), g_date_time_to_unix(to), NULL, &error);
  g_assert_no_error(error); g_assert_nonnull(events); return events;
}
static CwcEvent *day(GPtrArray *events, gint day) {
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *ev = events->pdata[i];
    g_autofree gchar *text = cwc_component_time_text(ev->component, FALSE);
    gint y, m, d; if (sscanf(text, "%d-%d-%d", &y, &m, &d) == 3 && d == day) return ev;
  }
  g_error("Missing day %d", day); return NULL;
}
static GtkWidget *open_editor(CwcSnapshot *snapshot, CwcEvent *event, GDateTime *date) {
  GtkWidget *dialog = cwc_editor_open(NULL, snapshot, event, date, G_CALLBACK(saved), NULL);
  g_object_ref(dialog); pump(); return dialog;
}
static gboolean confirm_delete(gpointer data G_GNUC_UNUSED) {
  GList *windows = gtk_window_list_toplevels();
  for (GList *it = windows; it; it = it->next) if (GTK_IS_MESSAGE_DIALOG(it->data)) {
    gtk_dialog_response(GTK_DIALOG(it->data), GTK_RESPONSE_OK); break;
  }
  g_list_free(windows); return G_SOURCE_REMOVE;
}
static void workflow(void) {
  saves = 0;
  g_autoptr(GError) error = NULL;
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  const gchar *dav_url = g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source = dav_url ? cwc_calendar_create_dav(registry, "Editor integration", dav_url, g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error) :
    cwc_calendar_create_local(registry, "Editor integration", NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  e_cal_client_set_default_timezone(client, i_cal_timezone_get_builtin_timezone("America/New_York"));
  g_autoptr(GPtrArray) calendars = g_ptr_array_new();
  CwcCalendar calendar = {.uid=(gchar *)e_source_get_uid(source), .name="Editor test", .writable=TRUE};
  g_ptr_array_add(calendars, &calendar); CwcSnapshot snapshot = {.calendars=calendars};
  g_autoptr(GDateTime) date = g_date_time_new_utc(2026, 3, 1, 9, 0, 0);
  GtkWidget *dialog = open_editor(&snapshot, NULL, date);
  set(dialog, "event-title", "Draft created"); set(dialog, "event-zone", "America/New_York");
  set(dialog, "event-start", "2026-03-01 09:00:00"); set(dialog, "event-end", "2026-03-01 10:00:00");
  set(dialog, "event-repeat", "FREQ=WEEKLY;COUNT=4");
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog, "event-description"))), "Line 1\n第二行", -1);
  GtkNotebook *pages = GTK_NOTEBOOK(widget(dialog, "event-pages"));
  gtk_notebook_set_current_page(pages, 1);
  g_autofree gchar *text = raw(dialog);
  g_assert_nonnull(strstr(text, "SUMMARY:Draft created")); g_assert_nonnull(strstr(text, "TZID=America/New_York"));
  g_autoptr(ICalComponent) comp = i_cal_component_new_from_string(text);
  g_autoptr(ICalProperty) extra = i_cal_property_new_x("payload"), url = i_cal_property_new_url("https://example.org/meeting");
  i_cal_property_set_x_name(extra, "X-EDITOR-KEEP"); i_cal_component_add_property(comp, extra); i_cal_component_add_property(comp, url);
  g_autofree gchar *valid = i_cal_component_as_ical_string(comp); set_raw(dialog, valid);
  gtk_notebook_set_current_page(pages, 0); g_assert_cmpstr(get(dialog, "event-url"), ==, "https://example.org/meeting");
  set(dialog, "event-location", "Room 42"); gtk_notebook_set_current_page(pages, 1);
  g_clear_pointer(&text, g_free); text = raw(dialog); g_assert_nonnull(strstr(text, "LOCATION:Room 42")); g_assert_nonnull(strstr(text, "X-EDITOR-KEEP:payload"));
  set_raw(dialog, "invalid text"); gtk_notebook_set_current_page(pages, 0);
  g_assert_cmpint(gtk_notebook_get_current_page(pages), ==, 1);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog, "event-error"))), !=, "");
  set_raw(dialog, text); gtk_notebook_set_current_page(pages, 0);
  set(dialog, "event-end", "2026-02-28 10:00:00"); gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT); pump();
  g_assert_cmpuint(saves, ==, 0); g_assert_true(gtk_widget_get_visible(dialog)); g_assert_cmpstr(get(dialog, "event-title"), ==, "Draft created");
  set(dialog, "event-end", "2026-03-01 10:00:00"); gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT); wait_saved(dialog, 1); g_object_unref(dialog);
  g_autoptr(GPtrArray) events = query(client); g_assert_cmpuint(events->len, ==, 4);
  dialog = open_editor(&snapshot, day(events, 8), NULL);
  g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(widget(dialog, "event-scope"))), ==, 0);
  g_assert_false(gtk_widget_get_sensitive(widget(dialog, "event-repeat")));
  gtk_combo_box_set_active(GTK_COMBO_BOX(widget(dialog, "event-scope")), 1); wait_scope(dialog);
  g_assert_cmpstr(get(dialog, "event-start"), ==, "2026-03-01 09:00:00");
  set(dialog, "event-title", "Whole series"); gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT); wait_saved(dialog, 2); g_object_unref(dialog);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(client); g_assert_cmpuint(events->len, ==, 4);
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *ev = events->pdata[i]; g_assert_cmpstr(i_cal_component_get_summary(ev->component), ==, "Whole series");
    g_autofree gchar *ics = i_cal_component_as_ical_string(ev->component); g_assert_nonnull(strstr(ics, "X-EDITOR-KEEP:payload"));
    g_assert_cmpstr(i_cal_component_get_description(ev->component), ==, "Line 1\n第二行");
  }
  dialog = open_editor(&snapshot, day(events, 15), NULL);
  gtk_combo_box_set_active(GTK_COMBO_BOX(widget(dialog, "event-scope")), 2); wait_scope(dialog);
  set(dialog, "event-title", "Future series"); set(dialog, "event-start", "2026-03-15 10:00:00"); set(dialog, "event-end", "2026-03-15 11:00:00");
  gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT); wait_saved(dialog, 3); g_object_unref(dialog);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(client); g_assert_cmpuint(events->len, ==, 4);
  g_assert_cmpstr(i_cal_component_get_summary(day(events, 8)->component), ==, "Whole series");
  g_assert_cmpstr(i_cal_component_get_summary(day(events, 15)->component), ==, "Future series");
  g_assert_cmpstr(i_cal_component_get_summary(day(events, 22)->component), ==, "Future series");
  g_autofree gchar *future_start = cwc_component_time_text(day(events, 15)->component, FALSE), *future_end = cwc_component_time_text(day(events, 15)->component, TRUE);
  g_assert_cmpstr(future_start, ==, "2026-03-15 10:00:00"); g_assert_cmpstr(future_end, ==, "2026-03-15 11:00:00");
  dialog = open_editor(&snapshot, day(events, 8), NULL); set(dialog, "event-title", "Single occurrence");
  gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT); wait_saved(dialog, 4); g_object_unref(dialog);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(client); g_assert_cmpuint(events->len, ==, 4);
  g_assert_cmpstr(i_cal_component_get_summary(day(events, 8)->component), ==, "Single occurrence");
  dialog = open_editor(&snapshot, day(events, 8), NULL); g_idle_add(confirm_delete, NULL);
  gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_REJECT); wait_saved(dialog, 5); g_object_unref(dialog);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(client); g_assert_cmpuint(events->len, ==, 3);
  calendar.writable = FALSE;
  dialog = open_editor(&snapshot, day(events, 1), NULL);
  g_assert_false(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT)));
  g_assert_false(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_REJECT)));
  gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL); g_object_unref(dialog);
  g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *ev = events->pdata[i]; const gchar *uid = i_cal_component_get_uid(ev->component);
    if (g_hash_table_contains(seen, uid)) continue;
    g_hash_table_add(seen, g_strdup(uid)); g_assert_true(cwc_calendar_remove(client, ev->component, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  }
}
static GtkWidget *wait_conflict(GtkWidget *editor) {
  gint64 until = g_get_monotonic_time() + 15*G_USEC_PER_SEC;
  while (g_get_monotonic_time() < until) {
    pump(); GList *windows = gtk_window_list_toplevels(); GtkWidget *result = NULL;
    for (GList *it = windows; it; it = it->next) if (!g_strcmp0(gtk_widget_get_name(it->data), "event-conflict") && gtk_widget_get_visible(it->data)) result = it->data;
    g_list_free(windows); if (result) return g_object_ref(result); g_usleep(1000);
  }
  g_error("Conflict dialog missing: %s", gtk_label_get_text(GTK_LABEL(widget(editor, "event-error")))); return NULL;
}
static gchar *view_text(GtkWidget *dialog, const gchar *name) {
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog, name))); GtkTextIter a, b;
  gtk_text_buffer_get_bounds(buffer, &a, &b); return gtk_text_buffer_get_text(buffer, &a, &b, FALSE);
}
static void choose(GtkWidget *conflict, const gchar *name) { gtk_button_clicked(GTK_BUTTON(widget(conflict, name))); g_object_unref(conflict); }
static CwcEvent *by_uid(GPtrArray *events, const gchar *uid) {
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *event = events->pdata[i]; if (!g_strcmp0(i_cal_component_get_uid(event->component), uid)) return event;
  }
  g_error("Missing event %s", uid); return NULL;
}
static gchar *http(SoupSession *session, const gchar *method, const gchar *url, const gchar *request, const gchar *etag, gchar **out_etag) {
  g_autoptr(SoupMessage) message = soup_message_new(method, url);
  g_autofree gchar *pair = g_strdup_printf("%s:%s", g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"));
  g_autofree gchar *encoded = g_base64_encode((const guchar *)pair, strlen(pair)), *auth = g_strconcat("Basic ", encoded, NULL);
#if EDS_CHECK_VERSION(3, 46, 0)
  SoupMessageHeaders *headers = soup_message_get_request_headers(message); soup_message_headers_append(headers, "Authorization", auth);
  if (etag) soup_message_headers_append(headers, "If-Match", etag);
  if (request) { g_autoptr(GBytes) bytes = g_bytes_new(request, strlen(request)); soup_message_set_request_body_from_bytes(message, "text/calendar", bytes); }
  g_autoptr(GError) error = NULL; g_autoptr(GBytes) body = soup_session_send_and_read(session, message, NULL, &error); g_assert_no_error(error);
  guint status = soup_message_get_status(message); g_assert_true(status == 200 || status == 201 || status == 204);
  if (out_etag) *out_etag = g_strdup(soup_message_headers_get_one(soup_message_get_response_headers(message), "ETag"));
  gsize size; const gchar *data = g_bytes_get_data(body, &size); return g_strndup(data, size);
#else
  soup_message_headers_append(message->request_headers, "Authorization", auth); if (etag) soup_message_headers_append(message->request_headers, "If-Match", etag);
  if (request) soup_message_set_request(message, "text/calendar", SOUP_MEMORY_COPY, request, strlen(request));
  guint status = soup_session_send_message(session, message); g_assert_true(status == 200 || status == 201 || status == 204);
  if (out_etag) *out_etag = g_strdup(soup_message_headers_get_one(message->response_headers, "ETag"));
  return g_strndup(message->response_body->data, message->response_body->length);
#endif
}
static void remote_edit(ECalClient *client, const gchar *uid, const gchar *title, const gchar *location) {
  const gchar *collection = g_getenv("CWC_TEST_DAV_URL");
  /* Local layout fixtures remain local inside a remote integration session. */
  if (collection && e_source_has_extension(e_client_get_source(E_CLIENT(client)), E_SOURCE_EXTENSION_WEBDAV_BACKEND)) {
    g_autoptr(SoupSession) session = soup_session_new(); g_autofree gchar *url = g_strconcat(collection, uid, ".ics", NULL), *etag = NULL;
    g_autofree gchar *body = http(session, "GET", url, NULL, NULL, &etag); g_assert_nonnull(etag);
    g_autoptr(ICalComponent) calendar = i_cal_component_new_from_string(body), event = i_cal_component_get_first_component(calendar, I_CAL_VEVENT_COMPONENT); g_assert_nonnull(event);
    i_cal_component_set_summary(event, title); i_cal_component_set_location(event, location); e_cal_util_component_set_x_property(event, "X-REMOTE", "preserved");
    g_autofree gchar *data = i_cal_component_as_ical_string(calendar), *reply = http(session, "PUT", url, data, etag, NULL); return;
  }
  g_autoptr(GError) error = NULL; ICalComponent *comp = NULL;
  g_assert_true(e_cal_client_get_object_sync(client, uid, NULL, &comp, NULL, &error)); g_assert_no_error(error);
  i_cal_component_set_summary(comp, title); i_cal_component_set_location(comp, location);
  e_cal_util_component_set_x_property(comp, "X-REMOTE", "preserved");
  g_assert_true(cwc_calendar_save(client, comp, FALSE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error); g_object_unref(comp);
}
static void conflicts(void) {
  saves = 0;
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  const gchar *url = g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source = url ? cwc_calendar_create_dav(registry, "Conflict integration", url, g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error) :
    cwc_calendar_create_local(registry, "Conflict integration", NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  if (url) { g_assert_true(e_client_refresh_sync(E_CLIENT(client), NULL, &error)); g_assert_no_error(error); }
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 3, 1, 9, 0, 0), end = g_date_time_add_hours(start, 1);
  g_autoptr(ICalComponent) comp = cwc_event_build("Original", start, end, FALSE, &error);
  g_assert_true(cwc_calendar_save(client, comp, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_autofree gchar *uid = g_strdup(i_cal_component_get_uid(comp));
  g_autoptr(GPtrArray) calendars = g_ptr_array_new(); CwcCalendar calendar = {.uid=(gchar *)e_source_get_uid(source), .name="Conflict calendar", .writable=TRUE};
  g_ptr_array_add(calendars, &calendar); CwcSnapshot snapshot = {.calendars=calendars};
  g_autoptr(GPtrArray) events = query(client); GtkWidget *editor = open_editor(&snapshot, by_uid(events, uid), NULL);
  set(editor, "event-title", "My title"); remote_edit(client, uid, "Remote title", "Room one");
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); GtkWidget *conflict = wait_conflict(editor);
  g_autofree gchar *original = view_text(conflict, "conflict-original"), *draft = view_text(conflict, "conflict-draft"), *current = view_text(conflict, "conflict-current");
  g_assert_nonnull(strstr(original, "SUMMARY:Original")); g_assert_nonnull(strstr(draft, "SUMMARY:My title")); g_assert_nonnull(strstr(current, "SUMMARY:Remote title"));
  choose(conflict, "conflict-keep"); g_assert_cmpstr(get(editor, "event-title"), ==, "My title"); g_assert_cmpuint(saves, ==, 0);
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); conflict = wait_conflict(editor);
  remote_edit(client, uid, "Remote title two", "Room two");
  choose(conflict, "conflict-apply"); conflict = wait_conflict(editor);
  g_clear_pointer(&current, g_free); current = view_text(conflict, "conflict-current"); g_assert_nonnull(strstr(current, "LOCATION:Room two"));
  const gchar *artifacts = g_getenv("CWC_TEST_ARTIFACTS");
  if (artifacts) {
    gint64 frame = g_get_monotonic_time() + 250000; while (g_get_monotonic_time() < frame) { pump(); g_usleep(1000); }
    gint width, height; gtk_window_get_size(GTK_WINDOW(conflict), &width, &height);
    g_autoptr(GdkPixbuf) pixbuf = cwc_test_pixbuf_from_window(gtk_widget_get_window(conflict), 0, 0, width, height);
    g_autofree gchar *path = g_build_filename(artifacts, "event-conflict.png", NULL);
    g_assert_true(gdk_pixbuf_save(pixbuf, path, "png", &error, NULL)); g_assert_no_error(error);
  }
  choose(conflict, "conflict-apply"); wait_saved(editor, 1); g_object_unref(editor);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(client); CwcEvent *event = by_uid(events, uid);
  g_assert_cmpstr(i_cal_component_get_summary(event->component), ==, "My title"); g_assert_cmpstr(i_cal_component_get_location(event->component), ==, "Room two");
  g_autofree gchar *raw = i_cal_component_as_ical_string(event->component); g_assert_nonnull(strstr(raw, "X-REMOTE:preserved"));
  editor = open_editor(&snapshot, event, NULL); set(editor, "event-title", "Copy draft"); remote_edit(client, uid, "Server kept", "Room three");
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); conflict = wait_conflict(editor); choose(conflict, "conflict-copy"); wait_saved(editor, 2); g_object_unref(editor);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(client); g_assert_cmpuint(events->len, ==, 2);
  g_assert_cmpstr(i_cal_component_get_summary(by_uid(events, uid)->component), ==, "Server kept");
  gboolean copied = FALSE;
  for (guint i = 0; i < events->len; i++) {
    CwcEvent *other = events->pdata[i]; if (g_strcmp0(i_cal_component_get_uid(other->component), uid)) { copied = TRUE; g_assert_cmpstr(i_cal_component_get_summary(other->component), ==, "Copy draft"); }
  }
  g_assert_true(copied);
  editor = open_editor(&snapshot, by_uid(events, uid), NULL); set(editor, "event-title", "Discarded draft"); remote_edit(client, uid, "Latest loaded", "Room four");
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); conflict = wait_conflict(editor); choose(conflict, "conflict-reload");
  g_assert_cmpstr(get(editor, "event-title"), ==, "Latest loaded"); g_assert_cmpuint(saves, ==, 2);
  set(editor, "event-title", "After reload"); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); wait_saved(editor, 3); g_object_unref(editor);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(client); editor = open_editor(&snapshot, by_uid(events, uid), NULL);
  remote_edit(client, uid, "Changed before deletion", "Room five");
  g_idle_add(confirm_delete, NULL); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_REJECT); conflict = wait_conflict(editor);
  choose(conflict, "conflict-delete"); wait_saved(editor, 4); g_object_unref(editor);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(client); g_assert_cmpuint(events->len, ==, 1);
  event = events->pdata[0]; editor = open_editor(&snapshot, event, NULL); set(editor, "event-title", "Recovered deleted draft");
  g_assert_true(cwc_calendar_remove(client, event->component, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); conflict = wait_conflict(editor);
  g_assert_null(named(conflict, "conflict-apply")); choose(conflict, "conflict-copy"); wait_saved(editor, 5); g_object_unref(editor);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(client); g_assert_cmpuint(events->len, ==, 1);
  g_assert_cmpstr(i_cal_component_get_summary(((CwcEvent *)events->pdata[0])->component), ==, "Recovered deleted draft");
}
static void window_loaded(GtkWidget *window G_GNUC_UNUSED, guint *count) { (*count)++; }
static GtkWidget *event_widget(GtkWidget *root, const gchar *uid) {
  CwcEvent *event = g_object_get_data(G_OBJECT(root), "event");
  if (event && !g_strcmp0(i_cal_component_get_uid(event->component), uid)) return root;
  if (GTK_IS_CONTAINER(root)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found = NULL;
    for (GList *it = children; it && !found; it = it->next) found = event_widget(it->data, uid);
    g_list_free(children); return found;
  }
  return NULL;
}
static void view_editing(void) {
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  const gchar *dav_url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source = dav_url ? cwc_calendar_create_dav(registry,"View editing",dav_url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error):cwc_calendar_create_local(registry, "View editing", NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  g_autoptr(GDateTime) start = g_date_time_new_local(2026, 3, 1, 9, 0, 0), end = g_date_time_add_hours(start, 1);
  g_autoptr(ICalComponent) comp = cwc_event_build("View event", start, end, FALSE, &error);
  g_assert_true(cwc_calendar_save(client, comp, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  const gchar *uid = i_cal_component_get_uid(comp);
  GtkApplication *app = test_application;
  GtkWidget *window = cwc_window_new(app); guint loads = 0;
  g_signal_connect(window, "calendar-loaded", G_CALLBACK(window_loaded), &loads);
  cwc_window_set_date(CWC_WINDOW(window), "2026-03-01"); gtk_widget_show_all(window);
  for (guint view = 0; view < 4; view++) {
    loads = 0; cwc_window_set_view(CWC_WINDOW(window), view);
    gint64 until = g_get_monotonic_time() + 10*G_USEC_PER_SEC; GtkWidget *button = NULL;
    while (g_get_monotonic_time() < until) {
      pump(); if (loads) button = event_widget(window, uid);
      if (button && gtk_widget_get_realized(button)) break;
      g_usleep(1000);
    }
    g_assert_nonnull(button); CwcEvent *event = g_object_get_data(G_OBJECT(button), "event"); g_assert_nonnull(event->revision);
    gtk_button_clicked(GTK_BUTTON(button)); pump();
    GList *windows = gtk_window_list_toplevels(); GtkWidget *editor = NULL;
    for (GList *it = windows; it; it = it->next) if (named(it->data, "event-title")) { editor = it->data; break; }
    g_list_free(windows); g_assert_nonnull(editor); g_object_ref(editor);
    g_autofree gchar *title = g_strdup_printf("Saved from view %u", view); set(editor, "event-title", title);
    gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT);
    until = g_get_monotonic_time() + 10*G_USEC_PER_SEC;
    while (gtk_widget_get_visible(editor) && g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
    g_assert_false(gtk_widget_get_visible(editor)); g_object_unref(editor);
    g_autoptr(GPtrArray) events = query(client); g_assert_cmpstr(i_cal_component_get_summary(by_uid(events, uid)->component), ==, title);
    if(dav_url) {g_autoptr(SoupSession) session=soup_session_new();g_autofree gchar *url=g_strconcat(dav_url,uid,".ics",NULL),*body=http(session,"GET",url,NULL,NULL,NULL);g_autoptr(ICalComponent) resource=i_cal_component_new_from_string(body);g_assert_nonnull(resource);g_autoptr(ICalComponent) stored=i_cal_component_get_first_component(resource,I_CAL_VEVENT_COMPONENT);g_assert_nonnull(stored);g_assert_cmpstr(i_cal_component_get_summary(stored),==,title);}

  }
  gtk_widget_destroy(window); pump();
  g_autoptr(GPtrArray) final=query(client);g_assert_cmpuint(final->len,==,1);g_assert_true(cwc_calendar_remove(client,by_uid(final,uid)->component,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);g_autoptr(GPtrArray) empty=query(client);g_assert_cmpuint(empty->len,==,0);
}
static void server_control(const gchar *command) {
  g_autoptr(GError) error = NULL; g_autoptr(GSocketClient) client = g_socket_client_new();
  /* The fixture allows up to 60 seconds for a controlled server restart. */
  g_socket_client_set_timeout(client, 70);
  g_test_message("Server control: %s", command);
  g_autoptr(GSocketAddress) address = g_unix_socket_address_new(g_getenv("CWC_TEST_DAV_CONTROL"));
  g_autoptr(GSocketConnection) connection = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, &error); g_assert_no_error(error); g_assert_nonnull(connection);
  g_autofree gchar *request = g_strconcat(command, "\n", NULL); gsize size;
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)), request, strlen(request), &size, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GDataInputStream) input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
  g_autofree gchar *response = g_data_input_stream_read_line(input, NULL, NULL, &error); g_assert_no_error(error); g_assert_cmpstr(response, ==, "OK");
}
static void failed_save(GtkWidget *editor) {
  gint64 until = g_get_monotonic_time() + 15*G_USEC_PER_SEC;
  while (g_get_monotonic_time() < until) {
    pump();
    if (gtk_widget_get_sensitive(widget(editor, "event-pages")) && *gtk_label_get_text(GTK_LABEL(widget(editor, "event-error")))) break;
    g_usleep(1000);
  }
  g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(widget(editor, "event-error"))), "Pending changes"));
  g_assert_true(gtk_widget_get_visible(editor)); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_CANCEL); g_object_unref(editor);
}
static void pending_count(GtkWidget *dialog, guint count) {
  gint64 until = g_get_monotonic_time() + 15*G_USEC_PER_SEC;
  while (g_get_monotonic_time() < until) {
    pump(); GList *children = gtk_container_get_children(GTK_CONTAINER(widget(dialog, "pending-list")));
    guint n = g_list_length(children); g_list_free(children);
    if (n == count) return;
    g_usleep(1000);
  }
  g_error("Pending list did not reach %u entries: %s", count, gtk_label_get_text(GTK_LABEL(widget(dialog, "pending-status"))));
}
static GtkWidget *recover_from_list(GtkWidget *dialog, const gchar *title) {
  GList *children = gtk_container_get_children(GTK_CONTAINER(widget(dialog, "pending-list"))); GtkListBoxRow *row = NULL;
  for (GList *it = children; it; it = it->next) {
    CwcPending *pending = g_object_get_data(G_OBJECT(it->data), "pending");
    if (!g_strcmp0(i_cal_component_get_summary(pending->draft), title)) row = it->data;
  }
  g_list_free(children); g_assert_nonnull(row);
  gtk_list_box_select_row(GTK_LIST_BOX(widget(dialog, "pending-list")), row); gtk_button_clicked(GTK_BUTTON(widget(dialog, "pending-open"))); pump();
  GList *windows = gtk_window_list_toplevels(); GtkWidget *editor = NULL;
  for (GList *it = windows; it; it = it->next) if (named(it->data, "event-title")) { editor = it->data; break; }
  g_list_free(windows); g_assert_nonnull(editor); return g_object_ref(editor);
}
typedef struct { CwcSnapshot *snapshot; GError *error; gboolean done; } SnapshotLoad;
static void snapshot_loaded(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data) {
  SnapshotLoad *load = data; load->snapshot = cwc_snapshot_load_finish(result, &load->error); load->done = TRUE;
}
static CwcSnapshot *march_snapshot(void) {
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 3, 1, 0, 0, 0), end = g_date_time_add_months(start, 1);
  SnapshotLoad load = {0}; cwc_snapshot_load_async(g_date_time_to_unix(start), g_date_time_to_unix(end), "UTC", NULL, snapshot_loaded, &load);
  gint64 until = g_get_monotonic_time() + 15*G_USEC_PER_SEC;
  while (!load.done && g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
  g_assert_true(load.done); g_assert_no_error(load.error); return load.snapshot;
}
static void offline_recovery(void) {
  if (!g_getenv("CWC_TEST_DAV_CONTROL")) { g_test_skip("Requires the controlled CalDAV fixture"); return; }
  saves = 0; g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = cwc_calendar_create_dav(registry, "Offline integration", g_getenv("CWC_TEST_DAV_URL"), g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 3, 1, 9, 0, 0), end = g_date_time_add_hours(start, 1);
  g_autoptr(ICalComponent) comp = cwc_event_build("Existing online", start, end, FALSE, &error);
  g_assert_true(cwc_calendar_save(client, comp, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_autofree gchar *uid = g_strdup(i_cal_component_get_uid(comp));
  g_autoptr(ICalComponent) deleted = cwc_event_build("Delete after reconnect", start, end, FALSE, &error);
  g_assert_true(cwc_calendar_save(client, deleted, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_autofree gchar *deleted_uid = g_strdup(i_cal_component_get_uid(deleted));
  g_autoptr(GPtrArray) calendars = g_ptr_array_new(); CwcCalendar cal = {.uid=(gchar *)e_source_get_uid(source), .name="Offline calendar", .writable=TRUE};
  g_ptr_array_add(calendars, &cal); CwcSnapshot snapshot = {.calendars=calendars};
  g_autoptr(GPtrArray) events = query(client);
  server_control("stop");
  GtkWidget *editor = open_editor(&snapshot, NULL, start); set(editor, "event-title", "Created while offline");
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); failed_save(editor);
  editor = open_editor(&snapshot, by_uid(events, uid), NULL); set(editor, "event-title", "Edited while offline");
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); failed_save(editor);
  editor = open_editor(&snapshot, by_uid(events, deleted_uid), NULL); g_idle_add(confirm_delete, NULL);
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_REJECT); failed_save(editor);
  g_autoptr(GPtrArray) pending = cwc_outbox_list(NULL, &error); g_assert_no_error(error); g_assert_cmpuint(pending->len, ==, 3);
  g_autoptr(CwcSnapshot) offline = march_snapshot(); g_assert_cmpuint(offline->pending_count, ==, 3); guint visible = 0;
  for (guint i = 0; i < offline->events->len; i++) {
    CwcEvent *ev = offline->events->pdata[i]; if (g_strcmp0(ev->calendar_uid, e_source_get_uid(source))) continue;
    visible++; g_assert_nonnull(ev->pending_id); g_assert_cmpstr(i_cal_component_get_uid(ev->component), !=, deleted_uid);
  }
  g_assert_cmpuint(visible, ==, 2);
  GtkWidget *manager = cwc_pending_open(NULL, &snapshot, G_CALLBACK(saved), NULL); g_object_ref(manager); pending_count(manager, 3);
  const gchar *artifacts = g_getenv("CWC_TEST_ARTIFACTS");
  if (artifacts) {
    gint64 until = g_get_monotonic_time()+250000; while (g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
    gint width, height; gtk_window_get_size(GTK_WINDOW(manager), &width, &height);
    g_autoptr(GdkPixbuf) image = cwc_test_pixbuf_from_window(gtk_widget_get_window(manager), 0, 0, width, height);
    g_autofree gchar *path = g_build_filename(artifacts, "pending-changes.png", NULL); g_assert_true(gdk_pixbuf_save(image, path, "png", &error, NULL)); g_assert_no_error(error);
  }
  gtk_widget_destroy(manager); g_object_unref(manager);
  server_control("start"); remote_edit(client, uid, "Another client", "Room changed remotely");
  manager = cwc_pending_open(NULL, &snapshot, G_CALLBACK(saved), NULL); g_object_ref(manager); pending_count(manager, 3);
  editor = recover_from_list(manager, "Created while offline"); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); wait_saved(editor, 1); g_object_unref(editor); pending_count(manager, 2);
  editor = recover_from_list(manager, "Edited while offline"); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT);
  GtkWidget *conflict = wait_conflict(editor); choose(conflict, "conflict-apply"); wait_saved(editor, 2); g_object_unref(editor); pending_count(manager, 1);
  editor = recover_from_list(manager, "Delete after reconnect"); g_idle_add(confirm_delete, NULL); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_REJECT);
  wait_saved(editor, 3); g_object_unref(editor); pending_count(manager, 0);
  gtk_widget_destroy(manager); g_object_unref(manager);
  g_clear_pointer(&pending, g_ptr_array_unref); pending = cwc_outbox_list(NULL, &error); g_assert_no_error(error); g_assert_cmpuint(pending->len, ==, 0);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(client); g_assert_cmpuint(events->len, ==, 2);
  CwcEvent *event = by_uid(events, uid); g_assert_cmpstr(i_cal_component_get_summary(event->component), ==, "Edited while offline");
  g_assert_cmpstr(i_cal_component_get_location(event->component), ==, "Room changed remotely");
  gboolean created = FALSE;
  for (guint i = 0; i < events->len; i++) {
    event = events->pdata[i]; g_assert_cmpstr(i_cal_component_get_uid(event->component), !=, deleted_uid);
    if (!g_strcmp0(i_cal_component_get_summary(event->component), "Created while offline")) created = TRUE;
  }
  g_assert_true(created);
  g_clear_pointer(&offline, cwc_snapshot_free); offline = march_snapshot(); g_assert_cmpuint(offline->pending_count, ==, 0);
  for (guint i = 0; i < offline->events->len; i++) g_assert_null(((CwcEvent *)offline->events->pdata[i])->pending_id);
}
static void pending_discard(void) {
  g_autoptr(GError) error = NULL; g_autoptr(GPtrArray) empty = cwc_outbox_list(NULL, &error); g_assert_no_error(error); g_assert_cmpuint(empty->len, ==, 0);
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 3, 1, 9, 0, 0), end = g_date_time_add_hours(start, 1);
  CwcCalendar cal = {.uid="unavailable-source", .name="Unavailable test calendar", .writable=TRUE};
  g_autoptr(GPtrArray) calendars = g_ptr_array_new(); g_ptr_array_add(calendars, &cal); CwcSnapshot snapshot = {.calendars=calendars};
  for (guint i = 0; i < 2; i++) {
    CwcPending pending = {.calendar_uid=cal.uid, .create=TRUE, .scope=E_CAL_OBJ_MOD_ALL};
    pending.draft = cwc_event_build(i ? "Keep this draft" : "Discard this draft", start, end, FALSE, &error); g_assert_no_error(error);
    g_assert_true(cwc_outbox_store(NULL, &pending, &error)); g_assert_no_error(error); g_free(pending.id); g_object_unref(pending.draft);
  }
  GtkWidget *manager = cwc_pending_open(NULL, &snapshot, NULL, NULL); g_object_ref(manager); pending_count(manager, 2);
  GtkListBox *list = GTK_LIST_BOX(widget(manager, "pending-list")); gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, 0));
  for (guint attempt = 0; attempt < 2; attempt++) {
    gtk_button_clicked(GTK_BUTTON(widget(manager, "pending-discard"))); pump();
    GList *windows = gtk_window_list_toplevels(); GtkWidget *confirm = NULL;
    for (GList *it = windows; it; it = it->next) if (GTK_IS_MESSAGE_DIALOG(it->data)) confirm = it->data;
    g_list_free(windows); g_assert_nonnull(confirm); gtk_dialog_response(GTK_DIALOG(confirm), attempt ? GTK_RESPONSE_OK : GTK_RESPONSE_CANCEL); pump();
    pending_count(manager, attempt ? 1 : 2);
  }
  GtkWidget *editor = recover_from_list(manager, "Keep this draft");
  gtk_widget_destroy(manager); g_object_unref(manager); pump(); g_assert_false(gtk_widget_get_visible(editor)); g_object_unref(editor);
  g_clear_pointer(&empty, g_ptr_array_unref); empty = cwc_outbox_list(NULL, &error); g_assert_no_error(error); g_assert_cmpuint(empty->len, ==, 1);
  CwcPending *pending = empty->pdata[0]; g_assert_cmpstr(i_cal_component_get_summary(pending->draft), ==, "Keep this draft");
  g_assert_true(cwc_outbox_remove(NULL, pending->id, pending->generation, &error)); g_assert_no_error(error);
}
static void pending_views(void) {
  g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = cwc_calendar_create_local(registry, "Pending view test", NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  g_autoptr(GDateTime) start = g_date_time_new_local(2026, 3, 1, 9, 0, 0), end = g_date_time_add_hours(start, 1);
  g_autoptr(CwcPending) pending = g_new0(CwcPending, 1); pending->calendar_uid = e_source_dup_uid(source); pending->create = TRUE; pending->scope = E_CAL_OBJ_MOD_ALL;
  pending->draft = cwc_event_build("Visible pending draft", start, end, FALSE, &error); g_assert_no_error(error);
  g_assert_true(cwc_outbox_store(NULL, pending, &error)); g_assert_no_error(error);
  GtkApplication *app = test_application;
  GtkWidget *window = cwc_window_new(app); guint loads = 0; g_signal_connect(window, "calendar-loaded", G_CALLBACK(window_loaded), &loads);
  cwc_window_set_date(CWC_WINDOW(window), "2026-03-01"); gtk_widget_show_all(window);
  for (guint view = 0; view < 4; view++) {
    loads = 0; cwc_window_set_view(CWC_WINDOW(window), view); gint64 until = g_get_monotonic_time() + 10*G_USEC_PER_SEC; GtkWidget *button = NULL;
    while (g_get_monotonic_time() < until) {
      pump(); if (loads) button = event_widget(window, i_cal_component_get_uid(pending->draft));
      if (button && gtk_widget_get_realized(button)) break;
      g_usleep(1000);
    }
    g_assert_nonnull(button); CwcEvent *ev = g_object_get_data(G_OBJECT(button), "event"); g_assert_cmpstr(ev->pending_id, ==, pending->id);
    g_assert_nonnull(strstr(gtk_button_get_label(GTK_BUTTON(button)), g_dgettext(GETTEXT_PACKAGE,"Pending")));
    const gchar *artifacts = g_getenv("CWC_TEST_ARTIFACTS");
    if (artifacts) {
      gint64 frame = g_get_monotonic_time()+200000; while (g_get_monotonic_time() < frame) { pump(); g_usleep(1000); }
      gint width, height; gtk_window_get_size(GTK_WINDOW(window), &width, &height);
      g_autoptr(GdkPixbuf) pixbuf = cwc_test_pixbuf_from_window(gtk_widget_get_window(window), 0, 0, width, height);
      g_autofree gchar *name = g_strdup_printf("pending-view-%u.png", view), *path = g_build_filename(artifacts, name, NULL);
      g_assert_true(gdk_pixbuf_save(pixbuf, path, "png", &error, NULL)); g_assert_no_error(error);
    }
    /* Snapshot refresh can replace the layout while a screenshot pumps GTK. */
    until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
    do {pump();button=event_widget(window,i_cal_component_get_uid(pending->draft));if(button && gtk_widget_get_realized(button)) break;g_usleep(1000);} while(g_get_monotonic_time()<until);
    g_assert_nonnull(button);
    gtk_button_clicked(GTK_BUTTON(button)); pump(); GList *windows = gtk_window_list_toplevels(); GtkWidget *editor = NULL;
    for (GList *it = windows; it; it = it->next) if (named(it->data, "event-title")) editor = it->data;
    g_list_free(windows); g_assert_nonnull(editor); g_assert_cmpstr(get(editor, "event-title"), ==, "Visible pending draft");
    gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_CANCEL); pump();
  }
  /* A pending identifier opens independently of the visible date range. */
  loads = 0; cwc_window_set_date(CWC_WINDOW(window), "2026-06-01"); cwc_window_open_pending(CWC_WINDOW(window), pending->id);
  gint64 until = g_get_monotonic_time() + 10*G_USEC_PER_SEC; GtkWidget *editor = NULL;
  while (g_get_monotonic_time() < until) {
    pump(); GList *windows = gtk_window_list_toplevels();
    for (GList *it = windows; it; it = it->next) if (named(it->data, "event-title")) editor = it->data;
    g_list_free(windows); if (editor) break; g_usleep(1000);
  }
  g_assert_nonnull(editor); g_assert_cmpstr(get(editor, "event-title"), ==, "Visible pending draft"); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_CANCEL);
  cwc_window_set_date(CWC_WINDOW(window), "2026-03-01");
  g_assert_true(cwc_outbox_remove(NULL, pending->id, pending->generation, &error)); g_assert_no_error(error);
  until = g_get_monotonic_time() + 10*G_USEC_PER_SEC;
  while (g_get_monotonic_time() < until) { pump(); if (loads && !event_widget(window, i_cal_component_get_uid(pending->draft))) break; g_usleep(1000); }
  g_assert_null(event_widget(window, i_cal_component_get_uid(pending->draft))); gtk_widget_destroy(window); pump();
}
static void future_recovery(void) {
  saves = 0; g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  g_autoptr(ESource) source = cwc_calendar_create_local(registry, "Future recovery", NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 3, 1, 9, 0, 0), end = g_date_time_add_hours(start, 1);
  g_autoptr(ICalComponent) comp = cwc_event_build("Series before recovery", start, end, FALSE, &error); g_assert_no_error(error);
  ICalRecurrence *rule = i_cal_recurrence_new_from_string("FREQ=WEEKLY;COUNT=4"); g_autoptr(ICalProperty) property = i_cal_property_new_rrule(rule); g_object_unref(rule); i_cal_component_add_property(comp, property);
  g_assert_true(cwc_calendar_save(client, comp, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) events = query(client); g_autoptr(CwcEditVersion) version = cwc_calendar_edit_version(client, day(events, 8)->component, E_CAL_OBJ_MOD_THIS_AND_FUTURE, NULL, &error); g_assert_no_error(error);
  g_autoptr(CwcPending) pending = g_new0(CwcPending, 1); pending->calendar_uid = e_source_dup_uid(source); pending->scope = E_CAL_OBJ_MOD_THIS_AND_FUTURE;
  pending->base = i_cal_component_clone(version->component); pending->draft = i_cal_component_clone(version->component); pending->revision = g_strdup(version->revision); i_cal_component_set_summary(pending->draft, "Resumed future series");
  g_assert_true(cwc_outbox_store(NULL, pending, &error)); g_assert_no_error(error); g_assert_true(cwc_future_prepare(client, pending, NULL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GKeyFile) key = g_key_file_new(); g_assert_true(g_key_file_load_from_data(key, pending->split_plan, -1, G_KEY_FILE_NONE, &error)); g_assert_no_error(error);
  g_autofree gchar *text = g_key_file_get_string(key, "Split", "new-desired", &error); g_assert_no_error(error);
  g_autoptr(ICalComponent) body = i_cal_component_new_from_string(text); g_assert_true(cwc_calendar_family_write(client, pending->id, body, NULL, NULL, &error)); g_assert_no_error(error);
  CwcCalendar calendar = {.uid=(gchar *)e_source_get_uid(source), .name="Recovery calendar", .writable=TRUE}; g_autoptr(GPtrArray) calendars = g_ptr_array_new(); g_ptr_array_add(calendars, &calendar); CwcSnapshot snapshot = {.calendars=calendars};
  GtkWidget *editor = cwc_editor_recover(NULL, &snapshot, pending, G_CALLBACK(saved), NULL); g_object_ref(editor); pump();
  g_assert_false(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(editor), GTK_RESPONSE_REJECT))); g_assert_false(gtk_widget_get_sensitive(widget(editor, "event-scope")));
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_REJECT); pump(); g_assert_cmpuint(saves, ==, 0);
  gtk_combo_box_set_active(GTK_COMBO_BOX(widget(editor, "event-scope")), 1); g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(widget(editor, "event-scope"))), ==, 2);
  const gchar *artifacts = g_getenv("CWC_TEST_ARTIFACTS");
  if (artifacts) {
    gint64 until = g_get_monotonic_time()+200000; while (g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
    gint width, height; gtk_window_get_size(GTK_WINDOW(editor), &width, &height);
    g_autoptr(GdkPixbuf) image = cwc_test_pixbuf_from_window(gtk_widget_get_window(editor), 0, 0, width, height);
    g_autofree gchar *path = g_build_filename(artifacts, "future-recovery.png", NULL); g_assert_true(gdk_pixbuf_save(image, path, "png", &error, NULL)); g_assert_no_error(error);
  }
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); wait_saved(editor, 1); g_object_unref(editor);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(client); g_assert_cmpuint(events->len, ==, 4);
  g_assert_cmpstr(i_cal_component_get_summary(day(events, 8)->component), ==, "Resumed future series");
  g_assert_null(cwc_outbox_read(NULL, pending->id, &error)); g_assert_error(error, G_FILE_ERROR, G_FILE_ERROR_NOENT);
}
static GtkWidget *alarm_dialog(void) {
  pump(); GList *windows = gtk_window_list_toplevels(); GtkWidget *found = NULL;
  for (GList *it = windows; it; it = it->next) if (!g_strcmp0(gtk_widget_get_name(it->data), "alarm-dialog")) found = it->data;
  g_list_free(windows); g_assert_nonnull(found); return found;
}
static GtkWidget *alarm_row(GtkWidget *editor, guint index) {
  GtkWidget *row = GTK_WIDGET(gtk_list_box_get_row_at_index(GTK_LIST_BOX(widget(editor, "alarm-list")), index)); g_assert_nonnull(row); return row;
}
static void alarm_count(GtkWidget *editor, guint count) {
  GList *rows = gtk_container_get_children(GTK_CONTAINER(widget(editor, "alarm-list"))); g_assert_cmpuint(g_list_length(rows), ==, count); g_list_free(rows);
}
static CwcAlarm *default_alarm_from_editor(GtkWidget *editor) {
  gtk_notebook_set_current_page(GTK_NOTEBOOK(widget(editor,"event-pages")),1);pump();
  g_autofree gchar *text=raw(editor);g_autoptr(ICalComponent) comp=i_cal_component_new_from_string(text);
  g_assert_nonnull(comp);g_assert_cmpint(i_cal_component_count_components(comp,I_CAL_VALARM_COMPONENT),==,1);
  g_autoptr(ICalComponent) alarm=i_cal_component_get_first_component(comp,I_CAL_VALARM_COMPONENT);g_autoptr(GError) error=NULL;CwcAlarm *spec=cwc_alarm_read(alarm,&error);g_assert_no_error(error);g_assert_nonnull(spec);g_assert_cmpint(spec->repeat,==,0);
  gtk_notebook_set_current_page(GTK_NOTEBOOK(widget(editor,"event-pages")),0);pump();return spec;
}
static void default_reminders(void) {
  g_autoptr(GError) error=NULL;g_autoptr(CwcPreferences) preferences=cwc_preferences_new("/usr/bin/true");
  g_assert_true(cwc_preferences_set_timed_reminder(preferences,15,&error));g_assert_true(cwc_preferences_set_all_day_reminder(preferences,540,&error));g_assert_no_error(error);
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) source=cwc_calendar_create_local(registry,"Default reminders",NULL,&error);g_assert_no_error(error);
  CwcCalendar calendar={.uid=(gchar *)e_source_get_uid(source),.name="Default reminders",.writable=TRUE};g_autoptr(GPtrArray) calendars=g_ptr_array_new();g_ptr_array_add(calendars,&calendar);CwcSnapshot snapshot={.calendars=calendars};
  g_autoptr(GDateTime) date=g_date_time_new_local(2026,3,1,9,0,0);GtkWidget *editor=open_editor(&snapshot,NULL,date);set(editor,"event-title","Default reminder");alarm_count(editor,1);
  g_autoptr(CwcAlarm) timed=default_alarm_from_editor(editor);g_assert_cmpint(timed->anchor,==,CWC_ALARM_START);g_assert_cmpint(timed->offset,==,-900);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(editor,"event-all-day")),TRUE);g_autoptr(CwcAlarm) all_day=default_alarm_from_editor(editor);g_assert_cmpint(all_day->offset,==,9*3600);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(editor,"event-all-day")),FALSE);g_autoptr(CwcAlarm) again=default_alarm_from_editor(editor);g_assert_cmpint(again->offset,==,-900);
  gtk_button_clicked(GTK_BUTTON(widget(alarm_row(editor,0),"alarm-remove")));alarm_count(editor,0);gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(editor,"event-all-day")),TRUE);alarm_count(editor,0);
  gtk_widget_destroy(editor);g_object_unref(editor);
  g_assert_true(cwc_preferences_set_timed_reminder(preferences,30,&error));g_assert_true(cwc_preferences_set_all_day_reminder(preferences,8*60+15,&error));g_assert_no_error(error);
  editor=open_editor(&snapshot,NULL,date);set(editor,"event-title","Configured reminder");g_autoptr(CwcAlarm) configured=default_alarm_from_editor(editor);g_assert_cmpint(configured->offset,==,-1800);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(editor,"event-all-day")),TRUE);g_autoptr(CwcAlarm) morning=default_alarm_from_editor(editor);g_assert_cmpint(morning->offset,==,495*60);
  gtk_widget_destroy(editor);g_object_unref(editor);
  g_assert_true(cwc_preferences_set_timed_reminder(preferences,15,NULL));g_assert_true(cwc_preferences_set_all_day_reminder(preferences,540,NULL));
}
static void alarm_fields(void) {
  saves = 0; g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  const gchar *url = g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source = url ? cwc_calendar_create_dav(registry, "Reminder editor", url, g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error) : cwc_calendar_create_local(registry, "Reminder editor", NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  g_autoptr(GDateTime) start = g_date_time_new_utc(2026, 3, 1, 9, 0, 0), end = g_date_time_add_hours(start, 1);
  g_autoptr(ICalComponent) component = cwc_event_build("Reminder form", start, end, FALSE, &error); g_assert_no_error(error);
  g_autoptr(ICalComponent) display = i_cal_component_new_from_string("BEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER;RELATED=END;X-KEEP=parameter:-PT15M\r\nREPEAT:2\r\nDURATION:PT30S\r\nDESCRIPTION;LANGUAGE=zh-CN:会议\\n提醒\r\nX-KEEP:reminder-payload\r\nEND:VALARM\r\n");
  g_autoptr(ICalComponent) audio = i_cal_component_new_from_string("BEGIN:VALARM\r\nACTION:AUDIO\r\nTRIGGER:-P1D\r\nATTACH:https://example.org/sound.ogg\r\nX-KEEP:audio-payload\r\nEND:VALARM\r\n");
  i_cal_component_add_component(component, display); i_cal_component_add_component(component, audio);
  g_assert_true(cwc_calendar_save(client, component, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) events = query(client); CwcEvent *event = by_uid(events, i_cal_component_get_uid(component)); g_assert_nonnull(event);
  CwcCalendar calendar = {.uid=(gchar *)e_source_get_uid(source), .name="Reminder calendar", .writable=TRUE};
  g_autoptr(GPtrArray) calendars = g_ptr_array_new(); g_ptr_array_add(calendars, &calendar); CwcSnapshot snapshot = {.calendars=calendars};
  GtkWidget *editor = open_editor(&snapshot, event, NULL); alarm_count(editor, 2);
  gtk_button_clicked(GTK_BUTTON(widget(alarm_row(editor, 0), "alarm-edit"))); GtkWidget *form = alarm_dialog();
  g_assert_null(named(form,"alarm-action"));g_assert_null(named(form,"alarm-summary"));g_assert_null(named(form,"alarm-recipients"));
  g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(widget(form, "alarm-anchor"))), ==, CWC_ALARM_END);
  g_assert_cmpint(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(widget(form, "alarm-offset"))), ==, 15);
  gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "alarm-anchor")), CWC_ALARM_ABSOLUTE); set(form, "alarm-absolute", "2026-02-30 10:00:00");
  gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_ACCEPT); pump(); g_assert_true(gtk_widget_get_visible(form)); g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(form, "alarm-error"))), !=, "");
  gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_CANCEL); alarm_count(editor, 2);
  gtk_button_clicked(GTK_BUTTON(widget(alarm_row(editor, 0), "alarm-edit"))); form = alarm_dialog();
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(form, "alarm-offset")), 45); gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(form, "alarm-repeat")), 3); gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(form, "alarm-interval")), 60);
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(form, "alarm-description"))), "Updated\n会议提醒", -1);
  const gchar *artifacts = g_getenv("CWC_TEST_ARTIFACTS");
  if (artifacts) {
    gint64 until = g_get_monotonic_time()+200000; while (g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
    gint width, height; gtk_window_get_size(GTK_WINDOW(form), &width, &height); g_autoptr(GdkPixbuf) image = cwc_test_pixbuf_from_window(gtk_widget_get_window(form), 0, 0, width, height);
    g_autofree gchar *path = g_build_filename(artifacts, "reminder-editor.png", NULL); g_assert_true(gdk_pixbuf_save(image, path, "png", &error, NULL)); g_assert_no_error(error);
  }
  gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_ACCEPT); pump(); alarm_count(editor, 2);
  gtk_button_clicked(GTK_BUTTON(widget(editor, "alarm-add"))); form = alarm_dialog(); gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "alarm-anchor")), CWC_ALARM_ABSOLUTE); set(form, "alarm-absolute", "2026-03-01 08:00:00"); gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_ACCEPT); pump(); alarm_count(editor, 3);
  gtk_button_clicked(GTK_BUTTON(widget(editor, "alarm-add"))); form = alarm_dialog(); gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_CANCEL); alarm_count(editor, 3);
  gtk_button_clicked(GTK_BUTTON(widget(alarm_row(editor, 1), "alarm-edit"))); pump();
  g_assert_cmpint(gtk_notebook_get_current_page(GTK_NOTEBOOK(widget(editor, "event-pages"))), ==, 1);
  g_autofree gchar *text = raw(editor); g_assert_nonnull(strstr(text, "audio-payload")); g_autoptr(ICalComponent) serialized_alarm_event=i_cal_component_new_from_string(text);
  g_autoptr(ICalComponent) serialized_alarm=i_cal_component_get_first_component(serialized_alarm_event,I_CAL_VALARM_COMPONENT);
  g_autoptr(CwcAlarm) serialized_spec=cwc_alarm_read(serialized_alarm,&error);g_assert_no_error(error);
  g_assert_cmpint(serialized_spec->anchor,==,CWC_ALARM_END);g_assert_cmpint(serialized_spec->offset,==,-2700);
  g_assert_cmpint(serialized_spec->repeat,==,3);g_assert_cmpint(serialized_spec->interval,==,60);
  g_assert_cmpstr(serialized_spec->description,==,"Updated\n会议提醒");
  gchar *tail = g_strrstr(text, "END:VEVENT"); g_assert_nonnull(tail); *tail = 0;
  g_autofree gchar *with_email = g_strconcat(text, "BEGIN:VALARM\r\nACTION:EMAIL\r\nTRIGGER:-PT5M\r\nSUMMARY:Email reminder\r\nDESCRIPTION:Message\r\nATTENDEE:mailto:test@example.org\r\nX-KEEP:email-payload\r\nEND:VALARM\r\nEND:VEVENT\r\n", NULL);
  set_raw(editor, with_email); gtk_notebook_set_current_page(GTK_NOTEBOOK(widget(editor, "event-pages")), 0); pump(); alarm_count(editor, 4);
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); wait_saved(editor, 1); g_object_unref(editor);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(client); event = by_uid(events, i_cal_component_get_uid(component)); g_assert_nonnull(event); g_assert_cmpint(i_cal_component_count_components(event->component, I_CAL_VALARM_COMPONENT), ==, 4);
  g_autofree gchar *stored = i_cal_component_as_ical_string(event->component); g_assert_nonnull(strstr(stored, "audio-payload")); g_assert_nonnull(strstr(stored, "email-payload")); g_assert_nonnull(strstr(stored, "X-KEEP=parameter")); g_assert_nonnull(strstr(stored, "LANGUAGE=zh-CN"));
  editor = open_editor(&snapshot, event, NULL); gtk_button_clicked(GTK_BUTTON(widget(alarm_row(editor, 0), "alarm-remove"))); alarm_count(editor, 3); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_CANCEL); g_object_unref(editor);
  editor = open_editor(&snapshot, event, NULL); alarm_count(editor, 4); gtk_button_clicked(GTK_BUTTON(widget(alarm_row(editor, 0), "alarm-remove"))); gtk_button_clicked(GTK_BUTTON(widget(alarm_row(editor, 0), "alarm-remove"))); alarm_count(editor, 2);
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); wait_saved(editor, 2); g_object_unref(editor);
  g_clear_pointer(&events, g_ptr_array_unref); events = query(client); event = by_uid(events, i_cal_component_get_uid(component)); g_assert_cmpint(i_cal_component_count_components(event->component, I_CAL_VALARM_COMPONENT), ==, 2);
  editor = open_editor(&snapshot, event, NULL); gtk_button_clicked(GTK_BUTTON(widget(editor, "alarm-add"))); form = alarm_dialog(); g_object_ref(form);
  cwc_alarm_editor_set_component(CWC_ALARM_EDITOR(widget(editor, "event-reminders")), event->component); gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_ACCEPT); pump(); g_assert_true(gtk_widget_get_visible(form)); g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(form, "alarm-error"))), !=, "");
  gtk_widget_destroy(editor); g_object_unref(editor); pump(); g_assert_false(gtk_widget_get_visible(form)); g_object_unref(form);
  calendar.writable = FALSE; editor = open_editor(&snapshot, event, NULL); g_assert_false(gtk_widget_is_sensitive(widget(editor, "alarm-add"))); gtk_widget_destroy(editor); g_object_unref(editor);
}
static GtkWidget *repeat_dialog(void) {
  pump(); GList *windows = gtk_window_list_toplevels(); GtkWidget *found = NULL;
  for (GList *it = windows; it; it = it->next) if (!g_strcmp0(gtk_widget_get_name(it->data), "repeat-dialog")) found = it->data;
  g_list_free(windows); g_assert_nonnull(found); return found;
}
static GPtrArray *query_uid(ECalClient *client, const gchar *uid, gint from_year, gint from_month, gint to_year, gint to_month) {
  g_autoptr(GDateTime) from = g_date_time_new_utc(from_year, from_month, 1, 0, 0, 0), to = g_date_time_new_utc(to_year, to_month, 1, 0, 0, 0);
  g_autoptr(GError) error = NULL; GPtrArray *events = cwc_calendar_query(client, g_date_time_to_unix(from), g_date_time_to_unix(to), NULL, &error); g_assert_no_error(error);
  for (guint i = events->len; i > 0; i--) if (g_strcmp0(i_cal_component_get_uid(((CwcEvent *)events->pdata[i-1])->component), uid)) g_ptr_array_remove_index(events, i-1);
  return events;
}
static void recurrence_fields(void) {
  saves = 0; g_autoptr(GError) error = NULL; g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  const gchar *url = g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source = url ? cwc_calendar_create_dav(registry, "Recurrence editor", url, g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error) : cwc_calendar_create_local(registry, "Recurrence editor", NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  CwcCalendar calendar = {.uid=(gchar *)e_source_get_uid(source), .name="Recurrence calendar", .writable=TRUE}; g_autoptr(GPtrArray) calendars = g_ptr_array_new(); g_ptr_array_add(calendars, &calendar); CwcSnapshot snapshot = {.calendars=calendars};
  g_autoptr(GDateTime) date = g_date_time_new_utc(2026, 3, 2, 9, 0, 0);
  GtkWidget *editor = open_editor(&snapshot, NULL, date); set(editor, "event-title", "Recurrence form"); set(editor, "event-zone", "America/New_York");
  set(editor, "event-repeat", "FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1;COUNT=5");
  gtk_notebook_set_current_page(GTK_NOTEBOOK(widget(editor, "event-pages")), 1); g_autofree gchar *text = raw(editor); gchar *tail = g_strrstr(text, "END:VEVENT"); g_assert_nonnull(tail); *tail = 0;
  g_autofree gchar *extra = g_strconcat(text, "RDATE:20260303T140000Z\r\nEXDATE:20260304T140000Z\r\nX-KEEP:recurrence-payload\r\nEND:VEVENT\r\n", NULL);
  GString *parameterized = g_string_new(extra); gchar *rule = strstr(parameterized->str, "RRULE:"); g_assert_nonnull(rule); g_string_insert(parameterized, rule-parameterized->str+5, ";X-KEEP=rule"); set_raw(editor, parameterized->str); g_string_free(parameterized, TRUE);
  gtk_notebook_set_current_page(GTK_NOTEBOOK(widget(editor, "event-pages")), 0); pump();
  g_autofree gchar *before = g_strdup(get(editor, "event-repeat")); gtk_button_clicked(GTK_BUTTON(widget(editor, "event-repeat-configure"))); GtkWidget *form = repeat_dialog();
  g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(widget(form, "repeat-frequency"))), ==, CWC_REPEAT_CUSTOM); gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_ACCEPT); pump(); g_assert_cmpstr(get(editor, "event-repeat"), ==, before);
  gtk_button_clicked(GTK_BUTTON(widget(editor, "event-repeat-configure"))); form = repeat_dialog(); gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "repeat-frequency")), CWC_REPEAT_WEEKLY); gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(form, "repeat-day-2")), TRUE);
  gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "repeat-end")), CWC_REPEAT_UNTIL); set(form, "repeat-until", "2026-02-30"); gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_ACCEPT); pump(); g_assert_true(gtk_widget_get_visible(form)); g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(form, "repeat-error"))), !=, ""); gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_CANCEL); g_assert_cmpstr(get(editor, "event-repeat"), ==, before);
  gtk_button_clicked(GTK_BUTTON(widget(editor, "event-repeat-configure"))); form = repeat_dialog(); gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "repeat-frequency")), CWC_REPEAT_WEEKLY); gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(form, "repeat-day-2")), TRUE); gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "repeat-week-start")), 6);
  gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "repeat-end")), CWC_REPEAT_COUNT); gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(form, "repeat-count")), 5);
  const gchar *artifacts = g_getenv("CWC_TEST_ARTIFACTS"); if (artifacts) {
    gint64 until = g_get_monotonic_time()+200000; while (g_get_monotonic_time() < until) { pump(); g_usleep(1000); }
    gint width, height; gtk_window_get_size(GTK_WINDOW(form), &width, &height); g_autoptr(GdkPixbuf) image = cwc_test_pixbuf_from_window(gtk_widget_get_window(form), 0, 0, width, height);
    g_autofree gchar *path = g_build_filename(artifacts, "recurrence-editor.png", NULL); g_assert_true(gdk_pixbuf_save(image, path, "png", &error, NULL)); g_assert_no_error(error);
  }
  gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_ACCEPT); pump(); g_assert_nonnull(strstr(get(editor, "event-repeat"), "BYDAY=MO,WE"));
  gtk_notebook_set_current_page(GTK_NOTEBOOK(widget(editor, "event-pages")), 1); g_autofree gchar *draft = raw(editor); g_autoptr(ICalComponent) parsed = i_cal_component_new_from_string(draft); g_autofree gchar *uid = g_strdup(i_cal_component_get_uid(parsed)); g_assert_nonnull(strstr(draft, "X-KEEP=rule"));
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); wait_saved(editor, 1); g_object_unref(editor);
  g_autoptr(GPtrArray) events = query_uid(client, uid, 2026, 3, 2026, 4); g_assert_cmpuint(events->len, ==, 5);
  const gint days[] = {2, 3, 9, 11, 16}; for (guint i = 0; i < G_N_ELEMENTS(days); i++) g_assert_nonnull(day(events, days[i]));
  editor = open_editor(&snapshot, day(events, 9), NULL); g_assert_false(gtk_widget_get_sensitive(widget(editor, "event-repeat-configure")));
  gtk_combo_box_set_active(GTK_COMBO_BOX(widget(editor, "event-scope")), 1); wait_scope(editor); gtk_button_clicked(GTK_BUTTON(widget(editor, "event-repeat-configure"))); form = repeat_dialog();
  gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "repeat-frequency")), CWC_REPEAT_DAILY); gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "repeat-end")), CWC_REPEAT_UNTIL);
  GtkWidget *date_button = widget(form, "repeat-date-button"); gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(date_button), TRUE); pump(); GtkWidget *popover = GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(date_button))), *cal = widget(popover, "repeat-calendar");
  cwc_date_calendar_select_month(CWC_DATE_CALENDAR(cal), 2, 2026); cwc_date_calendar_select_day(CWC_DATE_CALENDAR(cal), 8); gtk_button_clicked(GTK_BUTTON(widget(popover, "repeat-use-date")));
  gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_ACCEPT); pump(); g_assert_nonnull(strstr(get(editor, "event-repeat"), "UNTIL=20260309T035959Z")); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); wait_saved(editor, 2); g_object_unref(editor);
  g_clear_pointer(&events, g_ptr_array_unref); events = query_uid(client, uid, 2026, 3, 2026, 4); g_assert_cmpuint(events->len, ==, 6); g_assert_nonnull(day(events, 8));
  editor = open_editor(&snapshot, day(events, 2), NULL); gtk_combo_box_set_active(GTK_COMBO_BOX(widget(editor, "event-scope")), 1); wait_scope(editor);
  gtk_button_clicked(GTK_BUTTON(widget(editor, "event-repeat-configure"))); form = repeat_dialog(); gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "repeat-frequency")), CWC_REPEAT_MONTHLY); gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "repeat-monthly")), CWC_REPEAT_MONTH_LAST_DAY);
  gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_ACCEPT); pump(); g_assert_true(gtk_widget_get_visible(form));
  gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "repeat-monthly")), CWC_REPEAT_MONTH_WEEKDAY); gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "repeat-end")), CWC_REPEAT_COUNT); gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(form, "repeat-count")), 3);
  gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_ACCEPT); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); wait_saved(editor, 3); g_object_unref(editor);
  g_clear_pointer(&events, g_ptr_array_unref); events = query_uid(client, uid, 2026, 3, 2026, 6); g_assert_cmpuint(events->len, ==, 4);
  for (guint i = 0; i < events->len; i++) { CwcEvent *event = events->pdata[i]; g_autofree gchar *body = i_cal_component_as_ical_string(event->component); g_assert_nonnull(strstr(body, "X-KEEP:recurrence-payload")); }
  editor = open_editor(&snapshot, NULL, date); set(editor, "event-title", "Leap-day yearly"); set(editor, "event-start", "2028-02-29"); set(editor, "event-end", "2028-03-01"); gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(editor, "event-all-day")), TRUE);
  gtk_button_clicked(GTK_BUTTON(widget(editor, "event-repeat-configure"))); form = repeat_dialog(); gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "repeat-frequency")), CWC_REPEAT_YEARLY); gtk_combo_box_set_active(GTK_COMBO_BOX(widget(form, "repeat-end")), CWC_REPEAT_COUNT); gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(form, "repeat-count")), 3); gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_ACCEPT);
  gtk_notebook_set_current_page(GTK_NOTEBOOK(widget(editor, "event-pages")), 1); g_clear_pointer(&draft, g_free); draft = raw(editor); g_clear_object(&parsed); parsed = i_cal_component_new_from_string(draft); g_autofree gchar *year_uid = g_strdup(i_cal_component_get_uid(parsed)); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); wait_saved(editor, 4); g_object_unref(editor);
  g_clear_pointer(&events, g_ptr_array_unref); events = query_uid(client, year_uid, 2028, 2, 2037, 3); g_assert_cmpuint(events->len, ==, 3);
  for (guint i = 0; i < events->len; i++) { CwcEvent *event = events->pdata[i]; g_autoptr(ICalTime) start = i_cal_component_get_dtstart(event->component); g_assert_cmpint(i_cal_time_get_year(start), ==, 2028+4*i); g_assert_true(event->all_day); }
  editor = open_editor(&snapshot, NULL, date); gtk_button_clicked(GTK_BUTTON(widget(editor, "event-repeat-configure"))); form = repeat_dialog(); g_object_ref(form);
  set(editor, "event-title", "Changed during dialog"); gtk_dialog_response(GTK_DIALOG(form), GTK_RESPONSE_ACCEPT); pump(); g_assert_true(gtk_widget_get_visible(form)); g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(form, "repeat-error"))), !=, ""); gtk_widget_destroy(editor); g_object_unref(editor); pump(); g_assert_false(gtk_widget_get_visible(form)); g_object_unref(form);
  calendar.writable = FALSE; editor = open_editor(&snapshot, events->pdata[0], NULL); g_assert_false(gtk_widget_is_sensitive(widget(editor, "event-repeat-configure"))); gtk_widget_destroy(editor); g_object_unref(editor);
}
static void category_text(GtkWidget *dialog, guint index, const gchar *value) {
  g_autofree gchar *name = g_strdup_printf("event-category-%u", index);
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog, name))), value, -1);
}
static void choice(GtkWidget *dialog, const gchar *name, const gchar *value) {
  g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(dialog, name)), value));
}
static void check_detail(ICalComponent *component, ICalPropertyKind kind, const gchar *value) {
  g_autofree gchar *read = cwc_detail_value(component, kind); g_assert_cmpstr(read, ==, value);
}
static void detail_form(void) {
  saves = 0; g_autoptr(GError) error = NULL;
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  const gchar *url = g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source = url ? cwc_calendar_create_dav(registry, "Detail integration", url, g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error) : cwc_calendar_create_local(registry, "Detail integration", NULL, &error); g_assert_no_error(error);
  g_autoptr(ECalClient) client = cwc_calendar_connect(source, NULL, &error); g_assert_no_error(error);
  g_autoptr(ICalComponent) component = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:detail-form\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nSUMMARY:Detail fixture\r\nSTATUS;X-STATUS=keep:X-REVIEW\r\nCLASS;X-CLASS=keep:CONFIDENTIAL\r\nTRANSP;X-TIME=keep:TRANSPARENT\r\nPRIORITY;X-LEVEL=keep:9\r\nCATEGORIES;LANGUAGE=zh;X-CATEGORY=first:研究\\nA\r\nCATEGORIES;LANGUAGE=en;X-CATEGORY=second:work\r\nX-KEEP:payload\r\nEND:VEVENT\r\n");
  g_assert_true(cwc_calendar_save_revision(client, component, TRUE, E_CAL_OBJ_MOD_ALL, NULL, NULL, &error)); g_assert_no_error(error);
  g_autoptr(GPtrArray) calendars = g_ptr_array_new(); CwcCalendar calendar = {.uid=(gchar *)e_source_get_uid(source), .name="Details", .writable=TRUE}; g_ptr_array_add(calendars, &calendar); CwcSnapshot snapshot = {.calendars=calendars};
  g_autoptr(CwcFamily) remote_details = cwc_calendar_family_read(client, "detail-form", NULL, &error); g_assert_no_error(error);
  g_autofree gchar *server_text = i_cal_component_as_ical_string(remote_details->calendar); g_test_message("Server detail fixture: %s", server_text);
  ICalComponent *direct = NULL; g_assert_true(e_cal_client_get_object_sync(client, "detail-form", NULL, &direct, NULL, &error));
  g_autofree gchar *direct_text = i_cal_component_as_ical_string(direct); g_test_message("Direct detail fixture: %s", direct_text); g_object_unref(direct);
  g_autoptr(GPtrArray) events = query_uid(client, "detail-form", 2026, 3, 2026, 4); g_assert_cmpuint(events->len, ==, 1);
  g_autofree gchar *fixture_text = i_cal_component_as_ical_string(((CwcEvent *)events->pdata[0])->component);
  g_test_message("Detail fixture: %s", fixture_text);
  GtkWidget *editor = open_editor(&snapshot, events->pdata[0], NULL);
  g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget(editor, "event-status"))), ==, "preserve");
  g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget(editor, "event-privacy"))), ==, "CONFIDENTIAL");
  g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget(editor, "event-priority"))), ==, "9");
  set(editor, "event-title", "Details preserved");
  GtkNotebook *pages = GTK_NOTEBOOK(widget(editor, "event-pages")); gtk_notebook_set_current_page(pages, 1); g_autofree gchar *text = raw(editor);
  g_assert_nonnull(strstr(text, "X-STATUS=keep:X-REVIEW")); g_assert_nonnull(strstr(text, "X-CATEGORY=first")); g_assert_nonnull(strstr(text, "X-CATEGORY=second"));
  gtk_notebook_set_current_page(pages, 0); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); wait_saved(editor, 1); g_object_unref(editor);
  g_autoptr(CwcFamily) first_saved = cwc_calendar_family_read(client, "detail-form", NULL, &error); g_assert_no_error(error);
  g_autofree gchar *first_receipt = e_cal_util_component_dup_x_property(first_saved->family->pdata[0], "X-CWC-OPERATION-ID"); g_assert_nonnull(first_receipt);
  g_autofree gchar *first_saved_text = i_cal_component_as_ical_string(first_saved->calendar); g_assert_null(strstr(first_saved_text, "X-CWC-PENDING-"));
  g_clear_pointer(&events, g_ptr_array_unref); events = query_uid(client, "detail-form", 2026, 3, 2026, 4);
  editor = open_editor(&snapshot, events->pdata[0], NULL); pages = GTK_NOTEBOOK(widget(editor, "event-pages"));
  choice(editor, "event-status", "CONFIRMED"); choice(editor, "event-privacy", "PRIVATE"); choice(editor, "event-availability", "OPAQUE"); choice(editor, "event-priority", "1");
  category_text(editor, 0, "学术\n讨论"); gtk_button_clicked(GTK_BUTTON(widget(editor, "event-category-1-remove"))); gtk_button_clicked(GTK_BUTTON(widget(editor, "event-category-add"))); category_text(editor, 2, "new,extra");
  gtk_notebook_set_current_page(pages, 1); g_clear_pointer(&text, g_free); text = raw(editor);
  g_assert_nonnull(strstr(text, "X-CATEGORY=first")); g_assert_null(strstr(text, "X-CATEGORY=second")); g_assert_nonnull(strstr(text, "CATEGORIES:new")); g_assert_nonnull(strstr(text, "CATEGORIES:extra"));
  g_autoptr(ICalComponent) raw_component = i_cal_component_new_from_string(text);
  i_cal_component_set_status(raw_component, I_CAL_STATUS_TENTATIVE);
  g_autoptr(ICalProperty) privacy = i_cal_component_get_first_property(raw_component, I_CAL_CLASS_PROPERTY); i_cal_property_set_class(privacy, I_CAL_CLASS_PUBLIC);
  g_autofree gchar *updated = i_cal_component_as_ical_string(raw_component); set_raw(editor, updated); gtk_notebook_set_current_page(pages, 0);
  g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget(editor, "event-status"))), ==, "TENTATIVE");
  g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget(editor, "event-privacy"))), ==, "PUBLIC");
  category_text(editor, 0, "invalid\001"); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); pump(); g_assert_true(gtk_widget_get_visible(editor)); g_assert_cmpuint(saves, ==, 1); g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(editor, "event-error"))), !=, "");
  category_text(editor, 0, "学术\n讨论"); gtk_notebook_set_current_page(pages, 1); gtk_notebook_set_current_page(pages, 0);
  gtk_expander_set_expanded(GTK_EXPANDER(widget(editor, "event-details")), TRUE); pump();
  gint64 frame = g_get_monotonic_time()+250000; while (g_get_monotonic_time() < frame) { pump(); g_usleep(1000); }
  GtkWidget *scroll = gtk_widget_get_ancestor(widget(editor, "event-details"), GTK_TYPE_SCROLLED_WINDOW); GtkAdjustment *adjustment = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll)); gtk_adjustment_set_value(adjustment, gtk_adjustment_get_upper(adjustment)-gtk_adjustment_get_page_size(adjustment));
  frame = g_get_monotonic_time()+250000; while (g_get_monotonic_time() < frame) { pump(); g_usleep(1000); }
  const gchar *artifacts = g_getenv("CWC_TEST_ARTIFACTS"); if (artifacts) {
    gint width, height; gtk_window_get_size(GTK_WINDOW(editor), &width, &height); g_autoptr(GdkPixbuf) image = cwc_test_pixbuf_from_window(gtk_widget_get_window(editor), 0, 0, width, height);
    g_autofree gchar *path = g_build_filename(artifacts, "event-details.png", NULL); g_assert_true(gdk_pixbuf_save(image, path, "png", &error, NULL)); g_assert_no_error(error);
  }
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); wait_saved(editor, 2); g_object_unref(editor);
  g_autoptr(CwcFamily) second_saved = cwc_calendar_family_read(client, "detail-form", NULL, &error); g_assert_no_error(error);
  g_autofree gchar *second_receipt = e_cal_util_component_dup_x_property(second_saved->family->pdata[0], "X-CWC-OPERATION-ID"); g_assert_nonnull(second_receipt); g_assert_cmpstr(first_receipt, !=, second_receipt);
  g_clear_pointer(&events, g_ptr_array_unref); events = query_uid(client, "detail-form", 2026, 3, 2026, 4); CwcEvent *event = events->pdata[0];
  check_detail(event->component, I_CAL_STATUS_PROPERTY, "TENTATIVE"); check_detail(event->component, I_CAL_CLASS_PROPERTY, "PUBLIC"); check_detail(event->component, I_CAL_TRANSP_PROPERTY, "OPAQUE"); check_detail(event->component, I_CAL_PRIORITY_PROPERTY, "1");
  g_assert_cmpint(i_cal_component_count_properties(event->component, I_CAL_CATEGORIES_PROPERTY), ==, 3);
  g_autofree gchar *stored = i_cal_component_as_ical_string(event->component); g_assert_nonnull(strstr(stored, "X-CATEGORY=first")); g_assert_nonnull(strstr(stored, "LANGUAGE=zh")); g_assert_nonnull(strstr(stored, "X-KEEP:payload"));
  editor = open_editor(&snapshot, event, NULL);
  choice(editor, "event-status", ""); choice(editor, "event-privacy", ""); choice(editor, "event-availability", ""); choice(editor, "event-priority", "");
  for (guint i = 0; i < 3; i++) { g_autofree gchar *name = g_strdup_printf("event-category-%u-remove", i); gtk_button_clicked(GTK_BUTTON(widget(editor, name))); }
  gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_ACCEPT); wait_saved(editor, 3); g_object_unref(editor);
  g_clear_pointer(&events, g_ptr_array_unref); events = query_uid(client, "detail-form", 2026, 3, 2026, 4); event = events->pdata[0];
  const ICalPropertyKind kinds[] = {I_CAL_STATUS_PROPERTY, I_CAL_CLASS_PROPERTY, I_CAL_TRANSP_PROPERTY, I_CAL_PRIORITY_PROPERTY, I_CAL_CATEGORIES_PROPERTY};
  for (guint i = 0; i < G_N_ELEMENTS(kinds); i++) g_assert_cmpint(i_cal_component_count_properties(event->component, kinds[i]), ==, 0);
  calendar.writable = FALSE; editor = open_editor(&snapshot, event, NULL); g_assert_false(gtk_widget_is_sensitive(widget(editor, "event-status"))); g_assert_false(gtk_widget_is_sensitive(widget(editor, "event-category-add"))); gtk_dialog_response(GTK_DIALOG(editor), GTK_RESPONSE_CANCEL); g_object_unref(editor);
}
static void category_draft(void) {
  g_autoptr(GError) error = NULL;
  g_autoptr(ICalComponent) component = i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:category-draft\r\nCATEGORIES;LANGUAGE=zh;X-KEEP=parameter:literal\\,comma\r\nEND:VEVENT\r\n");
  GtkWidget *form = cwc_details_editor_new(); g_object_ref_sink(form);
  cwc_details_editor_set_component(CWC_DETAILS_EDITOR(form), component);
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(form, "event-category-0"))); GtkTextIter begin, end;
  gtk_text_buffer_get_bounds(buffer, &begin, &end); g_autofree gchar *shown = gtk_text_buffer_get_text(buffer, &begin, &end, FALSE); g_assert_cmpstr(shown, ==, "literal\\,comma");
  g_assert_true(cwc_details_editor_apply(CWC_DETAILS_EDITOR(form), component, &error)); g_assert_no_error(error);
  g_assert_cmpint(i_cal_component_count_properties(component, I_CAL_CATEGORIES_PROPERTY), ==, 1);
  category_text(form, 0, "研究\\,讨论,second\\\\path");
  g_assert_true(cwc_details_editor_apply(CWC_DETAILS_EDITOR(form), component, &error)); g_assert_no_error(error);
  g_autofree gchar *wire = cwc_component_serialize(component);
  g_assert_nonnull(strstr(wire, "研究\\,讨论")); g_assert_nonnull(strstr(wire, "second\\\\path"));
  g_autoptr(ICalComponent) restored = i_cal_component_new_from_string(wire); g_assert_cmpint(i_cal_component_count_properties(restored, I_CAL_CATEGORIES_PROPERTY), ==, 2);
  g_autoptr(ICalProperty) first = i_cal_component_get_first_property(restored, I_CAL_CATEGORIES_PROPERTY);
  g_assert_cmpstr(i_cal_property_get_categories(first), ==, "研究,讨论");
  g_autoptr(ICalParameter) language = i_cal_property_get_first_parameter(first, I_CAL_LANGUAGE_PARAMETER); g_assert_cmpstr(i_cal_parameter_get_language(language), ==, "zh");
  cwc_details_editor_set_component(CWC_DETAILS_EDITOR(form), restored);
  g_assert_true(cwc_details_editor_apply(CWC_DETAILS_EDITOR(form), restored, &error)); g_assert_no_error(error);
  g_autofree gchar *again = cwc_component_serialize(restored); g_assert_cmpstr(again, ==, wire);
  gtk_widget_destroy(form); g_object_unref(form);
}
static void assert_monitor_fit(GtkWidget *dialog,const gchar *filename) {
  g_autoptr(GError) error=NULL;
  gint64 settle=g_get_monotonic_time()+200000;while(g_get_monotonic_time()<settle) {pump();g_usleep(1000);}
  GdkMonitor *monitor=gdk_display_get_monitor_at_window(gtk_widget_get_display(dialog),gtk_widget_get_window(dialog));GdkRectangle area;gdk_monitor_get_workarea(monitor,&area);
  gint width,height;gtk_window_get_size(GTK_WINDOW(dialog),&width,&height);
  g_test_message("Editor %dx%d; work area %dx%d; scale %d",width,height,area.width,area.height,gtk_widget_get_scale_factor(dialog));
  const gchar *directory=g_getenv("CWC_TEST_ARTIFACTS");if(directory) {g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(gtk_widget_get_window(dialog),0,0,width,height);g_autofree gchar *path=g_build_filename(directory,filename,NULL);g_assert_true(gdk_pixbuf_save(image,path,"png",&error,NULL));g_assert_no_error(error);}
  g_assert_cmpint(width,<=,area.width);g_assert_cmpint(height,<=,area.height);
  GList *buttons=gtk_container_get_children(GTK_CONTAINER(gtk_widget_get_parent(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL))));
  for(GList *it=buttons;it;it=it->next) {GtkWidget *button=it->data;if(!gtk_widget_get_visible(button)) continue;gint x,y;g_assert_true(gtk_widget_translate_coordinates(button,dialog,0,0,&x,&y));g_assert_cmpint(x,>=,0);g_assert_cmpint(y,>=,0);g_assert_cmpint(x+gtk_widget_get_allocated_width(button),<=,width);g_assert_cmpint(y+gtk_widget_get_allocated_height(button),<=,height);}
  g_list_free(buttons);
  if(g_getenv("CWC_TEST_FONT_NAME")) {
    const gchar *names[]={"event-start","event-end","event-zone","event-end-zone"};
    for(guint i=0;i<G_N_ELEMENTS(names);i++) {
      GtkWidget *field=named(dialog,names[i]);if(!field) continue;
      gint text_width=0;PangoLayout *layout=gtk_widget_create_pango_layout(field,gtk_entry_get_text(GTK_ENTRY(field)));pango_layout_get_pixel_size(layout,&text_width,NULL);g_object_unref(layout);
      GtkBorder padding,border;GtkStyleContext *style=gtk_widget_get_style_context(field);GtkStateFlags state=gtk_widget_get_state_flags(field);
      gtk_style_context_get_padding(style,state,&padding);gtk_style_context_get_border(style,state,&border);
      gint available=gtk_widget_get_allocated_width(field)-padding.left-padding.right-border.left-border.right-4;
      g_test_message("%s: full text %d px, available %d px",names[i],text_width,available);g_assert_cmpint(text_width,<=,available);
    }
  }
}
static void monitor_layout(void) {
  saves=0;g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_local(registry,"Editor layout",NULL,&error);g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);
  g_autoptr(GPtrArray) calendars=g_ptr_array_new();CwcCalendar calendar={.uid=(gchar *)e_source_get_uid(source),.name="Editor layout",.writable=TRUE};g_ptr_array_add(calendars,&calendar);CwcSnapshot snapshot={.calendars=calendars};
  g_autoptr(GDateTime) date=g_date_time_new_utc(2026,3,1,9,0,0);GtkWidget *dialog=open_editor(&snapshot,NULL,date);
  assert_monitor_fit(dialog,"editor-monitor-layout.png");
  set(dialog,"event-title","Compact editor saved");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);wait_saved(dialog,1);g_object_unref(dialog);
  g_autoptr(GPtrArray) events=query(client);g_assert_cmpuint(events->len,==,1);g_assert_cmpstr(i_cal_component_get_summary(((CwcEvent *)events->pdata[0])->component),==,"Compact editor saved");
  CwcEvent *event=events->pdata[0];dialog=open_editor(&snapshot,event,NULL);set(dialog,"event-title","Compact conflicting draft");
  remote_edit(client,i_cal_component_get_uid(event->component),"External update","Updated room");
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);GtkWidget *conflict=wait_conflict(dialog);assert_monitor_fit(conflict,"conflict-monitor-layout.png");choose(conflict,"conflict-apply");wait_saved(dialog,2);g_object_unref(dialog);
  g_clear_pointer(&events,g_ptr_array_unref);events=query(client);g_assert_cmpuint(events->len,==,1);event=events->pdata[0];g_assert_cmpstr(i_cal_component_get_summary(event->component),==,"Compact conflicting draft");g_assert_cmpstr(i_cal_component_get_location(event->component),==,"Updated room");
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(registered);g_assert_true(e_source_remove_sync(registered,NULL,&error));g_assert_no_error(error);
}
static ICalComponent *http_calendar(ECalClient *client,const gchar *uid) {
  g_autoptr(GError) error=NULL;g_autoptr(CwcFamily) family=cwc_calendar_family_read(client,uid,NULL,&error);g_assert_no_error(error);g_assert_nonnull(family);
  g_autoptr(SoupSession) session=soup_session_new();g_autoptr(SoupMessage) message=soup_message_new("GET",family->href);
  g_autofree gchar *pair=g_strdup_printf("%s:%s",g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD")),*encoded=g_base64_encode((guchar *)pair,strlen(pair)),*auth=g_strconcat("Basic ",encoded,NULL),*text=NULL;
#if EDS_CHECK_VERSION(3,46,0)
  soup_message_headers_append(soup_message_get_request_headers(message),"Authorization",auth);
  g_autoptr(GBytes) bytes=soup_session_send_and_read(session,message,NULL,&error);g_assert_no_error(error);g_assert_nonnull(bytes);g_assert_cmpuint(soup_message_get_status(message),==,200);
  gsize size=0;const gchar *data=g_bytes_get_data(bytes,&size);text=g_strndup(data,size);
#else
  soup_message_headers_append(message->request_headers,"Authorization",auth);g_assert_cmpuint(soup_session_send_message(session,message),==,200);text=g_strndup(message->response_body->data,message->response_body->length);
#endif
  ICalComponent *calendar=i_cal_component_new_from_string(text);g_assert_nonnull(calendar);return calendar;
}
static void fold_http(ECalClient *client,const gchar *uid,const gchar *expected_end) {
  if(!g_getenv("CWC_TEST_DAV_URL")) return;
  g_autoptr(ICalComponent) calendar=http_calendar(client,uid);gboolean found=FALSE;
  ICalComponent *component=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT);
  while(component) {
    if(!g_strcmp0(i_cal_component_get_uid(component),uid) && !g_strcmp0(i_cal_component_get_summary(component),"Edited repeated clock")) {
      g_autoptr(ICalTime) end=i_cal_component_get_dtend(component);g_assert_true(i_cal_time_is_utc(end));g_autofree gchar *finish=cwc_component_time_text(component,TRUE);g_assert_cmpstr(finish,==,expected_end);
      g_autoptr(ICalProperty) start=i_cal_component_get_first_property(component,I_CAL_DTSTART_PROPERTY);g_autoptr(ICalParameter) id=i_cal_property_get_first_parameter(start,I_CAL_TZID_PARAMETER);g_assert_nonnull(id);g_assert_true(g_str_has_suffix(i_cal_parameter_get_tzid(id),"America/New_York"));found=TRUE;
    }
    g_object_unref(component);component=i_cal_component_get_next_component(calendar,I_CAL_VEVENT_COMPONENT);
  }
  g_assert_true(found);g_test_message("Independent HTTP: first repeated DTSTART and exact UTC DTEND preserved");
}
static void repeated_clock(void) {
  saves=0;g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);const gchar *url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) created=url ? cwc_calendar_create_dav(registry,"Repeated clock",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error):cwc_calendar_create_local(registry,"Repeated clock",NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(created));g_assert_nonnull(source);g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);
  g_autoptr(ICalComponent) component=i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:rfc-wall-series\r\nDTSTART;TZID=America/New_York:20261031T013000\r\nDTEND;TZID=America/New_York:20261031T020000\r\nRRULE:FREQ=DAILY;COUNT=3\r\nSUMMARY:Repeated clock\r\nX-KEEP:clock-metadata\r\nEND:VEVENT\r\n");
  g_assert_true(cwc_calendar_save(client,component,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  g_autoptr(GPtrArray) events=query_uid(client,"rfc-wall-series",2026,10,2026,12);g_assert_cmpuint(events->len,==,3);CwcEvent *event=events->pdata[1];
  g_autoptr(GDateTime) expected=g_date_time_new_utc(2026,11,1,5,30,0);g_assert_cmpint(event->start,==,g_date_time_to_unix(expected));g_assert_cmpint(event->end-event->start,==,1800);
  g_autoptr(GPtrArray) calendars=g_ptr_array_new();CwcCalendar info={.uid=(gchar *)e_source_get_uid(source),.name="Repeated clock",.writable=TRUE};g_ptr_array_add(calendars,&info);CwcSnapshot snapshot={.calendars=calendars};
  GtkWidget *dialog=open_editor(&snapshot,event,NULL);g_assert_cmpstr(get(dialog,"event-start"),==,"2026-11-01 01:30:00");g_assert_cmpstr(get(dialog,"event-end"),==,"2026-11-01 06:00:00");assert_monitor_fit(dialog,"editor-repeated-clock-zones.png");set(dialog,"event-title","Edited repeated clock");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);wait_saved(dialog,1);g_object_unref(dialog);
  g_autoptr(GPtrArray) changed=query_uid(client,"rfc-wall-series",2026,10,2026,12);g_assert_cmpuint(changed->len,==,3);event=changed->pdata[1];g_assert_cmpstr(i_cal_component_get_summary(event->component),==,"Edited repeated clock");g_assert_cmpint(event->start,==,g_date_time_to_unix(expected));g_assert_cmpint(event->end-event->start,==,1800);fold_http(client,"rfc-wall-series","2026-11-01 06:00:00");
  dialog=open_editor(&snapshot,event,NULL);g_assert_true(g_str_has_suffix(get(dialog,"event-zone"),"America/New_York"));g_assert_cmpstr(get(dialog,"event-end-zone"),==,"UTC");
  set(dialog,"event-end","2026-11-01 06:15:00");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);wait_saved(dialog,2);g_object_unref(dialog);
  g_autoptr(GPtrArray) resized=query_uid(client,"rfc-wall-series",2026,10,2026,12);g_assert_cmpuint(resized->len,==,3);event=resized->pdata[1];g_assert_cmpint(event->start,==,g_date_time_to_unix(expected));g_assert_cmpint(event->end-event->start,==,2700);fold_http(client,"rfc-wall-series","2026-11-01 06:15:00");
  g_test_message("Independent time zones: end-only edit preserved first repeated start and UTC end");
  g_assert_true(cwc_calendar_remove(client,component,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);
}
static void linked_time_zones(void) {
  saves=0;g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_local(registry,"Linked time zones",NULL,&error);g_assert_no_error(error);
  g_autoptr(GPtrArray) calendars=g_ptr_array_new();CwcCalendar info={.uid=(gchar *)e_source_get_uid(source),.name="Linked time zones",.writable=TRUE};g_ptr_array_add(calendars,&info);CwcSnapshot snapshot={.calendars=calendars};
  g_autoptr(GDateTime) date=g_date_time_new_utc(2026,3,1,9,0,0);GtkWidget *dialog=open_editor(&snapshot,NULL,date);
  set(dialog,"event-zone","Asia/Singapore");g_assert_cmpstr(get(dialog,"event-end-zone"),==,"Asia/Singapore");
  set(dialog,"event-end-zone","UTC");set(dialog,"event-zone","America/New_York");g_assert_cmpstr(get(dialog,"event-end-zone"),==,"UTC");
  set(dialog,"event-zone","Asia/Singapore");set(dialog,"event-title","Independent time zones");set(dialog,"event-start","2026-03-01 18:00:00");set(dialog,"event-end","2026-03-01 09:00:00");
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);pump();g_assert_cmpuint(saves,==,0);g_assert_true(gtk_widget_get_visible(dialog));g_assert_cmpstr(get(dialog,"event-end-zone"),==,"UTC");
  set(dialog,"event-end","2026-03-01 11:00:00");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);wait_saved(dialog,1);g_object_unref(dialog);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);g_autoptr(GPtrArray) events=query(client);g_assert_cmpuint(events->len,==,1);CwcEvent *event=events->pdata[0];g_assert_cmpint(event->end-event->start,==,3600);
  dialog=open_editor(&snapshot,event,NULL);g_assert_true(g_str_has_suffix(get(dialog,"event-zone"),"Asia/Singapore"));g_assert_cmpstr(get(dialog,"event-end-zone"),==,"UTC");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(dialog,"event-all-day")),TRUE);g_assert_false(gtk_widget_is_sensitive(widget(dialog,"event-zone")));g_assert_false(gtk_widget_is_sensitive(widget(dialog,"event-end-zone")));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(dialog,"event-all-day")),FALSE);g_assert_true(gtk_widget_is_sensitive(widget(dialog,"event-end-zone")));
  assert_monitor_fit(dialog,"editor-independent-zones.png");
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);g_object_unref(dialog);
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_true(e_source_remove_sync(registered,NULL,&error));g_assert_no_error(error);
}
static void selected_creation(void) {
  saves=0;g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);const gchar *url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) created=url ? cwc_calendar_create_dav(registry,"Selected instants",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error):cwc_calendar_create_local(registry,"Selected instants",NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(created));g_assert_nonnull(source);g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);
  g_autoptr(GPtrArray) calendars=g_ptr_array_new();CwcCalendar info={.uid=(gchar *)e_source_get_uid(source),.name="Selected instants",.writable=TRUE};g_ptr_array_add(calendars,&info);CwcSnapshot snapshot={.calendars=calendars};
  g_autoptr(GTimeZone) ny=g_time_zone_new_identifier("America/New_York");
  const gchar *instants[]={"2026-11-01T05:30:00Z","2026-11-01T06:30:00Z","2026-03-08T06:30:00Z"};
  const gchar *starts[]={"2026-11-01 01:30:00","2026-11-01 06:30:00","2026-03-08 01:30:00"};
  const gchar *ends[]={"2026-11-01 06:30:00","2026-11-01 02:30:00","2026-03-08 03:30:00"};
  for(guint i=0;i<G_N_ELEMENTS(instants);i++) {
    g_autoptr(GDateTime) utc=g_date_time_new_from_iso8601(instants[i],NULL),date=g_date_time_to_timezone(utc,ny);
    GtkWidget *dialog=open_editor(&snapshot,NULL,date);g_assert_cmpstr(get(dialog,"event-start"),==,starts[i]);g_assert_cmpstr(get(dialog,"event-end"),==,ends[i]);
    g_assert_cmpstr(get(dialog,"event-zone"),==,i==1 ? "UTC":"America/New_York");g_assert_cmpstr(get(dialog,"event-end-zone"),==,i==0 ? "UTC":"America/New_York");
    g_autofree gchar *shot=g_strdup_printf("editor-selected-%u.png",i);assert_monitor_fit(dialog,shot);
    GtkNotebook *pages=GTK_NOTEBOOK(widget(dialog,"event-pages"));gtk_notebook_set_current_page(pages,1);g_autofree gchar *draft=raw(dialog);g_autoptr(ICalComponent) component=i_cal_component_new_from_string(draft);g_autofree gchar *uid=g_strdup(i_cal_component_get_uid(component));gtk_notebook_set_current_page(pages,0);
    set(dialog,"event-title","Selected actual instant");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);wait_saved(dialog,i+1);g_object_unref(dialog);
    g_autoptr(GPtrArray) events=query_uid(client,uid,2026,1,2027,1);g_assert_cmpuint(events->len,==,1);CwcEvent *event=events->pdata[0];g_assert_cmpint(event->start,==,g_date_time_to_unix(utc));g_assert_cmpint(event->end-event->start,==,3600);
    if(url) {
      g_autoptr(ICalComponent) calendar=http_calendar(client,uid);g_assert_cmpint(i_cal_component_count_components(calendar,I_CAL_VEVENT_COMPONENT),==,1);g_autoptr(ICalComponent) remote=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT);
      gboolean defined=FALSE;ICalComponent *zone_component=i_cal_component_get_first_component(calendar,I_CAL_VTIMEZONE_COMPONENT);
      while(zone_component) {g_autoptr(ICalProperty) id=i_cal_component_get_first_property(zone_component,I_CAL_TZID_PROPERTY);if(id && g_str_has_suffix(i_cal_property_get_tzid(id),"America/New_York")) defined=TRUE;g_object_unref(zone_component);zone_component=i_cal_component_get_next_component(calendar,I_CAL_VTIMEZONE_COMPONENT);}
      g_assert_true(defined);
      g_autoptr(ICalTime) from=i_cal_component_get_dtstart(remote),to=i_cal_component_get_dtend(remote);g_assert_cmpint(i_cal_time_is_utc(from),==,i==1);g_assert_cmpint(i_cal_time_is_utc(to),==,i==0);
      g_autofree gchar *from_text=cwc_component_time_text(remote,FALSE),*to_text=cwc_component_time_text(remote,TRUE);g_assert_cmpstr(from_text,==,starts[i]);g_assert_cmpstr(to_text,==,ends[i]);
      const ICalPropertyKind kinds[]={I_CAL_DTSTART_PROPERTY,I_CAL_DTEND_PROPERTY};
      for(guint j=0;j<2;j++) {g_autoptr(ICalProperty) property=i_cal_component_get_first_property(remote,kinds[j]);g_autoptr(ICalParameter) zone=i_cal_property_get_first_parameter(property,I_CAL_TZID_PARAMETER);if((j==0 && i==1) || (j==1 && i==0)) g_assert_null(zone);else {g_assert_nonnull(zone);g_assert_true(g_str_has_suffix(i_cal_parameter_get_tzid(zone),"America/New_York"));}}
      g_test_message("Independent HTTP selected instant %u: DTSTART, DTEND, timezone and one-hour duration verified",i);
    }
    g_assert_true(cwc_calendar_remove(client,event->component,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  }
  g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);
}
static GtkWidget *date_time_popover(GtkWidget *dialog,const gchar *name) {
  GtkWidget *entry=widget(dialog,name);g_signal_emit_by_name(entry,"icon-press",GTK_ENTRY_ICON_SECONDARY,NULL);pump();
  GtkWidget *popover=g_object_get_data(G_OBJECT(entry),"date-time-popover");g_assert_nonnull(popover);g_assert_true(gtk_widget_get_visible(popover));return popover;
}
static void picker_choose(GtkWidget *popover,const gchar *name,gint day,gint hour,gint minute,gint second) {
  g_autofree gchar *calendar=g_strconcat(name,"-calendar",NULL);cwc_date_calendar_select_month(CWC_DATE_CALENDAR(widget(popover,calendar)),2,2026);cwc_date_calendar_select_day(CWC_DATE_CALENDAR(widget(popover,calendar)),day);
  const gchar *suffixes[]={"-hour","-minute","-second"};const gint values[]={hour,minute,second};
  for(guint i=0;i<3;i++) {g_autofree gchar *field=g_strconcat(name,suffixes[i],NULL);gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(popover,field)),values[i]);}
}
static void picker_accept(GtkWidget *popover,const gchar *name) {
  g_autofree gchar *button=g_strconcat(name,"-pick",NULL);gtk_button_clicked(GTK_BUTTON(widget(popover,button)));gint64 until=g_get_monotonic_time()+G_USEC_PER_SEC;while(gtk_widget_get_visible(popover) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}g_assert_false(gtk_widget_get_visible(popover));
}
static void date_time_selection(void) {
  saves=0;g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_local(registry,"Picker calendar",NULL,&error);g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);
  g_autoptr(GPtrArray) calendars=g_ptr_array_new();CwcCalendar calendar={.uid=(gchar *)e_source_get_uid(source),.name="Picker calendar",.writable=TRUE};g_ptr_array_add(calendars,&calendar);CwcSnapshot snapshot={.calendars=calendars};
  g_autoptr(GDateTime) date=g_date_time_new_local(2026,3,1,9,0,0);GtkWidget *dialog=open_editor(&snapshot,NULL,date);
  GtkWidget *popup=date_time_popover(dialog,"event-start");picker_choose(popup,"event-start",2,10,15,30);
  g_assert_cmpstr(get(dialog,"event-start"),==,"2026-03-01 09:00:00");
  gtk_button_clicked(GTK_BUTTON(widget(popup,"event-start-pick-cancel")));pump();g_assert_cmpstr(get(dialog,"event-start"),==,"2026-03-01 09:00:00");
  popup=date_time_popover(dialog,"event-start");picker_choose(popup,"event-start",2,10,15,30);
  assert_monitor_fit(dialog,"editor-date-time-picker.png");
  const gchar *directory=g_getenv("CWC_TEST_ARTIFACTS");if(directory) {GdkWindow *root=gdk_get_default_root_window();g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(root,0,0,gdk_window_get_width(root),gdk_window_get_height(root));g_autofree gchar *path=g_build_filename(directory,"editor-date-time-picker.png",NULL);if(image) {g_assert_true(gdk_pixbuf_save(image,path,"png",&error,NULL));g_assert_no_error(error);}}
  picker_accept(popup,"event-start");g_assert_cmpstr(get(dialog,"event-start"),==,"2026-03-02 10:15:30");
  popup=date_time_popover(dialog,"event-end");picker_choose(popup,"event-end",2,11,45,0);picker_accept(popup,"event-end");
  set(dialog,"event-title","Chosen date and time");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);wait_saved(dialog,1);g_object_unref(dialog);
  g_autoptr(GPtrArray) events=query(client);g_assert_cmpuint(events->len,==,1);CwcEvent *event=events->pdata[0];
  g_autofree gchar *start=cwc_component_time_text(event->component,FALSE),*end=cwc_component_time_text(event->component,TRUE);
  g_assert_cmpstr(start,==,"2026-03-02 10:15:30");g_assert_cmpstr(end,==,"2026-03-02 11:45:00");
  dialog=open_editor(&snapshot,event,NULL);popup=date_time_popover(dialog,"event-start");
  g_assert_cmpint(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(widget(popup,"event-start-second"))),==,30);
  picker_choose(popup,"event-start",3,12,20,40);gtk_popover_popdown(GTK_POPOVER(popup));pump();g_assert_cmpstr(get(dialog,"event-start"),==,start);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(dialog,"event-all-day")),TRUE);gtk_widget_show_all(dialog);
  popup=date_time_popover(dialog,"event-start");g_assert_false(gtk_widget_get_visible(widget(popup,"event-start-time")));picker_choose(popup,"event-start",4,12,20,40);picker_accept(popup,"event-start");
  popup=date_time_popover(dialog,"event-end");picker_choose(popup,"event-end",5,13,0,0);picker_accept(popup,"event-end");
  g_assert_cmpstr(get(dialog,"event-start"),==,"2026-03-04");g_assert_cmpstr(get(dialog,"event-end"),==,"2026-03-05");
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);wait_saved(dialog,2);g_object_unref(dialog);
  g_clear_pointer(&events,g_ptr_array_unref);events=query(client);g_assert_cmpuint(events->len,==,1);event=events->pdata[0];g_assert_true(event->all_day);
  g_autofree gchar *all_day_start=cwc_component_time_text(event->component,FALSE),*all_day_end=cwc_component_time_text(event->component,TRUE);
  g_assert_cmpstr(all_day_start,==,"2026-03-04 00:00:00");g_assert_cmpstr(all_day_end,==,"2026-03-05 00:00:00");
  calendar.writable=FALSE;dialog=open_editor(&snapshot,event,NULL);GtkWidget *entry=widget(dialog,"event-start");popup=g_object_get_data(G_OBJECT(entry),"date-time-popover");
  g_signal_emit_by_name(entry,"icon-press",GTK_ENTRY_ICON_SECONDARY,NULL);pump();g_assert_false(gtk_widget_get_visible(popup));gtk_widget_destroy(dialog);g_object_unref(dialog);
  calendar.writable=TRUE;dialog=open_editor(&snapshot,NULL,date);date_time_popover(dialog,"event-start");gtk_widget_destroy(dialog);g_object_unref(dialog);pump();
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(registered);
  g_assert_true(e_source_remove_sync(registered,NULL,&error));g_assert_no_error(error);
}
static void end_follows_start(void) {
  saves=0;
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) created=cwc_calendar_create_local(registry,"Automatic end",NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(created));g_assert_nonnull(source);
  g_autoptr(GPtrArray) calendars=g_ptr_array_new();CwcCalendar calendar={.uid=(gchar *)e_source_get_uid(source),.name="Automatic end",.writable=TRUE};g_ptr_array_add(calendars,&calendar);CwcSnapshot snapshot={.calendars=calendars};
  g_autoptr(GDateTime) date=g_date_time_new_utc(2026,3,1,9,0,0),end=g_date_time_add_minutes(date,90);
  GtkWidget *dialog=open_editor(&snapshot,NULL,date);
  GtkWidget *popup=date_time_popover(dialog,"event-start");picker_choose(popup,"event-start",2,10,15,30);picker_accept(popup,"event-start");
  g_assert_cmpstr(get(dialog,"event-end"),==,"2026-03-02 11:15:30");
  set(dialog,"event-start","2026-03-03 12:00:00");g_assert_cmpstr(get(dialog,"event-end"),==,"2026-03-03 13:00:00");
  set(dialog,"event-end","2026-03-03 14:00:00");set(dialog,"event-end","2026-03-03 13:00:00");
  set(dialog,"event-start","2026-03-03 11:00:00");g_assert_cmpstr(get(dialog,"event-end"),==,"2026-03-03 13:00:00");
  gtk_notebook_set_current_page(GTK_NOTEBOOK(widget(dialog,"event-pages")),1);gtk_notebook_set_current_page(GTK_NOTEBOOK(widget(dialog,"event-pages")),0);
  set(dialog,"event-start","2026-03-03 10:00:00");g_assert_cmpstr(get(dialog,"event-end"),==,"2026-03-03 13:00:00");
  GtkWidget *other=open_editor(&snapshot,NULL,date);set(other,"event-start","");set(other,"event-start","2026-03-02");g_assert_cmpstr(get(other,"event-end"),==,"2026-03-01 10:00:00");
  set(other,"event-start","2026-03-02 12:00:00");g_assert_cmpstr(get(other,"event-end"),==,"2026-03-02 13:00:00");
  g_assert_cmpstr(get(dialog,"event-end"),==,"2026-03-03 13:00:00");gtk_widget_destroy(other);g_object_unref(other);gtk_widget_destroy(dialog);g_object_unref(dialog);
  dialog=open_editor(&snapshot,NULL,date);set(dialog,"event-end","2026-03-01 10:30:00");set(dialog,"event-start","2026-03-01 11:00:00");g_assert_cmpstr(get(dialog,"event-end"),==,"2026-03-01 10:30:00");gtk_widget_destroy(dialog);g_object_unref(dialog);
  g_autoptr(ICalComponent) comp=cwc_event_build("Existing event",date,end,FALSE,&error);g_assert_no_error(error);CwcEvent event={.calendar_uid=calendar.uid,.component=comp};
  dialog=open_editor(&snapshot,&event,NULL);set(dialog,"event-start","2026-03-02 11:00:00");g_assert_cmpstr(get(dialog,"event-end"),==,"2026-03-02 12:30:00");
  set(dialog,"event-end","2026-03-02 15:00:00");gtk_widget_destroy(dialog);g_object_unref(dialog);
  dialog=open_editor(&snapshot,&event,NULL);set(dialog,"event-start","2026-03-01 10:00:00");g_assert_cmpstr(get(dialog,"event-end"),==,"2026-03-01 11:30:00");gtk_widget_destroy(dialog);g_object_unref(dialog);
  g_autoptr(GDateTime) from=g_date_time_new_utc(2026,3,1,0,0,0),until=g_date_time_add_days(from,2);
  g_autoptr(ICalComponent) all_day=cwc_event_build("Two days",from,until,TRUE,&error);g_assert_no_error(error);event.component=all_day;
  dialog=open_editor(&snapshot,&event,NULL);set(dialog,"event-start","2026-03-05");g_assert_cmpstr(get(dialog,"event-end"),==,"2026-03-07");
  set(dialog,"event-end","2026-03-08");set(dialog,"event-start","2026-03-06");g_assert_cmpstr(get(dialog,"event-end"),==,"2026-03-08");gtk_widget_destroy(dialog);g_object_unref(dialog);
  g_autoptr(ICalComponent) zones=i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:follow-dst\r\nDTSTART;TZID=America/New_York:20260307T090000\r\nDTEND:20260307T153000Z\r\nSUMMARY:Across DST\r\nEND:VEVENT\r\n");event.component=zones;
  dialog=open_editor(&snapshot,&event,NULL);set(dialog,"event-start","2026-03-08 09:00:00");g_assert_cmpstr(get(dialog,"event-end"),==,"2026-03-08 14:30:00");g_assert_cmpstr(get(dialog,"event-end-zone"),==,"UTC");gtk_widget_destroy(dialog);g_object_unref(dialog);
  g_autoptr(ICalComponent) fold=i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:follow-fold\r\nDTSTART;TZID=America/New_York:20261101T003000\r\nDTEND;TZID=America/New_York:20261101T013000\r\nSUMMARY:Repeated hour\r\nEND:VEVENT\r\n");event.component=fold;
  dialog=open_editor(&snapshot,&event,NULL);set(dialog,"event-start","2026-11-01 01:30:00");g_assert_cmpstr(get(dialog,"event-end"),==,"2026-11-01 06:30:00");g_assert_cmpstr(get(dialog,"event-end-zone"),==,"UTC");gtk_widget_destroy(dialog);g_object_unref(dialog);
  dialog=open_editor(&snapshot,NULL,date);set(dialog,"event-title","Keep the duration");set(dialog,"event-start","2026-03-02 11:45:00");
  g_assert_cmpstr(get(dialog,"event-end"),==,"2026-03-02 12:45:00");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);wait_saved(dialog,1);g_object_unref(dialog);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);g_autoptr(GPtrArray) stored=query(client);g_assert_cmpuint(stored->len,==,1);
  g_autofree gchar *stored_end=cwc_component_time_text(((CwcEvent *)stored->pdata[0])->component,TRUE);g_assert_cmpstr(stored_end,==,"2026-03-02 12:45:00");
  g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);
}
int main(int argc, char **argv) {
  gtk_test_init(&argc, &argv, NULL);
  cwc_test_prepare_ui_environment();
  if(g_getenv("CWC_TEST_LOCALEDIR")) {g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain(GETTEXT_PACKAGE,g_getenv("CWC_TEST_LOCALEDIR"));bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");}
  test_application = gtk_application_new("org.xfce.ClockWithCalDAV.EditorTest", G_APPLICATION_NON_UNIQUE);
  g_autoptr(GError) error = NULL; g_assert_true(g_application_register(G_APPLICATION(test_application), NULL, &error)); g_assert_no_error(error);
  g_test_add_func("/editor/end-follows-start",end_follows_start);
  g_test_add_func("/editor/date-time-selection",date_time_selection);
  g_test_add_func("/editor/monitor-layout",monitor_layout);
  g_test_add_func("/editor/selected-instants",selected_creation);
  g_test_add_func("/editor/independent-time-zones",linked_time_zones);
  g_test_add_func("/editor/form-raw-crud-and-series-scopes", workflow);
  g_test_add_func("/editor/conflict-merge-copy-reload-and-delete", conflicts);
  g_test_add_func("/editor/save-from-four-view-buttons", view_editing);
  g_test_add_func("/editor/offline-durable-recovery", offline_recovery);
  g_test_add_func("/editor/pending-discard-and-close", pending_discard);
  g_test_add_func("/editor/pending-draft-from-four-views", pending_views);
  g_test_add_func("/editor/resume-partly-saved-future-series", future_recovery);
  g_test_add_func("/editor/default-reminders",default_reminders);
  g_test_add_func("/editor/reminder-form-raw-and-preservation", alarm_fields);
  g_test_add_func("/editor/recurrence-presets-and-inclusive-end", recurrence_fields);
  g_test_add_func("/editor/category-draft-escaping", category_draft);
  g_test_add_func("/editor/detail-fields-and-categories", detail_form);
  g_test_add_func("/editor/repeated-clock-resource",repeated_clock);
  gint result = g_test_run(); g_object_unref(test_application); return result;
}
