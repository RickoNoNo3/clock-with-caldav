/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screenshot.h"
#include "app/export.h"
#include "app/editor.h"
#include "backends/ical-file.h"
#include "backends/edit.h"
#include <glib/gstdio.h>
#include <locale.h>
#include <libintl.h>
#define T(text) g_dgettext("clock-with-caldav",text)
#if !HAVE_AUTOPTR_ICALTIMEZONE
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ICalTimezone, g_object_unref)
#endif
static void pump(guint ms) { gint64 end = g_get_monotonic_time()+ms*1000; do { while (g_main_context_iteration(NULL,FALSE)); g_usleep(1000); } while(g_get_monotonic_time()<end); }
static GtkWidget *named(GtkWidget *root, const gchar *name) {
  if (!g_strcmp0(gtk_widget_get_name(root),name)) return root;
  if (!GTK_IS_CONTAINER(root)) return NULL;
  GList *children = gtk_container_get_children(GTK_CONTAINER(root)); GtkWidget *found = NULL;
  for (GList *it=children; it && !found; it=it->next) found = named(it->data,name);
  g_list_free(children); return found;
}
static GtkWidget *chooser(void) {
  GList *windows = gtk_window_list_toplevels(); GtkWidget *found=NULL;
  for (GList *it=windows; it; it=it->next) if (GTK_IS_FILE_CHOOSER(it->data)) found=it->data;
  g_list_free(windows); g_assert_nonnull(found); return found;
}
static void screenshot(GtkWidget *widget,const gchar *name) {
  const gchar *directory=g_getenv("CWC_TEST_ARTIFACTS"); if(!directory) return;
  gtk_widget_queue_draw(widget); if(gtk_widget_get_window(widget)) gdk_window_invalidate_rect(gtk_widget_get_window(widget),NULL,TRUE);
  pump(200); gint width,height; gtk_window_get_size(GTK_WINDOW(widget),&width,&height);
  g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(gtk_widget_get_window(widget),0,0,width,height);
  g_autofree gchar *filename=g_strdup_printf("%s%s.png",name,g_getenv("CWC_TEST_LOCALEDIR") ? "-zh" : ""),*path=g_build_filename(directory,filename,NULL);
  g_autoptr(GError) error=NULL; g_assert_true(gdk_pixbuf_save(image,path,"png",&error,NULL)); g_assert_no_error(error);
}
typedef struct { const gchar *path; guint seen; gint answer; } Overwrite;
static gboolean overwrite_prompt(gpointer data) {
  Overwrite *o=data; GList *windows=gtk_window_list_toplevels(); GtkWidget *prompt=NULL;
  for(GList *it=windows;it;it=it->next) if(GTK_IS_MESSAGE_DIALOG(it->data) && gtk_dialog_get_widget_for_response(GTK_DIALOG(it->data),GTK_RESPONSE_ACCEPT)) prompt=it->data;
  g_list_free(windows); if(!prompt) return G_SOURCE_CONTINUE;
  g_autofree gchar *text=NULL; g_assert_true(g_file_get_contents(o->path,&text,NULL,NULL)); g_assert_cmpstr(text,==,"Existing file");
  o->seen++; gtk_dialog_response(GTK_DIALOG(prompt),o->answer); return G_SOURCE_REMOVE;
}
static const gchar *fixture = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Export Test//EN\r\nX-CALENDAR-KEEP:calendar metadata\r\n"
"BEGIN:VTIMEZONE\r\nTZID:Custom/Export\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:+0530\r\nTZOFFSETTO:+0530\r\nTZNAME:Test\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n"
"BEGIN:VEVENT\r\nUID:export-family\r\nDTSTAMP:20260101T000000Z\r\nDTSTART;TZID=Custom/Export:20260301T090000\r\nDTEND;TZID=Custom/Export:20260301T100000\r\nRRULE:FREQ=DAILY;COUNT=4\r\nEXDATE;TZID=Custom/Export:20260303T090000\r\nRDATE;TZID=Custom/Export:20260310T090000\r\nSUMMARY:Export 中文 🗓\r\nDESCRIPTION:Line one\\nLine two\r\nCATEGORIES;LANGUAGE=zh:研究,日程\r\nX-KEEP;X-PARAM=hello:preserved\r\nBEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT15M\r\nDESCRIPTION:Export reminder\r\nEND:VALARM\r\nEND:VEVENT\r\n"
"BEGIN:VEVENT\r\nUID:export-family\r\nDTSTAMP:20260101T000000Z\r\nRECURRENCE-ID;TZID=Custom/Export:20260302T090000\r\nDTSTART;TZID=Custom/Export:20260302T140000\r\nDTEND;TZID=Custom/Export:20260302T150000\r\nSUMMARY:Moved exception\r\nX-EXCEPTION-KEEP:yes\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
static void check_file(const gchar *path, gboolean remote) {
  g_autoptr(GError) error=NULL; g_autofree gchar *text=NULL; g_assert_true(g_file_get_contents(path,&text,NULL,&error)); g_assert_no_error(error);
  g_assert_nonnull(strstr(text,"BEGIN:VCALENDAR\r\n")); g_assert_nonnull(strstr(text,"X-KEEP;X-PARAM=hello:preserved"));
  g_assert_nonnull(strstr(text,"SUMMARY:Export 中文 🗓")); g_assert_nonnull(strstr(text,"X-EXCEPTION-KEEP:yes")); g_assert_nonnull(strstr(text,"SUMMARY:Moved exception")); g_assert_null(strstr(text,"Unsaved title")); g_assert_null(strstr(text,"X-EVOLUTION-CALDAV-ETAG"));
  if (remote) { g_assert_nonnull(strstr(text,"X-CALENDAR-KEEP:calendar metadata")); g_assert_nonnull(strstr(text,"研究\\,讨论")); }
  g_autoptr(ICalComponent) calendar=i_cal_component_new_from_string(text); g_assert_nonnull(calendar); g_assert_cmpint(i_cal_component_count_errors(calendar),==,0);
  g_assert_cmpint(i_cal_component_count_components(calendar,I_CAL_VEVENT_COMPONENT),==,2); g_assert_cmpint(i_cal_component_count_components(calendar,I_CAL_VTIMEZONE_COMPONENT),==,1);
  g_autoptr(ICalComponent) first=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT); g_assert_cmpint(i_cal_component_count_components(first,I_CAL_VALARM_COMPONENT),==,1);
  g_assert_cmpint(i_cal_component_count_properties(first,I_CAL_EXDATE_PROPERTY),==,1); g_assert_cmpint(i_cal_component_count_properties(first,I_CAL_RDATE_PROPERTY),==,1);
  GStatBuf st; g_assert_cmpint(g_stat(path,&st),==,0); g_assert_cmpint(st.st_mode & 0777,==,0600);
}
typedef struct { GSocketListener *listener; const gchar *document; } ReportServer;
static gpointer serve_report(gpointer data) {
  ReportServer *server=data; g_autoptr(GError) error=NULL;
  g_autoptr(GSocketConnection) connection=g_socket_listener_accept(server->listener,NULL,NULL,&error); g_assert_no_error(error);
  g_socket_set_timeout(g_socket_connection_get_socket(connection),10);
  g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
  g_autofree gchar *request=g_data_input_stream_read_line(input,NULL,NULL,&error); g_assert_no_error(error); g_assert_true(g_str_has_prefix(request,"REPORT ")); guint64 remaining=0;
  for(;;) {
    g_autofree gchar *line=g_data_input_stream_read_line(input,NULL,NULL,&error); g_assert_no_error(error); g_assert_nonnull(line);
    if(!*line || !g_strcmp0(line,"\r")) break;
    if(!g_ascii_strncasecmp(line,"Content-Length:",15)) remaining=g_ascii_strtoull(line+15,NULL,10);
  }
  while(remaining) { gchar buffer[4096]; gssize got=g_input_stream_read(G_INPUT_STREAM(input),buffer,MIN(remaining,sizeof buffer),NULL,&error); g_assert_no_error(error); g_assert_cmpint(got,>,0); remaining-=got; }
  g_autofree gchar *reply=g_strdup_printf("HTTP/1.1 207 Multi-Status\r\nContent-Type: application/xml; charset=utf-8\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",strlen(server->document),server->document); gsize written;
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),reply,strlen(reply),&written,NULL,&error)); g_assert_no_error(error); return NULL;
}
static void incomplete_reports(ECalClient *client,GFile *file) {
  ESource *source=e_client_get_source(E_CLIENT(client)); ESourceWebdav *dav=e_source_get_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND);
