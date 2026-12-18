/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/date-calendar.h"
#include "calendar/preferences.h"
#include "app/window.h"
#include "app/event-tooltip.h"
#include "app/accounts.h"
#include "app/calendar-selector.h"
#include "app/pending.h"
#include "app/search.h"
#include "app/import.h"
#include "app/export.h"
#include "calendar/search.h"
#include "calendar/layout.h"
#include "calendar/pending-watch.h"
#include "calendar/watch.h"
#include "calendar/placement.h"
#include "i18n.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
struct _CwcWindow {
  GtkApplicationWindow parent;
  GtkWidget *content, *title, *search, *status, *views, *layout, *picker, *date_popup, *import_button, *export_button, *search_bar, *loading, *spinner, *status_details, *status_accounts;
  GtkWidget *stack,*toolbar,*navigation_old;
  GDateTime *navigation_date,*navigation_range;
  gboolean navigation_busy,navigation_starting,navigation_notify;
  gint navigation_direction;
  guint navigation_finish;
  GtkWidget *view_buttons[4], *day_headers, *time_gutter, *header_scroll, *calendar_selector, *date_input, *date_error, *date_scroll;
  /* UTC midnight anchors carry calendar fields, not display instants. */
  GDateTime *date, *range_start, *new_event_date;
  GDateTime *current_day;
  guint clock_timer, panel_watch;
  gboolean new_event_all_day, date_focus_pending;
  CwcSnapshot *snapshot;
  GCancellable *cancel;
  CwcPendingWatch *watch; CwcCalendarWatch *live;
  GWeakRef range_search;
  guint generation, days, drag_scroll, interaction_check, timeline_resize;
  gint drag_y;
  gint64 release_until;
  double scroll_position, horizontal_position, minute_scale;
  guint loading_delay,period_timer;
  gint period_direction;
  GtkWidget *drag_source;
  gboolean restore_scroll;
  gboolean context_menu_active;
  gboolean destroyed,drag_active,pointer_active,physical_hold,live_dirty;
  gchar *open_calendar, *open_uid, *open_rid, *open_pending;
  gint layout_width, focus_minute, timeline_gutter;
  gchar *focus_calendar, *focus_uid, *focus_rid;
  gboolean focus_pending,location_missing,timeline_has_hbar,date_setting;
};
G_DEFINE_TYPE(CwcWindow, cwc_window, GTK_TYPE_APPLICATION_WINDOW)
static void refresh(CwcWindow *self);
static gboolean render(CwcWindow *self);
static void queue_timeline_layout(CwcWindow *self);
static void load_drag_period(CwcWindow *self);
static void drag_period_render(CwcWindow *self);
static void finish_navigation(CwcWindow *self);
static void timeline_font(GtkWidget *widget,CwcWindow *self) {
  /* Inherited GTK fonts can settle after the settings notification. */
  const PangoFontDescription *font=pango_context_get_font_description(gtk_widget_get_pango_context(widget));
  gchar *description=pango_font_description_to_string(font);
  if(g_strcmp0(description,g_object_get_data(G_OBJECT(widget),"timeline-font"))) {
    g_object_set_data_full(G_OBJECT(widget),"timeline-font",description,g_free);queue_timeline_layout(self);
  } else g_free(description);
}

static void click_released(CwcWindow *self) {
  gint delay=0; g_object_get(gtk_widget_get_settings(GTK_WIDGET(self)),"gtk-double-click-time",&delay,NULL);
  self->release_until=g_get_monotonic_time()+(gint64)MAX(0,delay)*1000;
  self->physical_hold=FALSE;
}
/* Preserve an open event list and its snapshot until the list closes. */
static gboolean event_list_open(GtkWidget *widget) {
  if(GTK_IS_MENU_BUTTON(widget)) {
    GtkPopover *popover=gtk_menu_button_get_popover(GTK_MENU_BUTTON(widget));
    if(popover && gtk_widget_get_visible(GTK_WIDGET(popover))) return TRUE;
  }
  if(GTK_IS_CONTAINER(widget)) {
    GList *children=gtk_container_get_children(GTK_CONTAINER(widget));gboolean open=FALSE;
    for(GList *it=children;it && !open;it=it->next) open=event_list_open(it->data);
    g_list_free(children);return open;
  }
  return FALSE;
}
static gboolean interaction_active(CwcWindow *self) {
  if(self->destroyed) return FALSE;
  if(self->navigation_busy || self->context_menu_active || self->drag_active || self->pointer_active || (self->content && event_list_open(self->content))) return TRUE;
  GdkWindow *window=gtk_widget_get_window(GTK_WIDGET(self)); if(!window) return FALSE;
  GdkSeat *seat=gdk_display_get_default_seat(gdk_window_get_display(window));
  GdkDevice *pointer=seat ? gdk_seat_get_pointer(seat) : NULL; if(!pointer) return FALSE;
  gint x=0,y=0; GdkModifierType state=0;
  /* The display server can have the press before GTK dispatches its handler. */
  gdk_window_get_device_position(window,pointer,&x,&y,&state);
  if(!(state & GDK_BUTTON1_MASK)) {
    if(self->physical_hold) {
      /* Keep the target window through the release between two clicks. */
      click_released(self);
    }
    return g_get_monotonic_time()<self->release_until;
  }
  if(x>=0 && y>=0 && x<gtk_widget_get_allocated_width(GTK_WIDGET(self)) && y<gtk_widget_get_allocated_height(GTK_WIDGET(self))) { self->physical_hold=TRUE; self->release_until=0; }
  return self->physical_hold || g_get_monotonic_time()<self->release_until;
}
static gboolean interaction_finished(gpointer data) {
  CwcWindow *self=data;
  if(!self->destroyed && gtk_widget_get_mapped(GTK_WIDGET(self)) && interaction_active(self)) return G_SOURCE_CONTINUE;
  self->interaction_check=0;
  gboolean reload=self->live_dirty && !self->destroyed && gtk_widget_get_mapped(GTK_WIDGET(self));
  self->live_dirty=FALSE; if(reload) refresh(self);
  return G_SOURCE_REMOVE;
}
static void defer_updates(CwcWindow *self) {
  if(self->destroyed) return;
  self->live_dirty=TRUE;
  if(!self->interaction_check) self->interaction_check=g_timeout_add(50,interaction_finished,self);
}
static void stop_drag_scroll(CwcWindow *self) {
  if (self->drag_scroll) { g_source_remove(self->drag_scroll); self->drag_scroll = 0; }
}
/* The pointer stays in viewport coordinates while the layout content moves.
 * Rendering and window destruction cancel this non-owning timer. */
