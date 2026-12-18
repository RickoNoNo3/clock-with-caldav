/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/date-calendar.h"
#include "calendar/layout.h"
#include "calendar/preferences.h"
#include "screenshot.h"
#include <locale.h>
#include <libintl.h>
#include "app/window.h"
#include "app/agenda.h"
#include "backends/edit.h"
#include "calendar/watch.h"
#include <gmodule.h>
#include <gdk/gdkx.h>
#include <glib/gstdio.h>
typedef struct { ESourceRegistry *registry; ESource *source; ECalClient *client; GtkWidget *window; gchar *uid; guint loads,days; } Fixture;
static GtkApplication *application;
static GModule *xtest;
static GDateTime *wall_clock;
GDateTime *__real_g_date_time_new_now_local(void);
GDateTime *__wrap_g_date_time_new_now_local(void) {
  return wall_clock ? g_date_time_ref(wall_clock):__real_g_date_time_new_now_local();
}
#if HAVE_NL_TIME_WEEK_INFO
#include <langinfo.h>
static guint locale_padding_calls;
char *__real_nl_langinfo(nl_item item);
/* The application sees a locale word with deliberate bytes outside its native
 * 32-bit representation. GTK's shared library retains the actual libc call. */
char *__wrap_nl_langinfo(nl_item item) {
  gchar *result=__real_nl_langinfo(item);
  if(item==_NL_TIME_WEEK_1STDAY && sizeof result>sizeof(guint32) && g_getenv("CWC_TEST_LOCALE_WORD_PADDING")) {
    guint32 word;memcpy(&word,&result,sizeof word);
    memset(&result,0xa5,sizeof result);memcpy(&result,&word,sizeof word);
    locale_padding_calls++;
  }
  return result;
}
#endif
static guint drag_count,drop_count;
static guint expected_week_start(void) {
  const gchar *value=g_getenv("CWC_TEST_WEEK_START");if(value) {guint result=g_ascii_strtoull(value,NULL,10);g_assert_cmpuint(result,<,7);return result;}
  const gchar *locale=setlocale(LC_TIME,NULL);return locale && (g_str_has_prefix(locale,"zh_CN") || g_str_has_prefix(locale,"en_GB")) ? 1:0;
}
static guint week_column(guint weekday) {return (weekday+7-expected_week_start())%7;}

