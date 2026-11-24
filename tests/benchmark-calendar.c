/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "app/window.h"
#include <sys/resource.h>
#include <glib/gstdio.h>
static guint loads;
static gboolean end_idle(gpointer loop) {g_main_loop_quit(loop);return G_SOURCE_REMOVE;}
static guint visible_events(GtkWidget *widget) {
  guint count=g_object_get_data(G_OBJECT(widget),"event") ? 1:0;
  if(GTK_IS_CONTAINER(widget)) {GList *children=gtk_container_get_children(GTK_CONTAINER(widget));for(GList *it=children;it;it=it->next) count+=visible_events(it->data);g_list_free(children);}return count;
}
/* Collapsed month rows remain accessible through their day popovers. Count
 * source/UID/recurrence identities once across both presentations. */
static void represented_events(GtkWidget *widget,GHashTable *identities) {
  CwcEvent *event=g_object_get_data(G_OBJECT(widget),"event");
  if(event) {g_autofree gchar *rid=cwc_component_rid(event->component);g_hash_table_add(identities,g_strdup_printf("%s\n%s\n%s",event->calendar_uid,i_cal_component_get_uid(event->component),rid ?: ""));}
  if(GTK_IS_MENU_BUTTON(widget)) {GtkPopover *popover=gtk_menu_button_get_popover(GTK_MENU_BUTTON(widget));if(popover) represented_events(GTK_WIDGET(popover),identities);}
  if(GTK_IS_CONTAINER(widget)) {GList *children=gtk_container_get_children(GTK_CONTAINER(widget));for(GList *it=children;it;it=it->next) represented_events(it->data,identities);g_list_free(children);}
}
static void loaded(GtkWidget *widget G_GNUC_UNUSED,gpointer data G_GNUC_UNUSED) {loads++;}
static void pump(void) {while(g_main_context_iteration(NULL,FALSE));}
static void wait_loaded(guint previous) {
  gint64 end=g_get_monotonic_time()+60*G_USEC_PER_SEC;
  while(loads<=previous && g_get_monotonic_time()<end) {pump();g_usleep(1000);}
  g_assert_cmpuint(loads,>,previous);
}
static void painted(GdkFrameClock *clock G_GNUC_UNUSED,gboolean *done) {*done=TRUE;}
static void wait_paint(GtkWidget *window) {
  gboolean done=FALSE;GdkFrameClock *clock=gtk_widget_get_frame_clock(window);g_assert_nonnull(clock);
  gulong id=g_signal_connect(clock,"after-paint",G_CALLBACK(painted),&done);
  gtk_widget_queue_draw(window);gint64 end=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(!done && g_get_monotonic_time()<end) {pump();g_usleep(1000);}
  g_signal_handler_disconnect(clock,id);g_assert_true(done);
}
static double seconds(gint64 start) {return (g_get_monotonic_time()-start)/(double)G_USEC_PER_SEC;}
static double cpu(void) {
  struct rusage usage;g_assert_cmpint(getrusage(RUSAGE_SELF,&usage),==,0);
  return usage.ru_utime.tv_sec+usage.ru_utime.tv_usec/1e6+usage.ru_stime.tv_sec+usage.ru_stime.tv_usec/1e6;
}
static guint64 rss(void) {
  g_autofree gchar *status=NULL;g_assert_true(g_file_get_contents("/proc/self/status",&status,NULL,NULL));
  gchar *line=strstr(status,"VmRSS:");g_assert_nonnull(line);return g_ascii_strtoull(line+6,NULL,10);
}
int main(int argc,char **argv) {
  if(g_strcmp0(g_getenv("CWC_TEST_ISOLATED"),"1")) return 77;
  if(argc!=3 && !(argc==6 && !g_strcmp0(argv[3],"measure"))) return 2;
  guint count=g_ascii_strtoull(argv[1],NULL,10);if(count<1 || count>100000) return 2;
  gchar *output=g_strdup(argv[2]);gtk_init(&argc,&argv);
  g_autoptr(GError) error=NULL;
  if(argc==3) {
  g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_local(registry,"Performance calendar",NULL,&error);g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);
  g_autoptr(GDateTime) epoch=g_date_time_new_local(2030,1,1,0,0,0),limit=g_date_time_add_days(epoch,28);
  gint64 started=g_get_monotonic_time();
  for(guint i=0;i<count;i++) {
    g_autoptr(GDateTime) day=g_date_time_add_days(epoch,i%28),start=g_date_time_add_minutes(day,8*60+(i/28)%48*15),end=g_date_time_add_minutes(start,45);
    g_autofree gchar *title=g_strdup_printf("Performance event %u · 中文",i);
    g_autoptr(ICalComponent) event=cwc_event_build(title,start,end,FALSE,&error);g_assert_no_error(error);
    g_assert_true(cwc_calendar_save(client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  }
  double write_seconds=seconds(started);started=g_get_monotonic_time();
  g_autoptr(GPtrArray) events=cwc_calendar_query(client,g_date_time_to_unix(epoch),g_date_time_to_unix(limit),NULL,&error);g_assert_no_error(error);g_assert_cmpuint(events->len,==,count);
  double query_seconds=seconds(started);
  gchar write_value[G_ASCII_DTOSTR_BUF_SIZE],query_value[G_ASCII_DTOSTR_BUF_SIZE];
  g_ascii_dtostr(write_value,sizeof write_value,write_seconds);g_ascii_dtostr(query_value,sizeof query_value,query_seconds);
  /* Measure a fresh process so fixture allocations do not inflate GTK memory. */
  gchar *child[]={argv[0],argv[1],output,"measure",write_value,query_value,NULL};gint status;
  g_assert_true(g_spawn_sync(NULL,child,NULL,G_SPAWN_DEFAULT,NULL,NULL,NULL,NULL,&status,&error));g_assert_no_error(error);
  g_assert_true(g_spawn_check_wait_status(status,&error));g_assert_no_error(error);g_free(output);return 0;
  }
  double write_seconds=g_ascii_strtod(argv[4],NULL),query_seconds=g_ascii_strtod(argv[5],NULL);
  gint64 started;
  g_autoptr(GtkApplication) app=gtk_application_new("org.xfce.ClockWithCalDAV.Benchmark",G_APPLICATION_NON_UNIQUE);
  g_assert_true(g_application_register(G_APPLICATION(app),NULL,&error));g_assert_no_error(error);
  started=g_get_monotonic_time();GtkWidget *window=cwc_window_new(app);g_signal_connect(window,"calendar-loaded",G_CALLBACK(loaded),NULL);
  cwc_window_set_date(CWC_WINDOW(window),"2030-01-01");gtk_widget_show_all(window);wait_loaded(0);wait_paint(window);
  double first_window_seconds=seconds(started),view_seconds[4];guint64 before=rss();
  for(guint view=0;view<4;view++) {
    guint previous=loads;started=g_get_monotonic_time();cwc_window_set_view(CWC_WINDOW(window),view);wait_loaded(previous);wait_paint(window);view_seconds[view]=seconds(started);
    if(view==3) {g_autoptr(GHashTable) identities=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);represented_events(window,identities);g_assert_cmpuint(g_hash_table_size(identities),==,count);g_assert_cmpuint(visible_events(window),<=,84);}
    else g_assert_cmpuint(visible_events(window),>=,MAX(1,count/28));
  }
  started=g_get_monotonic_time();double idle_start=cpu();
  GMainLoop *idle=g_main_loop_new(NULL,FALSE);g_timeout_add(10000,end_idle,idle);g_main_loop_run(idle);g_main_loop_unref(idle);
  double idle_seconds=seconds(started),idle_cpu=cpu()-idle_start;guint64 after=rss();
  g_autofree gchar *json=g_strdup_printf("{\n  \"events\": %u,\n  \"write_seconds\": %.6f,\n  \"query_seconds\": %.6f,\n  \"first_window_seconds\": %.6f,\n  \"view_seconds\": {\"day\": %.6f, \"three_days\": %.6f, \"seven_days\": %.6f, \"month\": %.6f},\n  \"rss_kib_first_window\": %" G_GUINT64_FORMAT ",\n  \"rss_kib_after_views\": %" G_GUINT64_FORMAT ",\n  \"idle_wall_seconds\": %.6f,\n  \"idle_cpu_seconds\": %.6f,\n  \"idle_cpu_percent\": %.4f\n}\n",count,write_seconds,query_seconds,first_window_seconds,view_seconds[0],view_seconds[1],view_seconds[2],view_seconds[3],before,after,idle_seconds,idle_cpu,100*idle_cpu/idle_seconds);
  g_assert_true(g_file_set_contents(output,json,-1,&error));g_assert_no_error(error);g_print("%s",json);
  gtk_widget_destroy(window);pump();g_free(output);return 0;
}
