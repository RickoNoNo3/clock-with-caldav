/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/date-calendar.h"
#include "screenshot.h"
#include "app/agenda.h"
#include "backends/dav-collections.h"
#include "backends/source-settings.h"
#include <string.h>

static void pump(void) { while(g_main_context_iteration(NULL,FALSE));g_usleep(1000); }
static gboolean has(GtkWidget *widget,const gchar *title) {
  CwcEvent *event=g_object_get_data(G_OBJECT(widget),"event");
  if(event && !g_strcmp0(i_cal_component_get_summary(event->component),title)) return TRUE;
  if(GTK_IS_CONTAINER(widget)) {GList *children=gtk_container_get_children(GTK_CONTAINER(widget));gboolean found=FALSE;for(GList *it=children;it && !found;it=it->next) found=has(it->data,title);g_list_free(children);return found;}
  return FALSE;
}
static guint rows(GtkWidget *widget) {
  guint count=g_object_get_data(G_OBJECT(widget),"event") ? 1:0;
  if(GTK_IS_CONTAINER(widget)) {GList *children=gtk_container_get_children(GTK_CONTAINER(widget));for(GList *it=children;it;it=it->next) count+=rows(it->data);g_list_free(children);}return count;
}
static ESource *child(ESourceRegistry *registry,ESource *account,const gchar *url) {
  gint64 until=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  do {GList *sources=e_source_registry_list_sources(registry,E_SOURCE_EXTENSION_CALENDAR);ESource *found=NULL;
    for(GList *it=sources;it && !found;it=it->next) if(!g_strcmp0(e_source_get_parent(it->data),e_source_get_uid(account))) {
      g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,it->data);if(!g_strcmp0(settings->url,url)) found=g_object_ref(it->data);
    }
    g_list_free_full(sources,g_object_unref);if(found) return found;pump();
  } while(g_get_monotonic_time()<until);g_error("Discovered calendar missing: %s",url);return NULL;
}
static void save(ECalClient *client,const gchar *title,const gchar *start,const gchar *end) {
  g_autoptr(GError) error=NULL;g_autoptr(GDateTime) a=g_date_time_new_from_iso8601(start,NULL),b=g_date_time_new_from_iso8601(end,NULL);
  g_autoptr(ICalComponent) event=cwc_event_build(title,a,b,FALSE,&error);g_assert_no_error(error);g_assert_true(cwc_calendar_save(client,event,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
}
static void persist(ESource *source) {g_autoptr(GError) error=NULL;g_assert_true(e_source_write_sync(source,NULL,&error));g_assert_no_error(error);}
static void visible(ESource *source,gboolean value) {e_source_selectable_set_selected(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR),value);persist(source);}
static void verify(GtkWidget *agenda,guint zone,gboolean a,gboolean b,const gchar *label) {
  CwcDateCalendar *cal=CWC_DATE_CALENDAR(cwc_agenda_calendar(CWC_AGENDA(agenda)));gboolean expected[32]={0};
  if(a) {if(zone!=2) expected[1]=1;if(zone!=1) expected[2]=1;expected[5]=1;}if(b) expected[7]=1;expected[10]=1;
  gint64 until=g_get_monotonic_time()+20*G_USEC_PER_SEC;gboolean ready=FALSE;
  do {pump();ready=TRUE;for(guint day=1;day<=31;day++) if(cwc_date_calendar_get_day_is_marked(cal,day)!=expected[day]) ready=FALSE;}while(!ready && g_get_monotonic_time()<until);
  g_assert_true(ready);
  for(guint day=1;day<=31;day++) {
    cwc_date_calendar_select_day(cal,day);pump();
    gboolean cross=a && ((day==1 && zone!=2) || (day==2 && zone!=1)),all=a && day==5,second=b && day==7,local=day==10;
    g_assert_cmpint(has(agenda,"Cross midnight A"),==,cross);g_assert_cmpint(has(agenda,"All day A"),==,all);g_assert_cmpint(has(agenda,"Visible B"),==,second);g_assert_cmpint(has(agenda,"Independent local"),==,local);
    g_assert_cmpuint(rows(agenda),==,(guint)cross+all+second+local);
    g_assert_cmpint(cwc_date_calendar_get_day_is_marked(cal,day),==,rows(agenda)>0);
  }
  g_test_message("31 date marks and exact event lists agree: %s",label);
}
static void workflow(void) {
  const gchar *url=g_getenv("CWC_TEST_DAV_URL");g_assert_nonnull(url);
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) account=cwc_account_create(registry,"Agenda account",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error);g_assert_no_error(error);
  g_autoptr(CwcDavCatalog) catalog=cwc_dav_catalog_load(registry,account,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(catalog->homes->len,>,0);
  g_autofree gchar *second_url=cwc_dav_collection_create(registry,account,catalog->homes->pdata[0],"Second agenda calendar","","#cc4466",E_WEBDAV_RESOURCE_SUPPORTS_EVENTS,NULL,&error);g_assert_no_error(error);g_assert_nonnull(second_url);
  g_assert_true(cwc_dav_sources_refresh(registry,account,NULL,&error));g_assert_no_error(error);
  g_autoptr(ESource) a=child(registry,account,url),b=child(registry,account,second_url),local=cwc_calendar_create_local(registry,"Independent local",NULL,&error);g_assert_no_error(error);
  g_autoptr(ECalClient) ca=cwc_calendar_connect(a,NULL,&error);g_assert_no_error(error);g_autoptr(ECalClient) cb=cwc_calendar_connect(b,NULL,&error);g_assert_no_error(error);g_autoptr(ECalClient) cl=cwc_calendar_connect(local,NULL,&error);g_assert_no_error(error);
  save(ca,"Cross midnight A","2026-03-01T23:30:00Z","2026-03-02T00:30:00Z");save(cb,"Visible B","2026-03-07T12:00:00Z","2026-03-07T13:00:00Z");save(cl,"Independent local","2026-03-10T12:00:00Z","2026-03-10T13:00:00Z");
  g_autoptr(ICalComponent) all=i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:agenda-all-day\r\nDTSTAMP:20260101T000000Z\r\nDTSTART;VALUE=DATE:20260305\r\nDTEND;VALUE=DATE:20260306\r\nSUMMARY:All day A\r\nEND:VEVENT\r\n");g_assert_true(cwc_calendar_save(ca,all,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  GtkWidget *window=gtk_window_new(GTK_WINDOW_TOPLEVEL),*agenda=cwc_agenda_new(NULL);gtk_container_add(GTK_CONTAINER(window),agenda);cwc_agenda_set_timezone(CWC_AGENDA(agenda),"UTC");CwcDateCalendar *cal=CWC_DATE_CALENDAR(cwc_agenda_calendar(CWC_AGENDA(agenda)));cwc_date_calendar_select_month(cal,2,2026);cwc_date_calendar_select_day(cal,1);gtk_widget_show_all(window);
  g_assert_false(cwc_date_calendar_get_display_options(cal)&GTK_CALENDAR_SHOW_DETAILS);g_assert_cmpint(cwc_date_calendar_get_detail_height_rows(cal),==,0);
  verify(agenda,0,TRUE,TRUE,"UTC all calendars");visible(b,FALSE);verify(agenda,0,TRUE,FALSE,"hidden B");
  cwc_agenda_set_timezone(CWC_AGENDA(agenda),"America/New_York");verify(agenda,1,TRUE,FALSE,"New York hidden B");visible(b,TRUE);verify(agenda,1,TRUE,TRUE,"New York restored B");
  e_source_set_enabled(account,FALSE);persist(account);verify(agenda,1,FALSE,FALSE,"disabled account, local remains");e_source_set_enabled(account,TRUE);persist(account);verify(agenda,1,TRUE,TRUE,"enabled account restored");
  cwc_agenda_set_timezone(CWC_AGENDA(agenda),"Asia/Tokyo");verify(agenda,2,TRUE,TRUE,"Tokyo shifts midnight event and preserves DATE");visible(a,FALSE);verify(agenda,2,FALSE,TRUE,"hidden A");visible(b,FALSE);verify(agenda,2,FALSE,FALSE,"both remote calendars hidden");
  visible(a,TRUE);visible(b,TRUE);cwc_agenda_set_timezone(CWC_AGENDA(agenda),"UTC");verify(agenda,0,TRUE,TRUE,"UTC restored");
  cwc_date_calendar_select_day(cal,5);pump();const gchar *directory=g_getenv("CWC_TEST_ARTIFACTS");if(directory) {g_autofree gchar *path=g_build_filename(directory,"agenda-filters-dots.png",NULL);gint w,h;gtk_window_get_size(GTK_WINDOW(window),&w,&h);g_autoptr(GdkPixbuf) pixels=cwc_test_pixbuf_from_window(gtk_widget_get_window(window),0,0,w,h);g_assert_true(gdk_pixbuf_save(pixels,path,"png",NULL,NULL));}
  gtk_widget_destroy(window);pump();g_assert_true(cwc_dav_collection_delete(registry,account,second_url,NULL,&error));g_assert_no_error(error);g_assert_true(e_source_remove_sync(account,NULL,&error));g_assert_no_error(error);g_autoptr(ESource) saved_local=e_source_registry_ref_source(registry,e_source_get_uid(local));g_assert_nonnull(saved_local);g_assert_true(e_source_remove_sync(saved_local,NULL,&error));g_assert_no_error(error);
}
int main(int argc,char **argv) {gtk_test_init(&argc,&argv,NULL);g_test_add_func("/agenda-filters/account-calendar-timezone",workflow);return g_test_run();}