static gboolean (*fake_motion)(gpointer, gint, gint, gint, gulong);
static gboolean (*fake_button)(gpointer, guint, gboolean, gulong);
static gboolean (*fake_key)(gpointer, guint, gboolean, gulong);
static void pump(guint milliseconds) {
  gint64 until = g_get_monotonic_time() + milliseconds * 1000;
  do { while (g_main_context_iteration(NULL, FALSE)); g_usleep(1000); } while (g_get_monotonic_time() < until);
}
static GtkWidget *named(GtkWidget *root, const gchar *name) {
  if (!g_strcmp0(gtk_widget_get_name(root), name)) return root;
  if (GTK_IS_CONTAINER(root)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found = NULL;
    for (GList *it = children; it && !found; it = it->next) found = named(it->data, name);
    g_list_free(children); return found;
  }
  return NULL;
}
static GtkWidget *event_button(GtkWidget *root, const gchar *uid, const gchar *calendar) {
  CwcEvent *event = g_object_get_data(G_OBJECT(root), "event");
  if (event && !g_strcmp0(event->calendar_uid, calendar) && !g_strcmp0(i_cal_component_get_uid(event->component), uid)) return root;
  if (GTK_IS_CONTAINER(root)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found = NULL;
    for (GList *it = children; it && !found; it = it->next) found = event_button(it->data, uid, calendar);
    g_list_free(children); return found;
  }
  return NULL;
}
static void loaded(GtkWidget *widget G_GNUC_UNUSED, Fixture *f) { f->loads++; }
static void wait_load(Fixture *f) {
  gint64 until = g_get_monotonic_time() + (g_getenv("CWC_TEST_DAV_URL") ? 45:10) * G_USEC_PER_SEC;
  while (!f->loads && g_get_monotonic_time() < until) pump(10);
  g_assert_cmpuint(f->loads, >, 0); pump(200);
}
static gint timeline_gutter(GtkWidget *timeline) {return MAX(56,GPOINTER_TO_INT(g_object_get_data(G_OBJECT(timeline),"timeline-gutter")));}
static gint timeline_width(GtkWidget *timeline) {guint width=0;gtk_layout_get_size(GTK_LAYOUT(timeline),&width,NULL);return MAX((guint)gtk_widget_get_allocated_width(timeline),width);}
static GtkWidget *stable_event(Fixture *f, guint days) {
  GtkWidget *previous = NULL; gint last_width = 0, last_height = 0;
  gint64 until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC, stable = 0;
  while(g_get_monotonic_time() < until) {
    pump(20);
    GtkWidget *source = event_button(f->window, f->uid, e_source_get_uid(f->source));
    GtkWidget *timeline = named(f->window, "calendar-timeline");
    if(!source || (days && !timeline)) { stable=0; continue; }
    gint width = gtk_widget_get_allocated_width(source), height = gtk_widget_get_allocated_height(source);
    guint lanes = MAX(1, GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(source), "geometry-lanes")));
    gint expected = days ? MAX(28, (timeline_width(timeline)-timeline_gutter(timeline))/(gint)days/(gint)lanes-4) : 28;
    if(source != previous || width != last_width || height != last_height || width < expected) stable=0;
    previous=source; last_width=width; last_height=height;
    if(!stable) stable=g_get_monotonic_time();
    if(width >= expected && g_get_monotonic_time()-stable >= 250000) return source;
  }
  g_error("The event did not finish layout"); return NULL;
}
static void setup(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error = NULL; f->registry = cwc_registry_open(NULL, &error); g_assert_no_error(error);
  const gchar *url = g_getenv("CWC_TEST_DAV_URL");
  f->source = url ? cwc_calendar_create_dav(f->registry, "Interaction calendar", url, g_getenv("CWC_TEST_DAV_USER"), g_getenv("CWC_TEST_DAV_PASSWORD"), NULL, &error) :
    cwc_calendar_create_local(f->registry, "Interaction calendar", NULL, &error); g_assert_no_error(error);
  f->client = cwc_calendar_connect(f->source, NULL, &error); g_assert_no_error(error);
  e_source_registry_set_default_calendar(f->registry, f->source);
  g_autoptr(GDateTime) start = g_date_time_new_local(2026, 3, 1, 9, 0, 0), end = g_date_time_add_hours(start, 1);
  g_autoptr(ICalComponent) component = cwc_event_build("Drag test", start, end, FALSE, &error); g_assert_no_error(error);
  f->uid = g_strdup(i_cal_component_get_uid(component));
  gboolean seeded=cwc_calendar_save(f->client, component, TRUE, E_CAL_OBJ_MOD_ALL, NULL, &error);g_assert_no_error(error);g_assert_true(seeded);
  f->days=1; f->window = cwc_window_new(application); g_signal_connect(f->window, "calendar-loaded", G_CALLBACK(loaded), f);
  cwc_window_set_date(CWC_WINDOW(f->window), "2026-03-01"); cwc_window_set_view(CWC_WINDOW(f->window), 0); gtk_widget_show_all(f->window); wait_load(f);
  g_autoptr(CwcCalendarWatch) watch = cwc_calendar_watch_new();
  gint64 until = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  while(!cwc_calendar_watch_ready(watch, e_source_get_uid(f->source)) && g_get_monotonic_time() < until) pump(10);
  g_assert_true(cwc_calendar_watch_ready(watch, e_source_get_uid(f->source))); stable_event(f, 1);
}
/* Server reads use the discovered href, including providers with opaque names. */
static gchar *remote_verify(Fixture *f,ICalComponent *expected,const gchar *known_href,gboolean absent) {
  g_autoptr(ICalComponent) retained=g_object_ref(expected);expected=retained;
  if(!g_getenv("CWC_TEST_DAV_URL")) return NULL;
  g_autoptr(GError) error=NULL;g_autoptr(CwcFamily) family=NULL;
  if(!known_href) {family=cwc_calendar_family_read(f->client,i_cal_component_get_uid(expected),NULL,&error);g_assert_no_error(error);g_assert_nonnull(family);g_assert_nonnull(family->href);}
  g_autofree gchar *href=g_strdup(known_href ?: family->href);
  g_autoptr(SoupSession) session=soup_session_new();g_autoptr(SoupMessage) message=soup_message_new("GET",href);
  g_autofree gchar *pair=g_strdup_printf("%s:%s",g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD")),*encoded=g_base64_encode((const guchar *)pair,strlen(pair)),*auth=g_strconcat("Basic ",encoded,NULL),*text=NULL;
#if EDS_CHECK_VERSION(3,46,0)
  soup_message_headers_append(soup_message_get_request_headers(message),"Authorization",auth);
  g_autoptr(GBytes) bytes=soup_session_send_and_read(session,message,NULL,&error);g_assert_no_error(error);g_assert_nonnull(bytes);
  guint status=soup_message_get_status(message);gsize size=0;const gchar *body=g_bytes_get_data(bytes,&size);text=g_strndup(body,size);
  const gchar *etag=soup_message_headers_get_one(soup_message_get_response_headers(message),"ETag");
#else
  soup_message_headers_append(message->request_headers,"Authorization",auth);guint status=soup_session_send_message(session,message);
  text=g_strndup(message->response_body->data ?: "",message->response_body->length);const gchar *etag=soup_message_headers_get_one(message->response_headers,"ETag");
#endif
  if(absent) {g_assert_true(status==404 || status==410);return g_steal_pointer(&href);}
  g_assert_cmpuint(status,==,200);g_assert_nonnull(etag);
  g_autoptr(ICalComponent) calendar=i_cal_component_new_from_string(text);g_assert_nonnull(calendar);
  g_autoptr(ICalComponent) event=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT);g_assert_nonnull(event);
  g_assert_cmpstr(i_cal_component_get_uid(event),==,i_cal_component_get_uid(expected));g_assert_cmpstr(i_cal_component_get_summary(event),==,i_cal_component_get_summary(expected));
  for(guint i=0;i<2;i++) {g_autofree gchar *actual=cwc_component_time_text(event,i),*wanted=cwc_component_time_text(expected,i);g_assert_cmpstr(actual,==,wanted);}
  return g_steal_pointer(&href);
}
static void teardown(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  if (f->window) gtk_widget_destroy(f->window);
  pump(50);
  g_autoptr(GError) error = NULL;g_autoptr(CwcFamily) own=cwc_calendar_family_read(f->client,f->uid,NULL,&error);g_assert_no_error(error);g_assert_nonnull(own);
  if(own->family->len) {g_assert_true(cwc_calendar_remove(f->client,own->family->pdata[0],E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);}
  g_autoptr(ESource) registered = e_source_registry_ref_source(f->registry, e_source_get_uid(f->source));
  g_assert_nonnull(registered); g_assert_true(e_source_remove_sync(registered, NULL, &error)); g_assert_no_error(error);
  pump(50); g_free(f->uid); g_object_unref(f->client); g_object_unref(f->source); g_object_unref(f->registry);
}
static void point(GtkWidget *widget, gint x, gint y, gint *rx, gint *ry) {
  GtkWidget *window = gtk_widget_get_toplevel(widget); gint wx, wy, ox, oy;
  g_assert_true(gtk_widget_translate_coordinates(widget, window, x, y, &wx, &wy));
  gdk_window_get_origin(gtk_widget_get_window(window), &ox, &oy); *rx = ox + wx; *ry = oy + wy;
}
static void motion(gint x, gint y) {
  gint scale=gdk_window_get_scale_factor(gdk_get_default_root_window());
  g_assert_true(fake_motion(GDK_DISPLAY_XDISPLAY(gdk_display_get_default()), -1, x*scale, y*scale, 0)); gdk_display_flush(gdk_display_get_default()); pump(60);
}
static GtkWidget *aim_event(Fixture *f, guint days, gint offset, gint *x, gint *y) {
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(g_get_monotonic_time()<until) {
    GtkWidget *source=stable_event(f,days); g_object_ref(source);
    point(source,20,offset<0 ? gtk_widget_get_allocated_height(source)-3 : offset,x,y); motion(*x,*y);
    if(source==event_button(f->window,f->uid,e_source_get_uid(f->source)) && gtk_widget_get_mapped(source)) {
      gint current_x,current_y; point(source,20,offset<0 ? gtk_widget_get_allocated_height(source)-3 : offset,&current_x,&current_y);
      if(current_x==*x && current_y==*y) return source;
    }
    g_object_unref(source);
  }
  g_error("The pointer could not reach the current event"); return NULL;
}
static void button(gboolean pressed) {
  g_assert_true(fake_button(GDK_DISPLAY_XDISPLAY(gdk_display_get_default()), 1, pressed, 0)); gdk_display_flush(gdk_display_get_default()); pump(60);
}
static void screenshot(GtkWidget *window, const gchar *name) {
  const gchar *directory = g_getenv("CWC_TEST_ARTIFACTS"); if (!directory) return;
  gint width, height; gtk_window_get_size(GTK_WINDOW(window), &width, &height);
  g_autoptr(GdkPixbuf) image = cwc_test_pixbuf_from_window(gtk_widget_get_window(window), 0, 0, width, height);
  g_autofree gchar *path = g_build_filename(directory, name, NULL); g_assert_true(gdk_pixbuf_save(image, path, "png", NULL, NULL));
}
static GtkWidget *editor(Fixture *f) {
  gint64 until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  do {
    GList *windows = gtk_window_list_toplevels(); GtkWidget *found = NULL;
    for (GList *it = windows; it; it = it->next) if (gtk_window_get_transient_for(GTK_WINDOW(it->data)) == GTK_WINDOW(f->window) && named(it->data, "event-title")) found = it->data;
    g_list_free(windows); if (found) return found; pump(10);
  } while (g_get_monotonic_time() < until);
  screenshot(f->window, "interaction-failure.png"); g_error("The pointer operation did not open an editor"); return NULL;
}
static gboolean native_drag(GSignalInvocationHint *hint G_GNUC_UNUSED, guint count G_GNUC_UNUSED, const GValue *values, gpointer data G_GNUC_UNUSED) {
  GtkWidget *source=g_value_get_object(values);
  if(g_object_get_data(G_OBJECT(source),"event")) drag_count++;
  return TRUE;
}
static gboolean native_drop(GSignalInvocationHint *hint G_GNUC_UNUSED,guint count G_GNUC_UNUSED,const GValue *values,gpointer data G_GNUC_UNUSED) {
  GtkWidget *target=g_value_get_object(values);drop_count++;
  GDateTime *date=g_object_get_data(G_OBJECT(target),"drop-date"),*week=g_object_get_data(G_OBJECT(target),"drop-week");g_autofree gchar *text=(date || week) ? g_date_time_format(date ?: week,"%F"):g_strdup("timeline");
  g_test_message("Drop target=%s x=%d y=%d size=%dx%d",text,g_value_get_int(values+2),g_value_get_int(values+3),gtk_widget_get_allocated_width(target),gtk_widget_get_allocated_height(target));return TRUE;
}
static void began(GtkWidget *source G_GNUC_UNUSED, GdkDragContext *context G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED) { drag_count++; }
static void response_ready(GtkWidget *dialog,gint response) {
  GtkWidget *action=gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),response);g_assert_nonnull(action);
  gint64 until=g_get_monotonic_time()+(g_getenv("CWC_TEST_DAV_URL") ? 45:15)*G_USEC_PER_SEC;
  while(!gtk_widget_is_sensitive(action) && g_get_monotonic_time()<until) pump(10);
  if(!gtk_widget_is_sensitive(action)) {screenshot(dialog,"interaction-editor-not-ready.png");g_error("Editor action %d is not available: %s",response,gtk_label_get_text(GTK_LABEL(named(dialog,"event-error"))));}
}
static GtkWidget *interaction_conflict(GtkWidget *dialog) {
  GList *windows=gtk_window_list_toplevels();GtkWidget *found=NULL;
  for(GList *it=windows;it;it=it->next) if(gtk_widget_get_visible(it->data) && gtk_window_get_transient_for(GTK_WINDOW(it->data))==GTK_WINDOW(dialog) && named(it->data,"conflict-current")) found=it->data;
  g_list_free(windows);return found;
}
static void conflict_diagnostic(GtkWidget *dialog) {
  screenshot(dialog,"interaction-conflict.png");const gchar *names[]={"conflict-original","conflict-draft","conflict-current"};
  for(guint i=0;i<G_N_ELEMENTS(names);i++) {GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(named(dialog,names[i])));GtkTextIter a,b;gtk_text_buffer_get_bounds(buffer,&a,&b);g_autofree gchar *text=gtk_text_buffer_get_text(buffer,&a,&b,FALSE);g_test_message("%s:\n%s",names[i],text);}
}
static void save(Fixture *f, GtkWidget *dialog) {
  response_ready(dialog,GTK_RESPONSE_ACCEPT);g_object_ref(dialog); f->loads = 0; gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
  gint64 until = g_get_monotonic_time() + (g_getenv("CWC_TEST_DAV_URL") ? 45:15) * G_USEC_PER_SEC;
  while (gtk_widget_get_visible(dialog) && g_get_monotonic_time() < until) {pump(10);GtkWidget *conflict=interaction_conflict(dialog);if(conflict) {conflict_diagnostic(conflict);g_error("Pointer edit opened an unexpected conflict review");}}
  if(gtk_widget_get_visible(dialog)) {screenshot(dialog,"interaction-save-failure.png");g_error("Editor did not finish saving: %s",gtk_label_get_text(GTK_LABEL(named(dialog,"event-error"))));}
  g_object_unref(dialog); wait_load(f);
}
static void check_time(Fixture *f, const gchar *start, const gchar *end) {
  g_autoptr(GError) error = NULL; ICalComponent *component = NULL;
  g_assert_true(e_cal_client_get_object_sync(f->client, f->uid, NULL, &component, NULL, &error)); g_assert_no_error(error);
  g_autofree gchar *st = cwc_component_time_text(component, FALSE), *en = cwc_component_time_text(component, TRUE);
  g_assert_cmpstr(st, ==, start); g_assert_cmpstr(en, ==, end);g_autofree gchar *href=remote_verify(f,component,NULL,FALSE); g_object_unref(component);
}
static GtkWidget *march_target(GtkWidget *, guint);
static GtkWidget *date_action(GtkWidget *,const gchar *);
static GtkWidget *drag_to(Fixture *f, GtkWidget *source G_GNUC_UNUSED, gint sy, GtkWidget *target, gint tx, gint ty) {
  gboolean timeline=GTK_IS_LAYOUT(target);
  GDateTime *date=g_object_get_data(G_OBJECT(target), "drop-date"); guint day=date ? g_date_time_get_day_of_month(date):0;
  double fraction=tx/(double)MAX(1,gtk_widget_get_allocated_width(target));
  double minute=timeline ? ty+gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(target))):ty;
  gint sx,srcy,x,y; source=aim_event(f,f->days,sy,&sx,&srcy);
  target=timeline ? named(f->window,"calendar-timeline"):march_target(f->window,day); g_assert_nonnull(target);
  tx=(gint)(fraction*gtk_widget_get_allocated_width(target));
  ty=timeline ? (gint)(minute-gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(target)))):ty;
  point(target,tx,ty,&x,&y);
  guint before = drag_count; gulong begin_handler = g_signal_connect(source, "drag-begin", G_CALLBACK(began), NULL);
  button(TRUE); motion(sx + 16, srcy + 8); pump(100);
  for (gint i = 1; i <= 5; i++) motion(sx + (x-sx)*i/5, srcy + (y-srcy)*i/5);
  button(FALSE);
  if (g_signal_handler_is_connected(source, begin_handler)) g_signal_handler_disconnect(source, begin_handler);
  g_object_unref(source); g_assert_cmpuint(drag_count, >, before); return editor(f);
}
static GtkWidget *drag_timeline(Fixture *f, gint source_y, guint column, gint minute) {
  GtkWidget *timeline = NULL, *source = NULL; gint64 until = g_get_monotonic_time() + 5*G_USEC_PER_SEC;
  do { pump(20); timeline = named(f->window, "calendar-timeline"); source = event_button(f->window, f->uid, e_source_get_uid(f->source)); } while ((!source || gtk_widget_get_allocated_width(source) < 2) && g_get_monotonic_time() < until);
  if (!source) screenshot(f->window, "interaction-missing.png");
  g_assert_nonnull(source); g_assert_nonnull(timeline);
  GtkAllocation allocation; gtk_widget_get_allocation(timeline, &allocation);
  guint days = f->days;
  gint x = timeline_gutter(timeline) + (timeline_width(timeline)-timeline_gutter(timeline))*(column+.5)/MAX(1, days)-(gint)gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(timeline))), y = minute - gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline)));
  return drag_to(f, source, source_y, timeline, x, y);
}
static GtkWidget *march_target(GtkWidget *root, guint day) {
  GDateTime *date = g_object_get_data(G_OBJECT(root), "drop-date"); if (date && g_date_time_get_year(date)==2026 && g_date_time_get_month(date)==3 && g_date_time_get_day_of_month(date) == (gint)day) return root;
  if (GTK_IS_CONTAINER(root)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found = NULL;
    for (GList *it = children; it && !found; it = it->next) found = march_target(it->data, day);
    g_list_free(children); return found;
  }
  return NULL;
}
static void switch_view(Fixture *f, guint index, guint days) {
  f->days=days; f->loads = 0; cwc_window_set_view(CWC_WINDOW(f->window), index); wait_load(f);
  GtkWidget *timeline = named(f->window, "calendar-timeline"); if (timeline) g_object_set_data(G_OBJECT(timeline), "test-days", GUINT_TO_POINTER(days));
}
static void drag_workflow(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  GtkWidget *dialog = drag_timeline(f, 15, 0, 10*60+45); g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog, "event-start"))), ==, "2026-03-01 10:30:00");
  pump(100); screenshot(dialog, "drag-proposal.png");
  gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL); pump(50); check_time(f, "2026-03-01 09:00:00", "2026-03-01 10:00:00");
  dialog = drag_timeline(f, 15, 0, 10*60+45); save(f, dialog); check_time(f, "2026-03-01 10:30:00", "2026-03-01 11:30:00");
  dialog = drag_timeline(f, -1, 0, 13*60); save(f, dialog); check_time(f, "2026-03-01 10:30:00", "2026-03-01 13:00:00");
  dialog = drag_timeline(f, 3, 0, 11*60); save(f, dialog); check_time(f, "2026-03-01 11:00:00", "2026-03-01 13:00:00");
  switch_view(f, 1, 3); dialog = drag_timeline(f, 15, 1, 12*60+15); save(f, dialog); check_time(f, "2026-03-02 12:00:00", "2026-03-02 14:00:00");
  f->loads = 0; cwc_window_set_date(CWC_WINDOW(f->window), "2026-03-02"); wait_load(f); switch_view(f, 2, 7);
  dialog = drag_timeline(f, 15, week_column(3), 13*60+15); save(f, dialog); check_time(f, "2026-03-04 13:00:00", "2026-03-04 15:00:00");
  switch_view(f, 3, 0); GtkWidget *target = march_target(f->window, 6); g_assert_nonnull(target);
  dialog = drag_to(f, event_button(f->window, f->uid, e_source_get_uid(f->source)), 12, target, 30, 70); save(f, dialog); check_time(f, "2026-03-06 13:00:00", "2026-03-06 15:00:00");
  screenshot(f->window, "drag-month.png");
}
static void autoscroll(Fixture *f, gconstpointer data) {
  guint view = GPOINTER_TO_UINT(data), days = view == 0 ? 1 : view == 1 ? 3 : 7;
  if (view) switch_view(f, view, days);
  for (guint direction = 0; direction < 2; direction++) {
    gint sx, sy; GtkWidget *source = aim_event(f, days, 15, &sx, &sy), *timeline = named(f->window, "calendar-timeline");
    g_assert_nonnull(source);
    CwcEvent *dragged = g_object_get_data(G_OBJECT(source), "event");
    g_test_message("Autoscroll view=%u direction=%u pending=%s drag-target=%p", view, direction, dragged->pending_id ?: "", (void *)gtk_drag_source_get_target_list(source));
    guint begin_count = drag_count; gulong drag_handler = g_signal_connect(source, "drag-begin", G_CALLBACK(began), NULL);
    GtkAdjustment *adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline));
    g_test_message("Viewport scroll=%g event-size=%dx%d", gtk_adjustment_get_value(adjustment), gtk_widget_get_allocated_width(source), gtk_widget_get_allocated_height(source));
    gint height = gtk_widget_get_allocated_height(timeline);
    guint column = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(source), "geometry-column"))-1;
    gint x, y, tx = timeline_gutter(timeline)+(timeline_width(timeline)-timeline_gutter(timeline))*(column+.5)/days-(gint)gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(timeline)));
    point(timeline, tx, direction ? 4 : height-5, &x, &y);
    button(TRUE); motion(sx+16, sy+8); pump(100);
    for (gint i = 1; i <= 5; i++) motion(sx+(x-sx)*i/5, sy+(y-sy)*i/5);
    timeline = named(f->window,"calendar-timeline"); adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline));
    if(drag_count<=begin_count) {
      screenshot(f->window,"interaction-drag-failure.png");
      g_test_message("Drag source mapped=%d current=%d at %d,%d target %d,%d",gtk_widget_get_mapped(source),source==event_button(f->window,f->uid,e_source_get_uid(f->source)),sx,sy,x,y);
      CwcEvent *shown=gtk_widget_get_mapped(source) ? g_object_get_data(G_OBJECT(source),"event") : NULL;
      g_autofree gchar *shown_start=shown ? cwc_component_time_text(shown->component,FALSE):NULL;
      g_test_message("Displayed start=%s",shown_start ?: "");
    }
    g_assert_cmpuint(drag_count, >, begin_count);
    double before = gtk_adjustment_get_value(adjustment); pump(500); double after = gtk_adjustment_get_value(adjustment);
    if (direction) g_assert_cmpfloat(before-after, >, 60); else g_assert_cmpfloat(after-before, >, 60);
    point(timeline, tx, height/2, &x, &y); motion(x, y); pump(120);
    double stopped = gtk_adjustment_get_value(adjustment); pump(160); g_assert_cmpfloat(gtk_adjustment_get_value(adjustment), ==, stopped);
    gint minute = ((height/2+(gint)stopped-15+7)/15)*15;
    g_autofree gchar *expected_start = g_strdup_printf("2026-03-01 %02d:%02d:00", minute/60, minute%60);
    g_autofree gchar *expected_end = g_strdup_printf("2026-03-01 %02d:%02d:00", (minute+60)/60, (minute+60)%60);
    button(FALSE); GtkWidget *dialog = editor(f);
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog, "event-start"))), ==, expected_start);
    pump(120); timeline = named(f->window, "calendar-timeline");
    adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline)); g_assert_cmpfloat(gtk_adjustment_get_value(adjustment), ==, stopped);
    screenshot(dialog, direction ? "drag-scroll-up.png" : "drag-scroll-down.png");
    if(g_signal_handler_is_connected(source, drag_handler)) g_signal_handler_disconnect(source, drag_handler);
    g_object_unref(source); save(f, dialog); check_time(f, expected_start, expected_end);
    GtkWidget *restored = named(f->window, "calendar-timeline"); g_assert_cmpfloat(gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(restored))), ==, stopped);
  }
}
static GtkAdjustment *view_adjustment(Fixture *f) {
  GtkWidget *timeline=named(f->window,"calendar-timeline"); g_assert_nonnull(timeline);
  return gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline));
}
static double scroll_value(Fixture *f) { return gtk_adjustment_get_value(view_adjustment(f)); }
static GtkWidget *start_edge_drag(Fixture *f, gint source_y) {
  gint sx,sy,x,y; GtkWidget *source=aim_event(f,f->days,source_y,&sx,&sy);
  GtkWidget *timeline=named(f->window,"calendar-timeline"); g_assert_nonnull(timeline);
  point(timeline,200,gtk_widget_get_allocated_height(timeline)-5,&x,&y);
  guint before=drag_count; button(TRUE); motion(sx+16,sy+8); pump(100);
  for(gint i=1;i<=5;i++) motion(sx+(x-sx)*i/5,sy+(y-sy)*i/5);
  g_assert_cmpuint(drag_count,>,before); g_object_unref(source);
  return named(f->window,"calendar-timeline");
}
static void scroll_lifetime(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  GtkWidget *timeline=start_edge_drag(f,15);
  GtkAdjustment *adjustment=view_adjustment(f);
  double before=gtk_adjustment_get_value(adjustment); pump(160); g_assert_cmpfloat(gtk_adjustment_get_value(adjustment),>,before);
  gint x,y; point(timeline,200,-20,&x,&y); motion(x,y); pump(100);
  double outside=gtk_adjustment_get_value(adjustment); pump(160); g_assert_cmpfloat(gtk_adjustment_get_value(adjustment),==,outside);
  point(timeline,200,gtk_widget_get_allocated_height(timeline)-5,&x,&y); motion(x,y); pump(160);
  g_assert_cmpfloat(gtk_adjustment_get_value(adjustment),>,outside);
  GdkKeymapKey *keys=NULL; gint count=0; g_assert_true(gdk_keymap_get_entries_for_keyval(gdk_keymap_get_for_display(gdk_display_get_default()),GDK_KEY_Escape,&keys,&count)); g_assert_cmpint(count,>,0);
  gpointer display=GDK_DISPLAY_XDISPLAY(gdk_display_get_default());
  g_assert_true(fake_key(display,keys[0].keycode,TRUE,0)); g_assert_true(fake_key(display,keys[0].keycode,FALSE,0)); g_free(keys); gdk_display_flush(gdk_display_get_default()); pump(400); button(FALSE);
  double stopped=scroll_value(f); cwc_window_reload(CWC_WINDOW(f->window)); pump(300); stable_event(f,1); g_assert_cmpfloat(scroll_value(f),==,stopped);
  check_time(f,"2026-03-01 09:00:00","2026-03-01 10:00:00");
  gtk_adjustment_set_value(view_adjustment(f),420); pump(100);
  timeline=start_edge_drag(f,-1); adjustment=view_adjustment(f); pump(120);
  gint end_minute=((gtk_widget_get_allocated_height(timeline)-5+(gint)gtk_adjustment_get_value(adjustment)+7)/15)*15;
  g_autofree gchar *expected_end=g_strdup_printf("2026-03-01 %02d:%02d:00",end_minute/60,end_minute%60);
  stopped=gtk_adjustment_get_value(adjustment); button(FALSE); GtkWidget *dialog=editor(f);
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-03-01 09:00:00");
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,expected_end);
  cwc_window_reload(CWC_WINDOW(f->window)); pump(300); stable_event(f,1); g_assert_cmpfloat(scroll_value(f),==,stopped);
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL); check_time(f,"2026-03-01 09:00:00","2026-03-01 10:00:00");
  gtk_adjustment_set_value(view_adjustment(f),420); pump(100);
  timeline=start_edge_drag(f,15); pump(120); adjustment=g_object_ref(view_adjustment(f)); gtk_widget_destroy(f->window); f->window=NULL;
  pump(120); stopped=gtk_adjustment_get_value(adjustment); pump(200); g_assert_cmpfloat(gtk_adjustment_get_value(adjustment),==,stopped); button(FALSE); g_object_unref(adjustment);
}
static void live_during_drag(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(CwcCalendarWatch) watch = cwc_calendar_watch_new();
  gint64 until = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  while (!cwc_calendar_watch_ready(watch, e_source_get_uid(f->source)) && g_get_monotonic_time() < until) pump(10);
  g_assert_true(cwc_calendar_watch_ready(watch, e_source_get_uid(f->source))); pump(500);
  GtkWidget *source = event_button(f->window, f->uid, e_source_get_uid(f->source)); g_assert_nonnull(source); g_object_ref(source);
  gint x, y; point(source, 20, 15, &x, &y); motion(x, y); button(TRUE);
  guint before = f->loads;
  g_autoptr(GError) error = NULL; g_autoptr(ICalComponent) component = NULL;
  g_assert_true(e_cal_client_get_object_sync(f->client, f->uid, NULL, &component, NULL, &error)); g_assert_no_error(error);
  i_cal_component_set_summary(component, "Externally changed while pressed");
  g_assert_true(e_cal_client_modify_object_sync(f->client, component, E_CAL_OBJ_MOD_ALL, E_CAL_OPERATION_FLAG_NONE, NULL, &error)); g_assert_no_error(error);
  pump(1000); g_assert_cmpuint(f->loads, ==, before); g_assert_true(gtk_widget_get_mapped(source));
  motion(x + 20, y + 12); pump(150); g_assert_nonnull(g_object_get_data(G_OBJECT(source), "cwc-event"));
  i_cal_component_set_summary(component, "Externally changed during drag");
  g_assert_true(e_cal_client_modify_object_sync(f->client, component, E_CAL_OBJ_MOD_ALL, E_CAL_OPERATION_FLAG_NONE, NULL, &error)); g_assert_no_error(error);
  pump(1800); g_assert_cmpuint(f->loads, ==, before); g_assert_true(gtk_widget_get_mapped(source));
  GdkKeymapKey *keys = NULL; gint count = 0;
  g_assert_true(gdk_keymap_get_entries_for_keyval(gdk_keymap_get_for_display(gdk_display_get_default()), GDK_KEY_Escape, &keys, &count)); g_assert_cmpint(count, >, 0);
  gpointer display = GDK_DISPLAY_XDISPLAY(gdk_display_get_default());
  g_assert_true(fake_key(display, keys[0].keycode, TRUE, 0)); g_assert_true(fake_key(display, keys[0].keycode, FALSE, 0));
  g_free(keys); gdk_display_flush(gdk_display_get_default()); pump(400); button(FALSE); g_object_unref(source);
  until = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  CwcEvent *event = NULL;
  do {
    pump(10); source = event_button(f->window, f->uid, e_source_get_uid(f->source));
    event = source ? g_object_get_data(G_OBJECT(source), "event") : NULL;
  } while ((!event || g_strcmp0(i_cal_component_get_summary(event->component), "Externally changed during drag")) && g_get_monotonic_time() < until);
  g_assert_nonnull(event); g_assert_cmpstr(i_cal_component_get_summary(event->component), ==, "Externally changed during drag");
  g_assert_cmpuint(f->loads, >, before); check_time(f, "2026-03-01 09:00:00", "2026-03-01 10:00:00");
}
static gboolean delivered_press(GtkWidget *widget G_GNUC_UNUSED,GdkEventButton *event G_GNUC_UNUSED,gpointer data) {
  *(gboolean *)data=TRUE; return FALSE;
}
static GdkFilterReturn hold_press(GdkXEvent *native, GdkEvent *event G_GNUC_UNUSED, gpointer data) {
  XEvent *xevent=native;
  if(xevent->type==ButtonPress && xevent->xbutton.button==1) { *(gboolean *)data=TRUE; return GDK_FILTER_REMOVE; }
  return GDK_FILTER_CONTINUE;
}
static void physical_press(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  gint x,y; GtkWidget *source=aim_event(f,1,15,&x,&y); guint before=f->loads; gboolean held=FALSE,delivered=FALSE;
  gulong handler=g_signal_connect(source,"button-press-event",G_CALLBACK(delivered_press),&delivered);
  /* Keep GTK's press handler pending while the X server owns the press. */
  gdk_window_add_filter(NULL,hold_press,&held); button(TRUE); g_assert_true(held); g_assert_false(delivered);
  g_autoptr(GError) error=NULL; g_autoptr(ICalComponent) component=NULL;
  g_assert_true(e_cal_client_get_object_sync(f->client,f->uid,NULL,&component,NULL,&error)); g_assert_no_error(error);
  i_cal_component_set_summary(component,"Changed before GTK press dispatch");
  g_assert_true(e_cal_client_modify_object_sync(f->client,component,E_CAL_OBJ_MOD_ALL,E_CAL_OPERATION_FLAG_NONE,NULL,&error)); g_assert_no_error(error);
  cwc_window_reload(CWC_WINDOW(f->window)); pump(1000);
  g_assert_false(delivered); g_assert_cmpuint(f->loads,==,before); g_assert_true(gtk_widget_get_mapped(source));
  motion(1300,900); cwc_window_reload(CWC_WINDOW(f->window)); pump(300); g_assert_cmpuint(f->loads,==,before);
  gdk_window_remove_filter(NULL,hold_press,&held);
  if(g_signal_handler_is_connected(source,handler)) g_signal_handler_disconnect(source,handler);
  button(FALSE); g_object_unref(source);
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  CwcEvent *event=NULL;
  do {
    pump(10); GtkWidget *current=event_button(f->window,f->uid,e_source_get_uid(f->source)); event=current ? g_object_get_data(G_OBJECT(current),"event"):NULL;
  } while((!event || g_strcmp0(i_cal_component_get_summary(event->component),"Changed before GTK press dispatch")) && g_get_monotonic_time()<until);
  g_assert_nonnull(event); g_assert_cmpstr(i_cal_component_get_summary(event->component),==,"Changed before GTK press dispatch"); g_assert_cmpuint(f->loads,>,before);
}
static void press_during_publication(GObject *label,GParamSpec *spec G_GNUC_UNUSED,gpointer data) {
  gboolean *injected=data;
  if(!*injected && !*gtk_label_get_text(GTK_LABEL(label))) {
    *injected=TRUE; g_assert_true(fake_button(GDK_DISPLAY_XDISPLAY(gdk_display_get_default()),1,TRUE,0)); gdk_display_flush(gdk_display_get_default());
  }
}
static void publication_press(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  gint x,y; GtkWidget *source=aim_event(f,1,15,&x,&y),*status=named(f->window,"calendar-status");
  gboolean injected=FALSE,held=FALSE,delivered=FALSE; guint before=f->loads;
  gulong press=g_signal_connect(source,"button-press-event",G_CALLBACK(delivered_press),&delivered);
  gulong notify=g_signal_connect(status,"notify::label",G_CALLBACK(press_during_publication),&injected);
  gdk_window_add_filter(NULL,hold_press,&held); cwc_window_reload(CWC_WINDOW(f->window));
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(!injected && g_get_monotonic_time()<until) pump(10);
  g_assert_true(injected); pump(100); g_assert_true(held); g_assert_false(delivered);
  g_assert_cmpuint(f->loads,==,before); g_assert_true(gtk_widget_get_mapped(source));
  CwcEvent *event=g_object_get_data(G_OBJECT(source),"event"); g_assert_nonnull(event);
  g_assert_cmpstr(i_cal_component_get_uid(event->component),==,f->uid);
  g_signal_handler_disconnect(status,notify);
  if(g_signal_handler_is_connected(source,press)) g_signal_handler_disconnect(source,press);
  gdk_window_remove_filter(NULL,hold_press,&held); button(FALSE); g_object_unref(source);
  until=g_get_monotonic_time()+10*G_USEC_PER_SEC; while(f->loads<=before && g_get_monotonic_time()<until) pump(10);
  g_assert_cmpuint(f->loads,>,before); g_assert_nonnull(stable_event(f,1));
}
static void date_and_slot(Fixture *f, gconstpointer data G_GNUC_UNUSED) {
  GtkWidget *pick = named(f->window, "date-picker-button"); gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(pick), TRUE); pump(100);
  GtkWidget *popover = GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(pick))), *cal = named(popover, "date-picker-calendar"); g_assert_nonnull(cal);
  cwc_date_calendar_select_month(CWC_DATE_CALENDAR(cal), 1, 2028); cwc_date_calendar_select_day(CWC_DATE_CALENDAR(cal), 29);
  pump(100);gint minimum=0;gtk_widget_get_preferred_width(cal,&minimum,NULL);g_assert_cmpint(gtk_widget_get_allocated_width(cal),>=,minimum);
  const gchar *controls[]={"date-picker-entry","date-picker-go"};
  for(guint i=0;i<G_N_ELEMENTS(controls);i++) {GtkWidget *control=named(popover,controls[i]);gint x=0,y=0;g_assert_true(gtk_widget_translate_coordinates(control,f->window,0,0,&x,&y));g_assert_cmpint(y,>=,0);g_assert_cmpint(y+gtk_widget_get_allocated_height(control),<=,gtk_widget_get_allocated_height(f->window));}
  screenshot(f->window, "date-picker.png");
  f->loads = 0; gtk_button_clicked(GTK_BUTTON(named(popover, "date-picker-go"))); wait_load(f);
  g_assert_nonnull(strstr(gtk_button_get_label(GTK_BUTTON(pick)), "2028"));
  GtkWidget *timeline = named(f->window, "calendar-timeline"); gint x, y;
  gtk_adjustment_set_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline)), 600); pump(100);
  point(timeline, 200, 14*60+15-600, &x, &y); motion(x, y); button(TRUE); button(FALSE);
  guint before=f->loads; cwc_window_reload(CWC_WINDOW(f->window)); pump(60); g_assert_cmpuint(f->loads,==,before);
  button(TRUE); button(FALSE);
  GtkWidget *dialog = editor(f); g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog, "event-start"))), ==, "2028-02-29 14:15:00");
  pump(100); screenshot(dialog, "time-slot-editor.png");
  gtk_entry_set_text(GTK_ENTRY(named(dialog, "event-title")), "Created in a time slot"); save(f, dialog);
  g_autoptr(GError) error = NULL; g_autoptr(GDateTime) start = g_date_time_new_local(2028, 2, 29, 0, 0, 0), end = g_date_time_add_days(start, 1);
  g_autoptr(GPtrArray) events = cwc_calendar_query(f->client, g_date_time_to_unix(start), g_date_time_to_unix(end), NULL, &error); g_assert_no_error(error);
  g_assert_cmpuint(events->len, ==, 1); g_assert_cmpstr(i_cal_component_get_summary(((CwcEvent *)events->pdata[0])->component), ==, "Created in a time slot");
  g_assert_true(cwc_calendar_remove(f->client,((CwcEvent *)events->pdata[0])->component,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
}
static gboolean confirm_event_delete(gpointer data G_GNUC_UNUSED) {
  GList *windows=gtk_window_list_toplevels();gboolean found=FALSE;
  for(GList *it=windows;it;it=it->next) if(GTK_IS_MESSAGE_DIALOG(it->data) && gtk_widget_get_visible(it->data)) {gtk_dialog_response(GTK_DIALOG(it->data),GTK_RESPONSE_OK);found=TRUE;}
  g_list_free(windows);return found ? G_SOURCE_REMOVE:G_SOURCE_CONTINUE;
}
static void reveal_point(GtkWidget *widget,gint x,gint y) {
  for(guint pass=0;pass<4;pass++) {
    GtkWidget *viewport=gtk_widget_get_ancestor(widget,GTK_TYPE_VIEWPORT),*popover=gtk_widget_get_ancestor(widget,GTK_TYPE_POPOVER);gboolean changed=FALSE;
    GtkWidget *layout=gtk_widget_get_ancestor(widget,GTK_TYPE_LAYOUT);
    if(layout) {
      GtkWidget *child=widget;while(gtk_widget_get_parent(child)!=layout) child=gtk_widget_get_parent(child);
      gint px=0,py=0,cx=0,cy=0;gtk_container_child_get(GTK_CONTAINER(layout),child,"x",&cx,"y",&cy,NULL);
      g_assert_true(gtk_widget_translate_coordinates(widget,child,x,y,&px,&py));px+=cx;py+=cy;
      GtkAdjustment *h=gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(layout)),*v=gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(layout));
      double old_h=gtk_adjustment_get_value(h),old_v=gtk_adjustment_get_value(v);
      gtk_adjustment_clamp_page(h,MAX(0,px-4),px+24);gtk_adjustment_clamp_page(v,MAX(0,py-4),py+24);changed|=old_h!=gtk_adjustment_get_value(h) || old_v!=gtk_adjustment_get_value(v);
      if(g_getenv("CWC_TEST_POINTER_TRACE")) g_test_message("Reveal layout pass=%u target=%d,%d h=%.0f->%.0f page=%.0f v=%.0f->%.0f",pass,px,py,old_h,gtk_adjustment_get_value(h),gtk_adjustment_get_page_size(h),old_v,gtk_adjustment_get_value(v));
    }
    while(viewport) {
      if(popover && !gtk_widget_is_ancestor(viewport,popover)) break;
      if(g_getenv("CWC_TEST_POINTER_TRACE")) g_test_message("Reveal viewport pass=%u type=%s",pass,G_OBJECT_TYPE_NAME(viewport));
      GtkWidget *content=gtk_bin_get_child(GTK_BIN(viewport));gint px=0,py=0;g_assert_true(gtk_widget_translate_coordinates(widget,content,x,y,&px,&py));
      GtkAdjustment *h=gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(viewport)),*v=gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(viewport));double old_h=gtk_adjustment_get_value(h),old_v=gtk_adjustment_get_value(v);
      gtk_adjustment_clamp_page(h,MAX(0,px-4),px+24);gtk_adjustment_clamp_page(v,MAX(0,py-4),py+24);changed|=old_h!=gtk_adjustment_get_value(h) || old_v!=gtk_adjustment_get_value(v);
      GtkWidget *parent=gtk_widget_get_parent(viewport);viewport=parent ? gtk_widget_get_ancestor(parent,GTK_TYPE_VIEWPORT):NULL;
    }
    if(changed) pump(100);else break;
  }
}
static void click_pointer(GtkWidget *widget,gint x,gint y) {reveal_point(widget,x,y);gint rx,ry;point(widget,x,y,&rx,&ry);motion(rx,ry);button(TRUE);button(FALSE);}
static GtkWidget *month_create(GtkWidget *root,guint day) {
  GDateTime *date=g_object_get_data(G_OBJECT(root),"date");if(GTK_IS_BUTTON(root) && date && g_date_time_get_year(date)==2026 && g_date_time_get_month(date)==3 && g_date_time_get_day_of_month(date)==(gint)day) return root;
  if(GTK_IS_CONTAINER(root)) {GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;for(GList *it=children;it && !found;it=it->next) found=month_create(it->data,day);g_list_free(children);return found;}return NULL;
}
static GPtrArray *crud_events(Fixture *f) {
  g_autoptr(GError) error=NULL;g_autoptr(GDateTime) start=g_date_time_new_local(2026,3,1,0,0,0),end=g_date_time_add_days(start,10);
  GPtrArray *events=cwc_calendar_query(f->client,g_date_time_to_unix(start),g_date_time_to_unix(end),NULL,&error);g_assert_no_error(error);return events;
}
static GtkWidget *crud_button(Fixture *f,const gchar *uid) {
  GtkWidget *previous=NULL;gint width=0,height=0;gint64 stable=0,until=g_get_monotonic_time()+(g_getenv("CWC_TEST_DAV_URL") ? 45:15)*G_USEC_PER_SEC;
  while(g_get_monotonic_time()<until) {
    pump(20);GtkWidget *event=event_button(f->window,uid,e_source_get_uid(f->source));
    if(!event || !gtk_widget_get_mapped(event)) {stable=0;continue;}
    gint w=gtk_widget_get_allocated_width(event),h=gtk_widget_get_allocated_height(event);
    if(event!=previous || w!=width || h!=height || w<24 || h<16) stable=0;
    previous=event;width=w;height=h;if(!stable) stable=g_get_monotonic_time();
    if(w>=24 && h>=16 && g_get_monotonic_time()-stable>=250000) return event;
  }
  g_error("Created event did not finish layout");return NULL;
}
static void click_current(Fixture *f,const gchar *uid,const gchar *iso) {
  gint64 until=g_get_monotonic_time()+(g_getenv("CWC_TEST_DAV_URL") ? 45:15)*G_USEC_PER_SEC;
  while(g_get_monotonic_time()<until) {
    GtkWidget *item=uid ? crud_button(f,uid):date_action(f->window,iso);if(!item) {pump(20);continue;}g_object_ref(item);gboolean ready=FALSE;gint x=0,y=0;
    reveal_point(item,20,10);
    if(gtk_widget_get_mapped(item) && gtk_widget_get_allocated_width(item)>=24 && gtk_widget_get_allocated_height(item)>=16) {
      point(item,20,10,&x,&y);motion(x,y);
      GtkWidget *current=uid ? event_button(f->window,uid,e_source_get_uid(f->source)):date_action(f->window,iso);
      if(current==item && gtk_widget_get_mapped(item)) {gint px=0,py=0;point(item,20,10,&px,&py);ready=px==x && py==y;}
      GtkWidget *layout=gtk_widget_get_ancestor(item,GTK_TYPE_LAYOUT);
      if(ready && layout) {
        gint ox=0,oy=0;GdkWindow *clip=gtk_widget_get_window(layout);gdk_window_get_origin(clip,&ox,&oy);
        ready=x>=ox && x<ox+gdk_window_get_width(clip) && y>=oy && y<oy+gdk_window_get_height(clip);
      }

    }
    if(ready) {
      gboolean delivered=FALSE;gulong handler=0;g_autoptr(GtkAdjustment) h=NULL,v=NULL;
      if(g_getenv("CWC_TEST_POINTER_TRACE")) {
        GtkWidget *parent=gtk_widget_get_parent(item);
        if(GTK_IS_LAYOUT(parent)) {
          gint bx=0,by=0;gtk_container_child_get(GTK_CONTAINER(parent),item,"x",&bx,"y",&by,NULL);
          h=g_object_ref(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(parent)));v=g_object_ref(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(parent)));
          g_test_message("Pointer target=%d,%d widget=%d,%d %dx%d scroll=%.0f,%.0f",x,y,bx,by,gtk_widget_get_allocated_width(item),gtk_widget_get_allocated_height(item),gtk_adjustment_get_value(h),gtk_adjustment_get_value(v));
          GtkWidget *headers=named(f->window,"calendar-day-header-scroll");
          g_test_message("Viewport layout=%d window=%d scroller=%d header=%d margin=%d header-viewport=%d h-page=%.0f upper=%.0f",gtk_widget_get_allocated_width(parent),gdk_window_get_width(gtk_widget_get_window(parent)),gtk_widget_get_allocated_width(gtk_widget_get_parent(parent)),gtk_widget_get_allocated_width(headers),gtk_widget_get_margin_end(headers),gtk_widget_get_allocated_width(gtk_bin_get_child(GTK_BIN(headers))),gtk_adjustment_get_page_size(h),gtk_adjustment_get_upper(h));
          handler=g_signal_connect(item,"button-press-event",G_CALLBACK(delivered_press),&delivered);
        }
      }
      button(TRUE);
      if(h) g_test_message("Pointer press delivered=%d scroll=%.0f,%.0f",delivered,gtk_adjustment_get_value(h),gtk_adjustment_get_value(v));
      button(FALSE);if(handler && g_signal_handler_is_connected(item,handler)) g_signal_handler_disconnect(item,handler);
      g_object_unref(item);return;
    }g_object_unref(item);pump(20);
  }
  screenshot(f->window,"interaction-click-target.png");g_error("The pointer could not reach the current calendar item");
}
static void four_view_crud(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  f->loads=0;cwc_window_set_date(CWC_WINDOW(f->window),"2026-03-02");wait_load(f);
  for(guint view=0;view<4;view++) {
    g_test_message("View %u: create",view);
    if(view) switch_view(f,view,view==1 ? 3:view==2 ? 7:0);
    if(view<3) {
      /* A background snapshot can replace the timeline while GTK dispatches
       * scrolling or motion. Aim at the current widget, then double-click
       * the screen coordinates without retaining a child across dispatch. */
      gboolean aimed=FALSE;gint rx=0,ry=0;
      gint64 until=g_get_monotonic_time()+(g_getenv("CWC_TEST_DAV_URL") ? 45:15)*G_USEC_PER_SEC;
      while(!aimed && g_get_monotonic_time()<until) {
        GtkWidget *timeline=named(f->window,"calendar-timeline");g_assert_nonnull(timeline);g_object_ref(timeline);
        gtk_adjustment_set_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline)),600);pump(100);
        if(timeline==named(f->window,"calendar-timeline") && gtk_widget_get_mapped(timeline)) {
          gint x=timeline_gutter(timeline)+(timeline_width(timeline)-timeline_gutter(timeline))*((view==2 ? week_column(3):view)+.5)/f->days-(gint)gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(timeline)));
          gint y=14*60+15-(gint)gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline)));
          point(timeline,x,y,&rx,&ry);motion(rx,ry);
          if(timeline==named(f->window,"calendar-timeline") && gtk_widget_get_mapped(timeline)) {
            gint current_x,current_y;point(timeline,x,y,&current_x,&current_y);aimed=current_x==rx && current_y==ry;
          }
        }
        g_object_unref(timeline);
      }
      g_assert_true(aimed);button(TRUE);button(FALSE);button(TRUE);button(FALSE);
    } else click_current(f,NULL,"2026-03-05");
    GtkWidget *dialog=editor(f);g_autofree gchar *title=g_strdup_printf("Created from view %u",view),*start=g_strdup_printf("2026-03-%02u %s",2+view,view==3 ? "00:00:00":"14:15:00");
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,start);gtk_entry_set_text(GTK_ENTRY(named(dialog,"event-title")),title);save(f,dialog);
    g_autoptr(GPtrArray) rows=crud_events(f);CwcEvent *created=NULL;
    for(guint i=0;i<rows->len;i++) {CwcEvent *event=rows->pdata[i];if(!g_strcmp0(i_cal_component_get_summary(event->component),title)) {g_assert_null(created);created=event;}}
    g_assert_nonnull(created);g_autofree gchar *uid=g_strdup(i_cal_component_get_uid(created->component)),*href=remote_verify(f,created->component,NULL,FALSE);
    g_test_message("View %u: edit",view);click_current(f,uid,NULL);dialog=editor(f);
    g_autofree gchar *edited=g_strdup_printf("Edited from view %u",view);gtk_entry_set_text(GTK_ENTRY(named(dialog,"event-title")),edited);save(f,dialog);
    g_autoptr(ICalComponent) latest=NULL;g_autoptr(GError) error=NULL;g_assert_true(e_cal_client_get_object_sync(f->client,uid,NULL,&latest,NULL,&error));g_assert_no_error(error);g_assert_cmpstr(i_cal_component_get_summary(latest),==,edited);
    g_autofree gchar *updated_href=remote_verify(f,latest,href,FALSE);
    g_test_message("View %u: delete",view);g_autofree gchar *shot=g_strdup_printf("crud-view-%u.png",view);screenshot(f->window,shot);click_current(f,uid,NULL);dialog=editor(f);response_ready(dialog,GTK_RESPONSE_REJECT);g_object_ref(dialog);f->loads=0;
    g_timeout_add(10,confirm_event_delete,NULL);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_REJECT);
    gint64 until=g_get_monotonic_time()+(g_getenv("CWC_TEST_DAV_URL") ? 45:15)*G_USEC_PER_SEC;while(gtk_widget_get_visible(dialog) && g_get_monotonic_time()<until) pump(10);g_assert_false(gtk_widget_get_visible(dialog));g_object_unref(dialog);wait_load(f);
    g_autoptr(GPtrArray) remaining=crud_events(f);for(guint i=0;i<remaining->len;i++) g_assert_cmpstr(i_cal_component_get_uid(((CwcEvent *)remaining->pdata[i])->component),!=,uid);
    until=g_get_monotonic_time()+(g_getenv("CWC_TEST_DAV_URL") ? 45:10)*G_USEC_PER_SEC;while(event_button(f->window,uid,e_source_get_uid(f->source)) && g_get_monotonic_time()<until) pump(20);g_assert_null(event_button(f->window,uid,e_source_get_uid(f->source)));
    g_autofree gchar *deleted_href=remote_verify(f,latest,href,TRUE);g_test_message("View %u: pointer creation, edit, deletion and EDS query%s passed",view,g_getenv("CWC_TEST_DAV_URL") ? "; independent HTTP verification":"");
  }
}
static guint month_segments(GtkWidget *root,const gchar *uid,GPtrArray *found) {
  guint count=0;CwcEvent *event=g_object_get_data(G_OBJECT(root),"event");
  if(event && gtk_widget_get_visible(root) && !g_strcmp0(i_cal_component_get_uid(event->component),uid) && g_object_get_data(G_OBJECT(root),"month-columns")) {if(found) g_ptr_array_add(found,root);count++;}
  if(GTK_IS_CONTAINER(root)) {GList *children=gtk_container_get_children(GTK_CONTAINER(root));for(GList *it=children;it;it=it->next) count+=month_segments(it->data,uid,found);g_list_free(children);}return count;
}
static gint dated_x(GtkWidget *item,guint day,gboolean month) {
  if(!month) return 20;
  GDateTime *start=g_object_get_data(G_OBJECT(item),"date-segment");guint columns=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item),"month-columns"));
  return 20+(day-g_date_time_get_day_of_month(start))*gtk_widget_get_allocated_width(item)/MAX(1,columns);
}
static GtkWidget *dated_event(Fixture *f,const gchar *uid,guint day,gboolean month) {
  GtkWidget *previous=NULL;gint old_x=0,old_y=0,old_width=0;gint64 stable=0,until=g_get_monotonic_time()+(g_getenv("CWC_TEST_DAV_URL") ? 45:15)*G_USEC_PER_SEC;
  while(g_get_monotonic_time()<until) {
    pump(20);GtkWidget *found=NULL;
    if(month) {g_autoptr(GPtrArray) rows=g_ptr_array_new();month_segments(f->window,uid,rows);for(guint i=0;i<rows->len;i++) {GtkWidget *item=rows->pdata[i];GDateTime *date=g_object_get_data(G_OBJECT(item),"date-segment");if(date) {guint first=g_date_time_get_day_of_month(date),columns=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item),"month-columns"));if(day>=first && day<first+columns) found=item;}}}
    else {GtkWidget *box=march_target(f->window,day);found=box ? event_button(box,uid,e_source_get_uid(f->source)):NULL;}
    if(!found || !gtk_widget_get_mapped(found) || gtk_widget_get_allocated_width(found)<64 || gtk_widget_get_allocated_height(found)<18) {stable=0;continue;}
    gint x=0,y=0;point(found,dated_x(found,day,month),10,&x,&y);gint width=gtk_widget_get_allocated_width(found);
    if(found!=previous || x!=old_x || y!=old_y || width!=old_width) stable=0;
    previous=found;old_x=x;old_y=y;old_width=width;if(!stable) stable=g_get_monotonic_time();if(g_get_monotonic_time()-stable>=250000) return found;
  }
  g_error("The dated event did not finish layout");return NULL;
}
static GtkWidget *aim_dated_event(Fixture *f,const gchar *uid,guint day,gboolean month,gint *x,gint *y) {
  gint64 until=g_get_monotonic_time()+(g_getenv("CWC_TEST_DAV_URL") ? 45:15)*G_USEC_PER_SEC;
  while(g_get_monotonic_time()<until) {
    GtkWidget *item=dated_event(f,uid,day,month);g_object_ref(item);gint offset=dated_x(item,day,month);reveal_point(item,offset,10);
    if(gtk_widget_get_mapped(item) && gtk_widget_get_toplevel(item)==f->window) {
      point(item,offset,10,x,y);motion(*x,*y);
      if(gtk_widget_get_mapped(item) && gtk_widget_get_toplevel(item)==f->window) {gint px=0,py=0;point(item,offset,10,&px,&py);if(px==*x && py==*y) return item;}
    }
    g_object_unref(item);
  }
  g_error("The pointer could not reach the dated event");return NULL;
}
static GtkWidget *month_overflow(GtkWidget *root,guint day) {
  GDateTime *date=g_object_get_data(G_OBJECT(root),"month-date");
  if(date && !gtk_widget_get_visible(root)) return NULL;
  if(date && g_date_time_get_year(date)==2026 && g_date_time_get_month(date)==3 && g_date_time_get_day_of_month(date)==(gint)day) return root;
  if(GTK_IS_CONTAINER(root)) {GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;for(GList *it=children;it && !found;it=it->next) found=month_overflow(it->data,day);g_list_free(children);return found;}return NULL;
}
static void month_font_bounds(Fixture *f,const gchar *uid) {
  GtkWidget *toolbar=named(f->window,"calendar-toolbar");g_assert_nonnull(toolbar);GList *buttons=gtk_container_get_children(GTK_CONTAINER(toolbar));gint row=-1;
  for(GList *it=buttons;it;it=it->next) {gint x=0,y=0;g_assert_true(gtk_widget_translate_coordinates(it->data,toolbar,0,0,&x,&y));if(row<0) row=y;g_assert_cmpint(y,==,row);g_assert_cmpint(x,>=,0);g_assert_cmpint(x+gtk_widget_get_allocated_width(it->data),<=,gtk_widget_get_allocated_width(toolbar));}g_list_free(buttons);

  g_autoptr(GPtrArray) segments=g_ptr_array_new();month_segments(f->window,uid,segments);g_assert_cmpuint(segments->len,==,2);
  for(guint i=0;i<segments->len;i++) {
    GtkWidget *item=segments->pdata[i];GDateTime *date=g_object_get_data(G_OBJECT(item),"date-segment");guint day=g_date_time_get_day_of_month(date);
    GtkWidget *cell=march_target(f->window,day),*header=month_create(f->window,day);gint x=0,y=0,hx=0,hy=0,cx=0,cy=0;
    g_assert_true(gtk_widget_translate_coordinates(item,f->window,0,0,&x,&y));g_assert_true(gtk_widget_translate_coordinates(header,f->window,0,0,&hx,&hy));g_assert_true(gtk_widget_translate_coordinates(cell,f->window,0,0,&cx,&cy));
    g_assert_cmpint(y,>=,hy+gtk_widget_get_allocated_height(header));g_assert_cmpint(y+gtk_widget_get_allocated_height(item),<=,cy+gtk_widget_get_allocated_height(cell)-1);
  }
  GtkWidget *more=month_overflow(f->window,7),*cell=march_target(f->window,7);g_assert_nonnull(more);gint x=0,y=0,cx=0,cy=0;
  g_assert_true(gtk_widget_translate_coordinates(more,f->window,0,0,&x,&y));g_assert_true(gtk_widget_translate_coordinates(cell,f->window,0,0,&cx,&cy));
  g_assert_cmpint(y+gtk_widget_get_allocated_height(more),<=,cy+gtk_widget_get_allocated_height(cell)-1);
}
/* Same-sized months must not resize the grid when events are added or removed. */
static gint month_height(Fixture *f,const gchar *date) {
  f->loads=0;cwc_window_set_date(CWC_WINDOW(f->window),date);wait_load(f);
  GtkWidget *header=date_action(f->window,date);g_assert_nonnull(header);
  GtkWidget *frame=gtk_widget_get_ancestor(header,GTK_TYPE_FRAME);
  gint cell=gtk_widget_get_allocated_height(frame);
  GtkWidget *scroll=named(f->window,"calendar-month-scroll");
  g_test_message("Month week %s: window=%d viewport=%d cell=%d",date,gtk_widget_get_allocated_height(f->window),gtk_widget_get_allocated_height(scroll),cell);
  return cell;
}
static void month_height_stable(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error=NULL;
  g_autoptr(GPtrArray) seeded=g_ptr_array_new_with_free_func(g_object_unref);
  for(guint i=0;i<5;i++) {
    g_autoptr(GDateTime) start=g_date_time_new_local(2026,3,15,9+i,0,0),end=g_date_time_add_hours(start,1);
    ICalComponent *event=cwc_event_build("Busy day",start,end,FALSE,&error);
    g_assert_true(cwc_calendar_save(f->client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
    g_ptr_array_add(seeded,event);
  }
  switch_view(f,3,0);
  g_autoptr(CwcPreferences) prefs=cwc_preferences_new("/usr/bin/clock-with-caldav");
  guint saved=cwc_preferences_week_start(prefs);
  g_assert_true(cwc_preferences_set_week_start(prefs,0,&error));g_assert_no_error(error);
  gint heights[2][2];
  for(guint i=0;i<2;i++) {
    gtk_window_resize(GTK_WINDOW(f->window),1120,i ? 980:530);pump(250);
    heights[i][0]=month_height(f,"2026-03-15");
    heights[i][1]=month_height(f,"2026-04-15");
  }
  for(guint i=0;i<2;i++) g_assert_cmpint(heights[i][0],==,heights[i][1]);
  g_assert_cmpint(heights[1][0],>,heights[0][0]);
  g_assert_true(cwc_preferences_set_week_start(prefs,saved,&error));g_assert_no_error(error);
  for(guint i=0;i<seeded->len;i++) {
    g_assert_true(cwc_calendar_remove(f->client,seeded->pdata[i],E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  }
}
static void month_spans(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error=NULL;g_autoptr(GPtrArray) seeded=g_ptr_array_new_with_free_func(g_object_unref);
  for(guint i=0;i<8;i++) {
    g_autoptr(GDateTime) start=i==0 ? g_date_time_new_local(2026,3,6,0,0,0) : i==7 ? g_date_time_new_local(2026,3,8,23,0,0) : g_date_time_new_local(2026,3,7,9+i,0,0);
    g_autoptr(GDateTime) end=i==0 ? g_date_time_add_days(start,4) : g_date_time_add_hours(start,i==7 ? 2:1);
    g_autofree gchar *title=i==0 ? g_strdup("Across the weekend") : i==7 ? g_strdup("Across midnight") : g_strdup_printf("Crowded day %u",i);
    ICalComponent *component=cwc_event_build(title,start,end,i==0,&error);g_assert_no_error(error);g_assert_nonnull(component);
    gboolean saved=cwc_calendar_save(f->client,component,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_assert_true(saved);g_ptr_array_add(seeded,component);
  }
  f->loads=0;cwc_window_set_date(CWC_WINDOW(f->window),"2026-03-07");wait_load(f);switch_view(f,3,0);
  const gchar *all_uid=i_cal_component_get_uid(seeded->pdata[0]),*night_uid=i_cal_component_get_uid(seeded->pdata[7]);
  gint64 until=g_get_monotonic_time()+(g_getenv("CWC_TEST_DAV_URL") ? 45:15)*G_USEC_PER_SEC;
  guint first_column=week_column(5),first_width=MIN(4,7-first_column),night_segments=week_column(0)==6 ? 2:1;
  g_assert_cmpuint(first_width,<,4);
  while((month_segments(f->window,all_uid,NULL)!=2 || month_segments(f->window,night_uid,NULL)!=night_segments || !month_overflow(f->window,7)) && g_get_monotonic_time()<until) pump(20);
  pump(300);g_autoptr(GPtrArray) segments=g_ptr_array_new();g_assert_cmpuint(month_segments(f->window,all_uid,segments),==,2);g_assert_cmpuint(month_segments(f->window,night_uid,NULL),==,night_segments);
  gboolean first=FALSE,second=FALSE;
  for(guint i=0;i<segments->len;i++) {
    GtkWidget *button=segments->pdata[i];gint column=0,width=0;gtk_container_child_get(GTK_CONTAINER(gtk_widget_get_parent(button)),button,"left-attach",&column,"width",&width,NULL);
    if(column==(gint)first_column && width==(gint)first_width) {
      first=TRUE;g_assert_nonnull(strstr(gtk_button_get_label(GTK_BUTTON(button)),"›"));
      GtkWidget *day=march_target(f->window,6);g_assert_nonnull(day);gint bx=0,by=0,dx=0,dy=0;
      g_assert_true(gtk_widget_translate_coordinates(button,f->window,0,0,&bx,&by));g_assert_true(gtk_widget_translate_coordinates(day,f->window,0,0,&dx,&dy));
      screenshot(f->window,"month-layout-debug.png");g_test_message("Month geometry: button=%d/%d day=%d/%d grid=%d",bx,gtk_widget_get_allocated_width(button),dx,gtk_widget_get_allocated_width(day),gtk_widget_get_allocated_width(gtk_widget_get_parent(button)));
      g_assert_cmpint(ABS(bx-dx),<=,4);g_assert_cmpint(ABS(gtk_widget_get_allocated_width(button)-(gint)first_width*gtk_widget_get_allocated_width(day)),<=,8);
      GtkWidget *header=month_create(f->window,6);g_assert_nonnull(header);gint hx=0,hy=0;g_assert_true(gtk_widget_translate_coordinates(header,f->window,0,0,&hx,&hy));
      g_assert_cmpint(by,>=,hy+gtk_widget_get_allocated_height(header));
    }
    if(column==0 && width==(gint)(4-first_width)) {second=TRUE;g_assert_true(g_str_has_prefix(gtk_button_get_label(GTK_BUTTON(button)),"‹"));}
  }
  g_assert_true(first);g_assert_true(second);g_assert_null(month_overflow(f->window,8));
  GtkWidget *more=month_overflow(f->window,7);g_assert_nonnull(more);
  g_autofree gchar *initial_count=g_strdup(gtk_button_get_label(GTK_BUTTON(more)));
  guint shown=0;
  for(guint i=0;i<7;i++) if(month_segments(f->window,i_cal_component_get_uid(seeded->pdata[i]),NULL)) shown++;
  g_autofree gchar *count=g_strdup_printf(g_dngettext(GETTEXT_PACKAGE,"+%u more event","+%u more events",7-shown),7-shown);
  g_assert_cmpstr(initial_count,==,count);
  GtkWidget *cell=march_target(f->window,7);gint mx=0,my=0,cx=0,cy=0;g_assert_true(gtk_widget_translate_coordinates(more,f->window,0,0,&mx,&my));g_assert_true(gtk_widget_translate_coordinates(cell,f->window,0,0,&cx,&cy));
  GtkWidget *days=gtk_widget_get_parent(cell),*rows=gtk_widget_get_parent(more);gint requested=0,min_height=0,natural_height=0;gtk_widget_get_size_request(days,NULL,&requested);gtk_widget_get_preferred_height(rows,&min_height,&natural_height);
  g_test_message("Month week: requested=%d allocated=%d rows=%d/%d margin=%d frame=%d more-bottom=%d",requested,gtk_widget_get_allocated_height(days),min_height,natural_height,gtk_widget_get_margin_top(rows),gtk_widget_get_allocated_height(cell),my+gtk_widget_get_allocated_height(more)-cy);
  gint width,height;
  gtk_window_get_size(GTK_WINDOW(f->window),&width,&height);
  gint pitch=gtk_widget_get_allocated_height(more)+2;
  gint chrome=height-gtk_widget_get_allocated_height(named(f->window,"calendar-month-scroll"));
  gint weeks=week_column(0)+31>35 ? 6:5;
  gint top=gtk_widget_get_margin_top(gtk_widget_get_parent(rows));
  gtk_window_resize(GTK_WINDOW(f->window),width,chrome+weeks*(top+5*pitch+pitch/2));pump(350);
  more=month_overflow(f->window,7);g_assert_nonnull(more);
  g_test_message("Month week after resize: %d, %s",gtk_widget_get_allocated_height(march_target(f->window,7)),gtk_button_get_label(GTK_BUTTON(more)));
  g_assert_nonnull(strstr(gtk_button_get_label(GTK_BUTTON(more)),"3"));
  gtk_window_resize(GTK_WINDOW(f->window),width,chrome+weeks*(top+7*pitch+pitch/2));pump(350);
  g_assert_null(month_overflow(f->window,7));
  for(guint i=1;i<7;i++) {
    const gchar *uid=i_cal_component_get_uid(seeded->pdata[i]);
    g_assert_cmpuint(month_segments(f->window,uid,NULL),==,1);
    GtkWidget *item=event_button(f->window,uid,e_source_get_uid(f->source));
    g_assert_true(gtk_widget_get_mapped(item));
  }
  screenshot(f->window,"month-expanded.png");
  gtk_window_resize(GTK_WINDOW(f->window),width,height);pump(350);
  more=month_overflow(f->window,7);g_assert_nonnull(more);
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(more)),==,initial_count);
  cell=march_target(f->window,7);
  g_assert_true(gtk_widget_translate_coordinates(more,f->window,0,0,&mx,&my));
  g_assert_true(gtk_widget_translate_coordinates(cell,f->window,0,0,&cx,&cy));
  screenshot(f->window,"month-font-layout.png");g_assert_cmpint(my+gtk_widget_get_allocated_height(more),<=,cy+gtk_widget_get_allocated_height(cell)-1);
  if(g_getenv("CWC_TEST_FONT_CYCLE")) {
    g_autofree gchar *original=NULL;g_object_get(gtk_settings_get_default(),"gtk-font-name",&original,NULL);
    const gchar *fonts[]={"Sans 18","Sans 32",original};gint first_height=0,last_height=0,original_height=gtk_widget_get_allocated_height(march_target(f->window,7));
    for(guint i=0;i<G_N_ELEMENTS(fonts);i++) {
      g_object_set(gtk_settings_get_default(),"gtk-font-name",fonts[i],NULL);dated_event(f,all_uid,6,TRUE);month_font_bounds(f,all_uid);
      gint height=gtk_widget_get_allocated_height(march_target(f->window,7));if(!i) first_height=height;if(i==1) g_assert_cmpint(height,>,first_height);if(i==2) last_height=height;
      GtkWidget *heading=month_create(f->window,7),*overflow=month_overflow(f->window,7);gint min=0,natural=0;gtk_widget_get_preferred_height(gtk_widget_get_parent(overflow),&min,&natural);
      g_test_message("Month font %s: week height=%d header=%d margin=%d rows=%d/%d",fonts[i],height,gtk_widget_get_allocated_height(heading),gtk_widget_get_margin_top(gtk_widget_get_parent(overflow)),min,natural);g_autofree gchar *shot=g_strdup_printf("month-font-cycle-%u.png",i);screenshot(f->window,shot);
    }
    g_assert_cmpint(last_height,==,original_height);
    if(!g_strcmp0(original,"Sans 28")) g_assert_cmpint(last_height,>,first_height);
  }
  for(guint i=0;i<2;i++) {
    GtkWidget *item=event_button(f->window,i ? night_uid:all_uid,e_source_get_uid(f->source));g_assert_nonnull(item);click_pointer(item,20,10);GtkWidget *details=editor(f);
    g_assert_cmpint(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(named(details,"event-all-day"))),==,!i);
    g_assert_true(g_str_has_prefix(gtk_entry_get_text(GTK_ENTRY(named(details,"event-start"))),i ? "2026-03-08 23:00":"2026-03-06"));
    g_assert_true(g_str_has_prefix(gtk_entry_get_text(GTK_ENTRY(named(details,"event-end"))),i ? "2026-03-09 01:00":"2026-03-10"));
    gtk_dialog_response(GTK_DIALOG(details),GTK_RESPONSE_CANCEL);pump(100);
  }
  more=month_overflow(f->window,7);g_assert_nonnull(more);
  screenshot(f->window,"month-spans.png");click_pointer(more,20,10);pump(300);GtkWidget *popover=GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(more)));g_assert_true(gtk_widget_get_mapped(popover));
  const gchar *hidden_uid=NULL,*hidden_title=NULL;
  for(guint i=1;i<7 && !hidden_uid;i++) {const gchar *uid=i_cal_component_get_uid(seeded->pdata[i]);if(!month_segments(f->window,uid,NULL)) {hidden_uid=uid;hidden_title=i_cal_component_get_summary(seeded->pdata[i]);}}
  g_assert_nonnull(hidden_uid);GtkWidget *hidden=event_button(popover,hidden_uid,e_source_get_uid(f->source));g_assert_nonnull(hidden);g_assert_true(gtk_widget_get_mapped(hidden));
  screenshot(f->window,"month-overflow.png");click_pointer(hidden,20,10);GtkWidget *dialog=editor(f);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-title"))),==,hidden_title);gtk_entry_set_text(GTK_ENTRY(named(dialog,"event-title")),"Edited from overflow");save(f,dialog);
  g_autoptr(ICalComponent) changed=NULL;g_assert_true(e_cal_client_get_object_sync(f->client,hidden_uid,NULL,&changed,NULL,&error));g_assert_no_error(error);g_assert_cmpstr(i_cal_component_get_summary(changed),==,"Edited from overflow");g_autofree gchar *href=remote_verify(f,changed,NULL,FALSE);
  gint sx=0,sy=0,tx=0,ty=0;GtkWidget *source=aim_dated_event(f,all_uid,9,TRUE,&sx,&sy);
  GtkWidget *target=march_target(f->window,11);g_assert_nonnull(target);point(target,30,70,&tx,&ty);
  gboolean pressed=FALSE;gulong press_handler=g_signal_connect(source,"button-press-event",G_CALLBACK(delivered_press),&pressed);
  guint before=drag_count,previous_drop=drop_count;button(TRUE);motion(sx+16,sy+8);pump(100);for(gint i=1;i<=5;i++) motion(sx+(tx-sx)*i/5,sy+(ty-sy)*i/5);button(FALSE);g_test_message("Month drag %d,%d to %d,%d pressed=%d drops=%u",sx,sy,tx,ty,pressed,drop_count-previous_drop);
  if(drag_count<=before) {screenshot(f->window,"month-drag-failure.png");g_test_message("Month source at %d,%d target %d,%d scale=%d mapped=%d sensitive=%d pressed=%d targets=%p",sx,sy,tx,ty,gdk_window_get_scale_factor(gdk_get_default_root_window()),gtk_widget_get_mapped(source),gtk_widget_is_sensitive(source),pressed,(void *)gtk_drag_source_get_target_list(source));}
  if(g_signal_handler_is_connected(source,press_handler)) g_signal_handler_disconnect(source,press_handler);
  g_object_unref(source);g_assert_cmpuint(drag_count,>,before);
  dialog=editor(f);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-03-08 00:00:00");g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-03-12 00:00:00");g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(named(dialog,"event-all-day"))));save(f,dialog);
  g_autoptr(ICalComponent) moved=NULL;g_assert_true(e_cal_client_get_object_sync(f->client,all_uid,NULL,&moved,NULL,&error));g_assert_no_error(error);g_autofree gchar *moved_start=cwc_component_time_text(moved,FALSE),*moved_end=cwc_component_time_text(moved,TRUE);g_assert_cmpstr(moved_start,==,"2026-03-08 00:00:00");g_assert_cmpstr(moved_end,==,"2026-03-12 00:00:00");g_autoptr(ICalTime) moved_date=i_cal_component_get_dtstart(moved);g_assert_true(i_cal_time_is_date(moved_date));g_autofree gchar *moved_href=remote_verify(f,moved,NULL,FALSE);
  for(guint view=1;view<=2;view++) {
    if(view==2) {f->loads=0;cwc_window_set_date(CWC_WINDOW(f->window),"2026-03-09");wait_load(f);}
    switch_view(f,view,view==1 ? 3:7);
    GtkWidget *day=march_target(f->window,view==1 ? 8:10),*destination=march_target(f->window,view==1 ? 9:12);g_assert_nonnull(day);g_assert_nonnull(destination);
    GtkWidget *item=aim_dated_event(f,all_uid,view==1 ? 8:10,FALSE,&sx,&sy);destination=march_target(f->window,view==1 ? 9:12);point(destination,30,70,&tx,&ty);
    before=drag_count;button(TRUE);motion(sx+16,sy+8);for(gint i=1;i<=5;i++) motion(sx+(tx-sx)*i/5,sy+(ty-sy)*i/5);button(FALSE);g_assert_cmpuint(drag_count,>,before);g_object_unref(item);
    dialog=editor(f);const gchar *from=view==1 ? "2026-03-09 00:00:00":"2026-03-11 00:00:00",*to=view==1 ? "2026-03-13 00:00:00":"2026-03-15 00:00:00";
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,from);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,to);save(f,dialog);
    g_autoptr(ICalComponent) result=NULL;g_assert_true(e_cal_client_get_object_sync(f->client,all_uid,NULL,&result,NULL,&error));g_assert_no_error(error);g_autofree gchar *st=cwc_component_time_text(result,FALSE),*en=cwc_component_time_text(result,TRUE);g_assert_cmpstr(st,==,from);g_assert_cmpstr(en,==,to);g_autofree gchar *path=remote_verify(f,result,NULL,FALSE);
  }
  for(guint i=0;i<seeded->len;i++) {gboolean removed=cwc_calendar_remove(f->client,seeded->pdata[i],E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_assert_true(removed);}
}
static void range_dates(GtkWidget *root,guint *count,GDateTime **first) {
  GDateTime *date=g_object_get_data(G_OBJECT(root),"drop-date");
  if(date) {(*count)++;if(!*first || g_date_time_compare(date,*first)<0) {g_clear_pointer(first,g_date_time_unref);*first=g_date_time_ref(date);}}
  if(GTK_IS_CONTAINER(root)) {GList *children=gtk_container_get_children(GTK_CONTAINER(root));for(GList *it=children;it;it=it->next) range_dates(it->data,count,first);g_list_free(children);}
}
static void assert_range(Fixture *f,guint expected,const gchar *start) {
  guint count=0;g_autoptr(GDateTime) first=NULL;range_dates(f->window,&count,&first);g_assert_cmpuint(count,==,expected);g_assert_nonnull(first);g_autofree gchar *text=g_date_time_format(first,"%F");g_assert_cmpstr(text,==,start);
}
static GtkWidget *date_action(GtkWidget *root,const gchar *iso) {
  GDateTime *date=g_object_get_data(G_OBJECT(root),"date");
  if(GTK_IS_BUTTON(root) && date) {g_autofree gchar *text=g_date_time_format(date,"%F");if(!g_strcmp0(text,iso)) return root;}
  if(GTK_IS_CONTAINER(root)) {GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;for(GList *it=children;it && !found;it=it->next) found=date_action(it->data,iso);g_list_free(children);return found;}return NULL;
}
static void month_week_counts(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error=NULL;
  g_autoptr(CwcPreferences) prefs=cwc_preferences_new("/usr/bin/clock-with-caldav");
  guint saved=cwc_preferences_week_start(prefs);
  g_assert_true(cwc_preferences_set_week_start(prefs,0,&error));g_assert_no_error(error);
  switch_view(f,3,0);
  gtk_window_resize(GTK_WINDOW(f->window),1120,980);pump(200);
  gint four=month_height(f,"2026-02-15");assert_range(f,28,"2026-02-01");
  g_assert_nonnull(date_action(f->window,"2026-02-28"));
  g_assert_null(date_action(f->window,"2026-03-01"));
  gint five=month_height(f,"2026-03-15");assert_range(f,35,"2026-03-01");
  gint six=month_height(f,"2026-08-15");assert_range(f,42,"2026-07-26");
  g_assert_nonnull(date_action(f->window,"2026-09-05"));
  g_assert_cmpint(four,>,five);g_assert_cmpint(five,>,six);
  wall_clock=g_date_time_new_local(2026,9,1,12,0,0);
  f->loads=0;gtk_button_clicked(GTK_BUTTON(named(f->window,"calendar-today")));wait_load(f);
  assert_range(f,35,"2026-08-30");g_assert_nonnull(date_action(f->window,"2026-09-30"));
  g_clear_pointer(&wall_clock,g_date_time_unref);
  /* February 2026 starts on Sunday. Its grid needs a fifth row for every
   * other first weekday, including the trailing days of March. */
  const gchar *first[]={"2026-02-01","2026-01-26","2026-01-27","2026-01-28","2026-01-29","2026-01-30","2026-01-31"};
  for(guint start=1;start<7;start++) {
    g_assert_true(cwc_preferences_set_week_start(prefs,start,&error));g_assert_no_error(error);
    month_height(f,"2026-02-15");assert_range(f,35,first[start]);
    g_assert_nonnull(date_action(f->window,"2026-03-01"));
  }
  g_assert_true(cwc_preferences_set_week_start(prefs,1,&error));g_assert_no_error(error);
  month_height(f,"2024-02-15");assert_range(f,35,"2024-01-29");
  g_assert_nonnull(date_action(f->window,"2024-02-29"));
  g_assert_true(cwc_preferences_set_week_start(prefs,saved,&error));g_assert_no_error(error);
}
static void locale_week(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  const gchar *region=g_getenv("LC_TIME");
  g_test_message("Requested LC_TIME=%s; active LC_TIME=%s",region ?: "(default)",setlocale(LC_TIME,NULL));
  if(region && *region && (!g_getenv("LC_ALL") || !*g_getenv("LC_ALL"))) g_assert_cmpstr(setlocale(LC_TIME,NULL),==,region);
  guint start=expected_week_start();g_assert_true(start==0 || start==1 || start==6);
  const gchar *first=start==1 ? "2025-12-29":start==6 ? "2025-12-27":"2025-12-28",*next=start==1 ? "2026-01-05":start==6 ? "2026-01-03":"2026-01-04",*feb=start==1 ? "2026-01-26":start==6 ? "2026-01-31":"2026-02-01",*last=start==1 ? "2026-01-04":start==6 ? "2026-01-02":"2026-01-03";
  f->loads=0;cwc_window_set_date(CWC_WINDOW(f->window),"2026-01-01");wait_load(f);assert_range(f,1,"2026-01-01");
  switch_view(f,1,3);assert_range(f,3,"2026-01-01");switch_view(f,2,7);assert_range(f,7,first);
  f->loads=0;click_pointer(named(f->window,"calendar-next"),20,10);wait_load(f);assert_range(f,7,next);
  f->loads=0;click_pointer(named(f->window,"calendar-previous"),20,10);wait_load(f);assert_range(f,7,first);
  guint january=start==6 ? 42:35,february=start==0 ? 28:35;
  switch_view(f,3,0);assert_range(f,january,first);f->loads=0;click_pointer(named(f->window,"calendar-next"),20,10);wait_load(f);assert_range(f,february,feb);
  f->loads=0;click_pointer(named(f->window,"calendar-previous"),20,10);wait_load(f);assert_range(f,january,first);
  click_current(f,NULL,last);GtkWidget *dialog=editor(f);g_autofree gchar *expected=g_strconcat(last," 00:00:00",NULL);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,expected);gtk_entry_set_text(GTK_ENTRY(named(dialog,"event-title")),"Week start event");save(f,dialog);
  g_autoptr(GError) error=NULL;g_autoptr(GDateTime) begin=g_date_time_new_local(2026,1,1,0,0,0),end=g_date_time_add_days(begin,7);g_autoptr(GPtrArray) events=cwc_calendar_query(f->client,g_date_time_to_unix(begin),g_date_time_to_unix(end),NULL,&error);g_assert_no_error(error);g_assert_cmpuint(events->len,==,1);
  CwcEvent *event=events->pdata[0];g_assert_cmpstr(i_cal_component_get_summary(event->component),==,"Week start event");g_autofree gchar *actual=cwc_component_time_text(event->component,FALSE);g_assert_cmpstr(actual,==,expected);g_autofree gchar *href=remote_verify(f,event->component,NULL,FALSE);
  gboolean removed=cwc_calendar_remove(f->client,event->component,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_assert_true(removed);g_autofree gchar *gone=remote_verify(f,event->component,href,TRUE);
#if HAVE_NL_TIME_WEEK_INFO
  if(g_getenv("CWC_TEST_LOCALE_WORD_PADDING") && sizeof(gpointer)>sizeof(guint32)) {
    g_assert_cmpuint(locale_padding_calls,>,0);
    g_test_message("Locale word padding: %u calls",locale_padding_calls);
  }
#endif
  g_test_message("Locale %s: week starts on %u; cross-year navigation, date creation and readback passed",setlocale(LC_TIME,NULL),start);
}
/* XTest exercises GTK's focused-widget propagation and accelerator dispatch. */
static void keyval(guint key,gboolean pressed) {
  GdkKeymapKey *keys=NULL;gint count=0;
  g_assert_true(gdk_keymap_get_entries_for_keyval(gdk_keymap_get_for_display(gdk_display_get_default()),key,&keys,&count));g_assert_cmpint(count,>,0);
  g_assert_true(fake_key(GDK_DISPLAY_XDISPLAY(gdk_display_get_default()),keys[0].keycode,pressed,0));g_free(keys);
  gdk_display_flush(gdk_display_get_default());
}
/* Queue a complete physical key tap before dispatching potentially slow GTK
 * callbacks, so the fixture never leaves a key held across remote reads. */