#if EDS_CHECK_VERSION(3,46,0)
  g_autoptr(GUri) original=e_source_webdav_dup_uri(dav);
#else
  SoupURI *original=e_source_webdav_dup_uri(dav);
#endif
  g_autofree gchar *valid=g_markup_escape_text(fixture,-1);
  const gchar *bad[]={"<D:response><D:href>/missing.ics</D:href><D:status>HTTP/1.1 404 Not Found</D:status></D:response>","<D:response><D:href>/invalid.ics</D:href><D:propstat><D:prop><C:calendar-data>broken</C:calendar-data></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>","<D:response><D:href>/denied.ics</D:href><D:propstat><D:prop/><D:status>HTTP/1.1 403 Forbidden</D:status></D:propstat></D:response>","<D:error><D:number-of-matches-within-limits/></D:error>"};
  for(guint k=0;k<G_N_ELEMENTS(bad);k++) {
    g_autoptr(GError) error=NULL; g_autoptr(GSocketListener) listener=g_socket_listener_new();
    g_autoptr(GInetAddress) loopback=g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
    g_autoptr(GSocketAddress) requested=g_inet_socket_address_new(loopback,0),effective=NULL;
    g_assert_true(g_socket_listener_add_address(listener,requested,G_SOCKET_TYPE_STREAM,G_SOCKET_PROTOCOL_TCP,NULL,&effective,&error)); g_assert_no_error(error);
    guint16 port=g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective));
    g_autofree gchar *url=g_strdup_printf("http://127.0.0.1:%u/calendar/",port);