static gboolean scroll_drag(gpointer data) {
  CwcWindow *self = data;
  if (self->destroyed || !self->layout) { self->drag_scroll = 0; return G_SOURCE_REMOVE; }
  /* A physical release can precede GTK's drop event. Keep its viewport fixed. */
  GdkWindow *window=gtk_widget_get_window(self->layout);GdkSeat *seat=window ? gdk_display_get_default_seat(gdk_window_get_display(window)):NULL;GdkDevice *pointer=seat ? gdk_seat_get_pointer(seat):NULL;
  GdkModifierType state=0;gint px=0,py=0;if(window && pointer) gdk_window_get_device_position(window,pointer,&px,&py,&state);
  if(!(state & GDK_BUTTON1_MASK)) {self->drag_scroll=0;return G_SOURCE_REMOVE;}
  GtkAdjustment *adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(self->layout));
  gint height = gtk_widget_get_allocated_height(self->layout), edge = MIN(48, height / 4);
  double speed = self->drag_y < edge ? -(edge-self->drag_y) / 4.0 : self->drag_y > height-edge ? (self->drag_y-height+edge) / 4.0 : 0;
  double value = gtk_adjustment_get_value(adjustment);
  double next = CLAMP(value + speed, gtk_adjustment_get_lower(adjustment), MAX(gtk_adjustment_get_lower(adjustment), gtk_adjustment_get_upper(adjustment)-gtk_adjustment_get_page_size(adjustment)));
  if (!speed || next == value) { self->drag_scroll = 0; return G_SOURCE_REMOVE; }
  gtk_adjustment_set_value(adjustment, next); return G_SOURCE_CONTINUE;
}
static void stop_period(CwcWindow *self) {
  if(self->period_timer) {g_source_remove(self->period_timer);self->period_timer=0;}
  self->period_direction=0;
}
static gboolean turn_drag_period(gpointer data) {
  CwcWindow *self=data;
  if(self->destroyed || !self->drag_active || !self->layout || !self->period_direction) {self->period_timer=0;return G_SOURCE_REMOVE;}
  GdkWindow *window=gtk_widget_get_window(self->layout);GdkModifierType state=0;gint x=0,y=0;
  GdkDevice *pointer=gdk_seat_get_pointer(gdk_display_get_default_seat(gtk_widget_get_display(self->layout)));
  gdk_window_get_device_position(window,pointer,&x,&y,&state);
  if(!(state&GDK_BUTTON1_MASK)) {self->period_timer=0;return G_SOURCE_REMOVE;}
  load_drag_period(self);return G_SOURCE_CONTINUE;
}
static void drag_end(GtkWidget *widget G_GNUC_UNUSED, GdkDragContext *context G_GNUC_UNUSED, CwcWindow *self) { stop_drag_scroll(self); stop_period(self);g_clear_object(&self->drag_source); self->drag_active=FALSE; self->pointer_active=FALSE; if(self->live_dirty) { self->live_dirty=FALSE; refresh(self); } }
static void drag_leave(GtkWidget *widget, GdkDragContext *context G_GNUC_UNUSED, guint time G_GNUC_UNUSED, CwcWindow *self) {
  gtk_drag_unhighlight(widget);stop_drag_scroll(self);stop_period(self);
}
/* GTK may suggest COPY even for an unmodified drag within one application. */
static gboolean drag_motion(GtkWidget *widget,GdkDragContext *context,gint x,gint y,guint time,CwcWindow *self) {
  GtkWidget *source=gtk_drag_get_source_widget(context);
  CwcEvent *event=source ? g_object_get_data(G_OBJECT(source),"cwc-event"):NULL;
  if(!event || self->destroyed || self->navigation_busy) return FALSE;
  GdkModifierType state=gdk_keymap_get_modifier_state(gdk_keymap_get_for_display(gtk_widget_get_display(widget)));
  GdkDragAction action=state&GDK_CONTROL_MASK ? GDK_ACTION_COPY:GDK_ACTION_MOVE;
  CwcCalendar *calendar=cwc_snapshot_calendar(self->snapshot,event->calendar_uid);
  if(!calendar || event->pending_id || !(gdk_drag_context_get_actions(context)&action) ||
     (action==GDK_ACTION_MOVE && !calendar->writable)) action=0;
  gdk_drag_status(context,action,time);
  if(!action) {
    gtk_drag_unhighlight(widget);stop_drag_scroll(self);stop_period(self);
    return TRUE;
  }
  gtk_drag_highlight(widget);
  if(widget!=self->layout) return TRUE;
  gint height=gtk_widget_get_allocated_height(widget),width=gtk_widget_get_allocated_width(widget),edge=MIN(48,height/4);
  if(x<0 || x>=width || y<0 || y>=height) {stop_drag_scroll(self);stop_period(self);return TRUE;}
  CwcPlacement mode=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(source),"cwc-mode"));
  gint left=MAX(0,self->timeline_gutter-(gint)gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(widget))));
  gint direction=(mode==CWC_PLACE_MOVE || mode==CWC_PLACE_DATE || action==GDK_ACTION_COPY) ? (x>=width-28 ? 1:x>=left && x<left+28 ? -1:0):0;
  if(direction!=self->period_direction) {
    stop_period(self);self->period_direction=direction;
    if(direction) self->period_timer=g_timeout_add(700,turn_drag_period,self);
  }
  if(x+(gint)gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(widget)))<self->timeline_gutter || (y>=edge && y<=height-edge)) stop_drag_scroll(self);
  else {self->drag_y=y;if(!self->drag_scroll) self->drag_scroll=g_timeout_add(40,scroll_drag,self);}
  return TRUE;
}
static void reload(gpointer data) { refresh(CWC_WINDOW(data)); }
static void clear(GtkWidget *child, gpointer data G_GNUC_UNUSED) { gtk_widget_hide(child); gtk_widget_destroy(child); }
static void clear_location(CwcWindow *self) {
  g_clear_pointer(&self->focus_calendar, g_free); g_clear_pointer(&self->focus_uid, g_free); g_clear_pointer(&self->focus_rid, g_free); self->focus_minute = 0; self->focus_pending = FALSE; self->location_missing=FALSE;
}
static gboolean focus_result(GtkWidget *root) {
  if (!g_strcmp0(gtk_widget_get_name(root), "calendar-focused-event")) {
    GtkWidget *layout=gtk_widget_get_ancestor(root,GTK_TYPE_LAYOUT),*viewport=gtk_widget_get_ancestor(root,GTK_TYPE_VIEWPORT);GtkAdjustment *horizontal=NULL;gint x=0,y=0;
    if(layout) {
      GtkWidget *child=root;while(gtk_widget_get_parent(child)!=layout) child=gtk_widget_get_parent(child);
      gtk_container_child_get(GTK_CONTAINER(layout),child,"x",&x,NULL);horizontal=gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(layout));
    } else if(viewport) {
      horizontal=g_object_get_data(G_OBJECT(viewport),"timeline-horizontal");
      if(horizontal) gtk_widget_translate_coordinates(root,gtk_bin_get_child(GTK_BIN(viewport)),0,0,&x,&y);
    }
    if(horizontal) gtk_adjustment_clamp_page(horizontal,x,x+gtk_widget_get_allocated_width(root));
    gtk_widget_grab_focus(root);return TRUE;
  }
  if (!GTK_IS_CONTAINER(root)) return FALSE;
  GList *children = gtk_container_get_children(GTK_CONTAINER(root)); gboolean found = FALSE;
  for (GList *it = children; it && !found; it = it->next) found = focus_result(it->data);
  g_list_free(children); return found;
}
static gboolean matches(CwcWindow *self, CwcEvent *ev) {
  return cwc_event_matches(ev, gtk_entry_get_text(GTK_ENTRY(self->search)));
}
static void clicked_event(GtkButton *button, CwcWindow *self) {
  CwcEvent *ev = g_object_get_data(G_OBJECT(button), "event");
  if (ev->pending_id) cwc_editor_open_pending(GTK_WINDOW(self), self->snapshot, ev->pending_id, G_CALLBACK(reload), self);
  else cwc_editor_open(GTK_WINDOW(self), self->snapshot, ev, NULL, G_CALLBACK(reload), self);
}
static void event_menu_closed(GtkMenuShell *menu G_GNUC_UNUSED,CwcWindow *self) {
  self->context_menu_active=FALSE;if(self->live_dirty) defer_updates(self);
}
static gboolean can_duplicate(CwcWindow *self,CwcEvent *event) {
  if(!self->snapshot || event->pending_id) return FALSE;
  CwcCalendar *source=cwc_snapshot_calendar(self->snapshot,event->calendar_uid);
  if(source && source->writable) return TRUE;
  for(guint i=0;i<self->snapshot->calendars->len;i++) {
    CwcCalendar *calendar=self->snapshot->calendars->pdata[i];
    if(calendar->writable) return TRUE;
  }
  return FALSE;
}
typedef enum { EVENT_EDIT, EVENT_DUPLICATE, EVENT_DELETE } EventAction;
static void event_menu_action(GtkMenuItem *item,GtkWidget *button) {
  CwcWindow *self=g_object_get_data(G_OBJECT(item),"owner");
  CwcEvent *event=g_object_get_data(G_OBJECT(button),"event");
  EventAction action=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item),"action"));
  if(action==EVENT_DUPLICATE) {
    if(can_duplicate(self,event)) cwc_editor_duplicate(GTK_WINDOW(self),self->snapshot,event,NULL,G_CALLBACK(reload),self);
    return;
  }
  GtkWidget *editor=event->pending_id ? cwc_editor_open_pending(GTK_WINDOW(self),self->snapshot,event->pending_id,G_CALLBACK(reload),self):
    cwc_editor_open(GTK_WINDOW(self),self->snapshot,event,NULL,G_CALLBACK(reload),self);
  if(action==EVENT_DELETE) gtk_dialog_response(GTK_DIALOG(editor),GTK_RESPONSE_REJECT);
}
static gboolean event_context(GtkWidget *button,GdkEventButton *event,CwcWindow *self) {
  if(event && event->button!=3) return FALSE;
  CwcEvent *ev=g_object_get_data(G_OBJECT(button),"event");
  CwcCalendar *calendar=cwc_snapshot_calendar(self->snapshot,ev->calendar_uid);
  GtkWidget *menu=gtk_menu_new();gtk_menu_attach_to_widget(GTK_MENU(menu),button,NULL);
  const gchar *labels[]={_("Edit"),_("Duplicate"),_("Delete")};
  const gchar *names[]={"event-menu-edit","event-menu-duplicate","event-menu-delete"};
  for(guint i=0;i<G_N_ELEMENTS(labels);i++) {
    GtkWidget *item=gtk_menu_item_new_with_label(labels[i]);gtk_widget_set_name(item,names[i]);
    g_object_set_data(G_OBJECT(item),"owner",self);g_object_set_data(G_OBJECT(item),"action",GUINT_TO_POINTER(i));
    if(i==EVENT_DUPLICATE) gtk_widget_set_sensitive(item,can_duplicate(self,ev));
    if(i==EVENT_DELETE) gtk_widget_set_sensitive(item,calendar && calendar->writable && !ev->pending_id);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu),item);g_signal_connect_object(item,"activate",G_CALLBACK(event_menu_action),button,0);
  }
  self->context_menu_active=TRUE;
  g_signal_connect_object(menu,"selection-done",G_CALLBACK(event_menu_closed),self,0);
  g_signal_connect_swapped(menu,"selection-done",G_CALLBACK(gtk_widget_destroy),menu);
  gtk_widget_show_all(menu);
  if(event) gtk_menu_popup_at_pointer(GTK_MENU(menu),(GdkEvent *)event);
  else gtk_menu_popup_at_widget(GTK_MENU(menu),button,GDK_GRAVITY_SOUTH_WEST,GDK_GRAVITY_NORTH_WEST,NULL);
  return TRUE;
}
static gboolean event_popup(GtkWidget *button,CwcWindow *self) {return event_context(button,NULL,self);}
static const GtkTargetEntry drag_targets[] = {{"application/x-clock-with-caldav-event", GTK_TARGET_SAME_APP, 0}};
static guint calendar_day(GDateTime *date) {
  GDate day;g_date_clear(&day,1);g_date_set_dmy(&day,g_date_time_get_day_of_month(date),g_date_time_get_month(date),g_date_time_get_year(date));return g_date_get_julian(&day);
}
static gchar *offset_text(GDateTime *value) {
  gint seconds=g_date_time_get_utc_offset(value)/G_TIME_SPAN_SECOND;gint64 magnitude=seconds<0 ? -(gint64)seconds:seconds;
  if(magnitude%60) return g_strdup_printf("%c%02d%02d%02d",seconds<0 ? '-':'+',(gint)(magnitude/3600),(gint)(magnitude%3600/60),(gint)(magnitude%60));
  return g_strdup_printf("%c%02d%02d",seconds<0 ? '-':'+',(gint)(magnitude/3600),(gint)(magnitude%3600/60));
}
static GDate date_fields(GDateTime *value) {
  GDate date;g_date_clear(&date,1);g_date_set_dmy(&date,g_date_time_get_day_of_month(value),g_date_time_get_month(value),g_date_time_get_year(value));return date;
}
static GDateTime *calendar_date(GDateTime *base,gint days) {
  g_autoptr(GDateTime) anchor=g_date_time_new_utc(g_date_time_get_year(base),g_date_time_get_month(base),g_date_time_get_day_of_month(base),0,0,0);
  return g_date_time_add_days(anchor,days);
}
static GDateTime *display_midnight(GDateTime *date) {
  GDate fields=date_fields(date);g_autoptr(GTimeZone) zone=g_time_zone_new_local();return cwc_layout_wall_time(zone,&fields,0,0,FALSE);
}
static GDateTime *date_anchor(const GDate *date) {
  return g_date_time_new_utc(g_date_get_year(date),g_date_get_month(date),g_date_get_day(date),0,0,0);
}
static gboolean event_on_day(CwcEvent *event,GDateTime *date) {
  GDate fields=date_fields(date);g_autoptr(GTimeZone) zone=g_time_zone_new_local();return cwc_event_on_date(event,&fields,zone);
}
static gboolean event_press(GtkWidget *widget, GdkEventButton *event, CwcWindow *self) {
  if (event->button != 1) return FALSE;
  self->pointer_active=TRUE;
  GtkAllocation a; gtk_widget_get_allocation(widget, &a);
  GDateTime *segment=g_object_get_data(G_OBJECT(widget),"date-segment");
  if(segment) {
    guint columns=MAX(1,GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(widget),"month-columns")));
    g_object_set_data_full(G_OBJECT(widget),"grab-date",g_date_time_add_days(segment,CLAMP((gint)(event->x*columns/MAX(1,a.width)),0,(gint)columns-1)),(GDestroyNotify)g_date_time_unref);
  }
  gboolean timeline = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "timeline-event"));
  CwcPlacement mode = !timeline ? CWC_PLACE_DATE : event->y < 7 ? CWC_PLACE_START : event->y >= a.height - 7 ? CWC_PLACE_END : CWC_PLACE_MOVE;
  CwcDayPiece *piece=g_object_get_data(G_OBJECT(widget),"timeline-piece");CwcEvent *whole=g_object_get_data(G_OBJECT(widget),"event");
  if(piece && ((mode==CWC_PLACE_START && piece->start!=whole->start) || (mode==CWC_PLACE_END && piece->end!=whole->end))) mode=CWC_PLACE_MOVE;
  g_object_set_data(G_OBJECT(widget), "drag-mode", GINT_TO_POINTER(mode));
  g_object_set_data(G_OBJECT(widget), "drag-offset", GINT_TO_POINTER((gint)event->y));
  return FALSE;
}
static gboolean event_release(GtkWidget *widget G_GNUC_UNUSED, GdkEvent *event G_GNUC_UNUSED, CwcWindow *self) {
  self->pointer_active=FALSE;
  if(!self->drag_active && self->live_dirty) { self->live_dirty=FALSE; refresh(self); }
  return FALSE;
}
static void drag_begin(GtkWidget *widget, GdkDragContext *context G_GNUC_UNUSED, CwcWindow *self) {
  self->drag_active=TRUE;g_set_object(&self->drag_source,widget);
  CwcEvent *event = g_object_get_data(G_OBJECT(widget), "event");
  g_object_set_data_full(G_OBJECT(widget), "cwc-event", cwc_event_copy(event), (GDestroyNotify)cwc_event_free);
  g_object_set_data(G_OBJECT(widget), "cwc-mode", g_object_get_data(G_OBJECT(widget), "drag-mode"));
  gint offset = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "drag-offset"));
  CwcDayPiece *piece=g_object_get_data(G_OBJECT(widget),"timeline-piece");
  if(piece) {
    GDateTime *day=g_object_get_data(G_OBJECT(widget),"piece-date");GDate fields=date_fields(day);g_autoptr(GTimeZone) zone=g_time_zone_new_local();
    gint minute=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget),"timeline-minute"))+offset/self->minute_scale;
    g_autoptr(GDateTime) grabbed=cwc_layout_wall_time(zone,&fields,minute,piece->offset,TRUE);
    gint64 *elapsed=g_new(gint64,1);*elapsed=g_date_time_to_unix(grabbed)-event->start;g_object_set_data_full(G_OBJECT(widget),"cwc-elapsed",elapsed,g_free);
    CwcPlacement mode=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget),"cwc-mode"));
    /* An ordinary resize follows the pointer's timeline coordinate. Only a
     * short piece stretched for readability needs its visual end corrected. */
    if(mode==CWC_PLACE_START || mode==CWC_PLACE_END) offset=mode==CWC_PLACE_END && gtk_widget_get_allocated_height(widget)>(piece->end_minute-piece->minute)*self->minute_scale+2 ? (minute-(gint)piece->end_minute)*self->minute_scale:0;
  }
  g_object_set_data(G_OBJECT(widget), "cwc-offset", GINT_TO_POINTER(offset));
}
static void enable_drag(CwcWindow *self, GtkWidget *button, CwcEvent *event) {
  CwcCalendar *calendar = cwc_snapshot_calendar(self->snapshot, event->calendar_uid);
  if(!calendar || !can_duplicate(self,event)) return;
  gtk_drag_source_set(button,GDK_BUTTON1_MASK,drag_targets,G_N_ELEMENTS(drag_targets),
                      calendar->writable ? GDK_ACTION_MOVE | GDK_ACTION_COPY : GDK_ACTION_COPY);
  g_signal_connect_object(button, "button-press-event", G_CALLBACK(event_press), self, 0);
  g_signal_connect_object(button, "button-release-event", G_CALLBACK(event_release), self, 0);
  g_signal_connect_object(button, "grab-broken-event", G_CALLBACK(event_release), self, 0);
  g_signal_connect_object(button, "drag-begin", G_CALLBACK(drag_begin), self, 0);
  g_signal_connect_object(button, "drag-end", G_CALLBACK(drag_end), self, 0);
}
static GDateTime *timeline_time(CwcWindow *self, GtkWidget *widget, gint x, gint y, gint offset,GtkWidget *source,gboolean snap) {
  GtkAllocation a; gtk_widget_get_allocation(widget, &a);
  if(!self->days || x<0 || x>=a.width) return NULL;
  guint content_width=a.width;
  if(GTK_IS_LAYOUT(widget)) {
    gtk_layout_get_size(GTK_LAYOUT(widget),&content_width,NULL);
    x+=(gint)gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(widget)));
  }
  if(content_width<=(guint)self->timeline_gutter || x<self->timeline_gutter || x>=(gint)content_width) return NULL;
  gint column=MIN((guint)((x-self->timeline_gutter)*self->days/(content_width-self->timeline_gutter)),self->days-1);
  g_autoptr(GDateTime) day=calendar_date(self->range_start,column);
  if(GTK_IS_LAYOUT(widget)) y+=(gint)gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(widget)));
  gint minute=CLAMP((gint)((y-offset)/self->minute_scale),-1440,2880);if(snap) minute=((minute+7)/15)*15;
  CwcDayPiece *piece=source ? g_object_get_data(G_OBJECT(source),"timeline-piece"):NULL;
  if(piece && snap) {
    CwcEvent *whole=g_object_get_data(G_OBJECT(source),"cwc-event");GDateTime *original=g_object_get_data(G_OBJECT(source),"piece-date");CwcPlacement mode=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(source),"cwc-mode"));
    double edge=mode==CWC_PLACE_START ? piece->minute:piece->end_minute;
    if(whole && calendar_day(day)==calendar_day(original) && minute==(((gint)edge+7)/15)*15 && (mode==CWC_PLACE_START || mode==CWC_PLACE_END)) return g_date_time_new_from_unix_local(mode==CWC_PLACE_START ? whole->start:whole->end);
  }
  GDate fields=date_fields(day);g_autoptr(GTimeZone) zone=g_time_zone_new_local();return cwc_layout_wall_time(zone,&fields,minute,piece ? piece->offset:0,piece!=NULL);
}
static gboolean drop_event(GtkWidget *widget, GdkDragContext *context, gint x, gint y, guint time, CwcWindow *self) {
  g_autoptr(CwcWindow) hold=g_object_ref(self);
  stop_drag_scroll(self);stop_period(self);
  GtkWidget *source = gtk_drag_get_source_widget(context);
  CwcEvent *event = source ? g_object_get_data(G_OBJECT(source), "cwc-event") : NULL;
  if (!event || self->destroyed) return FALSE;
  CwcCalendar *calendar = cwc_snapshot_calendar(self->snapshot, event->calendar_uid);
  GdkDragAction action=gdk_drag_context_get_selected_action(context);
  gboolean duplicate=action==GDK_ACTION_COPY;
  if(self->navigation_busy || !calendar || event->pending_id ||
     (duplicate ? !can_duplicate(self,event) : (action!=GDK_ACTION_MOVE || !calendar->writable))) {
    gtk_drag_finish(context,FALSE,FALSE,time);return TRUE;
  }
  GDateTime *date = g_object_get_data(G_OBJECT(widget), "drop-date");
  GDateTime *week = g_object_get_data(G_OBJECT(widget), "drop-week");
  g_autoptr(GDateTime) week_date = week ? g_date_time_add_days(week, CLAMP((gint)(7.0*x/MAX(1,gtk_widget_get_allocated_width(widget))),0,6)) : NULL;
  if(week_date) date=week_date;
  GDateTime *grabbed=g_object_get_data(G_OBJECT(source),"grab-date");
  g_autoptr(GDateTime) shifted=NULL;
  if(date && grabbed) {
    GDate from,to;
    g_autoptr(GDateTime) original=event->all_day && cwc_event_date_range(event,&from,&to) ? date_anchor(&from):g_date_time_new_from_unix_local(event->start);
    shifted=g_date_time_add_days(date,(gint64)calendar_day(original)-(gint64)calendar_day(grabbed));date=shifted;
  }
  CwcPlacement mode = date ? CWC_PLACE_DATE : GPOINTER_TO_INT(g_object_get_data(G_OBJECT(source), "cwc-mode"));
  if(duplicate && mode!=CWC_PLACE_DATE) mode=CWC_PLACE_MOVE;
  gint offset=mode==CWC_PLACE_MOVE ? 0:GPOINTER_TO_INT(g_object_get_data(G_OBJECT(source),"cwc-offset"));
  g_autoptr(GDateTime) target = date ? g_date_time_ref(date) : timeline_time(self,widget,x,y,offset,source,mode!=CWC_PLACE_MOVE);
  gint64 *elapsed=source ? g_object_get_data(G_OBJECT(source),"cwc-elapsed"):NULL;
  if(target && !date && mode==CWC_PLACE_MOVE && elapsed) {
    g_autoptr(GDateTime) start=g_date_time_new_from_unix_local(g_date_time_to_unix(target)-*elapsed);GDate fields=date_fields(start);
    gint minute=((g_date_time_get_hour(start)*60+g_date_time_get_minute(start)+7)/15)*15;
    g_autoptr(GTimeZone) zone=g_time_zone_new_local();g_clear_pointer(&target,g_date_time_unref);
    target=cwc_layout_wall_time(zone,&fields,minute,g_date_time_get_utc_offset(start)/G_TIME_SPAN_SECOND,TRUE);
  }
  if(target && date && !event->all_day) {
    g_autoptr(GDateTime) local=display_midnight(target);
    if(!local || calendar_day(local)!=calendar_day(target)) {
      gtk_label_set_text(GTK_LABEL(self->status),_("Choose another date for a timed event; this date has no local time."));
      gtk_drag_finish(context,FALSE,FALSE,time);return TRUE;
    }
    g_clear_pointer(&target,g_date_time_unref);target=g_steal_pointer(&local);
  }
  if (!target) { gtk_drag_finish(context, FALSE, FALSE, time); return TRUE; }
  g_autoptr(GError) error = NULL;
  g_autoptr(ICalComponent) proposal = cwc_event_place(event, target, mode, &error);
  gboolean accepted = FALSE;
  if (proposal && duplicate) {
    cwc_editor_duplicate(GTK_WINDOW(self),self->snapshot,event,proposal,G_CALLBACK(reload),self);
    accepted=TRUE;
  } else if (proposal) {
    gint scope=e_cal_util_component_is_instance(event->component) ? 0:1;
    if(e_cal_util_component_is_instance(event->component) || e_cal_util_component_has_recurrences(event->component)) {
      GtkWidget *choice=gtk_dialog_new_with_buttons(_("Apply change to"),GTK_WINDOW(self),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
        _("Cancel"),GTK_RESPONSE_CANCEL,_("This occurrence"),0,_("This and future occurrences"),2,_("Entire series"),1,NULL);
      gtk_widget_set_name(choice,"event-drag-scope");gtk_dialog_set_default_response(GTK_DIALOG(choice),GTK_RESPONSE_CANCEL);
      GtkWidget *label=gtk_label_new(_("Choose which occurrences to move. Review the change before saving."));
      gtk_container_set_border_width(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(choice))),16);
      gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(choice))),label,TRUE,TRUE,0);gtk_widget_show_all(choice);
      scope=gtk_dialog_run(GTK_DIALOG(choice));gtk_widget_destroy(choice);
    }
    if(scope>=0 && scope<=2 && !self->destroyed) {
      GtkWidget *editor=cwc_editor_open(GTK_WINDOW(self),self->snapshot,event,NULL,G_CALLBACK(reload),self);
      cwc_editor_propose_scoped_times(editor,proposal,scope);accepted=TRUE;
    }
  }
  if (error) gtk_label_set_text(GTK_LABEL(self->status), error->message);
  gtk_drag_finish(context, accepted, FALSE, time); return TRUE;
}
static void drop_target(CwcWindow *self, GtkWidget *widget, GDateTime *date) {
  if (date) g_object_set_data_full(G_OBJECT(widget), "drop-date", g_date_time_ref(date), (GDestroyNotify)g_date_time_unref);
  gtk_drag_dest_set(widget, 0, drag_targets, G_N_ELEMENTS(drag_targets), GDK_ACTION_MOVE | GDK_ACTION_COPY);
  g_signal_connect(widget, "drag-drop", G_CALLBACK(drop_event), self);
  g_signal_connect_object(widget,"drag-motion",G_CALLBACK(drag_motion),self,0);
  g_signal_connect_object(widget,"drag-leave",G_CALLBACK(drag_leave),self,0);
}
static gboolean event_is_focused(CwcWindow *self,CwcEvent *event) {
  if(!self->focus_uid || g_strcmp0(event->calendar_uid,self->focus_calendar) || g_strcmp0(i_cal_component_get_uid(event->component),self->focus_uid)) return FALSE;
  g_autofree gchar *rid=cwc_component_rid(event->component);return !g_strcmp0(rid,self->focus_rid);
}
static GtkWidget *event_button(CwcWindow *self, CwcEvent *event, gboolean multiline) {
  const gchar *summary = i_cal_component_get_summary(event->component) ?: _("Untitled event");
  g_autofree gchar *pending_summary = event->pending_id ? g_strdup_printf("%s · %s", event->pending_blocked ? _("Needs review") : _("Pending"), summary) : NULL;
  if (pending_summary) summary = pending_summary;
  g_autoptr(GDateTime) utc = g_date_time_new_from_unix_utc(event->start), local = g_date_time_to_local(utc);
  g_autofree gchar *time = event->all_day ? g_strdup("") : g_date_time_format(local, "%H:%M");
  g_autofree gchar *text = event->all_day ? g_strdup(summary) : g_strdup_printf(multiline ? "%s\n%s" : "%s  %s", time, summary);
  GtkWidget *button = gtk_button_new_with_label(text);
  GtkWidget *label = gtk_bin_get_child(GTK_BIN(button));
  gtk_label_set_xalign(GTK_LABEL(label), 0); gtk_label_set_yalign(GTK_LABEL(label), 0);
  gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);

  CwcCalendar *cal = cwc_snapshot_calendar(self->snapshot, event->calendar_uid);
  cwc_event_tooltip_attach(button,event,cal,NULL);
  GdkRGBA color;
  if (!cal || !gdk_rgba_parse(&color, cal->color ?: "")) gdk_rgba_parse(&color, "#3584e4");
  g_autofree gchar *rgba = gdk_rgba_to_string(&color);
  g_autofree gchar *css = g_strdup_printf("button { background-image: none; background-color: alpha(%s,0.24); border-left: 4px solid %s; border-radius: 4px; padding: 3px; }", rgba, rgba);
  GtkCssProvider *provider = gtk_css_provider_new(); gtk_css_provider_load_from_data(provider, css, -1, NULL);
  gtk_style_context_add_provider(gtk_widget_get_style_context(button), GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_object_unref(provider);
  if(event_is_focused(self,event)) {
    gtk_widget_set_name(button, "calendar-focused-event");
    GdkRGBA selected; if (!gtk_style_context_lookup_color(gtk_widget_get_style_context(button), "theme_selected_bg_color", &selected)) gdk_rgba_parse(&selected, "#3584e4");
    g_autofree gchar *selected_color = gdk_rgba_to_string(&selected), *highlight = g_strdup_printf("button { outline: 2px solid %s; outline-offset: -2px; }", selected_color);
    provider = gtk_css_provider_new(); gtk_css_provider_load_from_data(provider, highlight, -1, NULL); gtk_style_context_add_provider(gtk_widget_get_style_context(button), GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION+1); g_object_unref(provider);
  }
  g_object_set_data_full(G_OBJECT(button), "event", cwc_event_copy(event), (GDestroyNotify)cwc_event_free);
  g_signal_connect(button, "clicked", G_CALLBACK(clicked_event), self);
  g_signal_connect(button,"button-press-event",G_CALLBACK(event_context),self);
  g_signal_connect(button,"popup-menu",G_CALLBACK(event_popup),self);
  enable_drag(self, button, event);
  return button;
}
static void create_for_day(CwcWindow *self,GDateTime *date) {
  g_autoptr(GDateTime) local=display_midnight(date);
  gboolean skipped=!local || calendar_day(local)!=calendar_day(date);
  if(self->snapshot) {
    GtkWidget *editor=cwc_editor_open(GTK_WINDOW(self),self->snapshot,NULL,skipped ? date:local,G_CALLBACK(reload),self);
    if(skipped) { /* A skipped civil date is represented by a DATE event. */
      g_autoptr(GDateTime) end=g_date_time_add_days(date,1);
      g_autoptr(ICalComponent) proposal=cwc_event_build("",date,end,TRUE,NULL);
      cwc_editor_propose_times(editor,proposal,NULL);
    }
  } else { cwc_window_create_event(self,skipped ? date:local);self->new_event_all_day=skipped; }
}
static void new_date(GtkButton *button, CwcWindow *self) {
  GDateTime *date = g_object_get_data(G_OBJECT(button), "date");
  if(!date) {create_for_day(self,self->date);return;}
  if(self->navigation_busy) return;
  if(!self->snapshot) {
    g_clear_pointer(&self->new_event_date,g_date_time_unref);self->new_event_date=g_date_time_ref(date);self->new_event_all_day=TRUE;refresh(self);return;
  }
  GtkWidget *editor=cwc_editor_open(GTK_WINDOW(self),self->snapshot,NULL,date,G_CALLBACK(reload),self);
  g_autoptr(GDateTime) end=calendar_date(date,1);
  g_autoptr(ICalComponent) proposal=cwc_event_build("",date,end,TRUE,NULL);cwc_editor_propose_times(editor,proposal,NULL);
}
static gboolean focus_requested_date(gpointer data) {
  GtkWidget *button=data,*window=gtk_widget_get_toplevel(button);
  if(CWC_IS_WINDOW(window) && gtk_widget_get_mapped(button)) {
    CwcWindow *self=CWC_WINDOW(window);
    GDateTime *date=g_object_get_data(G_OBJECT(button),"date");
    if(self->date_focus_pending && !self->destroyed && date && calendar_day(date)==calendar_day(self->date)) {
      self->date_focus_pending=FALSE;
      if(!self->focus_uid && !self->open_uid && !self->open_pending) {
        gtk_widget_grab_focus(button);
        GtkWidget *viewport=gtk_widget_get_ancestor(button,GTK_TYPE_VIEWPORT),*frame=gtk_widget_get_ancestor(button,GTK_TYPE_FRAME);
        if(!self->days && viewport && frame) {
          gint x=0,y=0;GtkAdjustment *vertical=gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(viewport));
          if(gtk_widget_translate_coordinates(frame,gtk_bin_get_child(GTK_BIN(viewport)),0,0,&x,&y))
            gtk_adjustment_clamp_page(vertical,y,y+MIN(gtk_widget_get_allocated_height(frame),gtk_adjustment_get_page_size(vertical)));
        }
      }
    }
  }
  return G_SOURCE_REMOVE;
}
static void selected_date_allocated(GtkWidget *button,GtkAllocation *allocation G_GNUC_UNUSED,CwcWindow *self) {
  if(self->date_focus_pending) g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,focus_requested_date,g_object_ref(button),g_object_unref);
}
static void highlight_date(GtkWidget *button,CwcWindow *self) {
  GDateTime *date=g_object_get_data(G_OBJECT(button),"date");
  GtkCssProvider *old=g_object_get_data(G_OBJECT(button),"date-highlight");
  if(old) gtk_style_context_remove_provider(gtk_widget_get_style_context(button),GTK_STYLE_PROVIDER(old));
  g_object_set_data(G_OBJECT(button),"date-highlight",NULL);
  gtk_widget_set_name(button,"calendar-date");
  gboolean selected=calendar_day(date)==calendar_day(self->date);
  gboolean current=self->current_day && calendar_day(date)==calendar_day(self->current_day);
  GtkStyleContext *style=gtk_widget_get_style_context(button);
  if(current) gtk_style_context_add_class(style,"calendar-current-day");
  else gtk_style_context_remove_class(style,"calendar-current-day");
  atk_object_set_description(gtk_widget_get_accessible(button),current ? _("Today"):"");
  if(selected) gtk_widget_set_name(button,"calendar-selected-date");
  if(!selected && !current) return;
  GdkRGBA color;if(!gtk_style_context_lookup_color(style,"theme_selected_bg_color",&color)) gdk_rgba_parse(&color,"#3584e4");
  g_autofree gchar *rgba=gdk_rgba_to_string(&color),*css=g_strdup_printf(
    "button { background-image: none; background-color: alpha(%s,%s); box-shadow: inset 0 0 0 %dpx %s; font-weight: %s; }",
    rgba,current ? "0.18":"0",current ? 2:1,rgba,current ? "bold":"normal");
  GtkCssProvider *provider=gtk_css_provider_new();gtk_css_provider_load_from_data(provider,css,-1,NULL);
  gtk_style_context_add_provider(gtk_widget_get_style_context(button),GTK_STYLE_PROVIDER(provider),GTK_STYLE_PROVIDER_PRIORITY_APPLICATION+1);
  g_object_set_data_full(G_OBJECT(button),"date-highlight",provider,g_object_unref);
}
static GtkWidget *date_button(CwcWindow *self, GDateTime *date, const gchar *format) {
  g_autofree gchar *text = g_date_time_format(date, format);
  GtkWidget *button = gtk_button_new_with_label(text);
  gtk_button_set_relief(GTK_BUTTON(button), GTK_RELIEF_NONE);
  g_object_set_data_full(G_OBJECT(button), "date", g_date_time_ref(date), (GDestroyNotify)g_date_time_unref);
  g_object_set_data(G_OBJECT(button),"date-header-button",GINT_TO_POINTER(TRUE));highlight_date(button,self);
  g_signal_connect_object(button,"size-allocate",G_CALLBACK(selected_date_allocated),self,0);
  g_autofree gchar *caption=g_date_time_format(date,"%A, %x");gtk_widget_set_tooltip_text(button,caption);

  g_signal_connect(button, "clicked", G_CALLBACK(new_date), self);
  return button;
}
static GtkWidget *month_event(CwcWindow *self,CwcEvent *event,GDateTime *week,guint column,guint columns) {
  GtkWidget *button=event_button(self,event,FALSE);
  g_autoptr(GDateTime) end=g_date_time_add_days(week,7),begin=display_midnight(week),finish=display_midnight(end);
  GDate from,to;gboolean dates=event->all_day && cwc_event_date_range(event,&from,&to);
  GDate week_date=date_fields(week),week_end=date_fields(end);
  const gchar *label=gtk_button_get_label(GTK_BUTTON(button));
  g_autofree gchar *text=g_strdup_printf("%s%s%s",(dates ? g_date_compare(&from,&week_date)<0:event->start<g_date_time_to_unix(begin)) ? "‹ " : "",label,(dates ? g_date_compare(&to,&week_end)>0:event->end>g_date_time_to_unix(finish)) ? " ›" : "");
  gtk_button_set_label(GTK_BUTTON(button),text);
  GtkWidget *caption=gtk_bin_get_child(GTK_BIN(button));gtk_label_set_xalign(GTK_LABEL(caption),0);gtk_label_set_ellipsize(GTK_LABEL(caption),PANGO_ELLIPSIZE_END);
  g_object_set_data_full(G_OBJECT(button),"date-segment",g_date_time_add_days(week,column),(GDestroyNotify)g_date_time_unref);
  g_object_set_data(G_OBJECT(button),"month-column",GUINT_TO_POINTER(column+1));
  g_object_set_data(G_OBJECT(button),"month-columns",GUINT_TO_POINTER(columns));
  gtk_style_context_add_class(gtk_widget_get_style_context(button),"calendar-month-event");
  return button;
}
static void fit_event_list(GtkWidget *popover,gpointer data G_GNUC_UNUSED) {
  GtkWidget *button=gtk_popover_get_relative_to(GTK_POPOVER(popover)),*window=gtk_widget_get_toplevel(button);
  GtkWidget *scroll=g_object_get_data(G_OBJECT(popover),"event-list-scroll"),*heading=g_object_get_data(G_OBJECT(popover),"event-list-heading");
  gint x=0,y=0,minimum=0;
  if(!GTK_IS_WINDOW(window) || !gtk_widget_translate_coordinates(button,window,0,0,&x,&y)) return;
  gint above=MAX(0,y-16),below=MAX(0,gtk_widget_get_allocated_height(window)-y-gtk_widget_get_allocated_height(button)-16);
  gtk_widget_get_preferred_height(heading,&minimum,NULL);
  gtk_popover_set_position(GTK_POPOVER(popover),below>=above ? GTK_POS_BOTTOM:GTK_POS_TOP);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll),CLAMP(MAX(above,below)-minimum-48,1,360));
}
static void set_more_count(GtkWidget *button,guint hidden) {
  g_autofree gchar *label=g_strdup_printf(g_dngettext(GETTEXT_PACKAGE,"+%u more event","+%u more events",hidden),hidden);
  gtk_button_set_label(GTK_BUTTON(button),label);
}
static GtkWidget *more_events(CwcWindow *self,GDateTime *date,guint hidden,gboolean all_day) {
  GtkWidget *button=gtk_menu_button_new();gtk_widget_set_name(button,all_day ? "calendar-allday-more":"calendar-month-more");
  g_object_set_data_full(G_OBJECT(button),all_day ? "all-day-date":"month-date",g_date_time_ref(date),(GDestroyNotify)g_date_time_unref);
  set_more_count(button,hidden);gtk_button_set_relief(GTK_BUTTON(button),GTK_RELIEF_NONE);
  GtkWidget *caption=gtk_bin_get_child(GTK_BIN(button));gtk_label_set_ellipsize(GTK_LABEL(caption),PANGO_ELLIPSIZE_END);
  GtkWidget *popover=gtk_popover_new(button),*box=gtk_box_new(GTK_ORIENTATION_VERTICAL,4),*scroll=gtk_scrolled_window_new(NULL,NULL),*list=gtk_box_new(GTK_ORIENTATION_VERTICAL,2);
  gtk_container_set_border_width(GTK_CONTAINER(box),8);
  g_autofree gchar *heading=g_date_time_format(date,"%A, %x");GtkWidget *heading_label=gtk_label_new(heading);
  gtk_label_set_ellipsize(GTK_LABEL(heading_label),PANGO_ELLIPSIZE_END);gtk_box_pack_start(GTK_BOX(box),heading_label,FALSE,FALSE,0);
  g_object_set_data(G_OBJECT(popover),"event-list-scroll",scroll);g_object_set_data(G_OBJECT(popover),"event-list-heading",heading_label);
  g_signal_connect(popover,"show",G_CALLBACK(fit_event_list),NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);
  gtk_widget_set_size_request(scroll,260,-1);gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll),360);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll),TRUE);
  cwc_event_tooltip_watch(list);
  gtk_container_add(GTK_CONTAINER(scroll),list);gtk_box_pack_start(GTK_BOX(box),scroll,TRUE,TRUE,0);
  for(guint i=0;self->snapshot && i<self->snapshot->events->len;i++) {
    CwcEvent *event=self->snapshot->events->pdata[i];
    if((!all_day || event->all_day) && matches(self,event) && event_on_day(event,date)) {
      GtkWidget *item=event_button(self,event,FALSE);
      g_object_set_data_full(G_OBJECT(item),"date-segment",g_date_time_ref(date),(GDestroyNotify)g_date_time_unref);
      gtk_box_pack_start(GTK_BOX(list),item,FALSE,FALSE,0);
      g_signal_connect_swapped(item,"clicked",G_CALLBACK(gtk_widget_hide),popover);
    }
  }
  gtk_container_add(GTK_CONTAINER(popover),box);gtk_widget_show_all(box);gtk_menu_button_set_popover(GTK_MENU_BUTTON(button),popover);return button;
}
enum { MONTH_MIN_HEIGHT=112, MONTH_ROW_GAP=2 };
/* The month grid owns row height. Event overlays consume the space below each header.
 * Each span owns one button across all columns it covers, even when clipped. */