static void chord(guint modifier,guint key) {
  if(modifier) keyval(modifier,TRUE);
  keyval(key,TRUE);keyval(key,FALSE);
  if(modifier) keyval(modifier,FALSE);
  pump(300);
}
static void focus_main(Fixture *f) {
  gtk_window_present(GTK_WINDOW(f->window));gdk_window_focus(gtk_widget_get_window(f->window),GDK_CURRENT_TIME);pump(100);
}
static void keyboard(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  focus_main(f);
  g_assert_cmpstr(atk_object_get_name(gtk_widget_get_accessible(named(f->window,"calendar-previous"))),==,g_dgettext("clock-with-caldav","Previous period"));
  g_assert_cmpstr(atk_object_get_name(gtk_widget_get_accessible(named(f->window,"calendar-menu"))),==,g_dgettext("clock-with-caldav","Calendar menu"));
  for(guint view=0;view<4;view++) {
    f->loads=0;chord(GDK_KEY_Control_L,GDK_KEY_1+view);if(view) wait_load(f);
    for (guint i=0;i<4;i++) {
      g_autofree gchar *name=g_strdup_printf("calendar-view-%u",i);
      GtkWidget *button=named(f->window,name);g_assert_nonnull(button);g_assert_true(gtk_widget_get_mapped(button));
      g_assert_cmpint(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(button)),==,i==view);
    }
    chord(GDK_KEY_Control_L,GDK_KEY_n);GtkWidget *dialog=editor(f);
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-title"))),==,"");
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(100);focus_main(f);
  }
  for (guint view=0;view<4;view++) {
    g_autofree gchar *name=g_strdup_printf("calendar-view-%u",view);
    f->loads=0;click_pointer(named(f->window,name),12,12);wait_load(f);
    g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(named(f->window,name))));
  }
  screenshot(f->window,"single-row-toolbar.png");
  chord(GDK_KEY_Control_L,GDK_KEY_f);
  GtkWidget *search=named(f->window,"calendar-search");g_assert_true(gtk_widget_has_focus(search));
  pump(100);
  chord(0,GDK_KEY_x);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(search)),==,"x");
  chord(0,GDK_KEY_Escape);g_assert_false(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(named(f->window,"calendar-search-toggle"))));g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(search)),==,"");
  focus_main(f);f->loads=0;chord(GDK_KEY_Alt_L,GDK_KEY_Right);wait_load(f);
  chord(GDK_KEY_Control_L,GDK_KEY_n);GtkWidget *dialog=editor(f);
  g_assert_true(g_str_has_prefix(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),"2026-04-01 "));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(100);focus_main(f);
  f->loads=0;chord(GDK_KEY_Alt_L,GDK_KEY_Left);wait_load(f);
  chord(GDK_KEY_Control_L,GDK_KEY_n);dialog=editor(f);g_assert_true(g_str_has_prefix(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),"2026-03-01 "));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(100);focus_main(f);
  f->loads=0;chord(GDK_KEY_Control_L,GDK_KEY_t);wait_load(f);
  chord(GDK_KEY_Control_L,GDK_KEY_n);dialog=editor(f);g_autoptr(GDateTime) now=g_date_time_new_now_local();g_autofree gchar *date=g_date_time_format(now,"%Y-%m-%d");g_assert_true(g_str_has_prefix(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),date));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(100);focus_main(f);
  chord(0,GDK_KEY_F10);GtkMenuButton *menu=GTK_MENU_BUTTON(named(f->window,"calendar-menu"));g_assert_true(gtk_widget_get_mapped(GTK_WIDGET(gtk_menu_button_get_popup(menu))));chord(0,GDK_KEY_Escape);g_assert_false(gtk_widget_get_mapped(GTK_WIDGET(gtk_menu_button_get_popup(menu))));
}
static void keyboard_tap(guint key) {keyval(key,TRUE);keyval(key,FALSE);pump(30);}
static void keyboard_tab(GtkWidget *window,GtkWidget *target) {
  for(guint i=0;i<120 && gtk_window_get_focus(GTK_WINDOW(window))!=target;i++) {
    GtkWidget *focus=gtk_window_get_focus(GTK_WINDOW(window));
    if(GTK_IS_TEXT_VIEW(focus)) {keyval(GDK_KEY_Control_L,TRUE);keyval(GDK_KEY_Tab,TRUE);keyval(GDK_KEY_Tab,FALSE);keyval(GDK_KEY_Control_L,FALSE);pump(30);}
    else keyboard_tap(GDK_KEY_Tab);
  }
  if(gtk_window_get_focus(GTK_WINDOW(window))!=target) {screenshot(window,"keyboard-focus-failure.png");g_error("Tab did not reach %s",gtk_widget_get_name(target));}
}
static void keyboard_window(GtkWidget *window) {gtk_window_present(GTK_WINDOW(window));gdk_window_focus(gtk_widget_get_window(window),GDK_CURRENT_TIME);pump(100);}
static void keyboard_value(GtkWidget *window,const gchar *name,const gchar *value) {
  GtkWidget *target=named(window,name);
  if(!target && !g_strcmp0(name,"date-picker-entry")) target=named(GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(named(window,"date-picker-button")))),name);
  g_assert_nonnull(target);keyboard_tab(window,target);chord(GDK_KEY_Control_L,GDK_KEY_a);
  gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),value,-1);chord(GDK_KEY_Control_L,GDK_KEY_v);
  if(GTK_IS_ENTRY(target)) g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(target)),==,value);
  else {GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(target));GtkTextIter a,b;gtk_text_buffer_get_bounds(buffer,&a,&b);g_autofree gchar *actual=gtk_text_buffer_get_text(buffer,&a,&b,FALSE);g_assert_cmpstr(actual,==,value);}
}
static void keyboard_saved(Fixture *f,GtkWidget *dialog) {
  response_ready(dialog,GTK_RESPONSE_ACCEPT);g_object_ref(dialog);f->loads=0;chord(GDK_KEY_Control_L,GDK_KEY_s);
  gint64 until=g_get_monotonic_time()+(g_getenv("CWC_TEST_DAV_URL") ? 45:15)*G_USEC_PER_SEC;
  while(gtk_widget_get_visible(dialog) && g_get_monotonic_time()<until) pump(10);
  if(gtk_widget_get_visible(dialog)) {screenshot(dialog,"keyboard-save-failure.png");g_error("Ctrl+S did not save: %s",gtk_label_get_text(GTK_LABEL(named(dialog,"event-error"))));}
  g_object_unref(dialog);wait_load(f);
}
static void keyboard_open(Fixture *f,const gchar *uid) {
  crud_button(f,uid);focus_main(f);gboolean reached=FALSE;gint64 until=g_get_monotonic_time()+(g_getenv("CWC_TEST_DAV_URL") ? 45:15)*G_USEC_PER_SEC;
  for(guint i=0;i<140 && !reached && g_get_monotonic_time()<until;) {
    GtkWidget *button=event_button(f->window,uid,e_source_get_uid(f->source));if(!button) {pump(20);continue;}
    i++;
    reached=gtk_window_get_focus(GTK_WINDOW(f->window))==button;
    if(!reached) keyboard_tap(GDK_KEY_Tab);
  }
  g_assert_true(reached);pump(100);
  GtkWidget *button=event_button(f->window,uid,e_source_get_uid(f->source)),*layout=gtk_widget_get_ancestor(button,GTK_TYPE_LAYOUT);
  if(layout) {
    gint x=0,y=0;gtk_container_child_get(GTK_CONTAINER(layout),button,"x",&x,"y",&y,NULL);
    GtkAdjustment *h=gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(layout)),*v=gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(layout));
    g_assert_cmpfloat(x,>=,gtk_adjustment_get_value(h)-1);g_assert_cmpfloat(y,>=,gtk_adjustment_get_value(v)-1);
    g_assert_cmpfloat(y+MIN(gtk_widget_get_allocated_height(button),gtk_adjustment_get_page_size(v)),<=,gtk_adjustment_get_value(v)+gtk_adjustment_get_page_size(v)+1);
  }
  keyboard_tap(GDK_KEY_space);GtkWidget *dialog=editor(f);keyboard_window(dialog);
  g_assert_true(gtk_window_get_focus(GTK_WINDOW(dialog))==named(dialog,"event-title"));
}
static void keyboard_date(Fixture *f,gint step) {
  focus_main(f);keyboard_tab(f->window,named(f->window,"date-picker-button"));keyboard_tap(GDK_KEY_space);
  GtkWidget *picker=named(GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(named(f->window,"date-picker-button")))),"date-picker-calendar");g_assert_nonnull(picker);
  GtkWidget *popover=GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(named(f->window,"date-picker-button"))));
  keyboard_value(f->window,"date-picker-entry","2026-02-30");keyboard_tap(GDK_KEY_Return);g_assert_true(gtk_widget_get_mapped(popover));g_assert_true(gtk_widget_get_visible(named(popover,"date-picker-error")));
  keyboard_value(f->window,"date-picker-entry",step>0 ? "2026-03-02":"2026-03-01");
  guint year,month,day;cwc_date_calendar_get_date(CWC_DATE_CALENDAR(picker),&year,&month,&day);g_assert_cmpuint(year,==,2026);g_assert_cmpuint(month,==,2);g_assert_cmpuint(day,==,step>0 ? 2:1);
  g_assert_false(gtk_widget_get_visible(named(popover,"date-picker-error")));pump(100);
  const gchar *controls[]={"date-picker-entry","date-picker-go"};
  for(guint i=0;i<G_N_ELEMENTS(controls);i++) {GtkWidget *control=named(popover,controls[i]);gint x=0,y=0;g_assert_true(gtk_widget_translate_coordinates(control,f->window,0,0,&x,&y));g_assert_cmpint(y,>=,0);g_assert_cmpint(y+gtk_widget_get_allocated_height(control),<=,gtk_widget_get_allocated_height(f->window));}
  screenshot(f->window,"keyboard-date-picker.png");f->loads=0;keyboard_tap(GDK_KEY_Return);wait_load(f);
}
typedef struct {GtkWidget *editor;gboolean accept,finished;guint tabs;} KeyboardConfirm;
static gboolean keyboard_confirmation(gpointer data) {
  KeyboardConfirm *work=data;GList *windows=gtk_window_list_toplevels();GtkWidget *confirm=NULL;
  for(GList *it=windows;it && !confirm;it=it->next) if(GTK_IS_MESSAGE_DIALOG(it->data) && gtk_widget_get_visible(it->data) && gtk_window_get_transient_for(GTK_WINDOW(it->data))==GTK_WINDOW(work->editor)) confirm=it->data;
  g_list_free(windows);if(!confirm) return G_SOURCE_CONTINUE;
  GtkWidget *cancel=gtk_dialog_get_widget_for_response(GTK_DIALOG(confirm),GTK_RESPONSE_CANCEL),*ok=gtk_dialog_get_widget_for_response(GTK_DIALOG(confirm),GTK_RESPONSE_OK);
  g_assert_true(gtk_window_get_default_widget(GTK_WINDOW(confirm))==cancel);
  gdk_window_focus(gtk_widget_get_window(confirm),GDK_CURRENT_TIME);
  guint key=GDK_KEY_Return;
  if(work->accept && gtk_window_get_focus(GTK_WINDOW(confirm))!=ok) {g_assert_cmpuint(work->tabs++,<,8);key=GDK_KEY_Tab;}
  else {work->finished=TRUE;if(work->accept) key=GDK_KEY_space;}
  keyval(key,TRUE);keyval(key,FALSE);
  return work->finished ? G_SOURCE_REMOVE:G_SOURCE_CONTINUE;
}
static void keyboard_delete(Fixture *f,GtkWidget *dialog,gboolean accept) {
  keyboard_window(dialog);response_ready(dialog,GTK_RESPONSE_REJECT);keyboard_tab(dialog,gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_REJECT));
  KeyboardConfirm work={dialog,accept,FALSE,0};guint timer=g_timeout_add(30,keyboard_confirmation,&work);g_object_ref(dialog);f->loads=0;keyboard_tap(GDK_KEY_space);
  gint64 until=g_get_monotonic_time()+(g_getenv("CWC_TEST_DAV_URL") ? 45:15)*G_USEC_PER_SEC;
  while((!work.finished || (accept && gtk_widget_get_visible(dialog))) && g_get_monotonic_time()<until) pump(10);
  if(!work.finished) g_source_remove(timer);
  g_assert_true(work.finished);g_assert_cmpint(gtk_widget_get_visible(dialog),==,!accept);g_object_unref(dialog);
  if(accept) wait_load(f);
}
static void keyboard_crud(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  for(guint view=0;view<4;view++) {
    focus_main(f);f->loads=0;chord(GDK_KEY_Control_L,GDK_KEY_1+view);if(view) wait_load(f);
    chord(GDK_KEY_Control_L,GDK_KEY_n);GtkWidget *dialog=editor(f);keyboard_window(dialog);
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(dialog))==named(dialog,"event-title"));
    g_assert_cmpstr(atk_object_get_name(gtk_widget_get_accessible(named(dialog,"event-title"))),==,g_dgettext("clock-with-caldav","Title"));
    g_autofree gchar *title=g_strdup_printf("键盘日程 %u 🗓",view),*modified=g_strdup_printf("键盘改期 %u 🗓",view);
    keyboard_value(dialog,"event-title",title);keyboard_value(dialog,"event-start","2026-03-01 11:15:00");keyboard_value(dialog,"event-end","2026-03-01 10:00:00");keyboard_value(dialog,"event-zone","UTC");
    chord(GDK_KEY_Control_L,GDK_KEY_s);g_assert_true(gtk_widget_get_visible(dialog));g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(named(dialog,"event-error"))),!=,"");g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-title"))),==,title);
    keyboard_value(dialog,"event-end","2026-03-01 12:00:00");keyboard_value(dialog,"event-location","键盘会议室");keyboard_value(dialog,"event-description","键盘日程说明\nSecond line 🗓");keyboard_saved(f,dialog);
    g_autoptr(GPtrArray) events=crud_events(f);CwcEvent *created=NULL;
    for(guint i=0;i<events->len;i++) {CwcEvent *event=events->pdata[i];if(!g_strcmp0(i_cal_component_get_summary(event->component),title)) created=event;}
    g_assert_nonnull(created);g_autofree gchar *uid=g_strdup(i_cal_component_get_uid(created->component)),*href=remote_verify(f,created->component,NULL,FALSE);
    g_assert_cmpstr(i_cal_component_get_description(created->component),==,"键盘日程说明\nSecond line 🗓");
    g_test_message("Keyboard view %u: cancel draft",view);keyboard_open(f,uid);dialog=editor(f);keyboard_value(dialog,"event-title","未保存草稿");keyboard_tap(GDK_KEY_Escape);pump(100);
    g_test_message("Keyboard view %u: move and resize",view);keyboard_open(f,uid);dialog=editor(f);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-title"))),==,title);
    keyboard_value(dialog,"event-title",modified);keyboard_value(dialog,"event-start","2026-03-02 13:30:00");keyboard_value(dialog,"event-end","2026-03-02 14:45:00");keyboard_saved(f,dialog);
    g_autoptr(GError) error=NULL;g_autoptr(ICalComponent) latest=NULL;g_assert_true(e_cal_client_get_object_sync(f->client,uid,NULL,&latest,NULL,&error));g_assert_no_error(error);
    g_autofree gchar *start=cwc_component_time_text(latest,FALSE),*end=cwc_component_time_text(latest,TRUE);g_assert_cmpstr(start,==,"2026-03-02 13:30:00");g_assert_cmpstr(end,==,"2026-03-02 14:45:00");g_assert_cmpstr(i_cal_component_get_summary(latest),==,modified);g_autofree gchar *updated=remote_verify(f,latest,href,FALSE);
    g_test_message("Keyboard view %u: choose date and delete",view);keyboard_date(f,1);keyboard_open(f,uid);dialog=editor(f);keyboard_delete(f,dialog,FALSE);
    g_autoptr(ICalComponent) retained=NULL;g_assert_true(e_cal_client_get_object_sync(f->client,uid,NULL,&retained,NULL,&error));g_assert_no_error(error);keyboard_delete(f,dialog,TRUE);
    g_autofree gchar *gone=remote_verify(f,latest,href,TRUE);g_assert_null(event_button(f->window,uid,e_source_get_uid(f->source)));keyboard_date(f,-1);
    g_test_message("Keyboard view %u: create, validation recovery, Unicode paste, cancel draft, move, resize, date picker and confirmed deletion passed",view);
  }
}
static GtkWidget *selection_item(GtkWidget *list,const gchar *uid) {
  GList *children=gtk_container_get_children(GTK_CONTAINER(list));GtkWidget *item=NULL;
  for(GList *it=children;it && !item;it=it->next) if(!g_strcmp0(g_object_get_data(G_OBJECT(it->data),"calendar-uid"),uid)) item=it->data;
  g_list_free(children);return item;
}
static GtkWidget *wait_selection_item(GtkWidget *list,const gchar *uid) {
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;GtkWidget *item=NULL;
  while(!(item=selection_item(list,uid)) && g_get_monotonic_time()<until) pump(20);
  g_assert_nonnull(item);return item;
}
static void selection_keyboard(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  GtkWidget *selector=named(f->window,"calendar-selection");g_assert_nonnull(selector);
  g_assert_cmpstr(atk_object_get_name(gtk_widget_get_accessible(selector)),==,g_dgettext("clock-with-caldav","Calendars"));
  focus_main(f);click_pointer(selector,12,12);pump(100);
  GtkWidget *popover=GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(selector))),*list=named(popover,"calendar-selection-list");
  GtkWidget *item=wait_selection_item(list,e_source_get_uid(f->source));g_object_ref(item);
  gtk_widget_grab_focus(item);chord(0,GDK_KEY_space);
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while((gtk_widget_get_sensitive(list)==FALSE || event_button(f->window,f->uid,e_source_get_uid(f->source))) && g_get_monotonic_time()<until) pump(20);
  g_assert_true(gtk_widget_get_sensitive(list));g_assert_false(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(item)));g_assert_null(event_button(f->window,f->uid,e_source_get_uid(f->source)));
  chord(0,GDK_KEY_Escape);g_assert_false(gtk_widget_get_mapped(popover));focus_main(f);
  gtk_widget_grab_focus(selector);chord(0,GDK_KEY_space);g_assert_true(gtk_widget_get_mapped(popover));
  g_object_unref(item);item=wait_selection_item(list,e_source_get_uid(f->source));g_assert_false(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(item)));
  gtk_widget_grab_focus(item);chord(0,GDK_KEY_space);until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while((!gtk_widget_get_sensitive(list) || !event_button(f->window,f->uid,e_source_get_uid(f->source))) && g_get_monotonic_time()<until) pump(20);
  g_assert_true(gtk_widget_get_sensitive(list));g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(item)));g_assert_nonnull(event_button(f->window,f->uid,e_source_get_uid(f->source)));
  screenshot(f->window,"calendar-selection-keyboard.png");chord(0,GDK_KEY_Escape);g_assert_false(gtk_widget_get_mapped(popover));
}
static GtkWidget *stable_timeline(Fixture *f) {
  g_autoptr(GtkWidget) previous=NULL;gint last_width=0,last_height=0,last_content=0;double last_h=-1,last_v=-1,last_hpage=-1,last_vpage=-1;gint64 stable=0,until=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  while(g_get_monotonic_time()<until) {
    pump(20);GtkWidget *current=named(f->window,"calendar-timeline");if(!current) {stable=0;continue;}
    gint width=gtk_widget_get_allocated_width(current),height=gtk_widget_get_allocated_height(current),content=timeline_width(current);
    double h=gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(current))),v=gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(current)));
    double hpage=gtk_adjustment_get_page_size(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(current))),vpage=gtk_adjustment_get_page_size(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(current)));
    if(current!=previous || width!=last_width || height!=last_height || content!=last_content || h!=last_h || v!=last_v || hpage!=last_hpage || vpage!=last_vpage || width<100 || height<100) stable=0;
    if(current!=previous) {g_clear_object(&previous);previous=g_object_ref(current);}
    last_width=width;last_height=height;last_content=content;last_h=h;last_v=v;last_hpage=hpage;last_vpage=vpage;
    if(!stable) stable=g_get_monotonic_time();
    if(g_get_monotonic_time()-stable>=250000) return g_steal_pointer(&previous);
  }
  g_error("Timeline geometry did not settle");return NULL;
}
static void timeline_rectangles(GtkWidget *timeline) {
  GList *children=gtk_container_get_children(GTK_CONTAINER(timeline));
  for(GList *a=children;a;a=a->next) {
    if(!g_object_get_data(G_OBJECT(a->data),"timeline-event")) continue;
    GtkAllocation one;gtk_widget_get_allocation(a->data,&one);
    for(GList *b=a->next;b;b=b->next) {
      if(!g_object_get_data(G_OBJECT(b->data),"timeline-event")) continue;
      GtkAllocation two;gtk_widget_get_allocation(b->data,&two);
      gboolean separate=one.x+one.width<=two.x || two.x+two.width<=one.x || one.y+one.height<=two.y || two.y+two.height<=one.y;
      if(!separate) g_test_message("Visible timeline rectangles overlap: %s / %s at %d,%d %dx%d / %d,%d %dx%d",gtk_button_get_label(GTK_BUTTON(a->data)),gtk_button_get_label(GTK_BUTTON(b->data)),one.x,one.y,one.width,one.height,two.x,two.y,two.width,two.height);
      g_assert_true(separate);
    }
  }
  g_list_free(children);
}
static void timeline_headers(Fixture *f,GtkWidget *timeline) {
  GtkWidget *column=named(f->window,"calendar-day-column");g_assert_nonnull(column);GtkWidget *grid=gtk_widget_get_parent(column);
  GList *columns=gtk_container_get_children(GTK_CONTAINER(grid));g_assert_cmpuint(g_list_length(columns),==,f->days);
  gint tx=0,ty=0;g_assert_true(gtk_widget_translate_coordinates(timeline,f->window,0,0,&tx,&ty));
  for(GList *it=columns;it;it=it->next) {
    gint index=0,x=0,y=0;gtk_container_child_get(GTK_CONTAINER(grid),it->data,"left-attach",&index,NULL);
    g_assert_true(gtk_widget_translate_coordinates(it->data,f->window,0,0,&x,&y));
    double width=(timeline_width(timeline)-timeline_gutter(timeline))/(double)f->days;
    gint origin=tx-(gint)gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(timeline)));
    if(ABS(x-(origin+timeline_gutter(timeline)+index*width))>2 || ABS(gtk_widget_get_allocated_width(it->data)-width)>2) {
      g_test_message("Header col=%d x=%d expected=%.2f width=%d expected-width=%.2f timeline=%d gutter=%d grid=%d",index,x,origin+timeline_gutter(timeline)+index*width,gtk_widget_get_allocated_width(it->data),width,gtk_widget_get_allocated_width(timeline),timeline_gutter(timeline),gtk_widget_get_allocated_width(grid));
      screenshot(f->window,"timeline-header-diagnostic.png");
    }
    g_assert_cmpfloat(ABS(x-(origin+timeline_gutter(timeline)+index*width)),<=,2);
    g_assert_cmpfloat(ABS(gtk_widget_get_allocated_width(it->data)-width),<=,2);
  }
  g_list_free(columns);
  PangoLayout *label=gtk_widget_create_pango_layout(timeline,"23:00");gint width=0;pango_layout_get_pixel_size(label,&width,NULL);g_object_unref(label);g_assert_cmpint(width+8,<=,timeline_gutter(timeline));
}
static void timeline_short(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error=NULL;g_autoptr(GPtrArray) seeded=g_ptr_array_new_with_free_func(g_object_unref);
  for(guint i=0;i<6;i++) {
    guint day=i==4 ? 5:i==5 ? 6:4,minute=i==3 ? 1439:540+i*5;
    g_autoptr(GDateTime) start=g_date_time_new_local(2026,3,day,minute/60,minute%60,0),end=g_date_time_add_minutes(start,i==3 ? 1:5);
    g_autofree gchar *title=g_strdup_printf("Short event %u",i);
    ICalComponent *event=cwc_event_build(title,start,end,FALSE,&error);g_assert_no_error(error);
    gboolean saved=cwc_calendar_save(f->client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_assert_true(saved);g_ptr_array_add(seeded,event);
  }
  f->loads=0;cwc_window_set_date(CWC_WINDOW(f->window),"2026-03-04");wait_load(f);
  guint initial_loads=f->loads;GtkWidget *initial_timeline=named(f->window,"calendar-timeline");g_object_ref(initial_timeline);
  gtk_button_clicked(GTK_BUTTON(named(f->window,"calendar-new-event")));GtkWidget *initial_editor=editor(f);
  g_assert_true(initial_timeline==named(f->window,"calendar-timeline"));g_assert_cmpuint(f->loads,==,initial_loads);
  gtk_dialog_response(GTK_DIALOG(initial_editor),GTK_RESPONSE_CANCEL);g_object_unref(initial_timeline);
  for(guint view=0;view<3;view++) {
    if(view) switch_view(f,view,view==1 ? 3:7);
    g_autoptr(GtkWidget) layout_owner=stable_timeline(f);GtkWidget *timeline=layout_owner;timeline_rectangles(timeline);timeline_headers(f,timeline);
    if(g_getenv("CWC_TEST_TIMELINE_FONTS")) {
      GtkSettings *settings=gtk_widget_get_settings(f->window);g_autofree gchar *original=NULL;g_object_get(settings,"gtk-font-name",&original,NULL);
      GtkWidget *late=event_button(timeline,i_cal_component_get_uid(seeded->pdata[3]),e_source_get_uid(f->source));gint initial=gtk_widget_get_allocated_height(late);
      const gchar *fonts[]={"Sans 18","Sans 32",original};
      for(guint font=0;font<3;font++) {
        g_object_set(settings,"gtk-font-name",fonts[font],NULL);pump(100);g_clear_object(&layout_owner);layout_owner=stable_timeline(f);timeline=layout_owner;timeline_rectangles(timeline);timeline_headers(f,timeline);
        late=event_button(timeline,i_cal_component_get_uid(seeded->pdata[3]),e_source_get_uid(f->source));g_assert_nonnull(late);
        if(font==2) g_assert_cmpint(gtk_widget_get_allocated_height(late),==,initial);
        g_test_message("Timeline view %u font %s: late height=%d gutter=%d",view,fonts[font],gtk_widget_get_allocated_height(late),timeline_gutter(timeline));
      }
    }

    GtkWidget *late=event_button(timeline,i_cal_component_get_uid(seeded->pdata[3]),e_source_get_uid(f->source));g_assert_nonnull(late);GtkAllocation a;gtk_widget_get_allocation(late,&a);guint width,height;gtk_layout_get_size(GTK_LAYOUT(timeline),&width,&height);g_assert_cmpint(a.y+a.height,<=,height);
    for(guint i=0;i<(view ? 6:4);i++) {
      const gchar *uid=i_cal_component_get_uid(seeded->pdata[i]);GtkWidget *item=event_button(timeline,uid,e_source_get_uid(f->source));g_assert_nonnull(item);
      guint column=(view==2 ? week_column(3):0)+(i==4 ? 1:i==5 ? 2:0)+1;
      g_assert_cmpuint(GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item),"geometry-column")),==,column);
      CwcEvent *event=g_object_get_data(G_OBJECT(item),"event");g_autofree gchar *href=remote_verify(f,event->component,NULL,FALSE);
    }
    g_autofree gchar *name=g_strdup_printf("timeline-short-%u.png",view);screenshot(f->window,name);
    const gchar *uid=i_cal_component_get_uid(seeded->pdata[1]);click_current(f,uid,NULL);GtkWidget *dialog=editor(f);
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-03-04 09:05:00");
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-03-04 09:10:00");
    g_autofree gchar *title=g_strdup_printf("Readable short event view %u",view);gtk_entry_set_text(GTK_ENTRY(named(dialog,"event-title")),title);save(f,dialog);
    g_autoptr(ICalComponent) saved=NULL;g_assert_true(e_cal_client_get_object_sync(f->client,uid,NULL,&saved,NULL,&error));g_assert_no_error(error);
    g_autofree gchar *actual=cwc_component_time_text(saved,FALSE),*finish=cwc_component_time_text(saved,TRUE);g_assert_cmpstr(actual,==,"2026-03-04 09:05:00");g_assert_cmpstr(finish,==,"2026-03-04 09:10:00");g_assert_cmpstr(i_cal_component_get_summary(saved),==,title);g_autofree gchar *href=remote_verify(f,saved,NULL,FALSE);
    timeline=named(f->window,"calendar-timeline");g_autoptr(GtkAdjustment) adjustment=g_object_ref(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline)));
    gtk_adjustment_set_value(adjustment,gtk_adjustment_get_upper(adjustment)-gtk_adjustment_get_page_size(adjustment));pump(150);
    click_current(f,i_cal_component_get_uid(seeded->pdata[3]),NULL);dialog=editor(f);
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-03-04 23:59:00");
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-03-05 00:00:00");
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(100);gtk_adjustment_set_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(named(f->window,"calendar-timeline"))),420);pump(100);


  }
  for(guint i=0;i<seeded->len;i++) {gboolean removed=cwc_calendar_remove(f->client,seeded->pdata[i],E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_assert_true(removed);}
}
static void locate_main_result(Fixture *f,const gchar *title,const gchar *uid) {
  GtkMenu *menu=gtk_menu_button_get_popup(GTK_MENU_BUTTON(named(f->window,"calendar-menu")));
  gtk_menu_item_activate(GTK_MENU_ITEM(named(GTK_WIDGET(menu),"search-range-open")));pump(100);
  GList *windows=gtk_window_list_toplevels();GtkWidget *search=NULL;
  for(GList *it=windows;it && !search;it=it->next) if(named(it->data,"event-search-query") && gtk_window_get_transient_for(GTK_WINDOW(it->data))==GTK_WINDOW(f->window)) search=it->data;
  g_list_free(windows);g_assert_nonnull(search);g_object_ref(search);
  gtk_entry_set_text(GTK_ENTRY(named(search,"event-search-query")),title);gtk_button_clicked(GTK_BUTTON(named(search,"event-search-submit")));
  GtkWidget *locate=NULL;gint64 until=g_get_monotonic_time()+(g_getenv("CWC_TEST_DAV_URL") ? 45:15)*G_USEC_PER_SEC;
  while(!locate && g_get_monotonic_time()<until) {
    pump(20);GtkWidget *results=named(search,"event-search-results");GList *rows=gtk_container_get_children(GTK_CONTAINER(results));
    for(GList *it=rows;it && !locate;it=it->next) {
      GtkWidget *button=named(it->data,"search-event-locate");CwcEvent *event=button ? g_object_get_data(G_OBJECT(button),"event"):NULL;
      if(event && !g_strcmp0(i_cal_component_get_uid(event->component),uid) && !g_strcmp0(i_cal_component_get_summary(event->component),title)) locate=button;
    }
    g_list_free(rows);
  }
  g_assert_nonnull(locate);f->loads=0;gtk_button_clicked(GTK_BUTTON(locate));wait_load(f);f->days=1;
  g_autoptr(GtkWidget) timeline=stable_timeline(f);GtkWidget *focused=named(f->window,"calendar-focused-event");g_assert_nonnull(focused);
  g_assert_true(gtk_window_get_focus(GTK_WINDOW(f->window))==focused);CwcEvent *event=g_object_get_data(G_OBJECT(focused),"event");g_assert_cmpstr(i_cal_component_get_uid(event->component),==,uid);
  GtkWidget *label=gtk_bin_get_child(GTK_BIN(focused)),*clip=gtk_widget_get_ancestor(focused,event->all_day ? GTK_TYPE_VIEWPORT:GTK_TYPE_LAYOUT);g_assert_nonnull(clip);
  gint lx=0,ly=0,cx=0,cy=0,ox=0,oy=0,text=0;g_assert_true(gtk_widget_translate_coordinates(label,f->window,0,0,&lx,&ly));g_assert_true(gtk_widget_translate_coordinates(clip,f->window,0,0,&cx,&cy));
  /* GtkLabel offsets include the windowless widget allocation. Convert to
   * label-local pixels before translating the drawn text into the window. */
  GtkAllocation allocation;gtk_widget_get_allocation(label,&allocation);
  gtk_label_get_layout_offsets(GTK_LABEL(label),&ox,&oy);ox-=allocation.x;oy-=allocation.y;
  pango_layout_get_pixel_size(gtk_label_get_layout(GTK_LABEL(label)),&text,NULL);
  g_test_message("Located geometry: label=%d offset=%d text=%d clip=%d/%d button=%d horizontal=%.0f/%.0f",lx,ox,text,cx,gtk_widget_get_allocated_width(clip),gtk_widget_get_allocated_width(focused),gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(timeline))),gtk_adjustment_get_upper(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(timeline))));
  screenshot(f->window,"search-located-timeline.png");
  g_assert_cmpint(lx+ox,>=,cx-1);g_assert_cmpint(lx+ox+MIN(text,gtk_widget_get_allocated_width(clip)),<=,cx+gtk_widget_get_allocated_width(clip)+1);
  g_test_message("Located %s: visible focused entry",event->all_day ? "overflow all-day":"dense timed");gtk_widget_destroy(search);g_object_unref(search);
}
static guint all_day_items(GtkWidget *root) {
  CwcEvent *event=g_object_get_data(G_OBJECT(root),"event");guint count=0;
  if(event) {g_assert_true(event->all_day);count++;}
  if(GTK_IS_CONTAINER(root)) {GList *children=gtk_container_get_children(GTK_CONTAINER(root));for(GList *it=children;it;it=it->next) count+=all_day_items(it->data);g_list_free(children);}return count;
}
static void all_day_overflow(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error=NULL;g_autoptr(GPtrArray) seeded=g_ptr_array_new_with_free_func(g_object_unref);
  for(guint i=0;i<33;i++) {
    g_autoptr(GDateTime) start=g_date_time_new_local(2026,3,i==32 ? 6:4,0,0,0),end=g_date_time_add_days(start,i==0 ? 2:1);
    g_autofree gchar *title=g_strdup_printf("All-day item %u",i);ICalComponent *event=cwc_event_build(title,start,end,TRUE,&error);g_assert_no_error(error);
    gboolean saved=cwc_calendar_save(f->client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_assert_true(saved);g_ptr_array_add(seeded,event);
  }
  g_autofree gchar *last_uid=NULL;
  f->loads=0;cwc_window_set_date(CWC_WINDOW(f->window),"2026-03-04");wait_load(f);pump(500);
  guint initial_loads=f->loads;GtkWidget *initial_timeline=named(f->window,"calendar-timeline");g_object_ref(initial_timeline);
  gtk_button_clicked(GTK_BUTTON(named(f->window,"calendar-new-event")));GtkWidget *initial_editor=editor(f);
  g_assert_true(initial_timeline==named(f->window,"calendar-timeline"));g_assert_cmpuint(f->loads,==,initial_loads);
  gtk_dialog_response(GTK_DIALOG(initial_editor),GTK_RESPONSE_CANCEL);g_object_unref(initial_timeline);
  for(guint view=0;view<3;view++) {
    if(view) switch_view(f,view,view==1 ? 3:7);
    GtkWidget *column=march_target(f->window,4),*timeline=named(f->window,"calendar-timeline");g_assert_nonnull(column);g_assert_nonnull(timeline);
    g_assert_cmpuint(all_day_items(column),==,2);g_assert_cmpint(gtk_widget_get_allocated_height(timeline),>=,100);timeline_headers(f,timeline);
    GtkWidget *more=named(column,"calendar-allday-more");g_assert_nonnull(more);
    g_autofree gchar *count=g_strdup_printf(g_dngettext(GETTEXT_PACKAGE,"+%u more event","+%u more events",30),30);g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(more)),==,count);
    const gchar *uid=NULL;
    for(guint i=1;i<32 && !uid;i++) {const gchar *candidate=i_cal_component_get_uid(seeded->pdata[i]);if(!event_button(column,candidate,e_source_get_uid(f->source))) uid=candidate;}g_assert_nonnull(uid);g_free(last_uid);last_uid=g_strdup(uid);
    click_pointer(more,10,10);pump(200);
    /* A pending calendar refresh can replace the column during pointer motion. */
    more=named(march_target(f->window,4),"calendar-allday-more");g_assert_nonnull(more);
    GtkWidget *popover=GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(more)));
    g_assert_true(gtk_widget_get_mapped(popover));g_assert_cmpuint(all_day_items(popover),==,32);
    g_autofree gchar *shot=g_strdup_printf("all-day-overflow-%u.png",view);screenshot(f->window,shot);
    g_object_ref(popover);g_autoptr(ICalComponent) external=i_cal_component_clone(seeded->pdata[30]);
    g_autofree gchar *external_title=g_strdup_printf("External all-day change view %u",view);i_cal_component_set_summary(external,external_title);
    g_assert_true(e_cal_client_modify_object_sync(f->client,external,E_CAL_OBJ_MOD_ALL,E_CAL_OPERATION_FLAG_NONE,NULL,&error));g_assert_no_error(error);
    cwc_window_reload(CWC_WINDOW(f->window));pump(800);g_assert_true(gtk_widget_get_mapped(popover));
    g_assert_true(popover==GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(more))));

    GtkWidget *item=event_button(popover,uid,e_source_get_uid(f->source));g_assert_nonnull(item);
    reveal_point(item,20,10);gint px=0,py=0;point(item,20,10,&px,&py);g_test_message("View %u: hidden all-day at %d,%d",view,px,py);
    click_pointer(item,20,10);GtkWidget *dialog=editor(f);g_object_unref(popover);
    g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(named(dialog,"event-all-day"))));
    g_autofree gchar *title=g_strdup_printf("Edited hidden all-day view %u",view);gtk_entry_set_text(GTK_ENTRY(named(dialog,"event-title")),title);save(f,dialog);
    g_autoptr(ICalComponent) saved=NULL;g_assert_true(e_cal_client_get_object_sync(f->client,uid,NULL,&saved,NULL,&error));g_assert_no_error(error);g_assert_cmpstr(i_cal_component_get_summary(saved),==,title);
    g_autofree gchar *start=cwc_component_time_text(saved,FALSE),*end=cwc_component_time_text(saved,TRUE);g_assert_cmpstr(start,==,"2026-03-04 00:00:00");g_assert_cmpstr(end,==,"2026-03-05 00:00:00");g_autofree gchar *href=remote_verify(f,saved,NULL,FALSE);
    if(view) {
      GtkWidget *middle=march_target(f->window,5),*last=march_target(f->window,6);g_assert_nonnull(middle);g_assert_nonnull(last);g_assert_cmpuint(all_day_items(middle),==,1);g_assert_cmpuint(all_day_items(last),==,1);
      g_assert_nonnull(event_button(middle,i_cal_component_get_uid(seeded->pdata[0]),e_source_get_uid(f->source)));g_assert_null(event_button(last,i_cal_component_get_uid(seeded->pdata[0]),e_source_get_uid(f->source)));
    }
  }
  locate_main_result(f,"Edited hidden all-day view 2",last_uid);
  for(guint i=0;i<seeded->len;i++) {gboolean removed=cwc_calendar_remove(f->client,seeded->pdata[i],E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_assert_true(removed);}
}
static void timeline_dense(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error=NULL;g_autoptr(GPtrArray) seeded=g_ptr_array_new_with_free_func(g_object_unref);
  for(guint i=0;i<48;i++) {
    g_autoptr(GDateTime) start=g_date_time_new_local(2026,3,4,3,0,0),end=g_date_time_add_hours(start,1);
    g_autofree gchar *title=g_strdup_printf("Concurrent event %u",i);ICalComponent *event=cwc_event_build(title,start,end,FALSE,&error);g_assert_no_error(error);
    gboolean saved=cwc_calendar_save(f->client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_assert_true(saved);g_ptr_array_add(seeded,event);
  }
  g_autofree gchar *last_uid=NULL;
  f->loads=0;cwc_window_set_date(CWC_WINDOW(f->window),"2026-03-04");wait_load(f);pump(300);
  guint initial_loads=f->loads;GtkWidget *initial_timeline=named(f->window,"calendar-timeline");g_object_ref(initial_timeline);
  gtk_button_clicked(GTK_BUTTON(named(f->window,"calendar-new-event")));GtkWidget *initial_editor=editor(f);
  g_assert_true(initial_timeline==named(f->window,"calendar-timeline"));g_assert_cmpuint(f->loads,==,initial_loads);
  gtk_dialog_response(GTK_DIALOG(initial_editor),GTK_RESPONSE_CANCEL);g_object_unref(initial_timeline);
  for(guint view=0;view<3;view++) {
    if(view) switch_view(f,view,view==1 ? 3:7);
    g_autoptr(GtkWidget) layout_owner=stable_timeline(f);GtkWidget *timeline=layout_owner;timeline_rectangles(timeline);timeline_headers(f,timeline);
    g_assert_cmpint(timeline_width(timeline),>,gtk_widget_get_allocated_width(timeline));
    GList *children=gtk_container_get_children(GTK_CONTAINER(timeline));GtkWidget *rightmost=NULL;gint right=-1;guint count=0;
    for(GList *it=children;it;it=it->next) {
      CwcEvent *event=g_object_get_data(G_OBJECT(it->data),"event");if(!event || (!g_str_has_prefix(i_cal_component_get_summary(event->component),"Concurrent event") && !g_str_has_prefix(i_cal_component_get_summary(event->component),"Edited dense event"))) continue;
      gint x=0;gtk_container_child_get(GTK_CONTAINER(timeline),it->data,"x",&x,NULL);if(x>right) {right=x;rightmost=it->data;}count++;
    }
    g_list_free(children);g_assert_cmpuint(count,==,48);g_assert_nonnull(rightmost);
    CwcEvent *event=g_object_get_data(G_OBJECT(rightmost),"event");g_autofree gchar *uid=g_strdup(i_cal_component_get_uid(event->component));g_free(last_uid);last_uid=g_strdup(uid);
    click_current(f,uid,NULL);GtkWidget *dialog=editor(f);timeline=named(f->window,"calendar-timeline");
    double horizontal=gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(timeline)));g_assert_cmpfloat(horizontal,>,0);
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-03-04 03:00:00");g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-03-04 04:00:00");
    g_autofree gchar *title=g_strdup_printf("Edited dense event view %u",view);gtk_entry_set_text(GTK_ENTRY(named(dialog,"event-title")),title);save(f,dialog);g_clear_object(&layout_owner);layout_owner=stable_timeline(f);timeline=layout_owner;
    g_assert_cmpfloat(ABS(gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(timeline)))-horizontal),<=,1);timeline_headers(f,timeline);timeline_rectangles(timeline);
    g_autoptr(ICalComponent) saved=NULL;g_assert_true(e_cal_client_get_object_sync(f->client,uid,NULL,&saved,NULL,&error));g_assert_no_error(error);g_assert_cmpstr(i_cal_component_get_summary(saved),==,title);g_autofree gchar *href=remote_verify(f,saved,NULL,FALSE);
    focus_main(f);GtkWidget *column=march_target(f->window,4);g_autoptr(GtkWidget) date_owner=g_object_ref(g_object_get_data(G_OBJECT(column),"date-header"));GtkWidget *date_header=date_owner;g_assert_nonnull(date_header);
    gtk_widget_grab_focus(date_header);pump(150);timeline=named(f->window,"calendar-timeline");
    GtkWidget *header_viewport=gtk_widget_get_ancestor(date_header,GTK_TYPE_VIEWPORT);g_assert_nonnull(header_viewport);gint hx=0,hy=0;
    g_assert_true(gtk_widget_translate_coordinates(date_header,gtk_bin_get_child(GTK_BIN(header_viewport)),0,0,&hx,&hy));
    g_autoptr(GtkAdjustment) body_h=g_object_ref(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(timeline)));double center=hx+gtk_widget_get_allocated_width(date_header)/2.0;
    g_assert_cmpfloat(center,>=,gtk_adjustment_get_value(body_h));g_assert_cmpfloat(center,<=,gtk_adjustment_get_value(body_h)+gtk_adjustment_get_page_size(body_h));
    gtk_adjustment_set_value(body_h,horizontal);pump(100);timeline_headers(f,timeline);
    GtkWidget *header_scroll=named(f->window,"calendar-day-header-scroll");gint wx=0,wy=0;
    point(header_scroll,gtk_widget_get_allocated_width(header_scroll)/2,gtk_widget_get_allocated_height(header_scroll)/2,&wx,&wy);motion(wx,wy);keyval(GDK_KEY_Shift_L,TRUE);
    g_assert_true(fake_button(GDK_DISPLAY_XDISPLAY(gdk_display_get_default()),4,TRUE,0));g_assert_true(fake_button(GDK_DISPLAY_XDISPLAY(gdk_display_get_default()),4,FALSE,0));gdk_display_flush(gdk_display_get_default());pump(150);
    timeline=named(f->window,"calendar-timeline");g_set_object(&body_h,gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(timeline)));g_assert_cmpfloat(gtk_adjustment_get_value(body_h),<,horizontal);
    g_assert_true(fake_button(GDK_DISPLAY_XDISPLAY(gdk_display_get_default()),5,TRUE,0));g_assert_true(fake_button(GDK_DISPLAY_XDISPLAY(gdk_display_get_default()),5,FALSE,0));gdk_display_flush(gdk_display_get_default());keyval(GDK_KEY_Shift_L,FALSE);pump(150);
    timeline=named(f->window,"calendar-timeline");g_set_object(&body_h,gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(timeline)));g_assert_cmpfloat(ABS(gtk_adjustment_get_value(body_h)-horizontal),<=,1);timeline_headers(f,timeline);
    GtkWidget *current=event_button(timeline,uid,e_source_get_uid(f->source));g_assert_nonnull(current);gint world_x=0;gtk_container_child_get(GTK_CONTAINER(timeline),current,"x",&world_x,NULL);g_assert_cmpint(world_x,==,right);
    g_autofree gchar *shot=g_strdup_printf("timeline-dense-%u.png",view);screenshot(f->window,shot);
    GtkAdjustment *vertical=gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline));gtk_adjustment_set_value(vertical,780);
    g_clear_object(&layout_owner);layout_owner=stable_timeline(f);timeline=layout_owner;vertical=gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline));
    current=event_button(timeline,uid,e_source_get_uid(f->source));g_assert_nonnull(current);gtk_container_child_get(GTK_CONTAINER(timeline),current,"x",&world_x,NULL);
    gint x=world_x+20-gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(timeline))),y=915-gtk_adjustment_get_value(vertical),rx=0,ry=0;
    g_assert_cmpint(x,>=,0);g_assert_cmpint(x,<,gtk_widget_get_allocated_width(timeline));point(timeline,x,y,&rx,&ry);motion(rx,ry);button(TRUE);button(FALSE);button(TRUE);button(FALSE);
    dialog=editor(f);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-03-04 15:15:00");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(100);timeline=named(f->window,"calendar-timeline");
    g_test_message("Dense view %u: 48 events, content width=%d viewport=%d horizontal=%.0f",view,timeline_width(timeline),gtk_widget_get_allocated_width(timeline),horizontal);
  }
  locate_main_result(f,"Edited dense event view 2",last_uid);
  for(guint i=0;i<seeded->len;i++) {gboolean removed=cwc_calendar_remove(f->client,seeded->pdata[i],E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_assert_true(removed);}
}
static GPtrArray *clock_buttons(Fixture *f) {
  GPtrArray *result=g_ptr_array_new_with_free_func(g_object_unref);GtkWidget *timeline=named(f->window,"calendar-timeline");GList *children=gtk_container_get_children(GTK_CONTAINER(timeline));
  for(GList *it=children;it;it=it->next) {CwcEvent *event=g_object_get_data(G_OBJECT(it->data),"event");if(event && !g_strcmp0(i_cal_component_get_uid(event->component),f->uid) && g_object_get_data(G_OBJECT(it->data),"timeline-piece")) g_ptr_array_add(result,g_object_ref(it->data));}
  g_list_free(children);return result;
}
static void clock_update(Fixture *f,const gchar *from,const gchar *to,const gchar *date,gboolean create) {
  g_autoptr(GDateTime) utc_start=g_date_time_new_from_iso8601(from,NULL),utc_end=g_date_time_new_from_iso8601(to,NULL);g_autoptr(GDateTime) start=g_date_time_to_local(utc_start),end=g_date_time_to_local(utc_end);g_autoptr(GError) error=NULL;
  g_autoptr(ICalComponent) component=cwc_event_build("Clock pieces",start,end,FALSE,&error);g_assert_no_error(error);i_cal_component_set_uid(component,f->uid);
  gboolean written=FALSE;
  if(create) written=cwc_calendar_save(f->client,component,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error);
  else {g_autoptr(CwcEditVersion) version=cwc_calendar_edit_version(f->client,component,E_CAL_OBJ_MOD_ALL,NULL,&error);g_assert_no_error(error);g_assert_nonnull(version);written=cwc_calendar_save_revision(f->client,component,FALSE,E_CAL_OBJ_MOD_ALL,version->revision,NULL,&error);}
  g_assert_no_error(error);g_assert_true(written);g_autofree gchar *href=remote_verify(f,component,NULL,FALSE);f->loads=0;cwc_window_set_date(CWC_WINDOW(f->window),date);wait_load(f);
}
static GtkWidget *clock_aim(Fixture *f,gint offset,gint source_y,gint *x,gint *y) {
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(g_get_monotonic_time()<until) {
    stable_event(f,f->days);g_autoptr(GPtrArray) pieces=clock_buttons(f);GtkWidget *source=NULL;
    for(guint i=0;i<pieces->len;i++) {CwcDayPiece *piece=g_object_get_data(G_OBJECT(pieces->pdata[i]),"timeline-piece");if(piece->offset==offset) source=pieces->pdata[i];}
    if(!source) continue;
    gint sy=source_y<0 ? gtk_widget_get_allocated_height(source)-3:source_y;reveal_point(source,20,sy);point(source,20,sy,x,y);motion(*x,*y);
    if(!gtk_widget_get_mapped(source)) continue;
    gint rx=0,ry=0;point(source,20,sy,&rx,&ry);if(rx==*x && ry==*y) return g_object_ref(source);
  }
  g_error("The pointer could not reach the clock piece");return NULL;
}
static GtkWidget *clock_drag(Fixture *f,gint offset,gint source_y,gint target_minute) {
  GtkWidget *timeline=named(f->window,"calendar-timeline");gtk_adjustment_set_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline)),0);pump(200);
  gint sx=0,sy=0,tx=0,ty=0;GtkWidget *source=clock_aim(f,offset,source_y,&sx,&sy);timeline=named(f->window,"calendar-timeline");
  gint world_x=0;gtk_container_child_get(GTK_CONTAINER(timeline),source,"x",&world_x,NULL);
  if(target_minute<0) target_minute=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(source),"timeline-minute"))+(source_y<0 ? gtk_widget_get_allocated_height(source)-3:source_y)-target_minute-1;
  point(timeline,world_x+20-gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(timeline))),target_minute,&tx,&ty);
  guint before=drag_count;button(TRUE);motion(sx+16,sy+8);pump(100);for(gint i=1;i<=5;i++) motion(sx+(tx-sx)*i/5,sy+(ty-sy)*i/5);button(FALSE);g_object_unref(source);g_assert_cmpuint(drag_count,>,before);return editor(f);
}
static void timeline_clock_changes(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GTimeZone) zone=g_time_zone_new_local();
  if(g_strcmp0(g_time_zone_get_identifier(zone),"America/New_York")) {g_test_skip("Run with TZ=America/New_York");return;}
  g_autoptr(GError) error=NULL;g_autoptr(CwcFamily) original=cwc_calendar_family_read(f->client,f->uid,NULL,&error);g_assert_no_error(error);g_assert_true(cwc_calendar_remove(f->client,original->family->pdata[0],E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  clock_update(f,"2026-11-01T05:30:00Z","2026-11-01T06:15:00Z","2026-11-01",TRUE);
  guint initial_loads=f->loads;GtkWidget *initial_timeline=named(f->window,"calendar-timeline");g_object_ref(initial_timeline);
  gtk_button_clicked(GTK_BUTTON(named(f->window,"calendar-new-event")));GtkWidget *initial_editor=editor(f);
  g_assert_true(initial_timeline==named(f->window,"calendar-timeline"));g_assert_cmpuint(f->loads,==,initial_loads);
  gtk_dialog_response(GTK_DIALOG(initial_editor),GTK_RESPONSE_CANCEL);g_object_unref(initial_timeline);
  for(guint view=0;view<3;view++) {
    if(view) switch_view(f,view,view==1 ? 3:7);
    GtkWidget *timeline=named(f->window,"calendar-timeline");gtk_adjustment_set_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline)),0);pump(200);g_autoptr(GPtrArray) buttons=clock_buttons(f);g_assert_cmpuint(buttons->len,==,2);
    for(guint i=0;i<2;i++) {g_test_message("Clock view %u piece %u",view,i);gint px=0,py=0;g_autoptr(GtkWidget) held=clock_aim(f,i ? -18000:-14400,15,&px,&py);GtkWidget *piece_button=held;CwcDayPiece *piece=g_object_get_data(G_OBJECT(piece_button),"timeline-piece");g_assert_cmpint(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(piece_button),"timeline-minute")),==,piece->offset==-14400 ? 90:60);const gchar *label=gtk_button_get_label(GTK_BUTTON(piece_button));g_assert_nonnull(strstr(label,piece->offset==-14400 ? "-0400":"-0500"));g_assert_nonnull(strstr(label,piece->offset==-14400 ? "›":"‹"));
      button(TRUE);button(FALSE);GtkWidget *dialog=editor(f);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-11-01 01:30:00");g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-11-01 06:15:00");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(100);}
    g_autofree gchar *shot=g_strdup_printf("timeline-fold-%u.png",view);screenshot(f->window,shot);
  }
  switch_view(f,0,1);
  /* The top edge of the second piece belongs inside the complete event. */
  GtkWidget *dialog=clock_drag(f,-18000,3,78);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-11-01 01:45:00");g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-11-01 06:30:00");save(f,dialog);check_time(f,"2026-11-01 01:45:00","2026-11-01 06:30:00");
  clock_update(f,"2026-11-01T06:00:00Z","2026-11-01T06:15:00Z","2026-11-01",FALSE);
  dialog=clock_drag(f,-18000,15,90);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-11-01 06:15:00");save(f,dialog);check_time(f,"2026-11-01 06:15:00","2026-11-01 06:30:00");
  clock_update(f,"2026-11-01T05:30:00Z","2026-11-01T06:15:00Z","2026-11-01",FALSE);
  dialog=clock_drag(f,-14400,-1,-16);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-11-01 01:45:00");g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-11-01 06:30:00");save(f,dialog);check_time(f,"2026-11-01 01:45:00","2026-11-01 06:30:00");
  clock_update(f,"2026-11-01T05:30:00Z","2026-11-01T06:15:00Z","2026-11-01",FALSE);
  dialog=clock_drag(f,-18000,-1,-16);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-11-01 01:30:00");g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-11-01 06:30:00");save(f,dialog);check_time(f,"2026-11-01 01:30:00","2026-11-01 06:30:00");
  clock_update(f,"2026-11-01T05:30:00Z","2026-11-01T06:15:00Z","2026-11-01",FALSE);
  dialog=clock_drag(f,-14400,3,-16);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-11-01 01:45:00");g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-11-01 06:15:00");save(f,dialog);check_time(f,"2026-11-01 01:45:00","2026-11-01 06:15:00");
  clock_update(f,"2026-11-01T05:30:00Z","2026-11-01T06:00:00Z","2026-11-01",FALSE);
  dialog=clock_drag(f,-14400,-1,-1);g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-11-01 06:00:00");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(100);check_time(f,"2026-11-01 01:30:00","2026-11-01 06:00:00");
  clock_update(f,"2026-03-08T06:30:00Z","2026-03-08T07:30:00Z","2026-03-08",FALSE);g_autoptr(GPtrArray) spring=clock_buttons(f);g_assert_cmpuint(spring->len,==,2);screenshot(f->window,"timeline-gap.png");
  clock_update(f,"2026-03-08T04:30:00Z","2026-03-08T05:30:00Z","2026-03-08",FALSE);g_autoptr(GPtrArray) midnight=clock_buttons(f);g_assert_cmpuint(midnight->len,==,1);CwcDayPiece *piece=g_object_get_data(G_OBJECT(midnight->pdata[0]),"timeline-piece");g_assert_cmpfloat(piece->minute,==,0);g_assert_true(piece->before);g_assert_true(g_str_has_prefix(gtk_button_get_label(GTK_BUTTON(midnight->pdata[0])),"‹ 00:00"));
  switch_view(f,1,3);GtkWidget *timeline=named(f->window,"calendar-timeline");gtk_adjustment_set_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline)),0);pump(200);
  GtkWidget *date_target=march_target(f->window,9);g_assert_nonnull(date_target);dialog=drag_to(f,event_button(f->window,f->uid,e_source_get_uid(f->source)),15,date_target,20,20);
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-03-08 23:30:00");g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-03-09 00:30:00");save(f,dialog);check_time(f,"2026-03-08 23:30:00","2026-03-09 00:30:00");
  g_test_message("Clock pieces: three views, complete editor, internal-edge move, outer-edge resize, repeated occurrence, spring gap, midnight continuation and date-header move passed");
}
static guint date_cells(GtkWidget *root,GHashTable *dates) {
  guint count=0;GDateTime *date=g_object_get_data(G_OBJECT(root),"drop-date");
  if(date) {g_autofree gchar *text=g_date_time_format(date,"%Y-%m-%d");g_assert_false(g_hash_table_contains(dates,text));g_hash_table_add(dates,g_strdup(text));count++;}
  if(GTK_IS_CONTAINER(root)) {GList *children=gtk_container_get_children(GTK_CONTAINER(root));for(GList *it=children;it;it=it->next) count+=date_cells(it->data,dates);g_list_free(children);}return count;
}
static void civil_date(Fixture *f,const gchar *iso) {
  f->loads=0;cwc_window_set_date(CWC_WINDOW(f->window),iso);wait_load(f);
  GtkWidget *header=date_action(f->window,iso);g_assert_nonnull(header);
  gtk_button_clicked(GTK_BUTTON(named(f->window,"date-picker-button")));pump(50);
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(named(f->window,"date-picker-button")))),"date-picker-entry"))),==,iso);
  chord(0,GDK_KEY_Escape);pump(50);
}
static void civil_navigation(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  const gchar *zone=g_getenv("TZ");gboolean apia=!g_strcmp0(zone,"Pacific/Apia"),sao=!g_strcmp0(zone,"America/Sao_Paulo");
  if(!apia && !sao) {g_test_skip("Run with TZ=Pacific/Apia or America/Sao_Paulo");return;}
  g_autoptr(GError) error=NULL;
  const gchar *raw=apia ? "BEGIN:VEVENT\r\nUID:main-civil-day\r\nSUMMARY:Civil DATE appointment\r\nDTSTART;VALUE=DATE:20111230\r\nDTEND;VALUE=DATE:20111231\r\nEND:VEVENT\r\n":
    "BEGIN:VEVENT\r\nUID:main-civil-day\r\nSUMMARY:Civil DATE appointment\r\nDTSTART;VALUE=DATE:20181104\r\nDTEND;VALUE=DATE:20181105\r\nEND:VEVENT\r\n";
  g_autoptr(ICalComponent) component=i_cal_component_new_from_string(raw);
  g_assert_true(cwc_calendar_save(f->client,component,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  g_autofree gchar *href=remote_verify(f,component,NULL,FALSE);
  const gchar *selected=apia ? "2011-12-30":"2018-11-04",*following=apia ? "2011-12-31":"2018-11-05";
  civil_date(f,selected);g_assert_nonnull(event_button(f->window,"main-civil-day",e_source_get_uid(f->source)));
  f->loads=0;gtk_button_clicked(GTK_BUTTON(named(f->window,"calendar-next")));wait_load(f);g_assert_nonnull(date_action(f->window,following));
  g_assert_null(event_button(f->window,"main-civil-day",e_source_get_uid(f->source)));
  f->loads=0;gtk_button_clicked(GTK_BUTTON(named(f->window,"calendar-previous")));wait_load(f);g_assert_nonnull(date_action(f->window,selected));
  gtk_button_clicked(GTK_BUTTON(named(f->window,"calendar-new-event")));GtkWidget *dialog=editor(f);
  g_assert_cmpint(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(named(dialog,"event-all-day"))),==,apia);
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,apia ? "2011-12-30 00:00:00":"2018-11-04 01:00:00");
  gtk_entry_set_text(GTK_ENTRY(named(dialog,"event-title")),"Civil date created from toolbar");save(f,dialog);
  /* Query the displayed event so the independent server read uses its UID. */
  GtkWidget *created=NULL;GList *pending=g_list_append(NULL,f->window);
  while(pending) {GtkWidget *widget=pending->data;pending=g_list_delete_link(pending,pending);CwcEvent *event=g_object_get_data(G_OBJECT(widget),"event");if(event && !g_strcmp0(i_cal_component_get_summary(event->component),"Civil date created from toolbar")) {created=widget;g_list_free(pending);break;}if(GTK_IS_CONTAINER(widget)) {GList *children=gtk_container_get_children(GTK_CONTAINER(widget));pending=g_list_concat(pending,children);}}
  g_assert_nonnull(created);CwcEvent *event=g_object_get_data(G_OBJECT(created),"event");g_autofree gchar *created_href=remote_verify(f,event->component,NULL,FALSE);
  switch_view(f,1,3);g_assert_nonnull(date_action(f->window,selected));g_assert_nonnull(date_action(f->window,following));
  switch_view(f,2,7);g_assert_nonnull(date_action(f->window,selected));
  switch_view(f,3,0);g_autoptr(GHashTable) dates=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  guint expected=7*((week_column(4)+(apia ? 31:30)+6)/7);
  g_assert_cmpuint(date_cells(f->window,dates),==,expected);g_assert_true(g_hash_table_contains(dates,selected));g_assert_true(g_hash_table_contains(dates,following));
  GtkWidget *item=event_button(f->window,"main-civil-day",e_source_get_uid(f->source));g_assert_nonnull(item);
  g_autofree gchar *tooltip=gtk_widget_get_tooltip_text(item);g_autoptr(GDateTime) anchor=g_date_time_new_from_iso8601(apia ? "2011-12-30T00:00:00Z":"2018-11-04T00:00:00Z",NULL);g_autofree gchar *formatted=g_date_time_format(anchor,"%x"),*range=g_strdup_printf("%s – %s",formatted,formatted);g_assert_nonnull(strstr(tooltip,range));
  g_autofree gchar *shot=g_strdup_printf("civil-date-%s.png",apia ? "apia":"sao-paulo");screenshot(f->window,shot);
  gtk_button_clicked(GTK_BUTTON(date_action(f->window,selected)));dialog=editor(f);g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(named(dialog,"event-all-day"))));gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(100);
  g_test_message("Civil dates: day navigation, picker, four views, distinct month cells, DATE tooltip and toolbar/header creation passed");
}
static void wheel(guint number) {
  fake_button(gdk_x11_display_get_xdisplay(gdk_display_get_default()),number,TRUE,CurrentTime);
  fake_button(gdk_x11_display_get_xdisplay(gdk_display_get_default()),number,FALSE,CurrentTime);
  gdk_display_flush(gdk_display_get_default());pump(200);
}
static void duplicate_event(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  switch_view(f,3,0);
  keyval(GDK_KEY_Control_L,TRUE);pump(60);
  GtkWidget *month_copy=drag_to(f,NULL,12,march_target(f->window,6),30,70);
  keyval(GDK_KEY_Control_L,FALSE);pump(60);
  g_assert_null(gtk_dialog_get_widget_for_response(GTK_DIALOG(month_copy),GTK_RESPONSE_REJECT));
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(month_copy,"event-start"))),==,"2026-03-06 09:00:00");
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(month_copy,"event-end"))),==,"2026-03-06 10:00:00");
  gtk_dialog_response(GTK_DIALOG(month_copy),GTK_RESPONSE_CANCEL);pump(100);
  switch_view(f,0,1);
  g_autoptr(GError) error=NULL;
  g_autoptr(ICalComponent) original=NULL;
  g_assert_true(e_cal_client_get_object_sync(f->client,f->uid,NULL,&original,NULL,&error));
  g_autoptr(ICalProperty) rule=i_cal_property_new_from_string("RRULE:FREQ=DAILY;COUNT=4");
  i_cal_component_add_property(original,rule);
  i_cal_component_set_location(original,"Room B");
  g_autoptr(ICalComponent) alarm=i_cal_component_new_from_string("BEGIN:VALARM\r\nACTION:DISPLAY\r\nDESCRIPTION:Test\r\nTRIGGER:-PT25M\r\nEND:VALARM\r\n");
  i_cal_component_add_component(original,alarm);
  g_assert_true(cwc_calendar_save(f->client,original,FALSE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  f->loads=0;cwc_window_set_date(CWC_WINDOW(f->window),"2026-03-02");wait_load(f);
  gint x,y;GtkWidget *source=aim_event(f,1,15,&x,&y);wheel(3);
  GList *menus=gtk_menu_get_for_attach_widget(source);g_assert_nonnull(menus);
  GtkWidget *item=named(menus->data,"event-menu-duplicate");g_assert_nonnull(item);
  gtk_menu_shell_activate_item(GTK_MENU_SHELL(menus->data),item,TRUE);g_object_unref(source);
  GtkWidget *dialog=editor(f);
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-03-02 09:00:00");
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-location"))),==,"Room B");
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-repeat"))),==,"");
  g_assert_true(gtk_widget_is_sensitive(named(dialog,"event-calendar")));
  g_assert_null(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_REJECT));
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(150);
  keyval(GDK_KEY_Control_L,TRUE);pump(60);
  dialog=drag_timeline(f,15,0,10*60+45);
  keyval(GDK_KEY_Control_L,FALSE);pump(100);
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-03-02 10:30:00");
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-03-02 11:30:00");
  g_assert_false(gtk_widget_get_mapped(named(dialog,"event-scope")));
  g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(named(dialog,"event-calendar"))),==,e_source_get_uid(f->source));
  gtk_entry_set_text(GTK_ENTRY(named(dialog,"event-title")),"Independent copy");
  screenshot(dialog,"event-duplicate.png");save(f,dialog);
  g_autoptr(GDateTime) from=g_date_time_new_local(2026,3,1,0,0,0),to=g_date_time_add_days(from,6);
  g_autoptr(GPtrArray) events=cwc_calendar_query(f->client,g_date_time_to_unix(from),g_date_time_to_unix(to),NULL,&error);
  g_assert_no_error(error);g_assert_cmpuint(events->len,==,5);
  guint copies=0;
  for(guint i=0;i<events->len;i++) {
    CwcEvent *ev=events->pdata[i];
    if(!g_strcmp0(i_cal_component_get_uid(ev->component),f->uid)) {
      g_assert_cmpstr(i_cal_component_get_summary(ev->component),==,"Drag test");continue;
    }
    copies++;
    g_assert_cmpstr(i_cal_component_get_summary(ev->component),==,"Independent copy");
    g_assert_false(e_cal_util_component_is_instance(ev->component));
    g_assert_false(e_cal_util_component_has_recurrences(ev->component));
    g_assert_cmpint(i_cal_component_count_components(ev->component,I_CAL_VALARM_COMPONENT),==,1);
    g_autofree gchar *ical=i_cal_component_as_ical_string(ev->component);g_assert_nonnull(strstr(ical,"-PT25M"));
    g_assert_true(cwc_calendar_remove(f->client,ev->component,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  }
  g_assert_cmpuint(copies,==,1);
}
static void direct_operations(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  guint initial_loads=f->loads;GtkWidget *initial_timeline=named(f->window,"calendar-timeline");g_object_ref(initial_timeline);
  gtk_button_clicked(GTK_BUTTON(named(f->window,"calendar-new-event")));GtkWidget *initial_editor=editor(f);
  g_assert_true(initial_timeline==named(f->window,"calendar-timeline"));g_assert_cmpuint(f->loads,==,initial_loads);
  gtk_dialog_response(GTK_DIALOG(initial_editor),GTK_RESPONSE_CANCEL);g_object_unref(initial_timeline);
  for(guint view=0;view<3;view++) {
    if(view) switch_view(f,view,view==1 ? 3:7);
    GtkWidget *timeline=named(f->window,"calendar-timeline");g_object_ref(timeline);
    GtkAdjustment *vertical=gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(timeline));
    gint x=0,y=0;point(timeline,15,200,&x,&y);motion(x,y);
    double before=gtk_adjustment_get_value(vertical),scale=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(timeline),"timeline-scale"))/1000.;
    double minute=(before+200)/scale;wheel(4);
    double after_scale=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(timeline),"timeline-scale"))/1000.;
    g_assert_cmpfloat(after_scale,>,scale);
    g_assert_cmpfloat_with_epsilon((gtk_adjustment_get_value(vertical)+200)/after_scale,minute,2);
    /* The event area retains ordinary scroll, with the same zoom. */
    point(timeline,timeline_gutter(timeline)+60,200,&x,&y);motion(x,y);double scroll=gtk_adjustment_get_value(vertical);wheel(5);
    g_assert_cmpfloat(gtk_adjustment_get_value(vertical),>,scroll);
    g_assert_cmpint(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(timeline),"timeline-scale")),==,(gint)(after_scale*1000));
    gint click_y=260,minute_clicked=((gint)((click_y+gtk_adjustment_get_value(vertical))/after_scale)+7)/15*15;
    point(timeline,timeline_gutter(timeline)+50,click_y,&x,&y);motion(x,y);guint loads=f->loads;
    button(TRUE);button(FALSE);GtkWidget *dialog=editor(f);
    const gchar *start=gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start")));
    g_autofree gchar *clock=g_strdup_printf("%02d:%02d:00",minute_clicked/60,minute_clicked%60);g_assert_true(g_str_has_suffix(start,clock));
    g_assert_true(timeline==named(f->window,"calendar-timeline"));g_assert_cmpuint(f->loads,==,loads);
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(80);
    screenshot(f->window,"timeline-zoom.png");g_object_unref(timeline);
  }
  switch_view(f,0,1);reveal_point(stable_event(f,1),20,15);gint x=0,y=0;GtkWidget *source=aim_event(f,1,15,&x,&y);motion(x,y);wheel(3);
  gboolean menu=FALSE;GList *menus=gtk_menu_get_for_attach_widget(source);
  for(GList *it=menus;it;it=it->next) {GtkWidget *edit=named(it->data,"event-menu-edit"),*remove=named(it->data,"event-menu-delete");if(edit && remove) {menu=TRUE;g_assert_true(gtk_widget_is_sensitive(remove));gtk_menu_shell_activate_item(GTK_MENU_SHELL(it->data),edit,TRUE);break;}}
  g_assert_true(menu);GtkWidget *dialog=editor(f);gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);g_object_unref(source);
  pump(80);
  GtkWidget *zoomed=named(f->window,"calendar-timeline");
  double zoom=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(zoomed),"timeline-scale"))/1000.;
  reveal_point(stable_event(f,1),20,15);
  double offset=gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(zoomed)));
  dialog=drag_to(f,NULL,15,zoomed,timeline_gutter(zoomed)+90,12*60*zoom+15-offset);
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-03-01 12:00:00");
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(100);

  g_autoptr(GDateTime) now=g_date_time_new_now_local();g_autofree gchar *date=g_date_time_format(now,"%Y-%m-%d");
  f->loads=0;cwc_window_set_date(CWC_WINDOW(f->window),date);wait_load(f);
  GtkWidget *timeline=named(f->window,"calendar-timeline");g_object_ref(timeline);guint before=f->loads;
  gtk_button_clicked(GTK_BUTTON(named(f->window,"calendar-today")));pump(250);
  g_assert_true(timeline==named(f->window,"calendar-timeline"));g_assert_cmpuint(f->loads,==,before);g_object_unref(timeline);
}
static void cross_period(Fixture *f,gconstpointer data) {
  guint view=GPOINTER_TO_UINT(data)&3,days=view==0 ? 1:view==1 ? 3:7;gboolean left=(GPOINTER_TO_UINT(data)&8)!=0;if(view) switch_view(f,view,days);
  gint sx=0,sy=0;GtkWidget *source=aim_event(f,days,15,&sx,&sy),*timeline=named(f->window,"calendar-timeline");
  gint x=0,y=0;point(timeline,left ? timeline_gutter(timeline)+8:gtk_widget_get_allocated_width(timeline)-8,240,&x,&y);
  button(TRUE);motion(sx+16,sy+8);pump(100);motion(x,y);pump(950);
  g_assert_true(gtk_widget_get_mapped(source));g_assert_true(timeline==named(f->window,"calendar-timeline"));
  g_autoptr(GDateTime) original=g_date_time_new_utc(2026,3,1,0,0,0),next=g_date_time_add_days(original,left ? -(gint)days:(gint)days);
  g_autofree gchar *prefix=g_date_time_format(next,"%Y-%m-%d");g_assert_nonnull(date_action(f->window,prefix));
  point(timeline,timeline_gutter(timeline)+60,280,&x,&y);motion(x,y);pump(100);button(FALSE);
  GtkWidget *dialog=editor(f);const gchar *start=gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start")));
  g_assert_true(g_str_has_prefix(start,prefix));
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);g_object_unref(source);pump(100);
}
static gboolean choose_drag_scope(gpointer data) {
  GList *windows=gtk_window_list_toplevels();GtkWidget *choice=NULL;
  for(GList *it=windows;it;it=it->next) if(!g_strcmp0(gtk_widget_get_name(it->data),"event-drag-scope")) choice=it->data;
  g_list_free(windows);if(!choice) return G_SOURCE_CONTINUE;
  g_assert_nonnull(gtk_dialog_get_widget_for_response(GTK_DIALOG(choice),0));g_assert_nonnull(gtk_dialog_get_widget_for_response(GTK_DIALOG(choice),1));g_assert_nonnull(gtk_dialog_get_widget_for_response(GTK_DIALOG(choice),2));
  gtk_dialog_response(GTK_DIALOG(choice),GPOINTER_TO_INT(data));return G_SOURCE_REMOVE;
}
static void dragged_recurrence(Fixture *f,gconstpointer data) {
  gint scope=GPOINTER_TO_INT(data);g_autoptr(GError) error=NULL;
  g_autoptr(ICalComponent) comp=NULL;g_assert_true(e_cal_client_get_object_sync(f->client,f->uid,NULL,&comp,NULL,&error));g_assert_no_error(error);
  g_autoptr(ICalProperty) rule=i_cal_property_new_from_string("RRULE:FREQ=DAILY;COUNT=4");i_cal_component_add_property(comp,rule);
  g_assert_true(cwc_calendar_save(f->client,comp,FALSE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  f->loads=0;cwc_window_set_date(CWC_WINDOW(f->window),"2026-03-02");wait_load(f);
  g_timeout_add(30,choose_drag_scope,GINT_TO_POINTER(scope));GtkWidget *dialog=drag_timeline(f,15,0,10*60+45);
  response_ready(dialog,GTK_RESPONSE_ACCEPT);
  g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(named(dialog,"event-scope"))),==,scope);
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,scope==1 ? "2026-03-01 10:30:00":"2026-03-02 10:30:00");
  pump(250);
  GtkWidget *apply=named(dialog,"event-scope"),*configure=named(dialog,"event-repeat-configure");
  gint ax,ay,bx,by;
  g_assert_true(gtk_widget_get_mapped(apply));
  g_assert_true(gtk_widget_translate_coordinates(apply,dialog,0,0,&ax,&ay));
  g_assert_true(gtk_widget_translate_coordinates(configure,dialog,0,0,&bx,&by));
  g_assert_cmpint(ay+gtk_widget_get_allocated_height(apply),<=,by);
  g_assert_cmpint(gtk_widget_is_sensitive(configure),==,scope!=0);
  screenshot(dialog,"drag-recurrence.png");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(80);
}
static GtkWidget *month_blank_for(GtkWidget *widget,guint day) {
  GDateTime *date=g_object_get_data(G_OBJECT(widget),"month-blank-date");
  if(date && g_date_time_get_month(date)==3 && g_date_time_get_day_of_month(date)==(gint)day) return widget;
  if(GTK_IS_CONTAINER(widget)) {GList *children=gtk_container_get_children(GTK_CONTAINER(widget));GtkWidget *result=NULL;for(GList *it=children;it && !result;it=it->next) result=month_blank_for(it->data,day);g_list_free(children);return result;}return NULL;
}
static void header_and_month_create(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error=NULL;
  g_autoptr(GDateTime) start=g_date_time_new_local(2026,3,2,8,0,0),end=g_date_time_add_hours(start,1);
  for(guint i=0;i<3;i++) {
    g_autoptr(ICalComponent) event=cwc_event_build("Month occupied neighbor",start,end,FALSE,&error);g_assert_no_error(error);
    g_assert_true(cwc_calendar_save(f->client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  }
  f->loads=0;cwc_window_reload(CWC_WINDOW(f->window));wait_load(f);
  for(guint view=0;view<4;view++) {
    if(view) switch_view(f,view,view==1 ? 3:view==2 ? 7:0);
    click_current(f,NULL,"2026-03-01");GtkWidget *dialog=editor(f);
    g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(named(dialog,"event-all-day"))));
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-03-01 00:00:00");
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-03-02 00:00:00");
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(100);
  }
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(named(f->window,"calendar-view-2"))),==,g_dgettext("clock-with-caldav","Week"));
  GtkWidget *blank=month_blank_for(f->window,5);g_assert_nonnull(blank);click_pointer(blank,50,85);
  GtkWidget *dialog=editor(f);g_assert_false(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(named(dialog,"event-all-day"))));
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-start"))),==,"2026-03-05 09:00:00");
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-end"))),==,"2026-03-05 10:00:00");
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);pump(100);
}
static void observed_slide(GObject *object,GParamSpec *spec G_GNUC_UNUSED,guint *count) {
  if(gtk_stack_get_transition_running(GTK_STACK(object))) {(*count)++;g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(object)));}
}
static void animated_navigation(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  g_object_set(gtk_settings_get_default(),"gtk-enable-animations",TRUE,NULL);
  GtkWidget *stack=named(f->window,"calendar-pages"),*next=named(f->window,"calendar-next"),*prev=named(f->window,"calendar-previous");
  guint transitions=0;g_signal_connect(stack,"notify::transition-running",G_CALLBACK(observed_slide),&transitions);
  for(guint view=0;view<4;view++) {
    if(view) switch_view(f,view,view==1 ? 3:view==2 ? 7:0);
    for(guint direction=0;direction<2;direction++) {
      GtkWidget *button=direction ? prev:next;f->loads=0;
      GtkWidget *old=gtk_stack_get_visible_child(GTK_STACK(stack));g_object_ref(old);
      gtk_button_clicked(GTK_BUTTON(button));g_assert_false(gtk_widget_is_sensitive(stack));
      g_assert_true(old==gtk_stack_get_visible_child(GTK_STACK(stack)));
      for(guint i=0;i<8;i++) gtk_button_clicked(GTK_BUTTON(button));
      gint64 until=g_get_monotonic_time()+5*G_USEC_PER_SEC;
      while(!gtk_stack_get_transition_running(GTK_STACK(stack)) && !f->loads && g_get_monotonic_time()<until) pump(2);
      g_assert_true(gtk_stack_get_transition_running(GTK_STACK(stack)));
      g_assert_false(gtk_widget_is_sensitive(named(f->window,"calendar-toolbar")));
      g_assert_cmpint(gtk_stack_get_transition_type(GTK_STACK(stack)),==,direction ? GTK_STACK_TRANSITION_TYPE_SLIDE_RIGHT:GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT);
      pump(80);if(!view && !direction) screenshot(f->window,"navigation-slide-midpoint.png");
      gtk_button_clicked(GTK_BUTTON(button));wait_load(f);
      g_assert_true(gtk_widget_is_sensitive(stack));g_assert_false(gtk_stack_get_transition_running(GTK_STACK(stack)));
      GList *children=gtk_container_get_children(GTK_CONTAINER(stack));g_assert_cmpuint(g_list_length(children),==,1);g_list_free(children);
      g_assert_true(old!=gtk_stack_get_visible_child(GTK_STACK(stack)));g_object_unref(old);
      GtkWidget *header=date_action(f->window,direction ? "2026-03-01":view==0 ? "2026-03-02":view==1 ? "2026-03-04":view==2 ? "2026-03-08":"2026-04-01");g_assert_nonnull(header);
    }
  }
  g_assert_cmpuint(transitions,==,8);g_signal_handlers_disconnect_by_data(stack,&transitions);
}
static void expect_event_preview(void) {
  gboolean found=FALSE;gint64 until=g_get_monotonic_time()+3*G_USEC_PER_SEC;
  while(!found && g_get_monotonic_time()<until) {
    pump(20);GList *windows=gtk_window_list_toplevels();
    for(GList *it=windows;it && !found;it=it->next) {
      GtkWidget *title=named(it->data,"event-tooltip-title");
      if(title && gtk_widget_get_mapped(it->data) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(title)),"Drag test")) found=TRUE;
    }
    g_list_free(windows);
  }
  if(!found) {
    GList *windows=gtk_window_list_toplevels();for(GList *it=windows;it;it=it->next) g_test_message("Tooltip toplevel %s visible=%d mapped=%d card=%p",gtk_widget_get_name(it->data),gtk_widget_get_visible(it->data),gtk_widget_get_mapped(it->data),(void *)named(it->data,"event-tooltip"));g_list_free(windows);
  }
  g_assert_true(found);
}
static void event_tooltips(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error=NULL;
  for(guint i=0;i<3;i++) {
    g_autoptr(GDateTime) start=g_date_time_new_local(2026,3,1,12+i,0,0),end=g_date_time_add_hours(start,1);
    g_autoptr(ICalComponent) comp=cwc_event_build("Overflow neighbor",start,end,FALSE,&error);g_assert_no_error(error);
    g_assert_true(cwc_calendar_save(f->client,comp,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  }
  f->loads=0;cwc_window_reload(CWC_WINDOW(f->window));wait_load(f);
  for(guint view=0;view<4;view++) {
    if(view) switch_view(f,view,view==1 ? 3:view==2 ? 7:0);
    g_test_message("Tooltip view %u",view);
    GtkWidget *item=stable_event(f,f->days);g_object_ref(item);reveal_point(item,20,15);gint x=0,y=0;point(item,20,15,&x,&y);motion(x,y);expect_event_preview();
    point(named(f->window,"calendar-today"),10,10,&x,&y);motion(x,y);g_object_unref(item);
  }
  GtkWidget *more=month_overflow(f->window,1);g_assert_nonnull(more);click_pointer(more,20,10);pump(150);
  GtkWidget *popover=GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(more))),*overflow=event_button(popover,f->uid,e_source_get_uid(f->source));g_assert_nonnull(overflow);
  reveal_point(overflow,20,15);gint ox=0,oy=0;point(overflow,20,15,&ox,&oy);motion(ox,oy);expect_event_preview();gtk_popover_popdown(GTK_POPOVER(popover));pump(200);
  GtkWidget *window=gtk_window_new(GTK_WINDOW_TOPLEVEL),*agenda=cwc_agenda_new(NULL);gtk_container_add(GTK_CONTAINER(window),agenda);gtk_window_set_default_size(GTK_WINDOW(window),400,600);
  cwc_agenda_select_date(CWC_AGENDA(agenda),2026,2,1);gtk_widget_show_all(window);
  GtkWidget *item=NULL;gint64 until=g_get_monotonic_time()+5*G_USEC_PER_SEC;
  while(!item && g_get_monotonic_time()<until) {pump(20);item=event_button(agenda,f->uid,e_source_get_uid(f->source));}
  g_assert_nonnull(item);g_object_ref(item);reveal_point(item,20,15);gint x=0,y=0;point(item,20,15,&x,&y);motion(x,y);expect_event_preview();gtk_widget_destroy(window);g_object_unref(item);pump(100);
}
static GtkWidget *current_day_header(GtkWidget *root) {
  if(gtk_style_context_has_class(gtk_widget_get_style_context(root),"calendar-current-day")) return root;
  if(GTK_IS_CONTAINER(root)) {
    GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;
    for(GList *it=children;it && !found;it=it->next) found=current_day_header(it->data);
    g_list_free(children);return found;
  }
  return NULL;
}
static void set_wall_clock(gint day) {
  g_clear_pointer(&wall_clock,g_date_time_unref);g_autoptr(GDateTime) start=g_date_time_new_local(2026,3,1,12,0,0);wall_clock=g_date_time_add_days(start,day-1);
}
static void midnight_stable_range(Fixture *f,gconstpointer unused G_GNUC_UNUSED) {
  for(guint view=0;view<4;view++) {
    set_wall_clock(1);cwc_window_set_date(CWC_WINDOW(f->window),"2026-03-01");
    cwc_window_set_view(CWC_WINDOW(f->window),view);f->loads=0;cwc_window_reload(CWC_WINDOW(f->window));wait_load(f);pump(1200);
    GtkWidget *header=current_day_header(f->window);g_assert_nonnull(header);
    GtkWidget *page=gtk_stack_get_visible_child(GTK_STACK(named(f->window,"calendar-pages")));
    g_object_ref(page);g_object_ref(header);
    g_autofree gchar *title=g_strdup(gtk_button_get_label(GTK_BUTTON(named(f->window,"date-picker-button"))));
    GtkWidget *scroll=named(f->window,view==3 ? "calendar-month-scroll":"calendar-timeline-scroll");
    GtkAdjustment *vertical=gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
    gtk_adjustment_set_value(vertical,200);double position=gtk_adjustment_get_value(vertical);guint before=f->loads;
    set_wall_clock(2);pump(1400);
    g_assert_cmpuint(f->loads,==,before);g_assert_true(page==gtk_stack_get_visible_child(GTK_STACK(named(f->window,"calendar-pages"))));
    g_assert_false(gtk_style_context_has_class(gtk_widget_get_style_context(header),"calendar-current-day"));
    GtkWidget *current=current_day_header(f->window);
    if(view) {g_assert_nonnull(current);GDateTime *date=g_object_get_data(G_OBJECT(current),"date");g_assert_cmpint(g_date_time_get_day_of_month(date),==,2);} else g_assert_null(current);
    g_assert_cmpfloat(gtk_adjustment_get_value(vertical),==,position);
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(named(f->window,"date-picker-button"))),==,title);
    set_wall_clock(70);pump(1400);g_assert_null(current_day_header(f->window));
    f->loads=0;cwc_window_reload(CWC_WINDOW(f->window));wait_load(f);
    GtkWidget *anchor=named(f->window,"calendar-selected-date");g_assert_nonnull(anchor);
    GDateTime *date=g_object_get_data(G_OBJECT(anchor),"date");g_assert_cmpint(g_date_time_get_day_of_month(date),==,1);
    g_object_unref(header);g_object_unref(page);
  }
  g_clear_pointer(&wall_clock,g_date_time_unref);
}
static void panel_action(Fixture *f,gconstpointer data G_GNUC_UNUSED) {
  GtkWidget *menu=GTK_WIDGET(gtk_menu_button_get_popup(GTK_MENU_BUTTON(named(f->window,"calendar-menu"))));
  GtkWidget *item=named(menu,"calendar-add-panel");
  g_assert_nonnull(item);
  /* Only an explicitly provisioned private panel may receive this request. */
  if(g_strcmp0(g_getenv("CWC_TEST_ISOLATED"),"1") || g_strcmp0(g_getenv("CWC_TEST_PANEL_ACTION"),"1")) {
    if(g_getenv("CWC_TEST_ISOLATED")) g_assert_false(gtk_widget_get_visible(item));
    return;
  }
  g_assert_true(gtk_widget_get_visible(item));
  gtk_menu_item_activate(GTK_MENU_ITEM(item));
  /* The private panel starts with only the stock clock. Check what Xfce saved. */
  for(guint i=0;i<30;i++) {
    pump(100);
    g_autofree gchar *plugins=NULL;
    gint status=0;
    g_assert_true(g_spawn_command_line_sync("xfconf-query -c xfce4-panel -lv",&plugins,NULL,&status,NULL));
    g_assert_cmpint(status,==,0);
    if(g_regex_match_simple("^/plugins/plugin-[0-9]+[ \t]+clock-with-caldav$",plugins,G_REGEX_MULTILINE,0)) {
      g_assert_true(g_regex_match_simple("^/plugins/plugin-[0-9]+[ \t]+clock$",plugins,G_REGEX_MULTILINE,0));
      return;
    }
  }
  g_error("Xfce did not register Clock with CalDAV");
}
int main(int argc, char **argv) {
  gtk_test_init(&argc, &argv, NULL);
  cwc_test_prepare_ui_environment();
  if(g_getenv("CWC_TEST_LOCALEDIR")) {g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain(GETTEXT_PACKAGE,g_getenv("CWC_TEST_LOCALEDIR"));bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");}
  if (!GDK_IS_X11_DISPLAY(gdk_display_get_default())) return 77;
  xtest = g_module_open("libXtst.so.6", G_MODULE_BIND_LAZY); if (!xtest) return 77;
  g_assert_true(g_module_symbol(xtest, "XTestFakeMotionEvent", (gpointer *)&fake_motion)); g_assert_true(g_module_symbol(xtest, "XTestFakeButtonEvent", (gpointer *)&fake_button));
  g_assert_true(g_module_symbol(xtest, "XTestFakeKeyEvent", (gpointer *)&fake_key));
  application = gtk_application_new("org.xfce.ClockWithCalDAV.InteractionTest", G_APPLICATION_NON_UNIQUE);
  g_autoptr(GError) error = NULL; g_assert_true(g_application_register(G_APPLICATION(application), NULL, &error)); g_assert_no_error(error);
  g_test_add("/interaction/panel-action",Fixture,NULL,setup,panel_action,teardown);
  g_test_add("/interaction/midnight-stable-range",Fixture,NULL,setup,midnight_stable_range,teardown);
  g_test_add("/interaction/event-tooltips",Fixture,NULL,setup,event_tooltips,teardown);
  g_test_add("/interaction/animated-navigation",Fixture,NULL,setup,animated_navigation,teardown);
  g_test_add("/interaction/header-and-month-create",Fixture,NULL,setup,header_and_month_create,teardown);
  g_test_add("/interaction/duplicate-event",Fixture,NULL,setup,duplicate_event,teardown);
  g_test_add("/interaction/direct-operations",Fixture,NULL,setup,direct_operations,teardown);
  g_test_add("/interaction/cross-period-left",Fixture,GUINT_TO_POINTER(8),setup,cross_period,teardown);
  g_test_add("/interaction/cross-period-day",Fixture,GUINT_TO_POINTER(0),setup,cross_period,teardown);
  g_test_add("/interaction/cross-period-three-days",Fixture,GUINT_TO_POINTER(1),setup,cross_period,teardown);
  g_test_add("/interaction/cross-period-week",Fixture,GUINT_TO_POINTER(2),setup,cross_period,teardown);
  g_test_add("/interaction/drag-scope-this",Fixture,GINT_TO_POINTER(0),setup,dragged_recurrence,teardown);
  g_test_add("/interaction/drag-scope-series",Fixture,GINT_TO_POINTER(1),setup,dragged_recurrence,teardown);
  g_test_add("/interaction/drag-scope-future",Fixture,GINT_TO_POINTER(2),setup,dragged_recurrence,teardown);
  g_test_add("/interaction/timeline-clock-changes",Fixture,NULL,setup,timeline_clock_changes,teardown);
  g_test_add("/interaction/drag-move-resize-month", Fixture, NULL, setup, drag_workflow, teardown);
  g_test_add("/interaction/four-view-crud",Fixture,NULL,setup,four_view_crud,teardown);
  g_test_add("/interaction/locale-week-alignment",Fixture,NULL,setup,locale_week,teardown);
  g_test_add("/interaction/month-week-counts",Fixture,NULL,setup,month_week_counts,teardown);
  g_test_add("/interaction/month-height-stable",Fixture,NULL,setup,month_height_stable,teardown);
  g_test_add("/interaction/month-spans-and-overflow",Fixture,NULL,setup,month_spans,teardown);
  g_test_add("/interaction/date-picker-and-time-slot", Fixture, NULL, setup, date_and_slot, teardown);
  g_test_add("/interaction/autoscroll-day", Fixture, GUINT_TO_POINTER(0), setup, autoscroll, teardown);
  g_test_add("/interaction/autoscroll-three-days", Fixture, GUINT_TO_POINTER(1), setup, autoscroll, teardown);
  g_test_add("/interaction/autoscroll-week", Fixture, GUINT_TO_POINTER(2), setup, autoscroll, teardown);
  g_test_add("/interaction/autoscroll-cancel-drop-destroy", Fixture, NULL, setup, scroll_lifetime, teardown);
  g_test_add("/interaction/external-change-during-drag", Fixture, NULL, setup, live_during_drag, teardown);
  g_test_add("/interaction/physical-press-before-gtk-dispatch", Fixture, NULL, setup, physical_press, teardown);
  g_test_add("/interaction/press-during-snapshot-publication", Fixture, NULL, setup, publication_press, teardown);
  g_test_add("/interaction/keyboard-main",Fixture,NULL,setup,keyboard,teardown);
  g_test_add("/interaction/civil-date-navigation",Fixture,NULL,setup,civil_navigation,teardown);
  g_test_add("/interaction/keyboard-four-view-crud",Fixture,NULL,setup,keyboard_crud,teardown);
  g_test_add("/interaction/calendar-selection-keyboard",Fixture,NULL,setup,selection_keyboard,teardown);
  g_test_add("/interaction/timeline-short-events",Fixture,NULL,setup,timeline_short,teardown);
  g_test_add("/interaction/all-day-overflow",Fixture,NULL,setup,all_day_overflow,teardown);
  g_test_add("/interaction/timeline-dense-events",Fixture,NULL,setup,timeline_dense,teardown);
  guint signal = g_signal_lookup("drag-begin",GTK_TYPE_WIDGET); g_assert_cmpuint(signal,>,0);
  gulong hook = g_signal_add_emission_hook(signal,0,native_drag,NULL,NULL); g_assert_cmpuint(hook,>,0);
  guint drop_signal=g_signal_lookup("drag-drop",GTK_TYPE_WIDGET);gulong drop_hook=g_signal_add_emission_hook(drop_signal,0,native_drop,NULL,NULL);g_assert_cmpuint(drop_hook,>,0);
  gint result = g_test_run();g_signal_remove_emission_hook(drop_signal,drop_hook); g_signal_remove_emission_hook(signal,hook); g_object_unref(application); g_module_close(xtest); return result;
}