#if EDS_CHECK_VERSION(3,46,0)
    g_autoptr(GUri) uri=g_uri_parse(url,G_URI_FLAGS_NONE,&error); g_assert_no_error(error); e_source_webdav_set_uri(dav,uri);
#else
    SoupURI *uri=soup_uri_new(url); e_source_webdav_set_uri(dav,uri); soup_uri_free(uri);
#endif
    g_autofree gchar *document=g_strdup_printf("<?xml version=\"1.0\"?><D:multistatus xmlns:D=\"DAV:\" xmlns:C=\"urn:ietf:params:xml:ns:caldav\"><D:response><D:href>/good.ics</D:href><D:propstat><D:prop><C:calendar-data>%s</C:calendar-data></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>%s</D:multistatus>",valid,bad[k]);
    ReportServer server={listener,document}; GThread *thread=g_thread_new("calendar-report",serve_report,&server); guint count=99;
    g_assert_false(cwc_calendar_export_all(client,file,&count,NULL,&error)); g_assert_nonnull(error); g_assert_cmpuint(count,==,0); g_thread_join(thread);
    g_autofree gchar *still=NULL; g_assert_true(g_file_load_contents(file,NULL,&still,NULL,NULL,NULL)); g_assert_cmpstr(still,==,"Existing file");
  }
  e_source_webdav_set_uri(dav,original);
#if !EDS_CHECK_VERSION(3,46,0)
  soup_uri_free(original);
#endif
}