typedef struct {
  GArray *spans;
  GtkWidget *more[7];
  guint depth[7],rows,capacity;
} MonthWeek;
static void month_week_free(gpointer data) {
  MonthWeek *week=data;
  g_array_unref(week->spans);
  g_free(week);
}
static void month_show_rows(GtkGrid *grid,MonthWeek *week,guint capacity) {
  capacity=MIN(capacity,week->rows);
  if(capacity==week->capacity) return;
  week->capacity=capacity;
  guint hidden[7]={0};
  for(guint i=0;i<week->spans->len;i++) {
    CwcSpan *span=&g_array_index(week->spans,CwcSpan,i);
    gboolean show=span->lane<capacity;
    /* Reserve the last slot only where the day actually overflows. */
    if(span->lane+1==capacity)
      for(gint d=span->start;d<span->end;d++) if(week->depth[d]>capacity) show=FALSE;
    gtk_widget_set_visible(span->data,show);
    if(!show) for(gint d=span->start;d<span->end;d++) hidden[d]++;
  }
  for(guint d=0;d<7;d++) {
    GtkWidget *more=week->more[d];
    if(!more) continue;
    if(hidden[d]) {
      set_more_count(more,hidden[d]);
      gtk_container_child_set(GTK_CONTAINER(grid),more,"top-attach",(gint)capacity,NULL);
    } else if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(more))) {
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(more),FALSE);
    }
    gtk_widget_set_visible(more,hidden[d]>0);
  }
}
static gboolean month_week_resize(gpointer data) {
  GtkWidget *days=data;
  if(gtk_widget_get_parent(days) && gtk_widget_get_visible(days)) gtk_widget_queue_resize(days);
  return G_SOURCE_REMOVE;
}
static void month_week_allocated(GtkWidget *days,GtkAllocation *allocation G_GNUC_UNUSED,GtkWidget *events) {
  if(!gtk_widget_get_visible(days) || !gtk_widget_get_visible(events)) return;
  gint top=0,header_height=0;GList *frames=gtk_container_get_children(GTK_CONTAINER(days));
  for(GList *it=frames;it;it=it->next) {
    GtkWidget *header=g_object_get_data(G_OBJECT(it->data),"month-header");gint x=0,y=0;
    if(header && gtk_widget_translate_coordinates(header,days,0,0,&x,&y)) {
      gint h=gtk_widget_get_allocated_height(header);
      top=MAX(top,y+h+MONTH_ROW_GAP);
      header_height=MAX(header_height,h);
    }
  }
  g_list_free(frames);
  GtkWidget *grid=gtk_bin_get_child(GTK_BIN(events));
  MonthWeek *week=g_object_get_data(G_OBJECT(grid),"month-week");
  /* Scale the floor with the date header for large fonts. The same floor
   * applies to empty and busy weeks, including while a snapshot loads. */
  gint height=MAX(MONTH_MIN_HEIGHT,top+2*(header_height+MONTH_ROW_GAP)+1),previous=0;
  if(week->rows) {
    CwcSpan *span=&g_array_index(week->spans,CwcSpan,0);
    GtkWidget *first=gtk_widget_get_visible(span->data) ? span->data : week->more[span->start];
    gint row=0;
    gtk_widget_get_preferred_height(first,NULL,&row);
    /* Row zero contains empty column anchors. Each event row follows a gap. */
    gint pitch=MAX(1,row+(gint)gtk_grid_get_row_spacing(GTK_GRID(grid)));
    gint available=gtk_widget_get_allocated_height(days)-top-1;
    month_show_rows(GTK_GRID(grid),week,MAX(1,available/pitch));
  }
  gtk_widget_get_size_request(days,NULL,&previous);
  if(gtk_widget_get_margin_top(events)!=top) gtk_widget_set_margin_top(events,top);
  if(previous!=height) {
    gtk_widget_set_size_request(days,-1,height);
    /* GTK completes the current allocation before propagating this request. */
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,month_week_resize,g_object_ref(days),g_object_unref);
  }
}
static void month_rows_allocated(GtkWidget *events,GtkAllocation *allocation,GtkWidget *days) {
  month_week_allocated(days,allocation,events);
}
static gboolean month_blank(GtkWidget *widget,GdkEventButton *event,CwcWindow *self) {
  if(self->navigation_busy || event->button!=1 || event->type!=GDK_BUTTON_RELEASE || gtk_get_event_widget((GdkEvent *)event)!=widget) return FALSE;
  GDateTime *date=g_object_get_data(G_OBJECT(widget),"month-blank-date"),*week=g_object_get_data(G_OBJECT(widget),"drop-week");
  g_autoptr(GDateTime) selected=week ? calendar_date(week,CLAMP((gint)(7*event->x/MAX(1,gtk_widget_get_allocated_width(widget))),0,6)):NULL;
  if(selected) date=selected;
  if(!date) return FALSE;
  GDate fields=date_fields(date);g_autoptr(GTimeZone) zone=g_time_zone_new_local();
  g_autoptr(GDateTime) start=cwc_layout_wall_time(zone,&fields,9*60,0,FALSE);
  if(start) cwc_window_create_event(self,start);
  return TRUE;
}
/* The last day of the first displayed week always belongs to the month.
 * The stored range already incorporates the user's first weekday. */
