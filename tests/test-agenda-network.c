/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/date-calendar.h"
#include "app/agenda.h"
#include <glib/gi18n.h>
#include <locale.h>
#include "screenshot.h"
#include "backends/dav-sync-source.h"
#include <gio/gunixsocketaddress.h>
#include <string.h>
static gchar *program;
static gboolean zh;
static void pump(void) {while(g_main_context_iteration(NULL,FALSE));g_usleep(1000);}
static GtkWidget *named(GtkWidget *root,const gchar *name) {
  if(!g_strcmp0(gtk_widget_get_name(root),name)) return root;
  if(!GTK_IS_CONTAINER(root)) return NULL;
  GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;
  for(GList *it=children;it && !found;it=it->next) found=named(it->data,name);
  g_list_free(children);return found;
}
static const gchar *status(GtkWidget *agenda) {return gtk_label_get_text(GTK_LABEL(named(agenda,"agenda-status")));}
static gboolean event(GtkWidget *root,const gchar *title) {
  CwcEvent *e=g_object_get_data(G_OBJECT(root),"event");if(e && !g_strcmp0(i_cal_component_get_summary(e->component),title)) return TRUE;
  if(!GTK_IS_CONTAINER(root)) return FALSE;
  GList *children=gtk_container_get_children(GTK_CONTAINER(root));gboolean found=FALSE;
  for(GList *it=children;it && !found;it=it->next) found=event(it->data,title);
  g_list_free(children);return found;
}
static void capture(GtkWidget *window,const gchar *state) {
  const gchar *directory=g_getenv("CWC_TEST_ARTIFACTS");if(!directory) return;
  gint width,height;gtk_window_get_size(GTK_WINDOW(window),&width,&height);
  g_autoptr(GdkPixbuf) pixels=cwc_test_pixbuf_from_window(gtk_widget_get_window(window),0,0,width,height);
  g_autofree gchar *name=g_strdup_printf("agenda-network-%s%s.png",state,zh ? "-zh":""),*path=g_build_filename(directory,name,NULL);
  g_assert_true(gdk_pixbuf_save(pixels,path,"png",NULL,NULL));
}
static void wait_status(GtkWidget *agenda,const gchar *text) {
  gint64 deadline=g_get_monotonic_time()+25*G_USEC_PER_SEC;
  while(!strstr(status(agenda),text) && g_get_monotonic_time()<deadline) pump();
  g_test_message("Agenda status: %s",status(agenda));g_assert_nonnull(strstr(status(agenda),text));
}
static void control(const gchar *command) {
  g_autoptr(GError) error=NULL;g_autoptr(GSocketClient) client=g_socket_client_new();g_socket_client_set_timeout(client,15);
  g_autoptr(GSocketAddress) address=g_unix_socket_address_new(g_getenv("CWC_TEST_DAV_CONTROL"));
  g_autoptr(GSocketConnection) connection=g_socket_client_connect(client,G_SOCKET_CONNECTABLE(address),NULL,&error);g_assert_no_error(error);
  g_autofree gchar *request=g_strconcat(command,"\n",NULL);gsize count;
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),request,strlen(request),&count,NULL,&error));g_assert_no_error(error);
  g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
  g_autofree gchar *reply=g_data_input_stream_read_line(input,NULL,NULL,&error);g_assert_no_error(error);g_assert_cmpstr(reply,==,"OK");
}
static void authenticate(ESource *source,const gchar *password) {
  g_autoptr(GError) error=NULL;g_assert_true(e_source_store_password_sync(source,password,TRUE,NULL,&error));g_assert_no_error(error);
  ENamedParameters *credentials=e_named_parameters_new();e_named_parameters_set(credentials,E_SOURCE_CREDENTIAL_USERNAME,g_getenv("CWC_TEST_DAV_USER"));e_named_parameters_set(credentials,E_SOURCE_CREDENTIAL_PASSWORD,password);
  g_assert_true(e_source_invoke_authenticate_sync(source,credentials,NULL,&error));g_assert_no_error(error);e_named_parameters_free(credentials);
}
typedef struct {const gchar *uid;gboolean success,ok;GError *error;gint done;} Sync;
static gpointer sync_worker(gpointer data) {
  Sync *w=data;g_autoptr(GSubprocess) child=g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,&w->error,program,"--synchronize",w->uid,w->success ? "success":"failure",NULL);
  w->ok=child && g_subprocess_wait_check(child,NULL,&w->error);g_atomic_int_set(&w->done,1);return NULL;
}
static void synchronize(ESourceRegistry *registry G_GNUC_UNUSED,ESource *source,gboolean success) {
  Sync work={.uid=e_source_get_uid(source),.success=success};GThread *thread=g_thread_new("agenda-sync",sync_worker,&work);
  while(!g_atomic_int_get(&work.done)) pump();
  g_thread_join(thread);g_assert_no_error(work.error);g_assert_true(work.ok);
}
static void proxy_mode(const gchar *mode) {g_autoptr(GError) error=NULL;g_assert_true(g_file_set_contents(g_getenv("CWC_TEST_SYNC_MODE"),mode,-1,&error));g_assert_no_error(error);}
static void workflow(void) {
  g_assert_nonnull(g_getenv("CWC_TEST_DAV_CONTROL"));g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) created=cwc_calendar_create_dav(registry,"Agenda network fixture",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER"),"wrong-fixture-password",NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(created));g_assert_nonnull(source);
  GtkWidget *window=gtk_window_new(GTK_WINDOW_TOPLEVEL),*agenda=cwc_agenda_new("UTC");gtk_container_add(GTK_CONTAINER(window),agenda);
  CwcDateCalendar *calendar=CWC_DATE_CALENDAR(cwc_agenda_calendar(CWC_AGENDA(agenda)));cwc_date_calendar_select_month(calendar,2,2026);cwc_date_calendar_select_day(calendar,1);gtk_widget_show_all(window);
  wait_status(agenda,_("Sign-in required — open Accounts in Calendar"));capture(window,"sign-in");g_test_message("Real HTTP authentication failure displayed");
  authenticate(source,g_getenv("CWC_TEST_DAV_PASSWORD"));
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);g_assert_nonnull(client);
  g_autoptr(GDateTime) start=g_date_time_new_utc(2026,3,1,9,0,0),end=g_date_time_add_hours(start,1);
  g_autoptr(ICalComponent) component=cwc_event_build("Recovered network appointment",start,end,FALSE,&error);g_assert_no_error(error);
  g_assert_true(cwc_calendar_save(client,component,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  gint64 deadline=g_get_monotonic_time()+25*G_USEC_PER_SEC;
  while((!event(agenda,"Recovered network appointment") || strstr(status(agenda),_("Sign-in required — open Accounts in Calendar"))) && g_get_monotonic_time()<deadline) pump();
  g_test_message("Recovered status: %s",status(agenda));g_assert_true(event(agenda,"Recovered network appointment"));g_assert_null(strstr(status(agenda),_("Sign-in required — open Accounts in Calendar")));g_assert_true(cwc_date_calendar_get_day_is_marked(calendar,1));
  if(g_getenv("CWC_TEST_SYNC_MODE")) {
    proxy_mode("forbidden");synchronize(registry,source,FALSE);wait_status(agenda,_("Calendar synchronization failed"));capture(window,"failed");
    g_assert_true(event(agenda,"Recovered network appointment"));proxy_mode("normal");synchronize(registry,source,TRUE);
  } else {
    control("stop");synchronize(registry,source,FALSE);wait_status(agenda,_("Offline — showing available calendar data"));capture(window,"offline");
    g_assert_true(event(agenda,"Recovered network appointment"));control("start");synchronize(registry,source,TRUE);
  }
  deadline=g_get_monotonic_time()+25*G_USEC_PER_SEC;
  while((strstr(status(agenda),_("Offline — showing available calendar data")) || strstr(status(agenda),_("Calendar synchronization failed")) || strstr(status(agenda),_("Loading calendars…"))) && g_get_monotonic_time()<deadline) pump();
  g_assert_cmpstr(status(agenda),==,"");g_assert_true(event(agenda,"Recovered network appointment"));capture(window,"ready");
  cwc_date_calendar_select_day(calendar,2);pump();GtkWidget *empty=named(agenda,"agenda-empty");g_assert_nonnull(empty);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(empty)),==,_("No events on this day"));g_assert_false(cwc_date_calendar_get_day_is_marked(calendar,2));
  cwc_date_calendar_select_day(calendar,1);pump();g_assert_true(event(agenda,"Recovered network appointment"));
  gtk_widget_destroy(window);pump();
}
int main(int argc,char **argv) {
  if(argc==4 && !strcmp(argv[1],"--synchronize")) {
    g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
    g_autoptr(ESource) source=e_source_registry_ref_source(registry,argv[2]);g_assert_nonnull(source);
    CwcDavSyncResult *result=cwc_dav_sync_source(registry,source,NULL,&error);
    g_print("Independent synchronization process: %s\n",error ? error->message:"success");
    if(!strcmp(argv[3],"success")) {g_assert_no_error(error);g_assert_nonnull(result);}else {g_assert_nonnull(error);g_assert_null(result);}
    g_free(result);return 0;
  }
  program=g_canonicalize_filename(argv[0],NULL);gtk_test_init(&argc,&argv,NULL);
  if(g_getenv("CWC_TEST_LOCALEDIR")) {g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain(GETTEXT_PACKAGE,g_getenv("CWC_TEST_LOCALEDIR"));bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");textdomain(GETTEXT_PACKAGE);zh=TRUE;}
  g_test_add_func("/agenda-network/authentication-and-server-recovery",workflow);gint result=g_test_run();g_free(program);return result;
}
