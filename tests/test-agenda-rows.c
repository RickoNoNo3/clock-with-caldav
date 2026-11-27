/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "app/date-calendar.h"
#include "config.h"
#include "screenshot.h"
#include "app/agenda.h"
#include <locale.h>
#include <libintl.h>
#include <string.h>
static gboolean zh;
static void pump(void) {while(g_main_context_iteration(NULL,FALSE));g_usleep(1000);}
static GtkWidget *row(GtkWidget *widget,const gchar *title) {
  CwcEvent *event=g_object_get_data(G_OBJECT(widget),"event");if(event && !g_strcmp0(i_cal_component_get_summary(event->component),title)) return widget;
  if(GTK_IS_CONTAINER(widget)) {GList *children=gtk_container_get_children(GTK_CONTAINER(widget));GtkWidget *found=NULL;for(GList *it=children;it && !found;it=it->next) found=row(it->data,title);g_list_free(children);return found;}return NULL;
}
static void loaded(GtkWidget *widget G_GNUC_UNUSED,guint *count) {(*count)++;}
static void wait_loaded(guint *count,guint before) {gint64 until=g_get_monotonic_time()+15*G_USEC_PER_SEC;while(*count<=before && g_get_monotonic_time()<until) pump();g_assert_cmpuint(*count,>,before);}
static void save(ECalClient *client,const gchar *data) {g_autoptr(GError) error=NULL;g_autoptr(ICalComponent) component=i_cal_component_new_from_string(data);g_assert_nonnull(component);g_assert_true(cwc_calendar_save(client,component,TRUE,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);}
static void text(GtkWidget *agenda,const gchar *title,const gchar *english,const gchar *chinese) {
  GtkWidget *button=row(agenda,title);g_assert_nonnull(button);g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(button)),==,zh ? chinese:english);
  CwcEvent *event=g_object_get_data(G_OBJECT(button),"event");g_assert_nonnull(event);g_assert_cmpstr(i_cal_component_get_summary(event->component),==,title);
  g_autofree gchar *tip=gtk_widget_get_tooltip_text(button);g_assert_nonnull(strstr(tip,title));g_assert_nonnull(strstr(tip,"Agenda rows"));
}
static void range(GtkWidget *agenda,const gchar *title,const gchar *from,const gchar *to,gboolean all_day) {
  g_autoptr(GDateTime) a=g_date_time_new_from_iso8601(from,NULL),b=g_date_time_new_from_iso8601(to,NULL);
  g_autofree gchar *start=g_date_time_format(a,all_day ? "%x":"%x %X %Z"),*end=g_date_time_format(b,all_day ? "%x":"%x %X %Z");
  g_autofree gchar *tip=gtk_widget_get_tooltip_text(row(agenda,title));g_assert_nonnull(strstr(tip,start));g_assert_nonnull(strstr(tip,end));
}
static void shot(GtkWidget *window,const gchar *name) {
  const gchar *dir=g_getenv("CWC_TEST_ARTIFACTS");if(!dir) return;for(guint i=0;i<150;i++) pump();gint w,h;gtk_window_get_size(GTK_WINDOW(window),&w,&h);g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(gtk_widget_get_window(window),0,0,w,h);g_autofree gchar *path=g_build_filename(dir,name,NULL);g_assert_true(gdk_pixbuf_save(image,path,"png",NULL,NULL));
}
static void workflow(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);const gchar *url=g_getenv("CWC_TEST_DAV_URL");
  g_autoptr(ESource) source=url ? cwc_calendar_create_dav(registry,"Agenda rows",url,g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error):cwc_calendar_create_local(registry,"Agenda rows",NULL,&error);g_assert_no_error(error);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);
  const gchar *events[]={
    "BEGIN:VEVENT\r\nUID:rows-timed\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20260301T090000Z\r\nDTEND:20260301T100000Z\r\nSUMMARY:Timed\r\nEND:VEVENT\r\n",
    "BEGIN:VEVENT\r\nUID:rows-all\r\nDTSTAMP:20260101T000000Z\r\nDTSTART;VALUE=DATE:20260301\r\nDTEND;VALUE=DATE:20260302\r\nSUMMARY:All day\r\nEND:VEVENT\r\n",
    "BEGIN:VEVENT\r\nUID:rows-span\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20260301T230000Z\r\nDTEND:20260303T010000Z\r\nSUMMARY:Span\r\nEND:VEVENT\r\n",
    "BEGIN:VEVENT\r\nUID:rows-midnight\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20260301T200000Z\r\nDTEND:20260302T000000Z\r\nSUMMARY:Midnight end\r\nEND:VEVENT\r\n",
    "BEGIN:VEVENT\r\nUID:rows-boundary\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20260228T200000Z\r\nDTEND:20260302T000000Z\r\nSUMMARY:Boundary\r\nEND:VEVENT\r\n",
    "BEGIN:VEVENT\r\nUID:rows-date-span\r\nDTSTAMP:20260101T000000Z\r\nDTSTART;VALUE=DATE:20260301\r\nDTEND;VALUE=DATE:20260304\r\nSUMMARY:Date span\r\nEND:VEVENT\r\n",
    "BEGIN:VEVENT\r\nUID:rows-repeat\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20260301T120000Z\r\nDTEND:20260301T130000Z\r\nRRULE:FREQ=DAILY;COUNT=4\r\nEXDATE:20260302T120000Z\r\nSUMMARY:Repeat\r\nEND:VEVENT\r\n",
    "BEGIN:VEVENT\r\nUID:rows-date-repeat\r\nDTSTAMP:20260101T000000Z\r\nDTSTART;VALUE=DATE:20260301\r\nDTEND;VALUE=DATE:20260302\r\nRRULE:FREQ=DAILY;COUNT=2\r\nSUMMARY:Date repeat\r\nEND:VEVENT\r\n",
    "BEGIN:VEVENT\r\nUID:rows-rdate\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20260301T110000Z\r\nDTEND:20260301T113000Z\r\nRDATE:20260304T110000Z\r\nSUMMARY:RDATE\r\nEND:VEVENT\r\n"};
  for(guint i=0;i<G_N_ELEMENTS(events);i++) save(client,events[i]);
  g_autoptr(GDateTime) begin=g_date_time_new_utc(2026,3,1,0,0,0),end=g_date_time_new_utc(2026,3,5,0,0,0);
  g_autoptr(GPtrArray) instances=cwc_calendar_query(client,g_date_time_to_unix(begin),g_date_time_to_unix(end),NULL,&error);g_assert_no_error(error);CwcEvent *third=NULL;
  for(guint i=0;i<instances->len;i++) {CwcEvent *ev=instances->pdata[i];if(!g_strcmp0(i_cal_component_get_summary(ev->component),"Repeat")) {g_autoptr(GDateTime) date=g_date_time_new_from_unix_utc(ev->start);if(g_date_time_get_day_of_month(date)==3) third=ev;}}
  g_assert_nonnull(third);g_autoptr(ICalComponent) moved=cwc_calendar_prepare_edit(client,third->component,E_CAL_OBJ_MOD_THIS,NULL,&error);g_assert_no_error(error);i_cal_component_set_summary(moved,"Moved repeat");g_assert_true(cwc_component_set_times(moved,"2026-03-03 15:00:00","2026-03-03 16:00:00","UTC",FALSE,&error));g_assert_no_error(error);g_assert_true(cwc_calendar_save(client,moved,FALSE,E_CAL_OBJ_MOD_THIS,NULL,&error));g_assert_no_error(error);
  GtkWidget *window=gtk_window_new(GTK_WINDOW_TOPLEVEL),*agenda=cwc_agenda_new(NULL);gtk_container_add(GTK_CONTAINER(window),agenda);CwcDateCalendar *cal=CWC_DATE_CALENDAR(cwc_agenda_calendar(CWC_AGENDA(agenda)));
  g_autoptr(GDateTime) today=g_date_time_new_now_local();guint year,month,day;cwc_date_calendar_get_date(cal,&year,&month,&day);g_assert_cmpuint(year,==,g_date_time_get_year(today));g_assert_cmpuint(month+1,==,g_date_time_get_month(today));g_assert_cmpuint(day,==,g_date_time_get_day_of_month(today));
  cwc_agenda_set_timezone(CWC_AGENDA(agenda),"UTC");cwc_date_calendar_select_month(cal,2,2026);cwc_date_calendar_select_day(cal,1);guint count=0;g_signal_connect(agenda,"calendar-loaded",G_CALLBACK(loaded),&count);gtk_widget_show_all(window);wait_loaded(&count,0);
  text(agenda,"Timed","09:00:00  Timed","09时00分00秒  Timed");text(agenda,"All day","All day","All day");
  text(agenda,"Span","23:00:00  Span\nContinues tomorrow","23时00分00秒  Span\n延续至明日");text(agenda,"Midnight end","20:00:00  Midnight end","20时00分00秒  Midnight end");
  text(agenda,"Boundary","Until end of day  Boundary\nFrom previous day","至当日结束  Boundary\n从前日延续");
  text(agenda,"Repeat","12:00:00  Repeat","12时00分00秒  Repeat");text(agenda,"Date repeat","Date repeat","Date repeat");text(agenda,"RDATE","11:00:00  RDATE","11时00分00秒  RDATE");
  range(agenda,"Timed","2026-03-01T09:00:00Z","2026-03-01T10:00:00Z",FALSE);
  range(agenda,"Span","2026-03-01T23:00:00Z","2026-03-03T01:00:00Z",FALSE);
  range(agenda,"Date span","2026-03-01T00:00:00Z","2026-03-03T00:00:00Z",TRUE);
  range(agenda,"Boundary","2026-02-28T20:00:00Z","2026-03-02T00:00:00Z",FALSE);
  shot(window,zh ? "agenda-rows-first-zh.png":"agenda-rows-first.png");
  cwc_date_calendar_select_day(cal,2);pump();text(agenda,"Span","Continues  Span\nFrom previous day · Continues tomorrow","持续日程  Span\n从前日延续 · 延续至明日");text(agenda,"Date span","Date span\nFrom previous day · Continues tomorrow","Date span\n从前日延续 · 延续至明日");g_assert_null(row(agenda,"Timed"));g_assert_null(row(agenda,"All day"));g_assert_null(row(agenda,"Midnight end"));g_assert_null(row(agenda,"Boundary"));g_assert_null(row(agenda,"Repeat"));g_assert_null(row(agenda,"Moved repeat"));g_assert_null(row(agenda,"RDATE"));text(agenda,"Date repeat","Date repeat","Date repeat");
  shot(window,zh ? "agenda-rows-middle-zh.png":"agenda-rows-middle.png");
  cwc_date_calendar_select_day(cal,3);pump();text(agenda,"Span","Until 01:00:00  Span\nFrom previous day","至 01时00分00秒  Span\n从前日延续");text(agenda,"Moved repeat","15:00:00  Moved repeat","15时00分00秒  Moved repeat");g_autofree gchar *rid=cwc_component_rid(((CwcEvent *)g_object_get_data(G_OBJECT(row(agenda,"Moved repeat")),"event"))->component);g_assert_nonnull(rid);g_assert_null(row(agenda,"Repeat"));g_assert_null(row(agenda,"Date repeat"));
  range(agenda,"Moved repeat","2026-03-03T15:00:00Z","2026-03-03T16:00:00Z",FALSE);
  cwc_date_calendar_select_day(cal,4);pump();g_assert_null(row(agenda,"Span"));g_assert_null(row(agenda,"Date span"));text(agenda,"Repeat","12:00:00  Repeat","12时00分00秒  Repeat");text(agenda,"RDATE","11:00:00  RDATE","11时00分00秒  RDATE");
  cwc_date_calendar_select_day(cal,5);pump();g_assert_null(row(agenda,"Repeat"));g_assert_null(row(agenda,"RDATE"));
  gtk_widget_destroy(window);pump();g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(source));g_assert_nonnull(registered);g_assert_true(e_source_remove_sync(registered,NULL,&error));g_assert_no_error(error);
  g_test_message("Today, five selected dates, timed/DATE spans, exclusive midnight, RRULE/EXDATE/detached and RDATE labels verified");
}
static GdkPixbuf *calendar_image(GtkWidget *calendar) {
  gtk_container_check_resize(GTK_CONTAINER(gtk_widget_get_toplevel(calendar)));
  gint width=gtk_widget_get_allocated_width(calendar),height=gtk_widget_get_allocated_height(calendar);
  cairo_surface_t *surface=cairo_image_surface_create(CAIRO_FORMAT_ARGB32,width,height);cairo_t *cr=cairo_create(surface);
  gtk_widget_draw(calendar,cr);cairo_destroy(cr);GdkPixbuf *image=gdk_pixbuf_get_from_surface(surface,0,0,width,height);cairo_surface_destroy(surface);return image;
}
static void dot_spacing(void) {
  GtkSettings *settings=gtk_settings_get_default();g_autofree gchar *old_font=NULL,*old_theme=NULL;gboolean old_dark=FALSE;
  g_object_get(settings,"gtk-font-name",&old_font,"gtk-theme-name",&old_theme,"gtk-application-prefer-dark-theme",&old_dark,NULL);
  const gchar *fonts[]={"Sans 10","Sans 10","Sans 16","Sans 16"};
  for(guint mode=0;mode<4;mode++) {
    g_object_set(settings,"gtk-theme-name","Adwaita","gtk-font-name",fonts[mode],"gtk-application-prefer-dark-theme",mode!=0,NULL);
    GtkWidget *agenda=cwc_agenda_new("UTC");g_object_ref_sink(agenda);
    GtkWidget *calendar=cwc_agenda_calendar(CWC_AGENDA(agenda));g_object_ref(calendar);gtk_container_remove(GTK_CONTAINER(gtk_widget_get_parent(calendar)),calendar);
    g_signal_handlers_disconnect_by_data(calendar,agenda);gtk_widget_destroy(agenda);
    GtkWidget *window=gtk_window_new(GTK_WINDOW_TOPLEVEL);gtk_container_add(GTK_CONTAINER(window),calendar);
    cwc_date_calendar_select_month(CWC_DATE_CALENDAR(calendar),10,2026);cwc_date_calendar_set_display_options(CWC_DATE_CALENDAR(calendar),GTK_CALENDAR_SHOW_HEADING|GTK_CALENDAR_SHOW_DAY_NAMES|(mode==3 ? GTK_CALENDAR_SHOW_WEEK_NUMBERS:0));
    gtk_widget_set_direction(calendar,mode==3 ? GTK_TEXT_DIR_RTL:GTK_TEXT_DIR_LTR);gtk_widget_show_all(window);
    gint64 until=g_get_monotonic_time()+150000;while(g_get_monotonic_time()<until) pump();
    for(guint selected=0;selected<2;selected++) {
      cwc_date_calendar_unmark_day(CWC_DATE_CALENDAR(calendar),25);cwc_date_calendar_select_day(CWC_DATE_CALENDAR(calendar),selected ? 25:0);pump();
      g_autoptr(GdkPixbuf) before=calendar_image(calendar);cwc_date_calendar_mark_day(CWC_DATE_CALENDAR(calendar),25);pump();g_autoptr(GdkPixbuf) after=calendar_image(calendar);
      gint height=gdk_pixbuf_get_height(after),width=gdk_pixbuf_get_width(after),stride=gdk_pixbuf_get_rowstride(after),channels=gdk_pixbuf_get_n_channels(after);
      const guchar *a=gdk_pixbuf_get_pixels(before),*b=gdk_pixbuf_get_pixels(after);g_autofree gboolean *rows=g_new0(gboolean,height);
      for(gint y=0;y<height;y++) for(gint x=0;x<width;x++) for(gint c=0;c<3;c++) if(ABS((gint)a[y*stride+x*channels+c]-(gint)b[y*stride+x*channels+c])>3) rows[y]=TRUE;
      gint last=height-1;while(last>=0 && !rows[last]) last--;g_assert_cmpint(last,>=,0);
      gint top=last;while(top>0 && rows[top-1]) top--;
      gint number=top-1;while(number>=0 && !rows[number]) number--;
      g_test_message("Calendar mode %u selected %u: marker %d px, number gap %d px",mode,selected,last-top+1,top-number-1);
      g_assert_cmpint(last-top+1,>=,4);g_assert_cmpint(last-top+1,<=,7);g_assert_cmpint(number,>=,0);g_assert_cmpint(top-number-1,>=,2);
      const gchar *directory=g_getenv("CWC_TEST_ARTIFACTS");if(directory && selected) {g_autofree gchar *filename=g_strdup_printf("agenda-dot-spacing-%u.png",mode),*path=g_build_filename(directory,filename,NULL);g_assert_true(gdk_pixbuf_save(after,path,"png",NULL,NULL));}
    }
    gtk_widget_destroy(window);g_object_unref(calendar);gtk_widget_destroy(agenda);g_object_unref(agenda);pump();
  }
  g_object_set(settings,"gtk-theme-name",old_theme,"gtk-font-name",old_font,"gtk-application-prefer-dark-theme",old_dark,NULL);
}
int main(int argc,char **argv) {gtk_test_init(&argc,&argv,NULL);if(g_getenv("CWC_TEST_LOCALEDIR")) {g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain(GETTEXT_PACKAGE,g_getenv("CWC_TEST_LOCALEDIR"));bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");textdomain(GETTEXT_PACKAGE);zh=TRUE;}g_test_add_func("/agenda-rows/types-and-selected-date",workflow);g_test_add_func("/agenda-rows/dot-spacing",dot_spacing);return g_test_run();}