static guint month_weeks(GDateTime *range_start) {
  g_autoptr(GDateTime) first_week_end=calendar_date(range_start,6);
  guint days=g_date_get_days_in_month(g_date_time_get_month(first_week_end),g_date_time_get_year(first_week_end));
  guint remaining=days-g_date_time_get_day_of_month(first_week_end);
  return 1+(remaining+6)/7;
}
static void render_month(CwcWindow *self) {
  GtkWidget *grid=gtk_grid_new();gtk_widget_set_hexpand(grid,TRUE);gtk_grid_set_row_homogeneous(GTK_GRID(grid),TRUE);
  g_autoptr(GtkCssProvider) compact=gtk_css_provider_new();
  gtk_css_provider_load_from_data(compact,".calendar-month-event, .calendar-month-more { min-height: 18px; padding: 2px 4px; }",-1,NULL);
  guint weeks=month_weeks(self->range_start);
  for(guint row=0;row<weeks;row++) {
    g_autoptr(GDateTime) week=g_date_time_add_days(self->range_start,row*7);
    GtkWidget *overlay=gtk_overlay_new(),*days=gtk_grid_new(),*events=gtk_grid_new(),*surface=gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(surface),FALSE);gtk_widget_set_name(surface,"calendar-month-event-surface");
    gtk_widget_set_valign(surface,GTK_ALIGN_START);gtk_widget_add_events(surface,GDK_BUTTON_RELEASE_MASK);
    g_signal_connect(surface,"button-release-event",G_CALLBACK(month_blank),self);gtk_container_add(GTK_CONTAINER(surface),events);
    gtk_widget_set_hexpand(overlay,TRUE);gtk_widget_set_hexpand(days,TRUE);gtk_widget_set_hexpand(events,TRUE);gtk_widget_set_size_request(days,-1,MONTH_MIN_HEIGHT);
    gtk_grid_set_column_homogeneous(GTK_GRID(days),TRUE);gtk_grid_set_column_homogeneous(GTK_GRID(events),TRUE);
    gtk_grid_set_row_spacing(GTK_GRID(events),MONTH_ROW_GAP);gtk_widget_set_margin_start(events,2);gtk_widget_set_margin_end(events,2);gtk_widget_set_valign(events,GTK_ALIGN_START);
    for(guint d=0;d<7;d++) {
      g_autoptr(GDateTime) date=g_date_time_add_days(week,d);
      GtkWidget *frame=gtk_frame_new(NULL),*box=gtk_box_new(GTK_ORIENTATION_VERTICAL,0),*blank=gtk_event_box_new();
      gtk_event_box_set_visible_window(GTK_EVENT_BOX(blank),FALSE);gtk_widget_set_name(blank,"calendar-month-blank");
      gtk_widget_add_events(blank,GDK_BUTTON_RELEASE_MASK);g_object_set_data_full(G_OBJECT(blank),"month-blank-date",g_date_time_ref(date),(GDestroyNotify)g_date_time_unref);
      g_signal_connect(blank,"button-release-event",G_CALLBACK(month_blank),self);gtk_container_add(GTK_CONTAINER(blank),box);
      gtk_widget_set_hexpand(frame,TRUE);gtk_widget_set_vexpand(frame,TRUE);gtk_widget_set_size_request(frame,100,-1);gtk_container_add(GTK_CONTAINER(frame),blank);drop_target(self,frame,date);
      GtkWidget *header=date_button(self,date,row ? "%e" : "%a %e");g_object_set_data(G_OBJECT(frame),"month-header",header);
      gtk_box_pack_start(GTK_BOX(box),header,FALSE,FALSE,0);
      gtk_grid_attach(GTK_GRID(days),frame,d,0,1,1);
    }
    g_autoptr(GArray) spans=g_array_new(FALSE,FALSE,sizeof(CwcSpan));
    for(guint i=0;self->snapshot && i<self->snapshot->events->len;i++) {
      CwcEvent *event=self->snapshot->events->pdata[i];if(!matches(self,event)) continue;
      guint first=7,last=0;
      for(guint d=0;d<7;d++) {g_autoptr(GDateTime) date=g_date_time_add_days(week,d);if(event_on_day(event,date)) {first=MIN(first,d);last=d+1;}}
      if(first<last) {CwcSpan span={first,last,0,0,event};g_array_append_val(spans,span);}
    }
    cwc_layout_spans(spans);
    MonthWeek *layout=g_new0(MonthWeek,1);
    layout->spans=g_array_ref(spans);
    g_object_set_data_full(G_OBJECT(events),"month-week",layout,month_week_free);
    g_autoptr(GtkSizeGroup) heights=gtk_size_group_new(GTK_SIZE_GROUP_VERTICAL);
    for(guint i=0;i<spans->len;i++) {
      CwcSpan *span=&g_array_index(spans,CwcSpan,i);
      GtkWidget *button=month_event(self,span->data,week,span->start,span->end-span->start);
      gtk_style_context_add_provider(gtk_widget_get_style_context(button),GTK_STYLE_PROVIDER(compact),GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
      gtk_grid_attach(GTK_GRID(events),button,span->start,span->lane+1,span->end-span->start,1);
      gtk_size_group_add_widget(heights,button);
      gtk_widget_show_all(button);gtk_widget_set_no_show_all(button,TRUE);
      span->data=button;
      layout->rows=MAX(layout->rows,span->lane+1);
      for(gint d=span->start;d<span->end;d++) layout->depth[d]=MAX(layout->depth[d],span->lane+1);
    }
    for(guint d=0;d<7;d++) {
      gtk_grid_attach(GTK_GRID(events),gtk_box_new(GTK_ORIENTATION_VERTICAL,0),d,0,1,1);
      if(layout->rows<2 || !layout->depth[d]) continue;
      g_autoptr(GDateTime) date=g_date_time_add_days(week,d);
      GtkWidget *more=layout->more[d]=more_events(self,date,1,FALSE);
      gtk_style_context_add_class(gtk_widget_get_style_context(more),"calendar-month-more");
      gtk_style_context_add_provider(gtk_widget_get_style_context(more),GTK_STYLE_PROVIDER(compact),GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
      gtk_grid_attach(GTK_GRID(events),more,d,1,1,1);
      gtk_size_group_add_widget(heights,more);
      gtk_widget_show_all(more);gtk_widget_set_no_show_all(more,TRUE);
    }
    month_show_rows(GTK_GRID(events),layout,2);
    g_object_set_data_full(G_OBJECT(surface),"drop-week",g_date_time_ref(week),(GDestroyNotify)g_date_time_unref);
    drop_target(self,surface,NULL);
    gtk_container_add(GTK_CONTAINER(overlay),days);gtk_overlay_add_overlay(GTK_OVERLAY(overlay),surface);
    g_signal_connect_object(days,"size-allocate",G_CALLBACK(month_week_allocated),surface,G_CONNECT_AFTER);
    g_signal_connect_object(surface,"size-allocate",G_CALLBACK(month_rows_allocated),days,G_CONNECT_AFTER);
    gtk_grid_attach(GTK_GRID(grid),overlay,0,row,1,1);
  }
  GtkWidget *viewport=gtk_scrolled_window_new(NULL,NULL);atk_object_set_name(gtk_widget_get_accessible(viewport),_("Month"));gtk_widget_set_name(viewport,"calendar-month-scroll");
  if(self->snapshot && !self->snapshot->events->len)
    atk_object_set_description(gtk_widget_get_accessible(viewport),_("No events in this date range"));
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(viewport),GTK_POLICY_AUTOMATIC,GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(viewport),1);gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(viewport),1);
  gtk_container_add(GTK_CONTAINER(viewport),grid);gtk_box_pack_start(GTK_BOX(self->content),viewport,TRUE,TRUE,0);
}
static gboolean timeline_draw(GtkWidget *widget, cairo_t *cr, CwcWindow *self) {
  GtkAllocation a; gtk_widget_get_allocation(widget, &a);
  GtkStyleContext *style = gtk_widget_get_style_context(widget);
  GdkRGBA color; gtk_style_context_get_color(style, GTK_STATE_FLAG_NORMAL, &color);
  cairo_set_source_rgba(cr, color.red, color.green, color.blue, .18);
  for (gint h = 0; h <= 24; h++) { cairo_move_to(cr, self->timeline_gutter, h * 60*self->minute_scale); cairo_line_to(cr, a.width, h * 60*self->minute_scale); }
  for (guint d = 0; d <= self->days; d++) { double x = self->timeline_gutter + d * (a.width - (double)self->timeline_gutter) / self->days; cairo_move_to(cr, x, 0); cairo_line_to(cr, x, 1440*self->minute_scale); }
  cairo_stroke(cr);
  cairo_set_source_rgba(cr, color.red, color.green, color.blue, .8);
  PangoLayout *layout = gtk_widget_create_pango_layout(widget, NULL);
  for (gint h = 0; h < 24; h++) {
    g_autofree gchar *text = g_strdup_printf("%02d:00", h); pango_layout_set_text(layout, text, -1);
    cairo_move_to(cr, 4, 4 + h * 60*self->minute_scale); pango_cairo_show_layout(cr, layout);
  }
  g_object_unref(layout);
  return FALSE;
}
static gboolean create_at_time(GtkWidget *widget, GdkEventButton *event, CwcWindow *self) {
  if(event->button==1 && event->type==GDK_BUTTON_PRESS) { self->physical_hold=TRUE; self->release_until=0; }
  if(event->button==1 && event->type==GDK_BUTTON_RELEASE) { click_released(self); if(self->live_dirty) defer_updates(self); }
  if (event->button != 1 || event->type != GDK_BUTTON_RELEASE) return FALSE;
  if(event->window!=gtk_layout_get_bin_window(GTK_LAYOUT(widget))) return FALSE;
  gint x=event->x,y=event->y;
  if(GTK_IS_LAYOUT(widget)) {
    x-=gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(widget)));
    y-=gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(widget)));
  }
  g_autoptr(GDateTime) date=timeline_time(self,widget,x,y,0,NULL,TRUE);
  if (date) cwc_editor_open(GTK_WINDOW(self), self->snapshot, NULL, date, G_CALLBACK(reload), self);
  return date != NULL;
}
static gboolean focus_timed_event(GtkWidget *button,GdkEventFocus *event G_GNUC_UNUSED,gpointer data G_GNUC_UNUSED) {
  GdkEvent *current=gtk_get_current_event();gboolean keyboard=current && (current->type==GDK_KEY_PRESS || current->type==GDK_KEY_RELEASE);
  if(current) gdk_event_free(current);
  if(!keyboard) return FALSE;
  GtkWidget *layout=gtk_widget_get_ancestor(button,GTK_TYPE_LAYOUT);if(!layout) return FALSE;
  gint x=0,y=0;gtk_container_child_get(GTK_CONTAINER(layout),button,"x",&x,"y",&y,NULL);
  GtkAdjustment *horizontal=gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(layout)),*vertical=gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(layout));
  /* GtkLayout owns its scroll range. Keep the focused button's beginning in
   * view, including events taller or wider than the viewport. */
  gtk_adjustment_clamp_page(horizontal,x,x+MIN(gtk_widget_get_allocated_width(button),gtk_adjustment_get_page_size(horizontal)));
  gtk_adjustment_clamp_page(vertical,y,y+MIN(gtk_widget_get_allocated_height(button),gtk_adjustment_get_page_size(vertical)));
  return FALSE;
}
static void timeline_children(CwcWindow *self, gint width) {
  if (!self->layout || !self->range_start) return;
  if (!g_object_get_data(G_OBJECT(self->layout), "timeline-built")) {
    g_object_set_data(G_OBJECT(self->layout), "timeline-built", GINT_TO_POINTER(TRUE));
    GtkWidget *background=gtk_drawing_area_new();gtk_widget_set_has_window(background,FALSE);
    g_signal_connect(background,"draw",G_CALLBACK(timeline_draw),self);
    gtk_layout_put(GTK_LAYOUT(self->layout),background,0,0);
    g_object_set_data(G_OBJECT(self->layout),"timeline-background",background);
    for (guint d=0;d<self->days;d++) {
      g_autoptr(GDateTime) date=calendar_date(self->range_start,d);GDate fields=date_fields(date);g_autoptr(GTimeZone) zone=g_time_zone_new_local();
      g_autoptr(GArray) day=cwc_layout_day_pieces(zone,&fields,G_MININT64,G_MAXINT64);gboolean changed=day->len>1;
      for(guint j=0;self->snapshot && j<self->snapshot->events->len;j++) {
        CwcEvent *event=self->snapshot->events->pdata[j];if(event->all_day || !matches(self,event) || !day->len || !cwc_event_overlaps(event,g_array_index(day,CwcDayPiece,0).start,g_array_index(day,CwcDayPiece,day->len-1).end)) continue;
        g_autoptr(GArray) pieces=cwc_layout_day_pieces(zone,&fields,event->start,event->end);
        for(guint k=0;k<pieces->len;k++) {
          CwcDayPiece *piece=&g_array_index(pieces,CwcDayPiece,k);gint minutes=piece->minute;
          GtkWidget *button=event_button(self,event,TRUE);const gchar *old=gtk_button_get_label(GTK_BUTTON(button)),*summary=strchr(old,'\n');summary=summary ? summary+1:old;
          g_autoptr(GDateTime) from=g_date_time_new_from_unix_local(piece->start);
          g_autofree gchar *wall=g_date_time_format(from,"%H:%M"),*offset=offset_text(from);
          g_autofree gchar *clock=changed ? g_strdup_printf("%s %s",wall,offset):g_strdup(wall);
          g_autofree gchar *label=g_strdup_printf("%s%s%s\n%s",piece->before ? "‹ ":"",clock,piece->after ? " ›":"",summary);gtk_button_set_label(GTK_BUTTON(button),label);
          if(changed) g_object_set_data_full(G_OBJECT(button),"timeline-clock-label",g_strndup(label,strchr(label,'\n')-label),g_free);
          GtkWidget *caption=gtk_bin_get_child(GTK_BIN(button));gtk_label_set_xalign(GTK_LABEL(caption),0);gtk_label_set_yalign(GTK_LABEL(caption),0);gtk_label_set_ellipsize(GTK_LABEL(caption),PANGO_ELLIPSIZE_END);
          g_signal_connect(button,"focus-in-event",G_CALLBACK(focus_timed_event),NULL);g_signal_connect_object(caption,"style-updated",G_CALLBACK(timeline_font),self,0);
          if(self->focus_pending && !self->focus_minute && !g_strcmp0(gtk_widget_get_name(button),"calendar-focused-event")) self->focus_minute=minutes+1;
          CwcDayPiece *copy=g_new(CwcDayPiece,1);*copy=*piece;g_object_set_data_full(G_OBJECT(button),"timeline-piece",copy,g_free);
          g_object_set_data_full(G_OBJECT(button),"piece-date",g_date_time_ref(date),(GDestroyNotify)g_date_time_unref);
          g_object_set_data_full(G_OBJECT(button),"date-segment",g_date_time_ref(date),(GDestroyNotify)g_date_time_unref);
          g_object_set_data(G_OBJECT(button),"geometry-column",GUINT_TO_POINTER(d+1));g_object_set_data(G_OBJECT(button),"timeline-event",GINT_TO_POINTER(TRUE));
          g_object_set_data(G_OBJECT(button),"timeline-minute",GINT_TO_POINTER(minutes));g_object_set_data(G_OBJECT(button),"timeline-height",GINT_TO_POINTER(MAX(1,(gint)(piece->end_minute-piece->minute)-2)));
          gtk_layout_put(GTK_LAYOUT(self->layout),button,0,minutes);
        }
      }
    }
    gtk_widget_show_all(self->layout);
  }
  PangoLayout *text=gtk_widget_create_pango_layout(self->layout,NULL);gint gutter=56;
  for(guint h=0;h<24;h++) {
    g_autofree gchar *label=g_strdup_printf("%02u:00",h);gint pixels=0;
    pango_layout_set_text(text,label,-1);pango_layout_get_pixel_size(text,&pixels,NULL);gutter=MAX(gutter,pixels+8);
  }
  g_object_unref(text);self->timeline_gutter=gutter;
  g_object_set_data(G_OBJECT(self->layout),"timeline-gutter",GINT_TO_POINTER(gutter));
  if(self->time_gutter) gtk_widget_set_size_request(self->time_gutter,gutter,-1);
  if(self->header_scroll) gtk_widget_set_margin_end(self->header_scroll,MAX(0,gtk_widget_get_allocated_width(self->content)-width));
  gint column_minimum=32;
  GtkWidget *headers=self->day_headers ? g_object_get_data(G_OBJECT(self->day_headers),"date-columns"):NULL;
  if(headers) {
    GList *columns=gtk_container_get_children(GTK_CONTAINER(headers));
    for(GList *it=columns;it;it=it->next) {gint minimum=0;gtk_widget_get_preferred_width(it->data,&minimum,NULL);column_minimum=MAX(column_minimum,minimum);}
    g_list_free(columns);
  }
  gint content_height=1440*self->minute_scale;GList *children=gtk_container_get_children(GTK_CONTAINER(self->layout));
  g_autoptr(GPtrArray) days=g_ptr_array_new_with_free_func((GDestroyNotify)g_array_unref);
  for(guint d=0;d<self->days;d++) {
    GArray *spans=g_array_new(FALSE,FALSE,sizeof(CwcSpan));g_ptr_array_add(days,spans);gint minimum_width=28;
    for(GList *it=children;it;it=it->next) {
      GtkWidget *child=it->data;
      if(GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(child),"geometry-column"))!=d+1) continue;
      /* Measure without old requests so fonts can shrink. Visual intervals
       * reserve readable button height; the event's stored times stay intact. */
      gtk_widget_set_size_request(child,-1,-1);gint minimum=0,child_width=0;
      gtk_widget_get_preferred_height(child,&minimum,NULL);gtk_widget_get_preferred_width(child,&child_width,NULL);
      const gchar *clock=g_object_get_data(G_OBJECT(child),"timeline-clock-label");
      if(clock) {PangoLayout *caption=gtk_widget_create_pango_layout(gtk_bin_get_child(GTK_BIN(child)),clock);gint pixels=0;pango_layout_get_pixel_size(caption,&pixels,NULL);g_object_unref(caption);child_width=MAX(child_width,pixels+20);}
      minimum_width=MAX(minimum_width,child_width);
      gint top=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(child),"timeline-minute"))*self->minute_scale;
      gint height=MAX(30,MAX(minimum,(gint)(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(child),"timeline-height"))*self->minute_scale)));
      CwcSpan span={top,top+height+2,0,0,child};g_array_append_val(spans,span);
    }
    cwc_layout_spans(spans);
    for(guint i=0;i<spans->len;i++) column_minimum=MAX(column_minimum,(gint)g_array_index(spans,CwcSpan,i).lanes*(minimum_width+4));
  }
  /* Dense columns keep their actual GTK minimum width. Linked horizontal
   * positions move date headers with the timeline instead of overlapping. */
  gint content_width=MAX(width,gutter+(gint)self->days*column_minimum);
  /* Fix scrollbar visibility from measured content. GtkLayout must not lose
   * an edge position while the scroller probes intermediate allocations. */
  self->timeline_has_hbar=content_width>width;
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(gtk_widget_get_parent(self->layout)),self->timeline_has_hbar ? GTK_POLICY_ALWAYS:GTK_POLICY_NEVER,GTK_POLICY_ALWAYS);
  double col_width=(content_width-gutter)/(double)self->days;
  g_object_set_data(G_OBJECT(self->layout),"timeline-content-width",GINT_TO_POINTER(content_width));
  if(self->day_headers) gtk_widget_set_size_request(self->day_headers,content_width,-1);
  for(guint d=0;d<self->days;d++) {
    GArray *spans=days->pdata[d];
    for(guint i=0;i<spans->len;i++) {
      CwcSpan *span=&g_array_index(spans,CwcSpan,i);GtkWidget *child=span->data;
      g_object_set_data(G_OBJECT(child),"geometry-lane",GUINT_TO_POINTER(span->lane));
      g_object_set_data(G_OBJECT(child),"geometry-lanes",GUINT_TO_POINTER(span->lanes));
      gtk_widget_set_size_request(child,MAX(28,(gint)(col_width/span->lanes)-4),span->end-span->start-2);
      gtk_layout_move(GTK_LAYOUT(self->layout),child,gutter+2+col_width*d+col_width*span->lane/span->lanes,span->start);
      content_height=MAX(content_height,span->end);
    }
  }
  g_list_free(children);
  GtkWidget *background=g_object_get_data(G_OBJECT(self->layout),"timeline-background");
  gtk_widget_set_size_request(background,content_width,content_height);gtk_layout_set_size(GTK_LAYOUT(self->layout),content_width,content_height);
}
/* Preserve the native drag source window while replacing the other items. */
static void drag_period_render(CwcWindow *self) {
  if(!self->layout || !self->day_headers) return;
  GtkWidget *columns=g_object_get_data(G_OBJECT(self->day_headers),"date-columns");
  GList *boxes=gtk_container_get_children(GTK_CONTAINER(columns));guint d=0;
  for(GList *it=boxes;it;it=it->next,d++) {
    GtkWidget *box=it->data;GList *children=gtk_container_get_children(GTK_CONTAINER(box));
    for(GList *c=children;c;c=c->next) if(c->data!=self->drag_source) gtk_widget_destroy(c->data);
    g_list_free(children);
    g_autoptr(GDateTime) date=calendar_date(self->range_start,d);
    g_object_set_data_full(G_OBJECT(box),"drop-date",g_date_time_ref(date),(GDestroyNotify)g_date_time_unref);
    GtkWidget *header=date_button(self,date,"%a\n%e %b");g_object_set_data(G_OBJECT(box),"date-header",header);
    gtk_box_pack_start(GTK_BOX(box),header,FALSE,FALSE,0);gtk_box_reorder_child(GTK_BOX(box),header,0);
    guint count=0;
    for(guint j=0;self->snapshot && j<self->snapshot->events->len;j++) {
      CwcEvent *event=self->snapshot->events->pdata[j];
      if(!event->all_day || !matches(self,event) || !event_on_day(event,date)) continue;
      if(count++>=2) continue;
      GtkWidget *button=event_button(self,event,FALSE);
      g_object_set_data_full(G_OBJECT(button),"date-segment",g_date_time_ref(date),(GDestroyNotify)g_date_time_unref);
      gtk_box_pack_start(GTK_BOX(box),button,FALSE,FALSE,0);
    }
    if(count>2) gtk_box_pack_start(GTK_BOX(box),more_events(self,date,count-2,TRUE),FALSE,FALSE,0);
  }
  g_list_free(boxes);
  GList *children=gtk_container_get_children(GTK_CONTAINER(self->layout));
  for(GList *it=children;it;it=it->next) {
    if(it->data==self->drag_source) {
      g_object_set_data(G_OBJECT(it->data),"geometry-column",NULL);gtk_layout_move(GTK_LAYOUT(self->layout),it->data,-20000,0);
    } else gtk_widget_destroy(it->data);
  }
  g_list_free(children);g_object_set_data(G_OBJECT(self->layout),"timeline-built",NULL);
  timeline_children(self,self->layout_width);gtk_widget_show_all(self->day_headers);
  gtk_widget_queue_draw(self->layout);
}
static gboolean zoom_timeline(GtkWidget *widget G_GNUC_UNUSED,GdkEventScroll *event,CwcWindow *self) {
  if(!self->layout || self->drag_active || self->pointer_active) return FALSE;
  gint origin_x=0,origin_y=0;gdk_window_get_origin(gtk_layout_get_bin_window(GTK_LAYOUT(self->layout)),&origin_x,&origin_y);
  double content_x=event->x_root-origin_x,content_y=event->y_root-origin_y;
  if(content_x<0 || content_x>=self->timeline_gutter) return FALSE;
  double delta=0;
  if(event->direction==GDK_SCROLL_UP) delta=-1;
  else if(event->direction==GDK_SCROLL_DOWN) delta=1;
  else if(event->direction==GDK_SCROLL_SMOOTH) delta=event->delta_y;
  else return FALSE;
  double scale=CLAMP(self->minute_scale*pow(1.2,-delta),.5,4.0);
  if(fabs(scale-self->minute_scale)<.0001) return TRUE;
  GtkAdjustment *vertical=gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(self->layout));
  double view_y=content_y-gtk_adjustment_get_value(vertical),minute=content_y/self->minute_scale;
  self->minute_scale=scale;
  g_object_set_data(G_OBJECT(self->layout),"timeline-scale",GINT_TO_POINTER((gint)(scale*1000)));
  self->scroll_position=MAX(0,minute*scale-view_y);
  self->horizontal_position=gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(self->layout)));
  self->restore_scroll=TRUE;queue_timeline_layout(self);
  return TRUE;
}
static gboolean rebuild_timeline(gpointer data) {
  CwcWindow *self = data;self->timeline_resize=0;
  if(interaction_active(self) && !self->navigation_busy) { defer_updates(self); return G_SOURCE_REMOVE; }
  if (!self->destroyed && self->layout) {
    timeline_children(self, self->layout_width);
    gtk_widget_queue_resize(self->layout);
    GtkAllocation allocation; gtk_widget_get_allocation(self->layout, &allocation);
    gtk_widget_size_allocate(self->layout, &allocation);
    if (self->restore_scroll) {
      gtk_adjustment_set_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(self->layout)), self->scroll_position);
      gtk_adjustment_set_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(self->layout)),self->horizontal_position);self->restore_scroll=FALSE;
    }
    if (self->focus_pending && focus_result(self->content)) { self->focus_pending = FALSE; gtk_window_set_focus_visible(GTK_WINDOW(self), TRUE); }
    if (self->focus_minute) {
      gtk_adjustment_set_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(self->layout)), MAX(0, (self->focus_minute - 1)*self->minute_scale - 60)); self->focus_minute = 0;
    }
  }
  return G_SOURCE_REMOVE;
}
static void queue_timeline_layout(CwcWindow *self) {
  if(!self->destroyed && self->layout && !self->timeline_resize)
    self->timeline_resize=g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,rebuild_timeline,g_object_ref(self),g_object_unref);
}
static void timeline_settings(GObject *settings G_GNUC_UNUSED,GParamSpec *spec G_GNUC_UNUSED,CwcWindow *self) {
  queue_timeline_layout(self);
}
static void allocated(GtkWidget *widget,GtkAllocation *a,CwcWindow *self) {
  if(widget==self->layout && a->width!=self->layout_width) {
    self->layout_width=a->width;queue_timeline_layout(self);
  }
}
static void sync_timeline_header(GtkAdjustment *changed G_GNUC_UNUSED,GtkWidget *viewport) {
  GtkAdjustment *body=g_object_get_data(G_OBJECT(viewport),"timeline-horizontal");
  GtkWidget *headers=gtk_bin_get_child(GTK_BIN(viewport)),*grid=headers ? g_object_get_data(G_OBJECT(headers),"date-columns"):NULL;
  if(!body || !grid) return;
  double start=gtk_adjustment_get_value(body),end=start+gtk_adjustment_get_page_size(body);
  /* The timeline owns the scroll range. Header allocation must not clamp it. */
  gtk_adjustment_set_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(viewport)),start);
  GList *columns=gtk_container_get_children(GTK_CONTAINER(grid));
  for(GList *it=columns;it;it=it->next) {
    GList *buttons=gtk_container_get_children(GTK_CONTAINER(it->data));
    for(GList *item=buttons;item;item=item->next) {
      GtkWidget *button=item->data,*label=GTK_IS_BUTTON(button) ? gtk_bin_get_child(GTK_BIN(button)):NULL;
      if(!GTK_IS_LABEL(label)) continue;
      gint x=0,y=0,text_width=0;if(!gtk_widget_translate_coordinates(label,headers,0,0,&x,&y)) continue;
      gint width=gtk_widget_get_allocated_width(label);pango_layout_get_pixel_size(gtk_label_get_layout(GTK_LABEL(label)),&text_width,NULL);
      double left=MAX(start,x),right=MIN(end,x+width),align=g_object_get_data(G_OBJECT(button),"event") ? 0:.5;
      if(right>left && width>text_width) {
        double position=g_object_get_data(G_OBJECT(button),"event") ? MAX(x,start+4):(left+right-text_width)/2;
        align=CLAMP((position-x)/(width-text_width),0,1);
      }
      gtk_label_set_xalign(GTK_LABEL(label),align);
    }
    g_list_free(buttons);
  }
  g_list_free(columns);
}
static void timeline_header_allocated(GtkWidget *viewport,GtkAllocation *allocation G_GNUC_UNUSED,gpointer data G_GNUC_UNUSED) {sync_timeline_header(NULL,viewport);}
static gboolean scroll_timeline_header(GtkWidget *widget G_GNUC_UNUSED,GdkEventScroll *event,GtkAdjustment *body) {
  double delta=0,dx=0,dy=0;
  if(event->direction==GDK_SCROLL_LEFT) delta=-1;
  else if(event->direction==GDK_SCROLL_RIGHT) delta=1;
  else if(event->direction==GDK_SCROLL_UP && (event->state&GDK_SHIFT_MASK)) delta=-1;
  else if(event->direction==GDK_SCROLL_DOWN && (event->state&GDK_SHIFT_MASK)) delta=1;
  else if(gdk_event_get_scroll_deltas((GdkEvent *)event,&dx,&dy)) delta=dx ? dx:(event->state&GDK_SHIFT_MASK) ? dy:0;
  if(delta) gtk_adjustment_set_value(body,gtk_adjustment_get_value(body)+delta*MAX(10,gtk_adjustment_get_step_increment(body)));
  return TRUE;
}
static gboolean focus_timeline_header(GtkWidget *button,GdkEventFocus *event G_GNUC_UNUSED,GtkAdjustment *body) {
  GtkWidget *viewport=gtk_widget_get_ancestor(button,GTK_TYPE_VIEWPORT);if(!viewport) return FALSE;
  GtkWidget *headers=gtk_bin_get_child(GTK_BIN(viewport));gint x=0,y=0;
  if(gtk_widget_translate_coordinates(button,headers,0,0,&x,&y)) {
    double center=x+gtk_widget_get_allocated_width(button)/2.0;
    gtk_adjustment_clamp_page(body,center-32,center+32);
  }
  return FALSE;
}
static gboolean render(CwcWindow *self) {
  if(self->destroyed) return FALSE;
  if(self->navigation_busy && self->navigation_old) {defer_updates(self);return FALSE;}
  if(interaction_active(self) && !self->navigation_busy) { defer_updates(self); return FALSE; }
  stop_drag_scroll(self);
  GtkWidget *focused = gtk_window_get_focus(GTK_WINDOW(self));
  if (focused && !g_strcmp0(gtk_widget_get_name(focused), "calendar-focused-event")) self->focus_pending = TRUE;
  double scroll_position = self->restore_scroll ? self->scroll_position : self->layout ? gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(self->layout))) : 420;
  self->horizontal_position=self->restore_scroll ? self->horizontal_position:self->layout ? gtk_adjustment_get_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(self->layout))):0;
  self->scroll_position = scroll_position; self->restore_scroll = TRUE;
  if(self->navigation_busy && !self->navigation_old) {
    self->navigation_old=self->content;
    self->content=gtk_box_new(GTK_ORIENTATION_VERTICAL,0);cwc_event_tooltip_watch(self->content);g_autofree gchar *page_name=g_strdup_printf("page-%u",self->generation);gtk_stack_add_named(GTK_STACK(self->stack),self->content,page_name);
  }
  self->layout = NULL;self->day_headers=NULL;self->time_gutter=NULL;self->header_scroll=NULL;
  gtk_container_foreach(GTK_CONTAINER(self->content), clear, NULL);
  if (!self->range_start) return TRUE;
  if (!self->days) render_month(self);
  else {
    GtkWidget *headers = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0), *space = gtk_label_new(NULL), *columns = gtk_grid_new();
    self->day_headers=headers;self->time_gutter=space;
    g_signal_connect_object(space,"style-updated",G_CALLBACK(timeline_font),self,0);
    g_object_set_data_full(G_OBJECT(headers),"date-columns",g_object_ref(columns),g_object_unref);
    gtk_widget_set_size_request(space, self->timeline_gutter, -1);
    gtk_box_pack_start(GTK_BOX(headers), space, FALSE, FALSE, 0);
    gtk_grid_set_column_homogeneous(GTK_GRID(columns), TRUE);
    gtk_box_pack_start(GTK_BOX(headers), columns, TRUE, TRUE, 0);
    for (guint d = 0; d < self->days; d++) {
      g_autoptr(GDateTime) date=calendar_date(self->range_start,d);
      GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
      drop_target(self, box, date);gtk_widget_set_name(box,"calendar-day-column");
      GtkWidget *header=date_button(self,date,"%a\n%e %b");g_object_set_data(G_OBJECT(box),"date-header",header);
      gtk_box_pack_start(GTK_BOX(box),header,FALSE,FALSE,0);
      g_autoptr(GPtrArray) all_day=g_ptr_array_new();
      for(guint i=0;self->snapshot && i<self->snapshot->events->len;i++) {
        CwcEvent *event=self->snapshot->events->pdata[i];
        if(!event->all_day || !matches(self,event) || !event_on_day(event,date)) continue;
        /* A located event remains directly visible when this date overflows. */
        if(event_is_focused(self,event)) g_ptr_array_insert(all_day,0,event);else g_ptr_array_add(all_day,event);
      }
      for(guint i=0;i<MIN(2,all_day->len);i++) {
        GtkWidget *button=event_button(self,all_day->pdata[i],FALSE);g_object_set_data_full(G_OBJECT(button),"date-segment",g_date_time_ref(date),(GDestroyNotify)g_date_time_unref);
        gtk_box_pack_start(GTK_BOX(box),button,FALSE,FALSE,0);
      }
      if(all_day->len>2) gtk_box_pack_start(GTK_BOX(box),more_events(self,date,all_day->len-2,TRUE),FALSE,FALSE,0);
      gtk_grid_attach(GTK_GRID(columns), box, d, 0, 1, 1);
    }
    GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);atk_object_set_name(gtk_widget_get_accessible(scroll),_("Calendar"));gtk_widget_set_name(scroll,"calendar-timeline-scroll");
    /* Reserve scrollbar space so edge events remain fully clickable. */
    gtk_scrolled_window_set_overlay_scrolling(GTK_SCROLLED_WINDOW(scroll),FALSE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),self->timeline_has_hbar ? GTK_POLICY_ALWAYS:GTK_POLICY_NEVER,GTK_POLICY_ALWAYS);
    GtkAdjustment *horizontal=gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scroll));
    self->header_scroll=gtk_scrolled_window_new(NULL,NULL);atk_object_set_name(gtk_widget_get_accessible(self->header_scroll),_("Calendar"));gtk_widget_set_name(self->header_scroll,"calendar-day-header-scroll");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(self->header_scroll),GTK_POLICY_EXTERNAL,GTK_POLICY_NEVER);
    GtkAdjustment *header_horizontal=gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(self->header_scroll));
    GtkWidget *viewport=gtk_viewport_new(header_horizontal,NULL);gtk_viewport_set_shadow_type(GTK_VIEWPORT(viewport),GTK_SHADOW_NONE);
    g_object_set_data_full(G_OBJECT(viewport),"timeline-horizontal",g_object_ref(horizontal),g_object_unref);
    g_signal_connect_object(horizontal,"value-changed",G_CALLBACK(sync_timeline_header),viewport,0);
    g_signal_connect_object(horizontal,"changed",G_CALLBACK(sync_timeline_header),viewport,0);
    g_signal_connect_object(header_horizontal,"value-changed",G_CALLBACK(sync_timeline_header),viewport,0);
    g_signal_connect_object(header_horizontal,"changed",G_CALLBACK(sync_timeline_header),viewport,0);
    g_signal_connect(viewport,"size-allocate",G_CALLBACK(timeline_header_allocated),NULL);
    g_signal_connect_object(self->header_scroll,"scroll-event",G_CALLBACK(scroll_timeline_header),horizontal,0);
    GList *date_columns=gtk_container_get_children(GTK_CONTAINER(columns));
    for(GList *it=date_columns;it;it=it->next) g_signal_connect_object(g_object_get_data(G_OBJECT(it->data),"date-header"),"focus-in-event",G_CALLBACK(focus_timeline_header),horizontal,0);
    g_list_free(date_columns);
    gtk_container_add(GTK_CONTAINER(viewport),headers);gtk_container_add(GTK_CONTAINER(self->header_scroll),viewport);
    gtk_box_pack_start(GTK_BOX(self->content),self->header_scroll,FALSE,FALSE,0);
    self->layout=gtk_layout_new(horizontal,NULL);
    gtk_widget_add_events(scroll,GDK_SCROLL_MASK|GDK_SMOOTH_SCROLL_MASK);
    g_signal_connect(scroll,"scroll-event",G_CALLBACK(zoom_timeline),self);
    g_object_set_data(G_OBJECT(self->layout),"timeline-scale",GINT_TO_POINTER((gint)(self->minute_scale*1000)));
    gtk_widget_add_events(self->layout, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK); g_signal_connect(self->layout, "button-press-event", G_CALLBACK(create_at_time), self);
    g_signal_connect(self->layout, "button-release-event", G_CALLBACK(create_at_time), self);
    gtk_widget_set_name(self->layout, "calendar-timeline"); drop_target(self, self->layout, NULL);
    gtk_layout_set_size(GTK_LAYOUT(self->layout), 600, 1440);
    gtk_container_add(GTK_CONTAINER(scroll), self->layout);
    gtk_box_pack_start(GTK_BOX(self->content), scroll, TRUE, TRUE, 0);
    self->layout_width = 0;
    g_signal_connect(self->layout, "size-allocate", G_CALLBACK(allocated), self);
    gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll)), scroll_position);
  }
  g_object_set_data(G_OBJECT(self->content),"rendered-days",GUINT_TO_POINTER(self->days));
  gtk_widget_show_all(self->content);
  if(self->navigation_busy && self->navigation_old) {
    gtk_stack_set_transition_type(GTK_STACK(self->stack),self->navigation_direction>0 ? GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT:GTK_STACK_TRANSITION_TYPE_SLIDE_RIGHT);
    gtk_stack_set_visible_child(GTK_STACK(self->stack),self->content);
    if(!gtk_stack_get_transition_running(GTK_STACK(self->stack))) finish_navigation(self);
  }
  return TRUE;
}
typedef struct { GWeakRef window; guint generation; gboolean drag; } Load;
static void loaded(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data) {
  Load *load = data;
  g_autoptr(CwcWindow) self = g_weak_ref_get(&load->window);
  g_autoptr(GError) error = NULL;
  CwcSnapshot *snapshot = cwc_snapshot_load_finish(result, &error);
  if (self && !self->destroyed && self->generation == load->generation) {
    if(self->loading_delay) {g_source_remove(self->loading_delay);self->loading_delay=0;}
    gtk_spinner_stop(GTK_SPINNER(self->spinner)); gtk_widget_hide(self->loading);
    if(snapshot && load->drag && self->drag_active) {
      cwc_snapshot_free(self->snapshot);self->snapshot=snapshot;snapshot=NULL;drag_period_render(self);
    } else if(snapshot && interaction_active(self) && !self->navigation_busy) defer_updates(self);
    else if (snapshot) {
      /* Widget event data stays owned until the replacement is committed. */
      g_autoptr(CwcSnapshot) previous_snapshot = g_steal_pointer(&self->snapshot);
      g_autofree gchar *previous_status = g_strdup(gtk_label_get_text(GTK_LABEL(self->status)));
      self->snapshot = snapshot; snapshot = NULL;
      if(self->days==1) for(guint i=0;i<self->snapshot->events->len;) {
        CwcEvent *event=self->snapshot->events->pdata[i];
        if(event_on_day(event,self->range_start)) i++;else g_ptr_array_remove_index(self->snapshot->events,i);
      }
      cwc_calendar_selector_set_snapshot(CWC_CALENDAR_SELECTOR(self->calendar_selector),self->snapshot);
      g_autofree gchar *status = cwc_snapshot_status(self->snapshot);
      if (!*status && !self->location_missing) {
        guint selected=0;for(guint i=0;i<self->snapshot->calendars->len;i++) selected+=((CwcCalendar *)self->snapshot->calendars->pdata[i])->selected;
        const gchar *empty=!self->snapshot->calendars->len ? _("Add an account to display your calendars") : !selected ? _("All calendars are hidden — choose calendars to display") : self->days && !self->snapshot->events->len ? _("No events in this date range"):"";
        g_free(status);status=g_strdup(empty);
      }
      g_autofree gchar *display_status = self->location_missing ? g_strconcat(status, *status ? "\n" : "", _("Refresh search results to locate this event."), NULL) : g_strdup(status);
      gtk_label_set_text(GTK_LABEL(self->status), display_status);
      if (!self->destroyed && !render(self)) {
        snapshot = g_steal_pointer(&self->snapshot);
        self->snapshot = g_steal_pointer(&previous_snapshot);
        gtk_label_set_text(GTK_LABEL(self->status), previous_status);
      } else if (!self->destroyed) {
        gtk_widget_set_sensitive(self->import_button, TRUE); gtk_widget_set_sensitive(self->export_button, TRUE);
        if (self->focus_uid && self->focus_pending) {
          gboolean found = FALSE;
          for (guint i = 0; i < self->snapshot->events->len && !found; i++) {
            CwcEvent *event = self->snapshot->events->pdata[i]; g_autofree gchar *rid = cwc_component_rid(event->component);
            found = !g_strcmp0(event->calendar_uid, self->focus_calendar) && !g_strcmp0(i_cal_component_get_uid(event->component), self->focus_uid) && !g_strcmp0(rid, self->focus_rid);
          }
          if (!found) {
            clear_location(self); self->location_missing=TRUE; g_autofree gchar *previous = cwc_snapshot_status(self->snapshot);
            g_autofree gchar *message = g_strconcat(previous, *previous ? "\n" : "", _("Refresh search results to locate this event."), NULL); gtk_label_set_text(GTK_LABEL(self->status), message);
          }
        }
        if (self->new_event_date) {
          GtkWidget *editor=cwc_editor_open(GTK_WINDOW(self), self->snapshot, NULL, self->new_event_date, G_CALLBACK(reload), self);
          if(self->new_event_all_day) {
            g_autoptr(GDateTime) next=calendar_date(self->new_event_date,1);
            g_autoptr(ICalComponent) proposal=cwc_event_build("",self->new_event_date,next,TRUE,NULL);
            g_autoptr(GError) error=NULL;
            if(!proposal || !cwc_editor_propose_times(editor,proposal,&error)) {
              gtk_widget_destroy(editor);if(error) gtk_label_set_text(GTK_LABEL(self->status),error->message);
            }
          }
          self->new_event_all_day=FALSE;
          g_clear_pointer(&self->new_event_date, g_date_time_unref);
        }
        if (self->open_pending) {
          cwc_editor_open_pending(GTK_WINDOW(self), self->snapshot, self->open_pending, G_CALLBACK(reload), self);
          g_clear_pointer(&self->open_pending, g_free);
        }
        if (self->open_uid) {
          for (guint i = 0; i < self->snapshot->events->len; i++) {
            CwcEvent *ev = self->snapshot->events->pdata[i];
            g_autofree gchar *rid = cwc_component_rid(ev->component);
            if (!g_strcmp0(ev->calendar_uid, self->open_calendar) && !g_strcmp0(i_cal_component_get_uid(ev->component), self->open_uid)
                && (!self->open_rid || !g_strcmp0(rid, self->open_rid))) {
              cwc_editor_open(GTK_WINDOW(self), self->snapshot, ev, NULL, G_CALLBACK(reload), self); break;
            }
          }
          g_clear_pointer(&self->open_uid, g_free); g_clear_pointer(&self->open_calendar, g_free); g_clear_pointer(&self->open_rid, g_free);
        }
        if(self->navigation_busy) self->navigation_notify=TRUE;else g_signal_emit_by_name(self, "calendar-loaded");
      }
    } else if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
      gtk_label_set_text(GTK_LABEL(self->status),error->message);
      if(self->navigation_busy) {
        g_clear_pointer(&self->date,g_date_time_unref);self->date=g_date_time_ref(self->navigation_date);
        g_clear_pointer(&self->range_start,g_date_time_unref);self->range_start=g_date_time_ref(self->navigation_range);
        g_autofree gchar *title=g_date_time_format(self->date,"%B %Y");gtk_button_set_label(GTK_BUTTON(self->title),title);finish_navigation(self);
      }
    }
  }
  cwc_snapshot_free(snapshot); g_weak_ref_clear(&load->window); g_free(load);
}
static void load_drag_period(CwcWindow *self) {
  gint step=self->period_direction*(gint)self->days;
  GDateTime *date=calendar_date(self->date,step),*range=calendar_date(self->range_start,step);
  g_date_time_unref(self->date);self->date=date;g_date_time_unref(self->range_start);self->range_start=range;
  g_autofree gchar *title=g_date_time_format(self->date,"%B %Y");gtk_button_set_label(GTK_BUTTON(self->title),title);
  drag_period_render(self);self->live_dirty=TRUE;
  if(self->cancel) g_cancellable_cancel(self->cancel);
  g_clear_object(&self->cancel);self->cancel=g_cancellable_new();
  g_autoptr(GDateTime) last=calendar_date(range,self->days),begin=display_midnight(range),end=display_midnight(last);
  Load *load=g_new0(Load,1);g_weak_ref_init(&load->window,self);load->generation=++self->generation;load->drag=TRUE;
  g_autoptr(GTimeZone) zone=g_time_zone_new_local();
  cwc_snapshot_load_async(g_date_time_to_unix(begin),g_date_time_to_unix(end),g_time_zone_get_identifier(zone),self->cancel,loaded,load);
}
static GDateTime *start_of_week(GDateTime *date) {
  gint offset=(g_date_time_get_day_of_week(date)%7+7-cwc_preferences_current_week_start())%7;
  return g_date_time_add_days(date,-offset);
}
static gboolean show_loading(gpointer data) {
  CwcWindow *self=data;self->loading_delay=0;
  if(!self->destroyed) {gtk_widget_show(self->loading);gtk_spinner_start(GTK_SPINNER(self->spinner));}
  return G_SOURCE_REMOVE;
}
static void refresh(CwcWindow *self) {
  if (self->destroyed) return;
  if(interaction_active(self) && !self->navigation_starting) { defer_updates(self); return; }
  g_autoptr(GDateTime) previous_range=self->range_start ? g_date_time_ref(self->range_start):NULL;
  if (self->cancel) g_cancellable_cancel(self->cancel);
  g_clear_object(&self->cancel); self->cancel = g_cancellable_new();
  g_clear_pointer(&self->range_start, g_date_time_unref);
  if (!self->days) {
    g_autoptr(GDateTime) first = g_date_time_new_utc(g_date_time_get_year(self->date), g_date_time_get_month(self->date), 1, 0, 0, 0);
    self->range_start = start_of_week(first);
  } else if (self->days == 7) self->range_start = start_of_week(self->date);
  else self->range_start = g_date_time_ref(self->date);
  g_autoptr(GDateTime) last_date=calendar_date(self->range_start,self->days ?: 7*month_weeks(self->range_start)),first_date=calendar_date(self->range_start,0);
  g_autoptr(GDateTime) begin=display_midnight(first_date),end=display_midnight(last_date);
  g_autofree gchar *title = g_date_time_format(self->date, "%B %Y"); gtk_button_set_label(GTK_BUTTON(self->title), title);
  if(!self->navigation_busy && (!previous_range || calendar_day(previous_range)!=calendar_day(self->range_start) ||
     GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(self->content),"rendered-days"))!=self->days)) render(self);
  if(self->loading_delay) g_source_remove(self->loading_delay);
  self->loading_delay=g_timeout_add(180,show_loading,self);
  Load *load = g_new0(Load, 1); g_weak_ref_init(&load->window, self); load->generation = ++self->generation;
  g_autoptr(GTimeZone) zone = g_time_zone_new_local();
  gint64 query_start=g_date_time_to_unix(begin),query_end=g_date_time_to_unix(end);
  if(query_start==query_end) {query_start-=86400;query_end+=86400;}
  cwc_snapshot_load_async(query_start, query_end,
    g_time_zone_get_identifier(zone), self->cancel, loaded, load);
}
static gboolean navigation_ready(gpointer data) {
  CwcWindow *self=data;self->navigation_finish=0;
  if(self->destroyed) return G_SOURCE_REMOVE;
  if(self->navigation_old) {gtk_widget_destroy(self->navigation_old);self->navigation_old=NULL;}
  self->navigation_busy=FALSE;
  g_clear_pointer(&self->navigation_date,g_date_time_unref);g_clear_pointer(&self->navigation_range,g_date_time_unref);
  gtk_widget_set_sensitive(self->stack,TRUE);gtk_widget_set_sensitive(self->toolbar,TRUE);
  if(self->navigation_notify) {self->navigation_notify=FALSE;g_signal_emit_by_name(self,"calendar-loaded");}
  if(self->live_dirty) defer_updates(self);
  return G_SOURCE_REMOVE;
}
static void finish_navigation(CwcWindow *self) {
  if(self->navigation_busy && !self->navigation_finish)
    self->navigation_finish=g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,navigation_ready,g_object_ref(self),g_object_unref);
}
static void navigation_transition(GObject *stack,GParamSpec *spec G_GNUC_UNUSED,CwcWindow *self) {
  if(self->navigation_old && !gtk_stack_get_transition_running(GTK_STACK(stack))) finish_navigation(self);
}
static void view_changed(GtkToggleButton *button, CwcWindow *self) {
  if (!gtk_toggle_button_get_active(button) || self->navigation_busy) return;
  clear_location(self);
  const guint days[] = {1, 3, 7, 0};
  self->days = days[GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "view-index"))];
  refresh(self);
}
static void navigate(GtkButton *button, CwcWindow *self) {
  if(self->navigation_busy || self->drag_active || self->pointer_active || self->context_menu_active) return;
  clear_location(self);
  gint step = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "step"));
  self->navigation_busy=TRUE;self->navigation_starting=TRUE;self->navigation_direction=step;
  self->navigation_date=g_date_time_ref(self->date);self->navigation_range=g_date_time_ref(self->range_start);
  gtk_widget_set_sensitive(self->stack,FALSE);gtk_widget_set_sensitive(self->toolbar,FALSE);
  GDateTime *date = self->days ? g_date_time_add_days(self->date, step * self->days) : g_date_time_add_months(self->date, step);
  g_date_time_unref(self->date); self->date = date; refresh(self);self->navigation_starting=FALSE;
}
static void select_visible_date(GtkWidget *widget,CwcWindow *self) {
  if(g_object_get_data(G_OBJECT(widget),"date-header-button")) {highlight_date(widget,self);focus_requested_date(widget);}
  if(GTK_IS_CONTAINER(widget)) {GList *children=gtk_container_get_children(GTK_CONTAINER(widget));for(GList *it=children;it;it=it->next) select_visible_date(it->data,self);g_list_free(children);}
}
/* Civil time and the browsed range are independent. Updating date decorations
 * in place also preserves pointer targets, focus, open lists and scroll offsets. */