static void whole_calendar(ECalClient *client,ESource *source,GtkWindow *parent,CwcSnapshot *snapshot,const gchar *directory,gboolean remote) {
  g_autoptr(GError) error=NULL; g_autofree gchar *path=g_build_filename(directory,"calendar.ics",NULL); g_autoptr(GFile) file=g_file_new_for_path(path); guint count=99;
  g_assert_true(cwc_calendar_export_all(client,file,&count,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(count,==,1); check_file(path,remote);
  const gchar *day="BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Export Test//EN\r\nBEGIN:VEVENT\r\nUID:export-all-day\r\nDTSTAMP:20260101T000000Z\r\nDTSTART;VALUE=DATE:20400101\r\nDTEND;VALUE=DATE:20400103\r\nSUMMARY:Far future all day\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
  g_autoptr(ICalComponent) resource=i_cal_component_new_from_string(day);
  g_assert_true(cwc_calendar_family_write(client,"export-all-day",resource,NULL,NULL,&error)); g_assert_no_error(error);
  g_assert_true(cwc_calendar_export_all(client,file,&count,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(count,==,2);
  g_autofree gchar *text=NULL; g_assert_true(g_file_get_contents(path,&text,NULL,&error)); g_assert_no_error(error);
  g_autoptr(ICalComponent) merged=i_cal_component_new_from_string(text); g_assert_cmpint(i_cal_component_count_components(merged,I_CAL_VEVENT_COMPONENT),==,3); g_assert_nonnull(strstr(text,"DTSTART;VALUE=DATE:20400101"));
  g_autoptr(GCancellable) cancelled=g_cancellable_new(); g_cancellable_cancel(cancelled);
  g_assert_false(cwc_calendar_export_all(client,file,&count,cancelled,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED); g_clear_error(&error); g_assert_cmpuint(count,==,0);
  g_autofree gchar *intact=NULL; g_assert_true(g_file_get_contents(path,&intact,NULL,&error)); g_assert_no_error(error); g_assert_cmpstr(text,==,intact);
  if(remote) { g_assert_true(g_file_replace_contents(file,"Existing file",13,NULL,FALSE,G_FILE_CREATE_PRIVATE,NULL,NULL,&error)); g_assert_no_error(error); incomplete_reports(client,file); }
  GtkWidget *dialog=cwc_export_calendar_open(parent,snapshot); g_object_ref(dialog); pump(150);
  GtkWidget *combo=named(dialog,"calendar-export-source"); g_assert_nonnull(combo); g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo),e_source_get_uid(source)));
  g_assert_true(gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog),directory)); gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog),"whole-ui.ics"); screenshot(dialog,"calendar-export-dialog"); pump(200); gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);
  gint64 until=g_get_monotonic_time()+15*G_TIME_SPAN_SECOND; while(gtk_widget_get_visible(dialog) && g_get_monotonic_time()<until) pump(10);
  if(gtk_widget_get_visible(dialog)) g_test_message("Calendar export status: %s",gtk_label_get_text(GTK_LABEL(named(dialog,"series-export-status"))));
  g_assert_false(gtk_widget_get_visible(dialog)); g_object_unref(dialog);
  GList *windows=gtk_window_list_toplevels(); GtkWidget *complete=NULL;
  for(GList *it=windows;it;it=it->next) if(!g_strcmp0(gtk_widget_get_name(it->data),"calendar-export-complete")) complete=it->data;
  g_list_free(windows); g_assert_nonnull(complete); g_autofree gchar *message=NULL; g_object_get(complete,"text",&message,NULL); g_autofree gchar *expected=g_strdup_printf(T("Exported %u series"),2); g_assert_cmpstr(message,==,expected); screenshot(complete,"calendar-export-result"); gtk_dialog_response(GTK_DIALOG(complete),GTK_RESPONSE_OK);
  g_autofree gchar *ui_path=g_build_filename(directory,"whole-ui.ics",NULL),*ui_text=NULL; g_assert_true(g_file_get_contents(ui_path,&ui_text,NULL,&error)); g_assert_no_error(error); g_assert_cmpstr(text,==,ui_text);
  g_unlink(ui_path); g_unlink(path);
}
static void empty_calendar(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_local(registry,"Empty export",NULL,&error); g_assert_no_error(error); g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  g_autofree gchar *directory=g_dir_make_tmp("cwc-export-empty-XXXXXX",&error); g_assert_no_error(error); g_autofree gchar *path=g_build_filename(directory,"empty.ics",NULL); g_autoptr(GFile) file=g_file_new_for_path(path); guint count=99;
  g_assert_true(cwc_calendar_export_all(client,file,&count,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(count,==,0);
  g_autofree gchar *text=NULL; g_assert_true(g_file_get_contents(path,&text,NULL,&error)); g_assert_no_error(error); g_autoptr(ICalComponent) component=i_cal_component_new_from_string(text); g_assert_nonnull(component); g_assert_cmpint(i_cal_component_count_components(component,I_CAL_VEVENT_COMPONENT),==,0);
  g_unlink(path); g_rmdir(directory);
}

static void workflow(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  const gchar *url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source=url ? cwc_calendar_create_dav(registry,"Export calendar",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error) : cwc_calendar_create_local(registry,"Export calendar",NULL,&error); g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error); g_assert_no_error(error);
  g_autoptr(ICalComponent) calendar=i_cal_component_new_from_string(fixture), zone_comp=i_cal_component_get_first_component(calendar,I_CAL_VTIMEZONE_COMPONENT);
  g_autoptr(ICalTimezone) zone=i_cal_timezone_new(); g_assert_true(i_cal_timezone_set_component(zone,zone_comp));
  g_assert_true(e_cal_client_add_timezone_sync(client,zone,NULL,&error)); g_assert_no_error(error);
  if (url) {
    g_autoptr(ICalComponent) master=i_cal_component_get_first_component(calendar,I_CAL_VEVENT_COMPONENT);
    cwc_component_remove_properties(master,I_CAL_CATEGORIES_PROPERTY);
    g_autoptr(ICalProperty) category=i_cal_property_new_categories("研究,讨论"); g_autoptr(ICalParameter) language=i_cal_parameter_new_language("zh"); i_cal_property_add_parameter(category,language); i_cal_component_add_property(master,category);
  }
  g_assert_true(cwc_calendar_family_write(client,"export-family",calendar,NULL,NULL,&error)); g_assert_no_error(error);
  g_assert_true(cwc_calendar_family_wait(client,"export-family",calendar,NULL,&error)); g_assert_no_error(error);
  g_autofree gchar *directory=g_dir_make_tmp("cwc-export-XXXXXX",&error); g_assert_no_error(error);
  g_autofree gchar *path=g_build_filename(directory,"saved.ics",NULL); g_autoptr(GFile) file=g_file_new_for_path(path);
  g_assert_true(cwc_calendar_export_series(client,"export-family",file,NULL,&error)); g_assert_no_error(error); check_file(path,url!=NULL);
  g_autofree gchar *original=NULL; g_assert_true(g_file_get_contents(path,&original,NULL,&error)); g_assert_no_error(error);
  g_assert_false(cwc_calendar_export_series(client,"missing-export",file,NULL,&error)); g_assert_error(error,E_CAL_CLIENT_ERROR,E_CAL_CLIENT_ERROR_OBJECT_NOT_FOUND); g_clear_error(&error);
  g_autofree gchar *still=NULL; g_assert_true(g_file_get_contents(path,&still,NULL,&error)); g_assert_no_error(error); g_assert_cmpstr(still,==,original);
  g_autoptr(GCancellable) cancel=g_cancellable_new(); g_cancellable_cancel(cancel);
  g_assert_false(cwc_calendar_export_series(client,"export-family",file,cancel,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED); g_clear_error(&error);
  g_clear_pointer(&still,g_free); g_assert_true(g_file_get_contents(path,&still,NULL,&error)); g_assert_no_error(error); g_assert_cmpstr(still,==,original);
  g_autofree gchar *bad_path=g_build_filename(directory,"absent","export.ics",NULL); g_autoptr(GFile) bad_file=g_file_new_for_path(bad_path);
  g_assert_false(cwc_calendar_export_series(client,"export-family",bad_file,NULL,&error)); g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND); g_clear_error(&error);
  if (url) {
    g_autoptr(ESource) readonly=cwc_calendar_create_dav(registry,"Read-only export",url,"readonly","calendar-test-password",NULL,&error); g_assert_no_error(error);
    g_autoptr(ECalClient) ro=cwc_calendar_connect(readonly,NULL,&error); g_assert_no_error(error);
    g_assert_true(cwc_calendar_export_series(ro,"export-family",file,NULL,&error)); g_assert_no_error(error); check_file(path,TRUE);
    guint count=0; g_assert_true(cwc_calendar_export_all(ro,file,&count,NULL,&error)); g_assert_no_error(error); g_assert_cmpuint(count,==,1); check_file(path,TRUE);
  }
  CwcCalendar cal={.uid=(gchar *)e_source_get_uid(source),.name="Export calendar",.color="#3584e4",.selected=TRUE,.writable=FALSE};
  g_autoptr(GPtrArray) calendars=g_ptr_array_new(); g_ptr_array_add(calendars,&cal); CwcSnapshot snapshot={.calendars=calendars};
  g_autoptr(CwcFamily) family=cwc_calendar_family_read(client,"export-family",NULL,&error); g_assert_no_error(error);
  CwcEvent event={.calendar_uid=cal.uid,.component=family->family->pdata[1]};
  GtkWidget *parent=gtk_window_new(GTK_WINDOW_TOPLEVEL); g_object_ref_sink(parent); gtk_widget_show(parent);
  GtkWidget *editor=cwc_editor_open(GTK_WINDOW(parent),&snapshot,&event,NULL,NULL,NULL); pump(100);
  g_assert_false(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(editor),GTK_RESPONSE_ACCEPT)));
  GtkWidget *export_button=named(editor,"event-export-series"); g_assert_true(gtk_widget_get_sensitive(export_button));
  gtk_entry_set_text(GTK_ENTRY(named(editor,"event-title")),"Unsaved title"); gtk_button_clicked(GTK_BUTTON(export_button)); pump(200);
  GtkWidget *dialog=chooser(); g_object_ref(dialog);
  g_autofree gchar *ui_path=g_build_filename(directory,"ui.ics",NULL); g_assert_true(g_file_set_contents(ui_path,"Existing file",-1,&error)); g_assert_no_error(error); g_assert_cmpint(g_chmod(ui_path,0600),==,0);
  Overwrite overwrite={.path=ui_path,.answer=GTK_RESPONSE_CANCEL}; g_timeout_add(10,overwrite_prompt,&overwrite); g_assert_true(gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog),directory)); gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog),"ui.ics"); pump(200); gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);
  gint64 confirm_until=g_get_monotonic_time()+5*G_TIME_SPAN_SECOND; while(!overwrite.seen && g_get_monotonic_time()<confirm_until) pump(10);
  g_assert_cmpuint(overwrite.seen,==,1); g_assert_true(gtk_widget_get_visible(dialog));
  overwrite.answer=GTK_RESPONSE_ACCEPT; g_timeout_add(10,overwrite_prompt,&overwrite); gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);
  gint64 until=g_get_monotonic_time()+15*G_TIME_SPAN_SECOND; while(gtk_widget_get_visible(dialog) && g_get_monotonic_time()<until) pump(10);
  if (gtk_widget_get_visible(dialog)) g_test_message("Export status: %s",gtk_label_get_text(GTK_LABEL(named(dialog,"series-export-status"))));
  g_assert_false(gtk_widget_get_visible(dialog)); g_assert_cmpuint(overwrite.seen,==,2); g_object_unref(dialog); check_file(ui_path,url!=NULL);
  gtk_widget_queue_draw(editor); gdk_window_invalidate_rect(gtk_widget_get_window(editor),NULL,TRUE); pump(150);
  const gchar *artifacts=g_getenv("CWC_TEST_ARTIFACTS");
  if (artifacts) {
    gint width,height; gtk_window_get_size(GTK_WINDOW(editor),&width,&height); g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(gtk_widget_get_window(editor),0,0,width,height);
    g_autofree gchar *shot=g_build_filename(artifacts,g_getenv("CWC_TEST_LOCALEDIR") ? "export-editor-zh.png" : "export-editor.png",NULL); g_assert_true(gdk_pixbuf_save(image,shot,"png",&error,NULL)); g_assert_no_error(error);
  }
  GtkWidget *failed=cwc_export_series_open(GTK_WINDOW(editor),"missing-calendar","export-family"); g_object_ref(failed); pump(150);
  gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(failed),directory); gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(failed),"failed.ics"); pump(150); gtk_dialog_response(GTK_DIALOG(failed),GTK_RESPONSE_ACCEPT);
  until=g_get_monotonic_time()+5*G_TIME_SPAN_SECOND;
  while (!*gtk_label_get_text(GTK_LABEL(named(failed,"series-export-status"))) && g_get_monotonic_time()<until) pump(10);
  while (!gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(failed),GTK_RESPONSE_ACCEPT)) && g_get_monotonic_time()<until) pump(10);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(named(failed,"series-export-status"))),==,T("Calendar is unavailable"));
  gtk_dialog_response(GTK_DIALOG(failed),GTK_RESPONSE_CANCEL); g_object_unref(failed);
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(named(editor,"event-title"))),==,"Unsaved title");
  gtk_button_clicked(GTK_BUTTON(export_button)); pump(100); dialog=chooser(); gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL); pump(100);
  gtk_button_clicked(GTK_BUTTON(export_button)); pump(100); dialog=chooser(); g_object_ref(dialog); gtk_widget_destroy(editor); pump(150); g_assert_false(gtk_widget_get_visible(dialog)); g_object_unref(dialog);
  GtkWidget *draft=cwc_editor_open(GTK_WINDOW(parent),&snapshot,NULL,NULL,NULL,NULL); g_assert_false(gtk_widget_get_sensitive(named(draft,"event-export-series"))); gtk_widget_destroy(draft);
  whole_calendar(client,source,GTK_WINDOW(parent),&snapshot,directory,url!=NULL);
  gtk_widget_destroy(parent); g_object_unref(parent);
  g_unlink(path); g_unlink(ui_path); g_rmdir(directory);
}
int main(int argc,char **argv) { gtk_test_init(&argc,&argv,NULL);cwc_test_prepare_ui_environment();
  const gchar *directory=g_getenv("CWC_TEST_LOCALEDIR");
  if(directory) { g_assert_nonnull(setlocale(LC_ALL,"")); bindtextdomain("clock-with-caldav",directory); bind_textdomain_codeset("clock-with-caldav","UTF-8"); g_assert_cmpstr(T("Export saved series"),==,"导出已保存系列"); }
  g_test_add_func("/export/saved-series-file-and-editor",workflow); g_test_add_func("/export/empty-calendar",empty_calendar); return g_test_run(); }
