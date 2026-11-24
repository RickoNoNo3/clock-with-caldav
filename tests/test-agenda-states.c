/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "screenshot.h"
#include "app/agenda.h"
#include "backends/eds-compat.h"
#include <glib/gi18n.h>
#include <locale.h>
#include <string.h>

/* Control completion order at the asynchronous boundary; the real widget and
 * snapshot renderer handle success, retained data, failure and stale replies. */
static GPtrArray *requests;
static gboolean real_load,zh;
static GQuark query_domain;
static gint query_code;
static gchar *query_uid;
extern void __real_cwc_snapshot_load_async(gint64,gint64,const gchar *,GCancellable *,GAsyncReadyCallback,gpointer);
void __wrap_cwc_snapshot_load_async(gint64 start,gint64 end,const gchar *zone,GCancellable *cancel,GAsyncReadyCallback callback,gpointer data) {
  if(real_load) {__real_cwc_snapshot_load_async(start,end,zone,cancel,callback,data);return;}
  GTask *task=g_task_new(NULL,cancel,callback,data);
  /* Deliver stale replies even after cancellation to exercise the generation guard. */
  g_task_set_check_cancellable(task,FALSE);g_ptr_array_add(requests,task);
}
extern GPtrArray *__real_cwc_calendar_query_pending_full(ECalClient *,gint64,gint64,const GPtrArray *,CwcQueryInfo *,GCancellable *,GError **);
GPtrArray *__wrap_cwc_calendar_query_pending_full(ECalClient *client,gint64 start,gint64 end,const GPtrArray *pending,CwcQueryInfo *info,GCancellable *cancel,GError **error) {
  if(query_domain && !g_strcmp0(e_source_get_uid(e_client_get_source(E_CLIENT(client))),query_uid)) {g_set_error_literal(error,query_domain,query_code,"Fixture backend diagnostic");return NULL;}
  return __real_cwc_calendar_query_pending_full(client,start,end,pending,info,cancel,error);
}
static void pump(void) {while(g_main_context_iteration(NULL,FALSE));}
static GtkWidget *named(GtkWidget *root,const gchar *name) {
  if(!g_strcmp0(gtk_widget_get_name(root),name)) return root;
  if(!GTK_IS_CONTAINER(root)) return NULL;
  GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;
  for(GList *it=children;it && !found;it=it->next) found=named(it->data,name);
  g_list_free(children);return found;
}
static const gchar *label(GtkWidget *root,const gchar *name) {GtkWidget *widget=named(root,name);g_assert_nonnull(widget);return gtk_label_get_text(GTK_LABEL(widget));}
static void contains(const gchar *text,const gchar *en,const gchar *cn) {g_assert_nonnull(strstr(text,zh ? cn:en));}
static CwcSnapshot *snapshot(guint state,gboolean event) {
  CwcSnapshot *s=g_new0(CwcSnapshot,1);s->state=state;s->errors=g_string_new(NULL);
  s->calendars=g_ptr_array_new();s->events=g_ptr_array_new_with_free_func((GDestroyNotify)cwc_event_free);
  if(event) {
    g_autoptr(GError) error=NULL;g_autoptr(GDateTime) now=g_date_time_new_now_local(),end=g_date_time_add_hours(now,1);
    CwcEvent *e=g_new0(CwcEvent,1);e->component=cwc_event_build("Retained appointment",now,end,FALSE,&error);g_assert_no_error(error);
    e->start=g_date_time_to_unix(now);e->end=g_date_time_to_unix(end);g_ptr_array_add(s->events,e);
  }
  return s;
}
static GTask *latest(void) {g_assert_cmpuint(requests->len,>,0);return requests->pdata[requests->len-1];}
static void complete(GTask *task,CwcSnapshot *s) {g_task_return_pointer(task,s,(GDestroyNotify)cwc_snapshot_free);pump();}
static void reload(GtkWidget *agenda) {g_signal_emit_by_name(agenda,"map");}
static guint event_rows(GtkWidget *root) {
  guint count=g_object_get_data(G_OBJECT(root),"event") ? 1:0;
  if(GTK_IS_CONTAINER(root)) {GList *children=gtk_container_get_children(GTK_CONTAINER(root));for(GList *it=children;it;it=it->next) count+=event_rows(it->data);g_list_free(children);}
  return count;
}
static void widget_states(void) {
  requests=g_ptr_array_new_with_free_func(g_object_unref);
  GtkWidget *window=gtk_window_new(GTK_WINDOW_TOPLEVEL),*agenda=cwc_agenda_new(NULL);gtk_container_add(GTK_CONTAINER(window),agenda);gtk_widget_show_all(window);
  contains(label(agenda,"agenda-status"),"Loading calendars","正在加载日历");
  for(guint attempt=0;attempt<16 && !named(agenda,"agenda-empty");attempt++) {complete(latest(),snapshot(0,FALSE));}
  g_assert_nonnull(named(agenda,"agenda-empty"));contains(label(agenda,"agenda-empty"),"No events on this day","当日暂无日程");
  const guint states[]={CWC_SNAPSHOT_OFFLINE,CWC_SNAPSHOT_SYNC_FAILED,CWC_SNAPSHOT_SIGN_IN};
  const gchar *en[]={"Offline","synchronization failed","Sign-in required"},*cn[]={"当前离线","日历同步失败","需要重新登录"};
  for(guint i=0;i<G_N_ELEMENTS(states);i++) {
    reload(agenda);complete(latest(),snapshot(states[i],FALSE));contains(label(agenda,"agenda-status"),en[i],cn[i]);
    contains(label(agenda,"agenda-empty"),"No events available","暂无可显示");
    const gchar *directory=g_getenv("CWC_TEST_ARTIFACTS");
    if(directory) {
      gint width,height;gtk_window_get_size(GTK_WINDOW(window),&width,&height);
      g_autoptr(GdkPixbuf) pixels=cwc_test_pixbuf_from_window(gtk_widget_get_window(window),0,0,width,height);
      g_autofree gchar *name=g_strdup_printf("agenda-state-%u%s.png",i,zh ? "-zh":""),*path=g_build_filename(directory,name,NULL);
      g_assert_true(gdk_pixbuf_save(pixels,path,"png",NULL,NULL));
    }
    reload(agenda);contains(label(agenda,"agenda-status"),"Loading calendars","正在加载日历");contains(label(agenda,"agenda-status"),en[i],cn[i]);
    complete(latest(),snapshot(states[i],TRUE));g_assert_cmpuint(event_rows(agenda),==,1);
    reload(agenda);g_assert_cmpuint(event_rows(agenda),==,1);
    complete(latest(),snapshot(0,FALSE));g_assert_cmpstr(label(agenda,"agenda-status"),==,"");contains(label(agenda,"agenda-empty"),"No events on this day","当日暂无日程");
  }
  reload(agenda);complete(latest(),snapshot(0,TRUE));reload(agenda);
  g_task_return_new_error(latest(),G_IO_ERROR,G_IO_ERROR_FAILED,"Registry unavailable fixture");pump();
  contains(label(agenda,"agenda-status"),"synchronization failed","日历同步失败");g_assert_cmpuint(event_rows(agenda),==,1);
  reload(agenda);GTask *stale=latest();reload(agenda);complete(latest(),snapshot(0,FALSE));complete(stale,snapshot(CWC_SNAPSHOT_SIGN_IN,TRUE));
  g_assert_cmpstr(label(agenda,"agenda-status"),==,"");g_assert_cmpuint(event_rows(agenda),==,0);
  reload(agenda);GTask *after_destroy=latest();gtk_widget_destroy(window);complete(after_destroy,snapshot(0,TRUE));
  for(guint i=0;i<requests->len;i++) if(!g_task_get_completed(requests->pdata[i])) {
    g_task_return_new_error(requests->pdata[i],G_IO_ERROR,G_IO_ERROR_CANCELLED,"Cancelled fixture request");pump();
  }
  g_ptr_array_unref(requests);requests=NULL;
}
static CwcSnapshot *answer;
static GError *load_error;
static gboolean ready;
static void loaded(GObject *source G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {answer=cwc_snapshot_load_finish(result,&load_error);ready=TRUE;}
static CwcSnapshot *load(void) {
  ready=FALSE;answer=NULL;load_error=NULL;
  g_autoptr(GDateTime) a=g_date_time_new_utc(2026,3,1,0,0,0),b=g_date_time_add_months(a,1);
  g_autoptr(GCancellable) cancel=g_cancellable_new();
  cwc_snapshot_load_async(g_date_time_to_unix(a),g_date_time_to_unix(b),"UTC",cancel,loaded,NULL);
  gint64 deadline=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  while(!ready && g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}
  g_assert_true(ready);g_assert_no_error(load_error);g_assert_nonnull(answer);return answer;
}
static void backend_states(void) {
  real_load=TRUE;g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_local(registry,"Agenda state fixture",NULL,&error);g_assert_no_error(error);
  query_uid=g_strdup(e_source_get_uid(source));
  g_clear_object(&source);source=e_source_registry_ref_source(registry,query_uid);g_assert_nonnull(source);
  const GQuark domains[]={E_CLIENT_ERROR,E_CLIENT_ERROR,E_SOUP_SESSION_ERROR,G_IO_ERROR,E_SOUP_SESSION_ERROR,E_SOUP_SESSION_ERROR};
  const gint codes[]={E_CLIENT_ERROR_AUTHENTICATION_REQUIRED,E_CLIENT_ERROR_AUTHENTICATION_FAILED,401,G_IO_ERROR_NETWORK_UNREACHABLE,503,403};
  const guint states[]={CWC_SNAPSHOT_SIGN_IN,CWC_SNAPSHOT_SIGN_IN,CWC_SNAPSHOT_SIGN_IN,CWC_SNAPSHOT_OFFLINE,CWC_SNAPSHOT_SYNC_FAILED,CWC_SNAPSHOT_SYNC_FAILED};
  for(guint i=0;i<G_N_ELEMENTS(states);i++) {query_domain=domains[i];query_code=codes[i];g_autoptr(CwcSnapshot) s=load();g_assert_cmpuint(s->state,==,states[i]);g_autofree gchar *text=cwc_snapshot_status(s);g_assert_nonnull(strstr(text,"Fixture backend diagnostic"));}
  ESourceSelectable *select=e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR);e_source_selectable_set_selected(select,FALSE);g_assert_true(e_source_write_sync(source,NULL,&error));g_assert_no_error(error);
  gint64 deadline=g_get_monotonic_time()+5*G_USEC_PER_SEC;gboolean hidden=FALSE;
  while(!hidden && g_get_monotonic_time()<deadline) {g_autoptr(CwcSnapshot) s=load();hidden=s->state==0;if(!hidden) g_usleep(10000);}
  g_assert_true(hidden);query_domain=0;
  e_source_selectable_set_selected(select,TRUE);g_assert_true(e_source_write_sync(source,NULL,&error));g_assert_no_error(error);
  g_autoptr(CwcSnapshot) recovered=load();g_assert_cmpuint(recovered->state,==,0);
  g_clear_pointer(&query_uid,g_free);real_load=FALSE;
}
int main(int argc,char **argv) {
  gtk_test_init(&argc,&argv,NULL);
  if(g_getenv("CWC_TEST_LOCALEDIR")) {g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain(GETTEXT_PACKAGE,g_getenv("CWC_TEST_LOCALEDIR"));bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");textdomain(GETTEXT_PACKAGE);zh=TRUE;}
  g_test_add_func("/agenda-states/widget-transitions",widget_states);
  g_test_add_func("/agenda-states/typed-backend-errors",backend_states);
  return g_test_run();
}