static gboolean clock_tick(gpointer data) {
  CwcWindow *self=data;
  if(!gtk_widget_get_mapped(GTK_WIDGET(self))) return G_SOURCE_CONTINUE;
  g_autoptr(GDateTime) now=g_date_time_new_now_local();
  gboolean zone_changed=self->current_day &&
    (g_strcmp0(g_time_zone_get_identifier(g_date_time_get_timezone(now)),g_time_zone_get_identifier(g_date_time_get_timezone(self->current_day))) ||
     g_date_time_get_utc_offset(now)!=g_date_time_get_utc_offset(self->current_day));
  gboolean day_changed=!self->current_day || calendar_day(now)!=calendar_day(self->current_day);
  if(!day_changed && !zone_changed) return G_SOURCE_CONTINUE;
  g_clear_pointer(&self->current_day,g_date_time_unref);self->current_day=g_date_time_ref(now);
  select_visible_date(self->content,self);
  if(self->navigation_old) select_visible_date(self->navigation_old,self);
  /* Timed event placement must use the updated local timezone after a change. */
  if(zone_changed) refresh(self);
  return G_SOURCE_CONTINUE;
}
static void mapped(CwcWindow *self) { clock_tick(self);refresh(self); }
static void today(GtkButton *button G_GNUC_UNUSED, CwcWindow *self) {
  if(self->navigation_busy) return;
  g_autoptr(GDateTime) now = g_date_time_new_now_local(), date=calendar_date(now,0);
  clear_location(self);
  gboolean same_month=self->date && g_date_time_get_year(self->date)==g_date_time_get_year(date) &&
                      g_date_time_get_month(self->date)==g_date_time_get_month(date);
  g_clear_pointer(&self->date, g_date_time_unref);self->date=g_date_time_ref(date);
  /* A leading or trailing date belongs to a different month page. */
  g_autoptr(GDateTime) end=self->range_start && self->days ? calendar_date(self->range_start,self->days):NULL;
  gboolean visible=self->days ? end && calendar_day(date)>=calendar_day(self->range_start) && calendar_day(date)<calendar_day(end) : same_month;
  if(self->snapshot && visible) {
    self->date_focus_pending=TRUE;select_visible_date(self->content,self);self->date_focus_pending=FALSE;
    if(self->layout) {
      GtkAdjustment *vertical=gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(self->layout));
      double minute=g_date_time_get_hour(now)*60+g_date_time_get_minute(now);
      gtk_adjustment_set_value(vertical,MAX(0,minute*self->minute_scale-gtk_adjustment_get_page_size(vertical)/3));
    }
    g_autofree gchar *title=g_date_time_format(self->date,"%B %Y");gtk_button_set_label(GTK_BUTTON(self->title),title);return;
  }
  refresh(self);
}
static GDateTime *picker_input_date(CwcWindow *self) {
  const gchar *text=gtk_entry_get_text(GTK_ENTRY(self->date_input));
  if(strlen(text)!=10 || text[4]!='-' || text[7]!='-') return NULL;
  for(guint i=0;i<10;i++) if(i!=4 && i!=7 && !g_ascii_isdigit(text[i])) return NULL;
  gint year=0,month=0,day=0;if(sscanf(text,"%d-%d-%d",&year,&month,&day)!=3 || !g_date_valid_dmy(day,month,year)) return NULL;
  return g_date_time_new_utc(year,month,day,0,0,0);
}
static void fit_picker(CwcWindow *self) {
  /* Reserve gaps between the rendered date numbers, including large fonts. */
  gtk_widget_set_size_request(self->picker,-1,-1);gint minimum=0,number_width=0;gtk_widget_get_preferred_width(self->picker,&minimum,NULL);
  PangoLayout *numbers=gtk_widget_create_pango_layout(self->picker,NULL);
  for(guint day=1;day<=31;day++) {g_autofree gchar *text=g_strdup_printf("%u",day);gint width=0;pango_layout_set_text(numbers,text,-1);pango_layout_get_pixel_size(numbers,&width,NULL);number_width=MAX(number_width,width);}
  g_object_unref(numbers);gtk_widget_set_size_request(self->picker,MAX(minimum,7*(number_width+12)+16),-1);
  gint x=0,y=0,fixed=0;if(!gtk_widget_translate_coordinates(self->title,GTK_WIDGET(self),0,0,&x,&y)) return;
  gint above=MAX(0,y-16),below=MAX(0,gtk_widget_get_allocated_height(GTK_WIDGET(self))-y-gtk_widget_get_allocated_height(self->title)-16);
  GtkWidget *box=gtk_bin_get_child(GTK_BIN(self->date_popup));GList *children=gtk_container_get_children(GTK_CONTAINER(box));
  for(GList *it=children;it;it=it->next) if(it->data!=self->date_scroll && gtk_widget_get_visible(it->data)) {gint minimum=0;gtk_widget_get_preferred_height(it->data,&minimum,NULL);fixed+=minimum+6;}
  g_list_free(children);gtk_popover_set_position(GTK_POPOVER(self->date_popup),below>=above ? GTK_POS_BOTTOM:GTK_POS_TOP);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(self->date_scroll),MAX(1,MAX(above,below)-fixed-48));
}
static void date_input_changed(GtkEntry *entry G_GNUC_UNUSED,CwcWindow *self) {
  if(self->date_setting) return;
  g_autoptr(GDateTime) date=picker_input_date(self);if(!date) return;
  self->date_setting=TRUE;
  cwc_date_calendar_select_month(CWC_DATE_CALENDAR(self->picker),g_date_time_get_month(date)-1,g_date_time_get_year(date));
  cwc_date_calendar_select_day(CWC_DATE_CALENDAR(self->picker),g_date_time_get_day_of_month(date));self->date_setting=FALSE;gtk_widget_hide(self->date_error);fit_picker(self);
}
static void picker_selected(CwcDateCalendar *picker,CwcWindow *self) {
  if(self->date_setting) return;
  guint year,month,day;cwc_date_calendar_get_date(picker,&year,&month,&day);
  if(!g_date_valid_dmy(day,month+1,year)) return;
  g_autofree gchar *text=g_strdup_printf("%04u-%02u-%02u",year,month+1,day);self->date_setting=TRUE;gtk_entry_set_text(GTK_ENTRY(self->date_input),text);self->date_setting=FALSE;gtk_widget_hide(self->date_error);fit_picker(self);
}
static void choose_date(GtkWidget *widget G_GNUC_UNUSED,CwcWindow *self) {
  g_autoptr(GDateTime) date=picker_input_date(self);
  if(!date) {gtk_label_set_text(GTK_LABEL(self->date_error),_("Enter a valid date in YYYY-MM-DD format"));gtk_widget_show(self->date_error);fit_picker(self);gtk_widget_grab_focus(self->date_input);return;}
  g_autofree gchar *text=g_date_time_format(date,"%Y-%m-%d");gtk_popover_popdown(GTK_POPOVER(self->date_popup));cwc_window_set_date(self,text);
}
static void show_picker(GtkWidget *popover G_GNUC_UNUSED,CwcWindow *self) {
  self->date_setting=TRUE;
  cwc_date_calendar_select_month(CWC_DATE_CALENDAR(self->picker),g_date_time_get_month(self->date)-1,g_date_time_get_year(self->date));
  cwc_date_calendar_select_day(CWC_DATE_CALENDAR(self->picker),g_date_time_get_day_of_month(self->date));
  g_autofree gchar *text=g_date_time_format(self->date,"%Y-%m-%d");gtk_entry_set_text(GTK_ENTRY(self->date_input),text);self->date_setting=FALSE;
  gtk_widget_hide(self->date_error);fit_picker(self);gtk_widget_grab_focus(self->date_input);
}
static void locate_search(CwcSearchWindow *search G_GNUC_UNUSED, const gchar *calendar, const gchar *uid, const gchar *rid, gint64 start, CwcWindow *self) {
  g_autoptr(GDateTime) local = g_date_time_new_from_unix_local(start); g_autofree gchar *date = g_date_time_format(local, "%Y-%m-%d");
  gtk_entry_set_text(GTK_ENTRY(self->search), ""); cwc_window_set_date(self, date); cwc_window_set_view(self, 0);
  clear_location(self); self->focus_calendar = g_strdup(calendar); self->focus_uid = g_strdup(uid); self->focus_rid = g_strdup(rid); self->focus_pending = TRUE;
  self->focus_minute = g_date_time_get_hour(local)*60 + g_date_time_get_minute(local) + 1; gtk_window_present(GTK_WINDOW(self));
}

