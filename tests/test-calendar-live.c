/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/date-calendar.h"
#include "screenshot.h"
#include <locale.h>
#include <libintl.h>
#include "app/window.h"
#include "app/agenda.h"
#include "service/reminders.h"
#include "calendar/alarm.h"
#include "calendar/watch.h"
#include <glib/gstdio.h>
#include <signal.h>
#include <string.h>
static gchar *writer;
static gchar *notification_script;
static GtkApplication *application;
static void pump(guint ms) { gint64 end=g_get_monotonic_time()+ms*1000; do { while(g_main_context_iteration(NULL,FALSE)); g_usleep(1000); } while(g_get_monotonic_time()<end); }
static GtkWidget *event_button(GtkWidget *root,const gchar *source,const gchar *uid) {
  CwcEvent *event=g_object_get_data(G_OBJECT(root),"event"); if(event && !g_strcmp0(event->calendar_uid,source) && !g_strcmp0(i_cal_component_get_uid(event->component),uid)) return root;
  if(!GTK_IS_CONTAINER(root)) return NULL;
  GList *children=gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found=NULL;
  for(GList *it=children;it && !found;it=it->next) found=event_button(it->data,source,uid);
  g_list_free(children); return found;
}
static gboolean text(GtkWidget *root,const gchar *value) {
  if(GTK_IS_LABEL(root) && strstr(gtk_label_get_text(GTK_LABEL(root)),value)) return TRUE;
  if(!GTK_IS_CONTAINER(root)) return FALSE;
  GList *children=gtk_container_get_children(GTK_CONTAINER(root)); gboolean found=FALSE;
  for(GList *it=children;it && !found;it=it->next) found=text(it->data,value);
  g_list_free(children); return found;
}
static GtkWidget *named(GtkWidget *root,const gchar *value) {
  if(!g_strcmp0(gtk_widget_get_name(root),value)) return root;
  if(!GTK_IS_CONTAINER(root)) return NULL;
  GList *children=gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found=NULL;
  for(GList *it=children;it && !found;it=it->next) found=named(it->data,value);
  g_list_free(children); return found;
}
static GtkWidget *editor(void) {
  GList *windows=gtk_window_list_toplevels(); GtkWidget *result=NULL;
  for(GList *it=windows;it;it=it->next) if(named(it->data,"event-title")) result=it->data;
  g_list_free(windows); g_assert_nonnull(result); return result;
}
static void wait_event(GtkWidget *window,const gchar *source,const gchar *uid,const gchar *title) {
  gint64 end=g_get_monotonic_time()+30*G_USEC_PER_SEC; GtkWidget *button=NULL;
  while(g_get_monotonic_time()<end) { button=event_button(window,source,uid); if(title ? button && text(button,title):!button) return; pump(10); }
  g_assert_true(title ? button && text(button,title):!button);
}
static void write_event(ESource *source,const gchar *verb,const gchar *uid,const gchar *title) {
  g_autoptr(GError) error=NULL; const gchar *argv[]={writer,e_source_get_uid(source),verb,uid,title,NULL}; g_autoptr(GSubprocess) process=g_subprocess_newv(argv,G_SUBPROCESS_FLAGS_STDOUT_SILENCE|G_SUBPROCESS_FLAGS_STDERR_PIPE,&error); g_assert_no_error(error); g_autofree gchar *stderr_text=NULL;
  g_assert_true(g_subprocess_communicate_utf8(process,NULL,NULL,NULL,&stderr_text,&error)); g_assert_no_error(error); if(!g_subprocess_get_successful(process)) g_test_message("Writer failed: %s",stderr_text); g_assert_true(g_subprocess_get_successful(process));
}
static gboolean remote_contains(const gchar *url,const gchar *value) {
  if(!url) return TRUE;
  g_autoptr(SoupSession) session=soup_session_new();g_autoptr(SoupMessage) message=soup_message_new("REPORT",url);
  const gchar *query="<C:calendar-query xmlns:C=\"urn:ietf:params:xml:ns:caldav\" xmlns:D=\"DAV:\"><D:prop><C:calendar-data/></D:prop><C:filter><C:comp-filter name=\"VCALENDAR\"><C:comp-filter name=\"VEVENT\"/></C:comp-filter></C:filter></C:calendar-query>";
  g_autofree gchar *pair=g_strdup_printf("%s:%s",g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD")),*encoded=g_base64_encode((const guchar *)pair,strlen(pair)),*authorization=g_strconcat("Basic ",encoded,NULL),*body=NULL;
#if EDS_CHECK_VERSION(3,46,0)
  SoupMessageHeaders *headers=soup_message_get_request_headers(message);soup_message_headers_append(headers,"Authorization",authorization);soup_message_headers_append(headers,"Depth","1");
  g_autoptr(GBytes) request=g_bytes_new_static(query,strlen(query));soup_message_set_request_body_from_bytes(message,"application/xml",request);
  g_autoptr(GError) error=NULL;g_autoptr(GBytes) response=soup_session_send_and_read(session,message,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(soup_message_get_status(message),==,207);
  gsize size=0;const gchar *data=g_bytes_get_data(response,&size);body=g_strndup(data,size);
#else
  soup_message_headers_append(message->request_headers,"Authorization",authorization);soup_message_headers_append(message->request_headers,"Depth","1");soup_message_set_request(message,"application/xml",SOUP_MEMORY_COPY,query,strlen(query));
  g_assert_cmpuint(soup_session_send_message(session,message),==,207);body=g_strndup(message->response_body->data,message->response_body->length);
#endif
  return strstr(body,value)!=NULL;
}
static gboolean notification_owner(GDBusConnection *connection) {
  g_autoptr(GError) error=NULL;g_autoptr(GVariant) reply=g_dbus_connection_call_sync(connection,"org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus","NameHasOwner",g_variant_new("(s)","org.freedesktop.Notifications"),G_VARIANT_TYPE("(b)"),G_DBUS_CALL_FLAGS_NONE,3000,NULL,&error);
  if(!reply) return FALSE;
  gboolean owner=FALSE;g_variant_get(reply,"(b)",&owner);return owner;
}
static gboolean notification_active(GDBusConnection *connection,const gchar *title) {
  g_autoptr(GError) error=NULL;g_autoptr(GVariant) reply=g_dbus_connection_call_sync(connection,"org.freedesktop.Notifications","/org/freedesktop/Notifications","org.xfce.ClockWithCalDAV.TestNotifications","GetActive",NULL,G_VARIANT_TYPE("(a{u(ss)})"),G_DBUS_CALL_FLAGS_NONE,3000,NULL,&error);
  if(!reply) return FALSE;
  GVariant *items=NULL;g_variant_get(reply,"(@a{u(ss)})",&items);g_autoptr(GVariant) owned=items;GVariantIter iter;guint id;const gchar *summary,*body;g_variant_iter_init(&iter,items);
  while(g_variant_iter_next(&iter,"{u(&s&s)}",&id,&summary,&body)) if(!g_strcmp0(summary,title)) return TRUE;
  return FALSE;
}
static void wait_notification(GDBusConnection *connection,const gchar *title,gboolean expected) {
  gint64 end=g_get_monotonic_time()+30*G_USEC_PER_SEC;
  while(notification_active(connection,title)!=expected && g_get_monotonic_time()<end) pump(20);
  g_assert_cmpint(notification_active(connection,title),==,expected);
}
static GSubprocess *start_notification_server(GDBusConnection *connection,const gchar *log) {
  g_autoptr(GError) error=NULL;const gchar *argv[]={"/usr/bin/python3",notification_script,log,"--manual",NULL};GSubprocess *process=g_subprocess_newv(argv,G_SUBPROCESS_FLAGS_STDOUT_SILENCE|G_SUBPROCESS_FLAGS_STDERR_PIPE,&error);g_assert_no_error(error);g_assert_nonnull(process);
  gint64 end=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(!notification_owner(connection) && g_get_monotonic_time()<end) pump(20);g_assert_true(notification_owner(connection));return process;
}
static void loaded(GtkWidget *widget G_GNUC_UNUSED,guint *count) { (*count)++; }
static void load_count(guint *count,guint before) { gint64 end=g_get_monotonic_time()+10*G_USEC_PER_SEC; while(*count<=before && g_get_monotonic_time()<end) pump(10); g_assert_cmpuint(*count,>,before); }
static void finalized(gpointer data,GObject *object G_GNUC_UNUSED) { *(gboolean *)data=TRUE; }
static void screenshot(GtkWidget *window,const gchar *name) {
  const gchar *directory=g_getenv("CWC_TEST_ARTIFACTS"); if(!directory) return; pump(150); gint w,h; gtk_window_get_size(GTK_WINDOW(window),&w,&h); g_autoptr(GdkPixbuf) pixels=cwc_test_pixbuf_from_window(gtk_widget_get_window(window),0,0,w,h); g_autofree gchar *path=g_build_filename(directory,name,NULL); g_assert_true(gdk_pixbuf_save(pixels,path,"png",NULL,NULL));
}
static void live(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error); const gchar *url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) created=url ? cwc_calendar_create_dav(registry,"Live calendar",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error):cwc_calendar_create_local(registry,"Live calendar",NULL,&error); g_assert_no_error(error); g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(created)); g_assert_nonnull(source);
  GtkWidget *window=cwc_window_new(application); g_object_ref_sink(window); guint loads=0; g_signal_connect(window,"calendar-loaded",G_CALLBACK(loaded),&loads); cwc_window_set_date(CWC_WINDOW(window),"2026-03-01"); gtk_widget_show_all(window); load_count(&loads,0);
  CwcCalendarWatch *watch=cwc_calendar_watch_new(); gint64 end=g_get_monotonic_time()+10*G_USEC_PER_SEC; while(!cwc_calendar_watch_ready(watch,e_source_get_uid(source)) && g_get_monotonic_time()<end) pump(10); g_assert_true(cwc_calendar_watch_ready(watch,e_source_get_uid(source))); pump(350);
  for(guint view=0;view<4;view++) {
    guint before=loads; cwc_window_set_view(CWC_WINDOW(window),view); load_count(&loads,before);
    g_autofree gchar *uid=g_uuid_string_random(),*title=g_strdup_printf("External view %u",view),*modified=g_strdup_printf("Updated view %u",view); write_event(source,"create",uid,title); wait_event(window,e_source_get_uid(source),uid,title);
    GtkWidget *dialog=NULL;
    if(!view) { gtk_button_clicked(GTK_BUTTON(event_button(window,e_source_get_uid(source),uid))); dialog=editor(); gtk_entry_set_text(GTK_ENTRY(named(dialog,"event-title")),"Unsubmitted draft"); }
    write_event(source,"modify",uid,modified); wait_event(window,e_source_get_uid(source),uid,modified);
    if(dialog) { g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(dialog,"event-title"))),==,"Unsubmitted draft"); gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL); }
    if(view==2) screenshot(window,"calendar-live-week.png");
    write_event(source,"delete",uid,NULL); wait_event(window,e_source_get_uid(source),uid,NULL);
  }
  GtkWidget *popup=gtk_window_new(GTK_WINDOW_TOPLEVEL),*agenda=cwc_agenda_new(NULL); g_object_ref_sink(popup); gtk_container_add(GTK_CONTAINER(popup),agenda); CwcDateCalendar *calendar=CWC_DATE_CALENDAR(cwc_agenda_calendar(CWC_AGENDA(agenda))); cwc_date_calendar_select_month(calendar,2,2026); cwc_date_calendar_select_day(calendar,1); guint agenda_loads=0; g_signal_connect(agenda,"calendar-loaded",G_CALLBACK(loaded),&agenda_loads); gtk_widget_show_all(popup); load_count(&agenda_loads,0);
  gboolean gone=FALSE; g_object_weak_ref(G_OBJECT(watch),finalized,&gone); gtk_widget_destroy(window); g_object_unref(window); g_object_unref(watch); g_assert_false(gone);
  g_autofree gchar *uid=g_uuid_string_random(); write_event(source,"create",uid,"Popup live event"); end=g_get_monotonic_time()+10*G_USEC_PER_SEC; while((!cwc_date_calendar_get_day_is_marked(calendar,1) || !text(agenda,"Popup live event")) && g_get_monotonic_time()<end) pump(10); g_assert_true(cwc_date_calendar_get_day_is_marked(calendar,1)); g_assert_true(text(agenda,"Popup live event")); screenshot(popup,"calendar-live-agenda.png");
  write_event(source,"modify",uid,"Popup changed externally"); end=g_get_monotonic_time()+10*G_USEC_PER_SEC; while(!text(agenda,"Popup changed externally") && g_get_monotonic_time()<end) pump(10); g_assert_true(text(agenda,"Popup changed externally"));
  write_event(source,"delete",uid,NULL); end=g_get_monotonic_time()+10*G_USEC_PER_SEC; while(cwc_date_calendar_get_day_is_marked(calendar,1) && g_get_monotonic_time()<end) pump(10); g_assert_false(cwc_date_calendar_get_day_is_marked(calendar,1)); g_assert_false(text(agenda,"Popup changed externally")); gtk_widget_destroy(popup); g_object_unref(popup); g_assert_true(gone); pump(200);
  g_assert_true(e_source_remove_sync(source,NULL,&error)); g_assert_no_error(error);
}
static void end_to_end(void) {
  g_autoptr(GError) error=NULL;const gchar *url=g_getenv("CWC_TEST_DAV_URL"),*user=g_getenv("CWC_TEST_DAV_USER"),*password=g_getenv("CWC_TEST_DAV_PASSWORD");
  if(url) {
    g_autoptr(GPtrArray) discovered=cwc_account_discover(url,user,password,NULL,&error);g_assert_no_error(error);g_assert_nonnull(discovered);g_assert_cmpuint(discovered->len,>,0);
    gboolean matched=FALSE;for(guint i=0;i<discovered->len;i++) {EWebDAVDiscoveredSource *item=discovered->pdata[i];if(!g_strcmp0(item->href,url) && item->supports&E_WEBDAV_DISCOVER_SUPPORTS_EVENTS) matched=TRUE;}g_assert_true(matched);
  }
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) created=url ? cwc_calendar_create_dav(registry,"End-to-end calendar",url,user,password,NULL,&error):cwc_calendar_create_local(registry,"End-to-end calendar",NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(created));g_assert_nonnull(source);e_source_registry_set_default_calendar(registry,source);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);
  g_autoptr(GDBusConnection) connection=g_bus_get_sync(G_BUS_TYPE_SESSION,NULL,&error);g_assert_no_error(error);
  g_autofree gchar *log=g_build_filename(g_get_user_runtime_dir(),"e2e-notifications.jsonl",NULL);g_unlink(log);g_autoptr(GSubprocess) server=start_notification_server(connection,log);
  g_autoptr(CwcReminders) reminders=cwc_reminders_new(registry);
  g_autoptr(GDateTime) now=g_date_time_new_now_local(),day=g_date_time_add_days(now,1),start=g_date_time_new_local(g_date_time_get_year(day),g_date_time_get_month(day),g_date_time_get_day_of_month(day),9,0,0),end=g_date_time_add_hours(start,1);
  g_autoptr(ICalComponent) event=cwc_event_build("End-to-end original",start,end,FALSE,&error);g_assert_no_error(error);g_autofree gchar *uid=g_strdup(i_cal_component_get_uid(event));
  g_autoptr(GDateTime) utc_now=g_date_time_new_now_utc(),trigger=g_date_time_add_seconds(utc_now,3);g_autofree gchar *absolute=g_date_time_format(trigger,"%Y-%m-%d %H:%M:%S");CwcAlarm alarm={.anchor=CWC_ALARM_ABSOLUTE,.absolute=absolute,.description="End-to-end reminder"};g_autoptr(ICalComponent) valarm=cwc_alarm_write(NULL,&alarm,&error);g_assert_no_error(error);i_cal_component_add_component(event,valarm);
  g_assert_true(cwc_calendar_save(client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);g_assert_true(remote_contains(url,uid));

  GtkWidget *window=cwc_window_new(application);g_object_ref_sink(window);guint loads=0;g_signal_connect(window,"calendar-loaded",G_CALLBACK(loaded),&loads);g_autofree gchar *date=g_date_time_format(start,"%Y-%m-%d");cwc_window_set_date(CWC_WINDOW(window),date);gtk_widget_show_all(window);load_count(&loads,0);
  for(guint view=0;view<4;view++) {guint before=loads;cwc_window_set_view(CWC_WINDOW(window),view);cwc_window_reload(CWC_WINDOW(window));load_count(&loads,before);wait_event(window,e_source_get_uid(source),uid,"End-to-end original");}
  GtkWidget *popup=gtk_window_new(GTK_WINDOW_TOPLEVEL),*agenda=cwc_agenda_new(NULL);g_object_ref_sink(popup);gtk_container_add(GTK_CONTAINER(popup),agenda);CwcDateCalendar *calendar=CWC_DATE_CALENDAR(cwc_agenda_calendar(CWC_AGENDA(agenda)));cwc_agenda_select_date(CWC_AGENDA(agenda),g_date_time_get_year(start),g_date_time_get_month(start)-1,g_date_time_get_day_of_month(start));guint agenda_loads=0;g_signal_connect(agenda,"calendar-loaded",G_CALLBACK(loaded),&agenda_loads);gtk_widget_show_all(popup);load_count(&agenda_loads,0);g_assert_true(cwc_date_calendar_get_day_is_marked(calendar,g_date_time_get_day_of_month(start)));g_assert_true(text(agenda,"End-to-end original"));
  cwc_reminders_recheck(reminders);wait_notification(connection,"End-to-end original",TRUE);

  write_event(source,"modify",uid,"End-to-end updated externally");wait_event(window,e_source_get_uid(source),uid,"End-to-end updated externally");gint64 until=g_get_monotonic_time()+30*G_USEC_PER_SEC;while(!text(agenda,"End-to-end updated externally") && g_get_monotonic_time()<until) pump(20);g_assert_true(text(agenda,"End-to-end updated externally"));g_autoptr(ICalComponent) updated=NULL;g_assert_true(e_cal_client_get_object_sync(client,uid,NULL,&updated,NULL,&error));g_assert_no_error(error);g_assert_cmpstr(i_cal_component_get_summary(updated),==,"End-to-end updated externally");if(url) g_assert_true(remote_contains(url,"SUMMARY:End-to-end updated externally"));wait_notification(connection,"End-to-end updated externally",TRUE);g_assert_false(notification_active(connection,"End-to-end original"));

  write_event(source,"delete",uid,NULL);wait_event(window,e_source_get_uid(source),uid,NULL);until=g_get_monotonic_time()+30*G_USEC_PER_SEC;while((text(agenda,"End-to-end updated externally") || cwc_date_calendar_get_day_is_marked(calendar,g_date_time_get_day_of_month(start))) && g_get_monotonic_time()<until) pump(20);g_assert_false(text(agenda,"End-to-end updated externally"));g_assert_false(cwc_date_calendar_get_day_is_marked(calendar,g_date_time_get_day_of_month(start)));g_autoptr(ICalComponent) deleted=NULL;g_assert_false(e_cal_client_get_object_sync(client,uid,NULL,&deleted,NULL,&error));g_assert_nonnull(error);g_clear_error(&error);if(url) g_assert_false(remote_contains(url,uid));wait_notification(connection,"End-to-end updated externally",FALSE);
  gtk_widget_destroy(window);g_object_unref(window);gtk_widget_destroy(popup);g_object_unref(popup);g_clear_object(&reminders);g_subprocess_send_signal(server,SIGTERM);g_assert_true(g_subprocess_wait(server,NULL,&error));g_assert_no_error(error);g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);
}
static GtkWidget *selection_item(GtkWidget *window,const gchar *uid) {
  GtkWidget *selector=named(window,"calendar-selection");g_assert_nonnull(selector);
  GtkWidget *popover=GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(selector)));
  GtkWidget *list=named(popover,"calendar-selection-list");GList *children=gtk_container_get_children(GTK_CONTAINER(list));GtkWidget *found=NULL;
  for(GList *it=children;it && !found;it=it->next) if(!g_strcmp0(g_object_get_data(G_OBJECT(it->data),"calendar-uid"),uid)) found=it->data;
  g_list_free(children);return found;
}
static void wait_selection(GtkWidget *window,guint *changes,guint before) {
  load_count(changes,before);GtkWidget *selector=named(window,"calendar-selection");GtkWidget *popover=GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(selector)));
  g_assert_true(gtk_widget_get_sensitive(named(popover,"calendar-selection-list")));
}
static void filtering(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  const gchar *url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) created=url ? cwc_calendar_create_dav(registry,"Filter calendar",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error):cwc_calendar_create_local(registry,"Filter calendar",NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(created));g_assert_nonnull(source);
  e_source_registry_set_default_calendar(registry,source);
  g_autofree gchar *uid=g_uuid_string_random();write_event(source,"create",uid,"Visible through filter");
  GtkWidget *window=cwc_window_new(application);g_object_ref_sink(window);guint loads=0,changes=0;g_signal_connect(window,"calendar-loaded",G_CALLBACK(loaded),&loads);
  GtkWidget *selector=named(window,"calendar-selection");g_signal_connect(selector,"selection-changed",G_CALLBACK(loaded),&changes);
  cwc_window_set_date(CWC_WINDOW(window),"2026-03-01");gtk_widget_show_all(window);load_count(&loads,0);wait_event(window,e_source_get_uid(source),uid,"Visible through filter");
  GtkWidget *popup=gtk_window_new(GTK_WINDOW_TOPLEVEL),*agenda=cwc_agenda_new(NULL);g_object_ref_sink(popup);gtk_container_add(GTK_CONTAINER(popup),agenda);
  CwcDateCalendar *calendar=CWC_DATE_CALENDAR(cwc_agenda_calendar(CWC_AGENDA(agenda)));cwc_date_calendar_select_month(calendar,2,2026);cwc_date_calendar_select_day(calendar,1);
  guint agenda_loads=0;g_signal_connect(agenda,"calendar-loaded",G_CALLBACK(loaded),&agenda_loads);gtk_widget_show_all(popup);load_count(&agenda_loads,0);
  g_assert_true(cwc_date_calendar_get_day_is_marked(calendar,1));g_assert_true(text(agenda,"Visible through filter"));
  for(gint selected=0;selected<2;selected++) {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(selector),TRUE);pump(100);
    GtkWidget *item=selection_item(window,e_source_get_uid(source));g_assert_nonnull(item);g_assert_cmpint(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(item)),==,!selected);
    guint before=changes;gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(item),selected);wait_selection(window,&changes,before);
    g_assert_false(gtk_widget_get_visible(named(GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(selector))),"calendar-selection-error")));
    /* Reloads leave the pressed row intact until the popover is closed. */
    g_assert_true(item==selection_item(window,e_source_get_uid(source)));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(selector),FALSE);
    for(guint view=0;view<4;view++) {
      before=loads;cwc_window_set_view(CWC_WINDOW(window),view);cwc_window_reload(CWC_WINDOW(window));load_count(&loads,before);
      wait_event(window,e_source_get_uid(source),uid,selected ? "Visible through filter":NULL);
    }
    gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
    while((cwc_date_calendar_get_day_is_marked(calendar,1)!=selected || text(agenda,"Visible through filter")!=selected) && g_get_monotonic_time()<until) pump(10);
    g_assert_cmpint(cwc_date_calendar_get_day_is_marked(calendar,1),==,selected);g_assert_cmpint(text(agenda,"Visible through filter"),==,selected);
    g_autoptr(ESourceRegistry) check=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) saved=e_source_registry_ref_source(check,e_source_get_uid(source));g_assert_nonnull(saved);
    g_assert_cmpint(e_source_selectable_get_selected(e_source_get_extension(saved,E_SOURCE_EXTENSION_CALENDAR)),==,selected);
    write_event(source,"selected",selected ? "1":"0",NULL);
    g_autoptr(ESource) preferred=e_source_registry_ref_default_calendar(check);g_assert_true(e_source_equal(preferred,source));
  }
  screenshot(window,"calendar-selection-visible.png");gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(selector),TRUE);pump(100);screenshot(window,"calendar-selection-open.png");
  GtkWidget *item=selection_item(window,e_source_get_uid(source));g_assert_nonnull(item);g_object_ref(item);
  g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);pump(250);
  guint before=changes;gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(item),FALSE);wait_selection(window,&changes,before);
  g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(item)));GtkWidget *message=named(GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(selector))),"calendar-selection-error");g_assert_true(gtk_widget_get_visible(message));g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(message)),!=,"");g_object_unref(item);
  gtk_widget_destroy(window);g_object_unref(window);gtk_widget_destroy(popup);g_object_unref(popup);pump(200);
}
static void selection_lifetime(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) created=cwc_calendar_create_local(registry,"Selection lifetime",NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(created));g_assert_nonnull(source);
  GtkWidget *window=cwc_window_new(application);g_object_ref_sink(window);guint loads=0;g_signal_connect(window,"calendar-loaded",G_CALLBACK(loaded),&loads);gtk_widget_show_all(window);load_count(&loads,0);
  GtkWidget *selector=named(window,"calendar-selection");gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(selector),TRUE);pump(100);
  GtkWidget *item=selection_item(window,e_source_get_uid(source));g_assert_nonnull(item);gboolean gone=FALSE;g_object_weak_ref(G_OBJECT(item),finalized,&gone);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(item),FALSE);gtk_widget_destroy(window);g_object_unref(window);
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(!gone && g_get_monotonic_time()<until) pump(10);g_assert_true(gone);
  g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);
}
int main(int argc,char **argv) {
  g_assert_cmpstr(g_getenv("CWC_TEST_ISOLATED"),==,"1"); const gchar *binary=g_getenv("CWC_TEST_WRITER_BIN"); if(binary) writer=g_strdup(binary); else { g_assert_cmpint(argc,>=,2); writer=g_strdup(argv[1]); for(gint i=1;i<argc;i++) argv[i]=argv[i+1]; argc--; }
  const gchar *notifications=g_getenv("CWC_TEST_NOTIFICATION_SERVER");if(notifications) notification_script=g_strdup(notifications);else {g_assert_cmpint(argc,>=,2);notification_script=g_strdup(argv[1]);for(gint i=1;i<argc;i++) argv[i]=argv[i+1];argc--;}
  gtk_test_init(&argc,&argv,NULL);setlocale(LC_ALL,"");bindtextdomain(GETTEXT_PACKAGE,g_getenv("CWC_TEST_LOCALEDIR") ?: LOCALEDIR);bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");if(g_getenv("CWC_TEST_FONT_NAME")) g_object_set(gtk_settings_get_default(),"gtk-font-name",g_getenv("CWC_TEST_FONT_NAME"),NULL); application=gtk_application_new("org.xfce.ClockWithCalDAV.LiveTest",G_APPLICATION_NON_UNIQUE); g_autoptr(GError) error=NULL; g_assert_true(g_application_register(G_APPLICATION(application),NULL,&error)); g_assert_no_error(error); g_test_add_func("/calendar-live/end-to-end",end_to_end);g_test_add_func("/calendar-live/four-views-and-agenda",live); g_test_add_func("/calendar-live/calendar-selection",filtering); g_test_add_func("/calendar-live/selection-lifetime",selection_lifetime); gint result=g_test_run(); g_object_unref(application); g_free(writer);g_free(notification_script); return result;
}
