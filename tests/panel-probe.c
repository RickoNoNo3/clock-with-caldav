/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screenshot.h"
/* GTK test module: snapshots belong to processes in the isolated panel session. */
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <gmodule.h>
#include <json-glib/json-glib.h>
#include <glib/gstdio.h>
#include <unistd.h>
static gchar *directory, *state_path, *shot_path, *font_path;
static void member_string(JsonBuilder *builder, const gchar *key, const gchar *value) { json_builder_set_member_name(builder, key); json_builder_add_string_value(builder, value ?: ""); }
static void member_int(JsonBuilder *builder, const gchar *key, gint64 value) { json_builder_set_member_name(builder, key); json_builder_add_int_value(builder, value); }
/* Layer-shell surfaces expose their edge margins and monitor to the client.
 * Resolve this optional dependency at runtime so X11-only GTK builds retain
 * the same probe and dependency requirements. */
static gboolean layer_origin(GtkWidget *window,gint *x,gint *y) {
  static gboolean initialized;
  static gboolean (*is_layer)(GtkWindow *);
  static GdkMonitor *(*get_monitor)(GtkWindow *);
  static gboolean (*get_anchor)(GtkWindow *,gint);
  static gint (*get_margin)(GtkWindow *,gint);
  if(!initialized) {
    initialized=TRUE;GModule *module=g_module_open(NULL,G_MODULE_BIND_LAZY);
    if(module) {
      g_module_symbol(module,"gtk_layer_is_layer_window",(gpointer *)&is_layer);
      g_module_symbol(module,"gtk_layer_get_monitor",(gpointer *)&get_monitor);
      g_module_symbol(module,"gtk_layer_get_anchor",(gpointer *)&get_anchor);
      g_module_symbol(module,"gtk_layer_get_margin",(gpointer *)&get_margin);g_module_close(module);
    }
  }
  if(!GTK_IS_WINDOW(window) || !is_layer || !get_monitor || !get_anchor || !get_margin || !is_layer(GTK_WINDOW(window))) return FALSE;
  GdkMonitor *monitor=get_monitor(GTK_WINDOW(window));
  if(!monitor && gtk_widget_get_window(window)) monitor=gdk_display_get_monitor_at_window(gtk_widget_get_display(window),gtk_widget_get_window(window));
  if(!monitor) return FALSE;
  GdkRectangle bounds;gdk_monitor_get_geometry(monitor,&bounds);
  gint width=gtk_widget_get_allocated_width(window),height=gtk_widget_get_allocated_height(window);
  gint left=get_margin(GTK_WINDOW(window),0),right=get_margin(GTK_WINDOW(window),1),top=get_margin(GTK_WINDOW(window),2),bottom=get_margin(GTK_WINDOW(window),3);
  *x=bounds.x+(get_anchor(GTK_WINDOW(window),0) ? left:get_anchor(GTK_WINDOW(window),1) ? bounds.width-width-right:(bounds.width-width+left-right)/2);
  *y=bounds.y+(get_anchor(GTK_WINDOW(window),2) ? top:get_anchor(GTK_WINDOW(window),3) ? bounds.height-height-bottom:(bounds.height-height+top-bottom)/2);
  return TRUE;
}
static void node(JsonBuilder *builder, GtkWidget *widget, const gchar *parent, const gchar *window_id) {
  g_autofree gchar *id = g_strdup_printf("%p", widget); GtkWidget *window = gtk_widget_get_toplevel(widget);
  gint x = 0, y = 0, ox = 0, oy = 0;
  if (gtk_widget_get_realized(window) && gtk_widget_get_window(window)) {
    gtk_widget_translate_coordinates(widget, window, 0, 0, &x, &y); gdk_window_get_origin(gtk_widget_get_window(window), &ox, &oy);
    layer_origin(window,&ox,&oy);
  }
  json_builder_begin_object(builder); member_string(builder, "id", id); member_string(builder, "parent", parent); member_string(builder, "window", window_id);
  member_string(builder, "type", G_OBJECT_TYPE_NAME(widget)); member_string(builder, "name", gtk_widget_get_name(widget));
  member_string(builder, "buildable", GTK_IS_BUILDABLE(widget) ? gtk_buildable_get_name(GTK_BUILDABLE(widget)) : "");
  g_autofree gchar *buffer_text=NULL;
  if(GTK_IS_TEXT_VIEW(widget)) {GtkTextIter a,b;GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget));gtk_text_buffer_get_bounds(buffer,&a,&b);buffer_text=gtk_text_buffer_get_text(buffer,&a,&b,FALSE);}
  const gchar *text = GTK_IS_TEXT_VIEW(widget) ? buffer_text : GTK_IS_LABEL(widget) ? gtk_label_get_text(GTK_LABEL(widget)) : GTK_IS_BUTTON(widget) ? gtk_button_get_label(GTK_BUTTON(widget)) : GTK_IS_ENTRY(widget) ? gtk_entry_get_text(GTK_ENTRY(widget)) : GTK_IS_MENU_ITEM(widget) ? gtk_menu_item_get_label(GTK_MENU_ITEM(widget)) : GTK_IS_WINDOW(widget) ? gtk_window_get_title(GTK_WINDOW(widget)) : NULL;
  member_string(builder, "text", text); member_int(builder, "x", x+ox); member_int(builder, "y", y+oy); member_int(builder, "width", gtk_widget_get_allocated_width(widget)); member_int(builder, "height", gtk_widget_get_allocated_height(widget));
  member_int(builder, "scale", gtk_widget_get_scale_factor(widget)); member_int(builder, "mapped", gtk_widget_get_mapped(widget)); member_int(builder,"visible",gtk_widget_get_visible(widget)); member_int(builder, "sensitive", gtk_widget_is_sensitive(widget)); member_int(builder,"direction",gtk_widget_get_direction(widget)); member_int(builder,"suggested",gtk_style_context_has_class(gtk_widget_get_style_context(widget),"suggested-action"));
  if(GTK_IS_WINDOW(widget)) {member_int(builder,"active",gtk_window_is_active(GTK_WINDOW(widget)));gint lx,ly;member_int(builder,"layer-surface",layer_origin(widget,&lx,&ly));}
  if (GTK_IS_WINDOW(widget) && gtk_widget_get_realized(widget) && GDK_IS_X11_WINDOW(gtk_widget_get_window(widget))) member_int(builder, "xid", GDK_WINDOW_XID(gtk_widget_get_window(widget)));
  if(GTK_IS_WINDOW(widget) && gtk_widget_get_realized(widget)) {
    GdkDisplay *display=gtk_widget_get_display(widget);GdkMonitor *monitor=gdk_display_get_monitor_at_window(display,gtk_widget_get_window(widget));GdkRectangle bounds;
    member_int(builder,"monitor-count",gdk_display_get_n_monitors(display));
    if(monitor) {gdk_monitor_get_geometry(monitor,&bounds);member_string(builder,"monitor-name",gdk_monitor_get_model(monitor));member_int(builder,"monitor-x",bounds.x);member_int(builder,"monitor-y",bounds.y);member_int(builder,"monitor-width",bounds.width);member_int(builder,"monitor-height",bounds.height);}
  }
  json_builder_set_member_name(builder, "props"); json_builder_begin_object(builder);
  if(!g_strcmp0(gtk_widget_get_name(widget),"calendar-selected-date")) {
    GDateTime *date=g_object_get_data(G_OBJECT(widget),"date");
    if(date) {g_autofree gchar *text=g_date_time_format(date,"%Y-%m-%d");member_string(builder,"selected-date",text);}
  }
  if (g_str_has_prefix (G_OBJECT_TYPE_NAME(widget), "CwcClock")) {
    gint width=0,height=0;
    gtk_widget_get_preferred_width_for_height(widget,gtk_widget_get_allocated_height(widget),NULL,&width);
    gtk_widget_get_preferred_height_for_width(widget,gtk_widget_get_allocated_width(widget),NULL,&height);
    member_int(builder,"preferred-width-for-height",width);member_int(builder,"preferred-height-for-width",height);
  }
  const gchar *properties[] = {"active", "program-name", "version", "license-type", "editable", "wrap-mode", "unique-id", "mode", "size", "nrows", "tooltip-format", "command", "show-week-numbers", "rotate-vertically", "time-config-tool", "show-seconds", "show-military", "binary-mode", "show-inactive", "show-grid", "digital-layout", "digital-time-format", "digital-date-format", "digital-time-font", "digital-date-font", "fuzziness", "show-meridiem", "flash-separators", "orientation", "container-orientation", "year", "month", "day", "angle", NULL};
  for (guint i = 0; properties[i]; i++) {
    GParamSpec *spec = g_object_class_find_property(G_OBJECT_GET_CLASS(widget), properties[i]); if (!spec || !(spec->flags & G_PARAM_READABLE)) continue;
    GValue value = G_VALUE_INIT; g_value_init(&value, spec->value_type); g_object_get_property(G_OBJECT(widget), properties[i], &value);
    if (G_VALUE_HOLDS_STRING(&value)) member_string(builder, properties[i], g_value_get_string(&value));
    else if (G_VALUE_HOLDS_BOOLEAN(&value)) member_int(builder, properties[i], g_value_get_boolean(&value));
    else if (G_VALUE_HOLDS_UINT(&value)) member_int(builder, properties[i], g_value_get_uint(&value));
    else if (G_VALUE_HOLDS_INT(&value)) member_int(builder, properties[i], g_value_get_int(&value));
    else if (G_VALUE_HOLDS_ENUM(&value)) member_int(builder, properties[i], g_value_get_enum(&value));
    else if (G_VALUE_HOLDS_DOUBLE(&value)) { json_builder_set_member_name(builder, properties[i]); json_builder_add_double_value(builder, g_value_get_double(&value)); }
    g_value_unset(&value);
  }
  if(GTK_IS_SCROLLED_WINDOW(widget)) {
    GtkAdjustment *a=gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(widget));
    GtkWidget *bar=gtk_scrolled_window_get_vscrollbar(GTK_SCROLLED_WINDOW(widget));gint bx=0,by=0;
    if(bar && gtk_widget_translate_coordinates(bar,window,0,0,&bx,&by)) {
      member_int(builder,"vscroll-x",bx+ox);member_int(builder,"vscroll-y",by+oy);
      member_int(builder,"vscroll-width",gtk_widget_get_allocated_width(bar));member_int(builder,"vscroll-height",gtk_widget_get_allocated_height(bar));
    }
    const gchar *keys[]={"scroll-value","scroll-upper","scroll-page-size"};gdouble values[]={gtk_adjustment_get_value(a),gtk_adjustment_get_upper(a),gtk_adjustment_get_page_size(a)};
    for(guint i=0;i<3;i++) {json_builder_set_member_name(builder,keys[i]);json_builder_add_double_value(builder,values[i]);}
  }
  if(!g_strcmp0(G_OBJECT_TYPE_NAME(widget),"CwcDateCalendar")) {
    guint marks=0;g_object_get(widget,"marked-days",&marks,NULL);
    json_builder_set_member_name(builder,"marked-days");json_builder_begin_array(builder);
    for(guint day=1;day<=31;day++)if(marks & (1u<<(day-1)))json_builder_add_int_value(builder,day);
    json_builder_end_array(builder);
  }
  if (GTK_IS_CALENDAR(widget)) {
    json_builder_set_member_name(builder, "marked-days"); json_builder_begin_array(builder);
    for (guint day = 1; day <= 31; day++) if (gtk_calendar_get_day_is_marked(GTK_CALENDAR(widget), day)) json_builder_add_int_value(builder, day);
    json_builder_end_array(builder);
  }
  json_builder_end_object(builder); json_builder_end_object(builder);
  if (GTK_IS_CONTAINER(widget)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(widget));
    for (GList *it = children; it; it = it->next) node(builder, it->data, id, window_id);
    if(GTK_IS_MENU_BUTTON(widget)) {
      GtkPopover *popover=gtk_menu_button_get_popover(GTK_MENU_BUTTON(widget));
      if(popover && !g_list_find(children,popover)) node(builder,GTK_WIDGET(popover),id,window_id);
    }
    g_list_free(children);
  }
}
static gboolean snapshot(gpointer data G_GNUC_UNUSED) {
  g_autofree gchar *requested_font=NULL;
  if(g_file_get_contents(font_path,&requested_font,NULL,NULL)) {
    g_strstrip(requested_font);
    if(*requested_font && strlen(requested_font)<128 && g_utf8_validate(requested_font,-1,NULL))
      g_object_set(gtk_settings_get_default(),"gtk-font-name",requested_font,NULL);
    g_remove(font_path);
  }
  g_autoptr(JsonBuilder) builder = json_builder_new(); json_builder_begin_object(builder); member_int(builder, "pid", getpid()); member_int(builder, "time", g_get_monotonic_time()); member_string(builder, "program", g_get_prgname()); member_string(builder,"backend",gdk_display_get_default() ? G_OBJECT_TYPE_NAME(gdk_display_get_default()):"");
  g_autofree gchar *font=NULL;g_object_get(gtk_settings_get_default(),"gtk-font-name",&font,NULL);member_string(builder,"font",font);
  GtkWidget *grab=gtk_grab_get_current();member_string(builder,"gtk-grab-type",grab ? G_OBJECT_TYPE_NAME(grab):"");member_string(builder,"gtk-grab-name",grab ? gtk_widget_get_name(grab):"");member_int(builder,"gtk-grab-visible",grab ? gtk_widget_get_visible(grab):FALSE);
  GdkDisplay *display=gdk_display_get_default();GdkSeat *seat=display ? gdk_display_get_default_seat(display):NULL;GdkDevice *pointer=seat ? gdk_seat_get_pointer(seat):NULL;
  member_int(builder,"pointer-grabbed",pointer ? gdk_display_device_is_grabbed(display,pointer):FALSE);
  json_builder_set_member_name(builder, "nodes"); json_builder_begin_array(builder); GList *windows = gtk_window_list_toplevels();
  for (GList *it = windows; it; it = it->next) { g_autofree gchar *id = g_strdup_printf("%p", it->data); node(builder, it->data, "", id); }
  g_list_free(windows); json_builder_end_array(builder); json_builder_end_object(builder);
  g_autoptr(JsonGenerator) generator = json_generator_new(); g_autoptr(JsonNode) root = json_builder_get_root(builder); json_generator_set_root(generator, root); g_autofree gchar *text = json_generator_to_data(generator, NULL), *temporary = g_strconcat(state_path, ".tmp", NULL);
  if (g_file_set_contents(temporary, text, -1, NULL)) g_rename(temporary, state_path);
  g_autofree gchar *output = NULL;
  if (g_file_get_contents(shot_path, &output, NULL, NULL)) {
    GtkWidget *target=NULL;g_autofree gchar *filename=NULL;
    g_autoptr(JsonParser) parser=json_parser_new();
    if(output[0]=='{' && json_parser_load_from_data(parser,output,-1,NULL)) {
      JsonObject *request=json_node_get_object(json_parser_get_root(parser));
      if(request && json_object_has_member(request,"window") && json_object_has_member(request,"path")) {
        const gchar *id=json_object_get_string_member(request,"window");filename=g_strdup(json_object_get_string_member(request,"path"));
        GList *tops=gtk_window_list_toplevels();
        for(GList *it=tops;it;it=it->next) {g_autofree gchar *name=g_strdup_printf("%p",it->data);if(!g_strcmp0(name,id)) target=it->data;}
        g_list_free(tops);
      }
    }
    GdkWindow *screen=target ? gtk_widget_get_window(target):gdk_get_default_root_window();
    g_autoptr(GdkPixbuf) picture=screen ? cwc_test_pixbuf_from_window(screen,0,0,target ? gtk_widget_get_allocated_width(target):gdk_window_get_width(screen),target ? gtk_widget_get_allocated_height(target):gdk_window_get_height(screen)):NULL;
    if(picture) gdk_pixbuf_save(picture,filename ?: output,"png",NULL,NULL);
    g_remove(shot_path);
  }
  return G_SOURCE_CONTINUE;
}
G_MODULE_EXPORT void gtk_module_init(gint *argc G_GNUC_UNUSED, gchar ***argv G_GNUC_UNUSED) {
  const gchar *path = g_getenv("CWC_PANEL_PROBE_DIR"); if (!path || g_strcmp0(g_getenv("CWC_TEST_ISOLATED"), "1")) return;
  if(g_strcmp0(g_getenv("CWC_PANEL_HOTPLUG"),"1")==0) {
    gboolean panel=g_strcmp0(g_get_prgname(),"xfce4-panel")==0;
    /* Keep the panel's production log policy; child plugins stay strict. */
    g_log_set_always_fatal(G_LOG_FATAL_MASK | (panel ? 0:G_LOG_LEVEL_CRITICAL));
    if(panel) g_setenv("G_DEBUG","fatal-criticals",TRUE);
  }
  directory = g_strdup(path); g_mkdir_with_parents(directory, 0700); state_path = g_strdup_printf("%s/%d.json", directory, getpid()); shot_path = g_strdup_printf("%s/%d.shot", directory, getpid()); font_path = g_strdup_printf("%s/%d.font", directory, getpid());
  g_timeout_add(200, snapshot, NULL);
}