static void search_saved(CwcSearchWindow *search G_GNUC_UNUSED, CwcWindow *self) { refresh(self); }
static void search_closed(GtkWidget *search G_GNUC_UNUSED, CwcWindow *self) { g_weak_ref_set(&self->range_search, NULL); }
static void search_dates(GtkButton *button G_GNUC_UNUSED, CwcWindow *self) {
  g_autoptr(CwcSearchWindow) existing = g_weak_ref_get(&self->range_search);
  if (existing) { cwc_search_window_refresh(existing, gtk_entry_get_text(GTK_ENTRY(self->search))); gtk_window_present(GTK_WINDOW(existing)); return; }
  GtkWidget *search = cwc_search_window_new(GTK_WINDOW(self), self->date, gtk_entry_get_text(GTK_ENTRY(self->search)));
  g_weak_ref_set(&self->range_search, search); g_signal_connect_object(search, "destroy", G_CALLBACK(search_closed), self, 0);
  g_signal_connect_object(search, "show-event", G_CALLBACK(locate_search), self, 0); g_signal_connect_object(search, "calendar-changed", G_CALLBACK(search_saved), self, 0); gtk_widget_show_all(search);
}
static void export_calendar(GtkButton *button G_GNUC_UNUSED, CwcWindow *self) { cwc_export_calendar_open(GTK_WINDOW(self), self->snapshot); }
static void import_file(GtkButton *button G_GNUC_UNUSED, CwcWindow *self) { cwc_import_open(GTK_WINDOW(self), self->snapshot, G_CALLBACK(reload), self); }
static void search_changed(GtkSearchEntry *entry G_GNUC_UNUSED, CwcWindow *self) { render(self); }
static void accounts_changed(gpointer data) { CwcWindow *self = CWC_WINDOW(data); refresh(self); g_signal_emit_by_name(self, "accounts-changed"); }
static void accounts(GtkButton *button G_GNUC_UNUSED, CwcWindow *self) { cwc_accounts_open(GTK_WINDOW(self), G_CALLBACK(accounts_changed), self); }
static void status_changed(GtkLabel *label,GParamSpec *param G_GNUC_UNUSED,CwcWindow *self) {
  const gchar *text=gtk_label_get_text(label);
  g_autofree gchar *summary=g_strndup(text,strcspn(text,"\n"));
  gtk_expander_set_label(GTK_EXPANDER(self->status_details),summary);
  gtk_widget_set_visible(self->status_details,*text!=0);
  gtk_widget_set_visible(self->status_accounts,self->snapshot && (self->snapshot->state || self->snapshot->errors->len || !self->snapshot->calendars->len));
}
static void pending_changes(GtkButton *button G_GNUC_UNUSED, CwcWindow *self) { cwc_pending_open(GTK_WINDOW(self), self->snapshot, G_CALLBACK(reload), self); }
static void destroyed(GtkWidget *widget) {
  CwcWindow *self = CWC_WINDOW(widget); self->destroyed = TRUE;
  if(self->panel_watch) {g_bus_unwatch_name(self->panel_watch);self->panel_watch=0;}
  if(self->clock_timer) {g_source_remove(self->clock_timer);self->clock_timer=0;}
  stop_drag_scroll(self);stop_period(self);g_clear_object(&self->drag_source);
  if(self->loading_delay) {g_source_remove(self->loading_delay);self->loading_delay=0;}
  if(self->navigation_finish) {g_source_remove(self->navigation_finish);self->navigation_finish=0;}
  if(self->interaction_check) { g_source_remove(self->interaction_check); self->interaction_check=0; }
  if(self->timeline_resize) {g_source_remove(self->timeline_resize);self->timeline_resize=0;}
  if (self->cancel) g_cancellable_cancel(self->cancel);
  g_clear_object(&self->watch); if(self->live) g_signal_handlers_disconnect_by_data(self->live,self); g_clear_object(&self->live);
  GTK_WIDGET_CLASS(cwc_window_parent_class)->destroy(widget);
}
static void finalize(GObject *object) {
  CwcWindow *self = CWC_WINDOW(object);
  g_clear_pointer(&self->snapshot, cwc_snapshot_free); g_clear_object(&self->cancel);
  g_clear_pointer(&self->date, g_date_time_unref); g_clear_pointer(&self->range_start, g_date_time_unref);
  g_clear_pointer(&self->current_day,g_date_time_unref);
  g_clear_pointer(&self->new_event_date, g_date_time_unref);
  g_clear_pointer(&self->navigation_date,g_date_time_unref);g_clear_pointer(&self->navigation_range,g_date_time_unref);
  g_weak_ref_clear(&self->range_search); clear_location(self);
  g_free(self->open_uid); g_free(self->open_rid); g_free(self->open_calendar); g_free(self->open_pending);
  G_OBJECT_CLASS(cwc_window_parent_class)->finalize(object);
}
static void cwc_window_class_init(CwcWindowClass *klass) {
  GTK_WIDGET_CLASS(klass)->destroy = destroyed; G_OBJECT_CLASS(klass)->finalize = finalize;
  g_signal_new("accounts-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  g_signal_new("calendar-loaded", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}
static void pending_changed(CwcPendingWatch *watch G_GNUC_UNUSED, CwcWindow *self) { refresh(self); }
static void live_changed(CwcCalendarWatch *watch G_GNUC_UNUSED,CwcWindow *self) { if(interaction_active(self)) defer_updates(self); else if(gtk_widget_get_mapped(GTK_WIDGET(self))) refresh(self); }
/* Xfce owns panel selection, placement and the plugin instance ID. */
static void panel_available(GDBusConnection *bus,G_GNUC_UNUSED const gchar *name,
                            G_GNUC_UNUSED const gchar *owner,gpointer data) {
  g_object_set_data_full(G_OBJECT(data),"panel-bus",g_object_ref(bus),g_object_unref);
  gtk_widget_show(GTK_WIDGET(data));
}
static void panel_unavailable(G_GNUC_UNUSED GDBusConnection *bus,G_GNUC_UNUSED const gchar *name,gpointer data) {
  gtk_widget_hide(GTK_WIDGET(data));
  g_object_set_data(G_OBJECT(data),"panel-bus",NULL);
}
static void panel_add_done(GObject *source,GAsyncResult *result,gpointer data) {
  g_autoptr(CwcWindow) self=data;
  g_autoptr(GError) error=NULL;
  g_autoptr(GVariant) reply=g_dbus_connection_call_finish(G_DBUS_CONNECTION(source),result,&error);
  if(self->destroyed) return;
  if(!reply) {
    g_dbus_error_strip_remote_error(error);
    GtkWidget *dialog=gtk_message_dialog_new(GTK_WINDOW(self),GTK_DIALOG_DESTROY_WITH_PARENT,
                                             GTK_MESSAGE_ERROR,GTK_BUTTONS_CLOSE,"%s",_("Could not add the clock to the panel"));
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),"%s",error->message);
    g_signal_connect_swapped(dialog,"response",G_CALLBACK(gtk_widget_destroy),dialog);
    gtk_widget_show(dialog);
  }
}
static void add_to_panel(GtkMenuItem *item,CwcWindow *self) {
  GDBusConnection *bus=g_object_get_data(G_OBJECT(item),"panel-bus");
  if(!bus || self->destroyed) return;
  g_dbus_connection_call(bus,"org.xfce.Panel","/org/xfce/Panel","org.xfce.Panel","AddNewItem",
                         g_variant_new("(s@as)","clock-with-caldav",g_variant_new_strv(NULL,0)),
                         G_VARIANT_TYPE_UNIT,G_DBUS_CALL_FLAGS_NO_AUTO_START,-1,NULL,panel_add_done,g_object_ref(self));
}
static void preferences_clicked(GtkButton *button G_GNUC_UNUSED,CwcWindow *self) {
  GtkApplication *app=gtk_window_get_application(GTK_WINDOW(self));
  if(app && g_action_group_has_action(G_ACTION_GROUP(app),"preferences"))
    g_action_group_activate_action(G_ACTION_GROUP(app),"preferences",NULL);
}
static GtkWidget *menu_command(GtkWidget *menu,const gchar *label,const gchar *name,GCallback callback,CwcWindow *self) {
  GtkWidget *item=gtk_menu_item_new_with_label(label);gtk_widget_set_name(item,name);gtk_menu_shell_append(GTK_MENU_SHELL(menu),item);g_signal_connect(item,"activate",callback,self);return item;
}
static void search_mode_changed(GtkSearchBar *bar,GParamSpec *spec G_GNUC_UNUSED,CwcWindow *self) {
  if(self->destroyed) return;
  if(gtk_search_bar_get_search_mode(bar)) gtk_widget_grab_focus(self->search);
  else gtk_entry_set_text(GTK_ENTRY(self->search),"");
}
static gboolean search_key(GtkWidget *widget G_GNUC_UNUSED,GdkEventKey *event,CwcWindow *self) {
  if((event->state&gtk_accelerator_get_default_mod_mask())==GDK_CONTROL_MASK && event->keyval>=GDK_KEY_1 && event->keyval<=GDK_KEY_4) {cwc_window_set_view(self,event->keyval-GDK_KEY_1);return TRUE;}
  if((event->state&GDK_CONTROL_MASK) && (event->keyval==GDK_KEY_f || event->keyval==GDK_KEY_F)) {gtk_search_bar_set_search_mode(GTK_SEARCH_BAR(self->search_bar),TRUE);gtk_widget_grab_focus(self->search);return TRUE;}
  return gtk_search_bar_handle_event(GTK_SEARCH_BAR(self->search_bar),(GdkEvent *)event);
}
static void cwc_window_init(CwcWindow *self) {
  self->minute_scale=1.0;self->current_day=g_date_time_new_now_local();
  g_weak_ref_init(&self->range_search, NULL);self->timeline_gutter=56;
  GtkSettings *settings=gtk_widget_get_settings(GTK_WIDGET(self));
  g_signal_connect_object(settings,"notify::gtk-font-name",G_CALLBACK(timeline_settings),self,0);
  g_signal_connect_object(settings,"notify::gtk-theme-name",G_CALLBACK(timeline_settings),self,0);
  g_signal_connect_object(settings,"notify::gtk-xft-dpi",G_CALLBACK(timeline_settings),self,0);
  gtk_window_set_title(GTK_WINDOW(self), _("Clock with CalDAV"));
  gint default_width=1120,default_height=760;GdkDisplay *display=gtk_widget_get_display(GTK_WIDGET(self));GdkSeat *seat=gdk_display_get_default_seat(display);GdkDevice *pointer=seat ? gdk_seat_get_pointer(seat):NULL;
  gint x=0,y=0;if(pointer) gdk_device_get_position(pointer,NULL,&x,&y);
  GdkMonitor *monitor=gdk_display_get_monitor_at_point(display,x,y);
  if(monitor) {GdkRectangle area;gdk_monitor_get_workarea(monitor,&area);default_width=MIN(default_width,MAX(1,area.width-32));default_height=MIN(default_height,MAX(1,area.height-32));}
  gtk_window_set_default_size(GTK_WINDOW(self),default_width,default_height);
  GtkAccelGroup *keys=gtk_accel_group_new();gtk_window_add_accel_group(GTK_WINDOW(self),keys);g_object_unref(keys);
  GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6), *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_container_set_border_width(GTK_CONTAINER(root), 8); gtk_container_add(GTK_CONTAINER(self), root);
  GtkWidget *prev = gtk_button_new_with_label("‹"), *next = gtk_button_new_with_label("›"), *now = gtk_button_new_with_label(_("Today"));
  gtk_widget_set_name(prev,"calendar-previous");gtk_widget_set_name(next,"calendar-next");gtk_widget_set_name(now,"calendar-today");
  gtk_widget_set_tooltip_text(prev,_("Previous period"));atk_object_set_name(gtk_widget_get_accessible(prev),_("Previous period"));
  gtk_widget_set_tooltip_text(next,_("Next period"));atk_object_set_name(gtk_widget_get_accessible(next),_("Next period"));
  gtk_widget_add_accelerator(prev,"clicked",keys,GDK_KEY_Left,GDK_MOD1_MASK,GTK_ACCEL_VISIBLE);
  gtk_widget_add_accelerator(next,"clicked",keys,GDK_KEY_Right,GDK_MOD1_MASK,GTK_ACCEL_VISIBLE);
  gtk_widget_add_accelerator(now,"clicked",keys,GDK_KEY_t,GDK_CONTROL_MASK,GTK_ACCEL_VISIBLE);
  g_object_set_data(G_OBJECT(prev), "step", GINT_TO_POINTER(-1)); g_object_set_data(G_OBJECT(next), "step", GINT_TO_POINTER(1));
  g_signal_connect(prev, "clicked", G_CALLBACK(navigate), self); g_signal_connect(next, "clicked", G_CALLBACK(navigate), self); g_signal_connect(now, "clicked", G_CALLBACK(today), self);
  gtk_box_pack_start(GTK_BOX(toolbar), prev, FALSE, FALSE, 0); gtk_box_pack_start(GTK_BOX(toolbar), next, FALSE, FALSE, 0); gtk_box_pack_start(GTK_BOX(toolbar), now, FALSE, FALSE, 0);
  self->title = gtk_menu_button_new(); gtk_widget_set_name(self->title, "date-picker-button"); gtk_widget_set_tooltip_text(self->title, _("Choose a date"));
  self->date_popup = gtk_popover_new(self->title); GtkWidget *date_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  self->date_input=gtk_entry_new();gtk_widget_set_name(self->date_input,"date-picker-entry");gtk_entry_set_placeholder_text(GTK_ENTRY(self->date_input),"YYYY-MM-DD");
  atk_object_set_name(gtk_widget_get_accessible(self->date_input),_("Date"));g_signal_connect(self->date_input,"changed",G_CALLBACK(date_input_changed),self);g_signal_connect(self->date_input,"activate",G_CALLBACK(choose_date),self);gtk_box_pack_start(GTK_BOX(date_box),self->date_input,FALSE,FALSE,0);
  self->date_error=gtk_label_new(NULL);gtk_widget_set_name(self->date_error,"date-picker-error");gtk_label_set_line_wrap(GTK_LABEL(self->date_error),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(self->date_error),28);gtk_widget_set_no_show_all(self->date_error,TRUE);gtk_box_pack_start(GTK_BOX(date_box),self->date_error,FALSE,FALSE,0);
  self->picker = cwc_date_calendar_new(); gtk_widget_set_name(self->picker, "date-picker-calendar"); self->date_scroll=gtk_scrolled_window_new(NULL,NULL);gtk_widget_set_name(self->date_scroll,"date-picker-scroll");gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(self->date_scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(self->date_scroll),TRUE);gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(self->date_scroll),TRUE);gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(self->date_scroll),360);
  gtk_container_add(GTK_CONTAINER(self->date_scroll),self->picker);gtk_box_pack_start(GTK_BOX(date_box),self->date_scroll,TRUE,TRUE,0);
  g_signal_connect(self->picker,"day-selected",G_CALLBACK(picker_selected),self);g_signal_connect(self->picker,"month-changed",G_CALLBACK(picker_selected),self);
  GtkWidget *go = gtk_button_new_with_label(_("Go to date")); gtk_widget_set_name(go, "date-picker-go"); g_signal_connect(go, "clicked", G_CALLBACK(choose_date), self);
  gtk_box_pack_start(GTK_BOX(date_box), go, FALSE, FALSE, 0); gtk_container_add(GTK_CONTAINER(self->date_popup), date_box); gtk_widget_show_all(date_box);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(self->title), self->date_popup); g_signal_connect(self->date_popup, "show", G_CALLBACK(show_picker), self);
  gtk_box_pack_start(GTK_BOX(toolbar), self->title, TRUE, TRUE, 0);
  self->views = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_name(self->views, "calendar-view");
  gtk_style_context_add_class(gtk_widget_get_style_context(self->views), "linked");
  const gchar *names[] = {_("Day"), _("Three days"), _("Week"), _("Month")};
  for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
    GtkWidget *button = gtk_radio_button_new_with_label_from_widget(i ? GTK_RADIO_BUTTON(self->view_buttons[0]) : NULL, names[i]);
    self->view_buttons[i] = button;
    gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(button), FALSE);
    g_autofree gchar *name = g_strdup_printf("calendar-view-%u", i);
    gtk_widget_set_name(button, name);
    g_object_set_data(G_OBJECT(button), "view-index", GUINT_TO_POINTER(i));
    gtk_box_pack_start(GTK_BOX(self->views), button, FALSE, FALSE, 0);
  }
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->view_buttons[3]), TRUE);
  for (guint i = 0; i < G_N_ELEMENTS(names); i++)
    g_signal_connect(self->view_buttons[i], "toggled", G_CALLBACK(view_changed), self);
  gtk_box_pack_start(GTK_BOX(toolbar), self->views, FALSE, FALSE, 0);
  self->calendar_selector=cwc_calendar_selector_new();
  g_signal_connect_swapped(self->calendar_selector,"selection-changed",G_CALLBACK(accounts_changed),self);
  g_signal_connect(self->calendar_selector,"manage-accounts",G_CALLBACK(accounts),self);
  gtk_box_pack_start(GTK_BOX(toolbar),self->calendar_selector,FALSE,FALSE,0);
  GtkWidget *search_button=gtk_toggle_button_new();gtk_widget_set_name(search_button,"calendar-search-toggle");gtk_button_set_image(GTK_BUTTON(search_button),gtk_image_new_from_icon_name("edit-find-symbolic",GTK_ICON_SIZE_BUTTON));gtk_widget_set_tooltip_text(search_button,_("Search"));gtk_box_pack_start(GTK_BOX(toolbar),search_button,FALSE,FALSE,0);
  GtkWidget *add=gtk_button_new_with_label(_("New event"));gtk_widget_set_name(add,"calendar-new-event");gtk_style_context_add_class(gtk_widget_get_style_context(add),"suggested-action");g_signal_connect(add,"clicked",G_CALLBACK(new_date),self);gtk_box_pack_start(GTK_BOX(toolbar),add,FALSE,FALSE,0);
  gtk_widget_add_accelerator(add,"clicked",keys,GDK_KEY_n,GDK_CONTROL_MASK,GTK_ACCEL_VISIBLE);
  atk_object_set_name(gtk_widget_get_accessible(search_button),_("Search"));
  GtkWidget *menu_button=gtk_menu_button_new(),*menu=gtk_menu_new();gtk_widget_set_name(menu_button,"calendar-menu");gtk_button_set_image(GTK_BUTTON(menu_button),gtk_image_new_from_icon_name("open-menu-symbolic",GTK_ICON_SIZE_BUTTON));gtk_widget_set_tooltip_text(menu_button,_("Calendar menu"));gtk_menu_button_set_popup(GTK_MENU_BUTTON(menu_button),menu);
  atk_object_set_name(gtk_widget_get_accessible(menu_button),_("Calendar menu"));gtk_widget_add_accelerator(menu_button,"clicked",keys,GDK_KEY_F10,0,GTK_ACCEL_VISIBLE);
  menu_command(menu,_("Accounts"),"calendar-accounts-open",G_CALLBACK(accounts),self);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu),gtk_separator_menu_item_new());
  menu_command(menu,_("Pending changes"),"pending-changes-button",G_CALLBACK(pending_changes),self);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu),gtk_separator_menu_item_new());
  self->import_button=menu_command(menu,_("Import ICS…"),"calendar-import-open",G_CALLBACK(import_file),self);gtk_widget_set_sensitive(self->import_button,FALSE);
  self->export_button=menu_command(menu,_("Export calendar…"),"calendar-export-open",G_CALLBACK(export_calendar),self);gtk_widget_set_sensitive(self->export_button,FALSE);
  menu_command(menu,_("Search dates…"),"search-range-open",G_CALLBACK(search_dates),self);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu),gtk_separator_menu_item_new());
  GtkWidget *panel_item=menu_command(menu,_("Add to Xfce Panel"),"calendar-add-panel",G_CALLBACK(add_to_panel),self);
  gtk_widget_set_no_show_all(panel_item,TRUE);
  self->panel_watch=g_bus_watch_name(G_BUS_TYPE_SESSION,"org.xfce.Panel",G_BUS_NAME_WATCHER_FLAGS_NONE,
                                    panel_available,panel_unavailable,g_object_ref(panel_item),g_object_unref);
  menu_command(menu,_("Preferences"),"calendar-preferences-open",G_CALLBACK(preferences_clicked),self);
  gtk_widget_show_all(menu);gtk_box_pack_start(GTK_BOX(toolbar),menu_button,FALSE,FALSE,0);gtk_widget_set_name(toolbar,"calendar-toolbar");self->toolbar=toolbar;gtk_box_pack_start(GTK_BOX(root),toolbar,FALSE,FALSE,0);
  self->search_bar=gtk_search_bar_new();gtk_search_bar_set_show_close_button(GTK_SEARCH_BAR(self->search_bar),TRUE);
  self->search=gtk_search_entry_new();gtk_widget_set_name(self->search,"calendar-search");gtk_entry_set_placeholder_text(GTK_ENTRY(self->search),_("Search title, location and description"));gtk_widget_set_hexpand(self->search,TRUE);gtk_container_add(GTK_CONTAINER(self->search_bar),self->search);gtk_search_bar_connect_entry(GTK_SEARCH_BAR(self->search_bar),GTK_ENTRY(self->search));
  g_signal_connect(self->search,"search-changed",G_CALLBACK(search_changed),self);g_object_bind_property(search_button,"active",self->search_bar,"search-mode-enabled",G_BINDING_BIDIRECTIONAL|G_BINDING_SYNC_CREATE);
  g_signal_connect(self->search_bar,"notify::search-mode-enabled",G_CALLBACK(search_mode_changed),self);g_signal_connect(self,"key-press-event",G_CALLBACK(search_key),self);gtk_box_pack_start(GTK_BOX(root),self->search_bar,FALSE,FALSE,0);
  GtkWidget *overlay=gtk_overlay_new(); gtk_box_pack_start(GTK_BOX(root),overlay,TRUE,TRUE,0);
  self->stack=gtk_stack_new();
  /* Timeline coordinates and month drag spans progress chronologically left to right. */
  gtk_widget_set_direction(self->stack,GTK_TEXT_DIR_LTR);gtk_widget_set_name(self->stack,"calendar-pages");
  gtk_stack_set_hhomogeneous(GTK_STACK(self->stack),FALSE);gtk_stack_set_vhomogeneous(GTK_STACK(self->stack),FALSE);
  gtk_stack_set_transition_duration(GTK_STACK(self->stack),240);
  g_signal_connect(self->stack,"notify::transition-running",G_CALLBACK(navigation_transition),self);
  self->content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);cwc_event_tooltip_watch(self->content);gtk_stack_add_named(GTK_STACK(self->stack),self->content,"current");gtk_container_add(GTK_CONTAINER(overlay),self->stack);
  self->loading=gtk_frame_new(NULL); gtk_widget_set_name(self->loading,"calendar-loading");
  gtk_widget_set_halign(self->loading,GTK_ALIGN_CENTER); gtk_widget_set_valign(self->loading,GTK_ALIGN_START); gtk_widget_set_margin_top(self->loading,12);
  GtkWidget *progress=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8); gtk_container_set_border_width(GTK_CONTAINER(progress),10);
  self->spinner=gtk_spinner_new(); gtk_box_pack_start(GTK_BOX(progress),self->spinner,FALSE,FALSE,0);
  GtkWidget *loading_label=gtk_label_new(_("Loading calendars…"));gtk_widget_set_name(loading_label,"calendar-loading-label");gtk_box_pack_start(GTK_BOX(progress),loading_label,FALSE,FALSE,0);
  gtk_container_add(GTK_CONTAINER(self->loading),progress); gtk_widget_show_all(progress);
  gtk_widget_set_no_show_all(self->loading,TRUE); gtk_overlay_add_overlay(GTK_OVERLAY(overlay),self->loading);
  gtk_overlay_set_overlay_pass_through(GTK_OVERLAY(overlay),self->loading,TRUE);
  GtkWidget *status_row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);gtk_box_pack_start(GTK_BOX(root),status_row,FALSE,FALSE,0);
  self->status_details=gtk_expander_new(NULL);gtk_widget_set_no_show_all(self->status_details,TRUE);gtk_box_pack_start(GTK_BOX(status_row),self->status_details,TRUE,TRUE,0);
  self->status=gtk_label_new(NULL);gtk_widget_set_name(self->status,"calendar-status");gtk_label_set_line_wrap(GTK_LABEL(self->status),TRUE);gtk_label_set_xalign(GTK_LABEL(self->status),0);
  GtkWidget *status_scroll=gtk_scrolled_window_new(NULL,NULL);gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(status_scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(status_scroll),140);gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(status_scroll),TRUE);gtk_container_add(GTK_CONTAINER(status_scroll),self->status);gtk_container_add(GTK_CONTAINER(self->status_details),status_scroll);gtk_widget_show_all(status_scroll);
  self->status_accounts=gtk_button_new_with_label(_("Accounts"));gtk_widget_set_no_show_all(self->status_accounts,TRUE);gtk_box_pack_end(GTK_BOX(status_row),self->status_accounts,FALSE,FALSE,0);g_signal_connect(self->status_accounts,"clicked",G_CALLBACK(accounts),self);
  g_signal_connect(self->status,"notify::label",G_CALLBACK(status_changed),self);
  self->watch = cwc_pending_watch_new(); g_signal_connect(self->watch, "changed", G_CALLBACK(pending_changed), self);
  self->live=cwc_calendar_watch_new(); g_signal_connect_object(self->live,"changed",G_CALLBACK(live_changed),self,0);
  g_signal_connect_swapped(self,"map",G_CALLBACK(mapped),self);
  self->clock_timer=g_timeout_add_seconds(1,clock_tick,self);
  today(NULL, self);
}
GtkWidget *cwc_window_new(GtkApplication *app) { return g_object_new(CWC_TYPE_WINDOW, "application", app, NULL); }
void cwc_window_reload(CwcWindow *self) { refresh(self); }
void cwc_window_set_view(CwcWindow *self, guint index) { if(self->navigation_busy) return;gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->view_buttons[MIN(index, 3)]), TRUE); }
void cwc_window_set_date(CwcWindow *self, const gchar *text) {
  if(self->navigation_busy) return;
  gint y, m, d; char trailing;
  if (!text || sscanf(text, "%d-%d-%d%c", &y, &m, &d, &trailing) != 3) return;
  g_autoptr(GDateTime) date = g_date_time_new_utc(y, m, d, 0, 0, 0);
  if (!date) return;
  clear_location(self); g_date_time_unref(self->date); self->date = g_date_time_ref(date); self->date_focus_pending=TRUE; refresh(self);
}
void cwc_window_open_event(CwcWindow *self, const gchar *calendar, const gchar *uid, const gchar *rid) {
  self->date_focus_pending=FALSE;
  g_free(self->open_uid); g_free(self->open_calendar); g_free(self->open_rid);
  self->open_uid = g_strdup(uid); self->open_calendar = g_strdup(calendar); self->open_rid = g_strdup(rid); refresh(self);
}
void cwc_window_open_pending(CwcWindow *self, const gchar *id) { self->date_focus_pending=FALSE; g_free(self->open_pending); self->open_pending = g_strdup(id); refresh(self); }
void cwc_window_create_event(CwcWindow *self, GDateTime *date) {
  if(!date) {create_for_day(self,self->date);return;}
  if(self->snapshot) { cwc_editor_open(GTK_WINDOW(self),self->snapshot,NULL,date,G_CALLBACK(reload),self);return; }
  self->new_event_all_day=FALSE;
  g_clear_pointer(&self->new_event_date, g_date_time_unref);
  self->new_event_date = g_date_time_ref(date ?: self->date);
  refresh(self);
}

