/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/event-tooltip.h"
#include "screenshot.h"
#include <string.h>
static GtkWidget *named(GtkWidget *widget,const gchar *name) {
  if(!g_strcmp0(gtk_widget_get_name(widget),name)) return widget;
  if(GTK_IS_CONTAINER(widget)) {GList *children=gtk_container_get_children(GTK_CONTAINER(widget));GtkWidget *found=NULL;for(GList *it=children;it && !found;it=it->next) found=named(it->data,name);g_list_free(children);return found;}return NULL;
}
static const gchar *text(GtkWidget *root,const gchar *name) {GtkWidget *label=named(root,name);g_assert_nonnull(label);return gtk_label_get_text(GTK_LABEL(label));}
static void pump(void) {gint64 until=g_get_monotonic_time()+100000;do {while(gtk_events_pending()) gtk_main_iteration();g_usleep(1000);}while(g_get_monotonic_time()<until);}
static void rich(void) {
  g_autoptr(GDateTime) start=g_date_time_new_utc(2026,11,25,9,0,0),end=g_date_time_add_minutes(start,90);
  g_autoptr(ICalComponent) component=cwc_event_build("Design <review> & priorities",start,end,FALSE,NULL);
  i_cal_component_set_uid(component,"private-event-identifier");i_cal_component_set_location(component,"Room 301 · North building");
  GString *notes=g_string_new("<b>Plain notes</b>\nCheck the timeline and agree on the next release. ");for(guint i=0;i<30;i++) g_string_append(notes,"Review the remaining details. ");i_cal_component_set_description(component,notes->str);g_string_free(notes,TRUE);
  g_autoptr(CwcEvent) event=cwc_event_new("private-calendar",component,g_date_time_to_unix(start),g_date_time_to_unix(end));
  CwcCalendar calendar={.name="Work & planning",.color="#3584e4",.writable=TRUE};g_autoptr(GTimeZone) zone=g_time_zone_new_utc();
  for(guint dark=0;dark<2;dark++) {
    g_object_set(gtk_settings_get_default(),"gtk-theme-name","Adwaita","gtk-application-prefer-dark-theme",dark,NULL);
    GtkWidget *window=gtk_window_new(GTK_WINDOW_TOPLEVEL),*card=cwc_event_tooltip_create(event,&calendar,zone);gtk_window_set_decorated(GTK_WINDOW(window),FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(window),"tooltip");gtk_container_add(GTK_CONTAINER(window),card);gtk_widget_show_all(window);pump();
    g_assert_cmpstr(text(card,"event-tooltip-title"),==,"Design <review> & priorities");g_assert_false(gtk_label_get_use_markup(GTK_LABEL(named(card,"event-tooltip-title"))));
    g_assert_cmpstr(text(card,"event-tooltip-calendar"),==,"Work & planning");g_assert_cmpstr(text(card,"event-tooltip-location"),==,"Room 301 · North building");
    g_assert_true(g_str_has_suffix(text(card,"event-tooltip-notes"),"…"));g_assert_cmpint(gtk_label_get_lines(GTK_LABEL(named(card,"event-tooltip-notes"))),==,3);
    g_assert_nonnull(strstr(text(card,"event-tooltip-time"),"09:00 – 10:30"));g_assert_cmpstr(text(card,"event-tooltip-duration"),==,"1 h 30 min");
    g_assert_null(named(card,"event-tooltip-state"));g_assert_null(strstr(atk_object_get_description(gtk_widget_get_accessible(card)),"private-event-identifier"));
    gint width=0,height=0;gtk_window_get_size(GTK_WINDOW(window),&width,&height);g_assert_cmpint(width,<,440);g_assert_cmpint(height,<,360);
    if(g_getenv("CWC_TEST_ARTIFACT_DIR")) {g_autofree gchar *path=g_build_filename(g_getenv("CWC_TEST_ARTIFACT_DIR"),dark ? "event-tooltip-dark.png":"event-tooltip-light.png",NULL);g_autoptr(GdkPixbuf) picture=cwc_test_pixbuf_from_window(gtk_widget_get_window(window),0,0,width,height);g_assert_true(gdk_pixbuf_save(picture,path,"png",NULL,NULL));}
    gtk_widget_destroy(window);pump();
  }
}
static void date_and_dst(void) {
  g_autoptr(ICalComponent) comp=i_cal_component_new_from_string("BEGIN:VEVENT\r\nUID:date-preview\r\nDTSTAMP:20260101T000000Z\r\nDTSTART;VALUE=DATE:20261125\r\nDTEND;VALUE=DATE:20261128\r\nSUMMARY:Trip\r\nEND:VEVENT\r\n");
  g_autoptr(CwcEvent) event=cwc_event_new("local",comp,1795564800,1795824000);CwcCalendar calendar={.name="Personal",.color="#18a080",.writable=FALSE};
  GtkWidget *card=cwc_event_tooltip_create(event,&calendar,NULL);g_object_ref_sink(card);g_autoptr(GDateTime) first=g_date_time_new_utc(2026,11,25,0,0,0),last=g_date_time_new_utc(2026,11,27,0,0,0),exclusive=g_date_time_new_utc(2026,11,28,0,0,0);
  g_autofree gchar *a=g_date_time_format(first,"%x"),*b=g_date_time_format(last,"%x"),*c=g_date_time_format(exclusive,"%x");g_assert_nonnull(strstr(text(card,"event-tooltip-time"),a));g_assert_nonnull(strstr(text(card,"event-tooltip-time"),b));g_assert_null(strstr(text(card,"event-tooltip-time"),c));g_assert_cmpstr(text(card,"event-tooltip-duration"),==,"3 days");g_assert_cmpstr(text(card,"event-tooltip-state"),==,"Read-only calendar");gtk_widget_destroy(card);g_object_unref(card);
  g_autoptr(GDateTime) start=g_date_time_new_from_iso8601("2026-11-01T05:30:00Z",NULL),end=g_date_time_new_from_iso8601("2026-11-01T06:30:00Z",NULL);
  g_autoptr(ICalComponent) timed=cwc_event_build("Clock change",start,end,FALSE,NULL);g_autoptr(CwcEvent) repeated=cwc_event_new("local",timed,g_date_time_to_unix(start),g_date_time_to_unix(end));g_autoptr(GTimeZone) zone=g_time_zone_new_identifier("America/New_York");
  card=cwc_event_tooltip_create(repeated,&calendar,zone);g_object_ref_sink(card);g_assert_nonnull(strstr(text(card,"event-tooltip-time"),"-0400"));g_assert_nonnull(strstr(text(card,"event-tooltip-time"),"-0500"));g_assert_nonnull(strstr(text(card,"event-tooltip-zone"),"America/New_York"));g_assert_null(named(card,"event-tooltip-notes"));gtk_widget_destroy(card);g_object_unref(card);
}
static void hover(void) {
  g_autoptr(GDateTime) start=g_date_time_new_utc(2026,11,25,9,0,0),end=g_date_time_add_hours(start,1);
  g_autoptr(ICalComponent) component=cwc_event_build("Hover preview",start,end,FALSE,NULL);
  g_autoptr(CwcEvent) event=cwc_event_new("local",component,g_date_time_to_unix(start),g_date_time_to_unix(end));CwcCalendar calendar={.name="Personal",.writable=TRUE};
  GtkWidget *window=gtk_window_new(GTK_WINDOW_TOPLEVEL),*button=gtk_button_new_with_label("Hover preview");gtk_container_add(GTK_CONTAINER(window),button);gtk_window_move(GTK_WINDOW(window),80,80);gtk_window_set_default_size(GTK_WINDOW(window),300,80);
  cwc_event_tooltip_attach(button,event,&calendar,NULL);cwc_event_tooltip_attach(button,event,&calendar,NULL);gtk_widget_show_all(window);pump();
  GdkDisplay *display=gtk_widget_get_display(window);GdkDevice *pointer=gdk_seat_get_pointer(gdk_display_get_default_seat(display));gint x=0,y=0;
  gdk_window_get_origin(gtk_widget_get_window(window),&x,&y);gdk_device_warp(pointer,gtk_widget_get_screen(window),x+80,y+30);gdk_display_sync(display);
  gboolean found=FALSE;gint64 until=g_get_monotonic_time()+3*G_USEC_PER_SEC;
  while(!found && g_get_monotonic_time()<until) {
    pump();GList *windows=gtk_window_list_toplevels();
    for(GList *it=windows;it && !found;it=it->next) {GtkWidget *card=named(it->data,"event-tooltip");if(card && gtk_widget_get_mapped(it->data)) {g_assert_cmpstr(text(card,"event-tooltip-title"),==,"Hover preview");found=TRUE;}}
    g_list_free(windows);
  }
  g_assert_true(found);gtk_widget_destroy(window);pump();
}
int main(int argc,char **argv) {gtk_test_init(&argc,&argv,NULL);g_test_add_func("/event-tooltip/native-hover",hover);g_test_add_func("/event-tooltip/rich-and-bounded",rich);g_test_add_func("/event-tooltip/date-and-dst",date_and_dst);return g_test_run();}