static GtkWidget *language_widget(GtkWidget *root,const gchar *name) {
  if(!g_strcmp0(gtk_widget_get_name(root),name)) return root;
  if(GTK_IS_CONTAINER(root)) {
    GList *children=gtk_container_get_children(GTK_CONTAINER(root));GtkWidget *found=NULL;
    for(GList *it=children;it && !found;it=it->next) found=language_widget(it->data,name);
    g_list_free(children);return found;
  }
  return NULL;
}
static void language_label(GtkWidget *root,const gchar *name,const gchar *text) {
  GtkWidget *widget=language_widget(root,name);if(!widget) return;
  if(GTK_IS_MENU_ITEM(widget)) gtk_menu_item_set_label(GTK_MENU_ITEM(widget),text);
  else if(GTK_IS_BUTTON(widget)) gtk_button_set_label(GTK_BUTTON(widget),text);
  else if(GTK_IS_LABEL(widget)) gtk_label_set_text(GTK_LABEL(widget),text);
}
void cwc_window_language_changed(CwcWindow *self) {
  if(self->destroyed) return;
  cwc_date_calendar_refresh(CWC_DATE_CALENDAR(self->picker));
  gtk_window_set_title(GTK_WINDOW(self),_("Clock with CalDAV"));
  language_label(GTK_WIDGET(self),"calendar-today",_("Today"));language_label(GTK_WIDGET(self),"calendar-new-event",_("New event"));
  const gchar *views[]={_("Day"),_("Three days"),_("Week"),_("Month")};
  for(guint i=0;i<4;i++) gtk_button_set_label(GTK_BUTTON(self->view_buttons[i]),views[i]);
  const gchar *names[]={"calendar-previous","calendar-next","calendar-search-toggle","calendar-menu","date-picker-button"};
  const gchar *tips[]={_("Previous period"),_("Next period"),_("Search"),_("Calendar menu"),_("Choose a date")};
  for(guint i=0;i<G_N_ELEMENTS(names);i++) {GtkWidget *widget=language_widget(GTK_WIDGET(self),names[i]);if(widget) {gtk_widget_set_tooltip_text(widget,tips[i]);atk_object_set_name(gtk_widget_get_accessible(widget),tips[i]);}}
  GtkWidget *button=language_widget(GTK_WIDGET(self),"calendar-menu");GtkWidget *menu=GTK_WIDGET(gtk_menu_button_get_popup(GTK_MENU_BUTTON(button)));
  const gchar *items[]={"calendar-accounts-open","pending-changes-button","calendar-import-open","calendar-export-open","search-range-open","calendar-add-panel","calendar-preferences-open"};
  const gchar *labels[]={_("Accounts"),_("Pending changes"),_("Import ICS…"),_("Export calendar…"),_("Search dates…"),_("Add to Xfce Panel"),_("Preferences")};
  for(guint i=0;i<G_N_ELEMENTS(items);i++) language_label(menu,items[i],labels[i]);
  gtk_entry_set_placeholder_text(GTK_ENTRY(self->search),_("Search title, location and description"));
  atk_object_set_name(gtk_widget_get_accessible(self->date_input),_("Date"));language_label(self->date_popup,"date-picker-go",_("Go to date"));
  language_label(self->loading,"calendar-loading-label",_("Loading calendars…"));gtk_button_set_label(GTK_BUTTON(self->status_accounts),_("Accounts"));
  cwc_calendar_selector_language_changed(CWC_CALENDAR_SELECTOR(self->calendar_selector));refresh(self);
}
