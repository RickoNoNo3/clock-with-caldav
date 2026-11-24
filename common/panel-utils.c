/* SPDX-License-Identifier: GPL-3.0-or-later
 * Portions Copyright (C) 2009-2010 Nick Schermer <nick@xfce.org>.
 * Resource builder lifecycle based on Xfce Panel, LGPL-2.1-or-later.
 */
#include "config.h"
#include "panel-utils.h"
#include <libxfce4ui/libxfce4ui.h>
#include "i18n.h"
#if HAVE_CWC_LAYER_SHELL
#include <gtk-layer-shell.h>
#endif
#include <libxml/parser.h>
#include <libxml/tree.h>
static void destroyed(gpointer data, GObject *object G_GNUC_UNUSED) {
  xfce_panel_plugin_unblock_menu(XFCE_PANEL_PLUGIN(data));
  xfce_panel_plugin_block_autohide(XFCE_PANEL_PLUGIN(data), FALSE);
}
static void help_closed(GtkWidget *window,GtkWidget *parent) {
  if(g_object_get_data(G_OBJECT(parent),"clock-help-window")==window)
    g_object_set_data(G_OBJECT(parent),"clock-help-window",NULL);
}
static void help(GtkWidget *button G_GNUC_UNUSED, gpointer dialog) {
  GtkWidget *window=g_object_get_data(G_OBJECT(dialog),"clock-help-window");
  if(window) {gtk_window_present(GTK_WINDOW(window));return;}
  window=gtk_dialog_new_with_buttons(_("Clock and calendar help"),GTK_WINDOW(dialog),GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,NULL);
  gtk_widget_set_name(window,"clock-help-window");
  g_object_set_data(G_OBJECT(dialog),"clock-help-window",window);
  g_signal_connect_object(window,"destroy",G_CALLBACK(help_closed),dialog,0);
  g_signal_connect_swapped(window,"response",G_CALLBACK(gtk_widget_destroy),window);
  gint width=640,height=480;GdkWindow *anchor=gtk_widget_get_window(GTK_WIDGET(dialog));
  GdkMonitor *monitor=anchor ? gdk_display_get_monitor_at_window(gtk_widget_get_display(GTK_WIDGET(dialog)),anchor):NULL;
  if(monitor) {GdkRectangle area;gdk_monitor_get_workarea(monitor,&area);width=MIN(width,MAX(1,area.width-64));height=MIN(height,MAX(1,area.height-96));}
  gtk_window_set_default_size(GTK_WINDOW(window),width,height);
  GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL),*text=gtk_text_view_new();gtk_widget_set_name(text,"clock-help-text");
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text),GTK_WRAP_WORD_CHAR);gtk_text_view_set_editable(GTK_TEXT_VIEW(text),FALSE);gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(text),FALSE);
  gtk_text_view_set_left_margin(GTK_TEXT_VIEW(text),12);gtk_text_view_set_right_margin(GTK_TEXT_VIEW(text),12);gtk_text_view_set_top_margin(GTK_TEXT_VIEW(text),12);gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(text),12);
  atk_object_set_name(gtk_widget_get_accessible(text),_("Clock and calendar help"));
  g_autofree gchar *content=g_strjoin("\n\n",
    _("Clock settings\nOpen Properties to select Analog, Binary, Digital, Fuzzy or LCD. Digital has separate date and time formats and fonts. Leave Timezone empty to follow the system timezone. Settings are saved separately for each panel instance."),
    _("Calendar popup\nClick the clock to open the month calendar and daily agenda. Select a day to read its events, use Today to return to today, or choose New event. Open Calendar opens the main window. Escape, an outside click or another clock click closes the popup."),
    _("Main calendar\nChoose Day, Three days, Seven days or Month to browse events. Click an event to view or edit it. The menu starts with Accounts for CalDAV account management. Ctrl+N creates an event, Ctrl+F searches, and Ctrl+1 through Ctrl+4 select the four views."),
    _("Calendar command\nA nonempty Command in Properties runs that command when the clock is clicked. Clear it to use the integrated popup. Open Calendar remains available in the clock context menu. Time and Date Settings opens the configured system tool."),NULL);
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(text)),content,-1);
  gtk_container_add(GTK_CONTAINER(scroll),text);gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(window))),scroll,TRUE,TRUE,0);gtk_widget_show_all(window);
}
static void translate_builder_nodes(xmlNode *node) {
  for(;node;node=node->next) {
    xmlChar *enabled=xmlGetProp(node,BAD_CAST "translatable");
    if(enabled && (!xmlStrcasecmp(enabled,BAD_CAST "yes") || !xmlStrcasecmp(enabled,BAD_CAST "true"))) {
      xmlChar *text=xmlNodeGetContent(node),*context=xmlGetProp(node,BAD_CAST "context");
      if(text) {
        const gchar *translated=!text[0] ? "":context ? cwc_pgettext((const gchar *)context,(const gchar *)text):_((const gchar *)text);
        /* Text nodes preserve ampersands and Pango markup as property values. */
        xmlNodeSetContent(node,NULL);xmlAddChild(node,xmlNewText(BAD_CAST translated));
        xmlSetProp(node,BAD_CAST "translatable",BAD_CAST "no");xmlUnsetProp(node,BAD_CAST "context");
      }
      xmlFree(text);xmlFree(context);
    }
    xmlFree(enabled);translate_builder_nodes(node->children);
  }
}
static gboolean add_translated_resource(GtkBuilder *builder,const gchar *path,GError **error) {
  g_autoptr(GBytes) bytes=g_resources_lookup_data(path,G_RESOURCE_LOOKUP_FLAGS_NONE,error);if(!bytes) return FALSE;
  gsize length=0;const gchar *data=g_bytes_get_data(bytes,&length);
  xmlDoc *document=length<=G_MAXINT ? xmlReadMemory(data,(gint)length,path,NULL,XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING):NULL;
  if(!document) {g_set_error(error,G_MARKUP_ERROR,G_MARKUP_ERROR_PARSE,"Invalid GTK preferences resource: %s",path);return FALSE;}
  translate_builder_nodes(xmlDocGetRootElement(document));xmlChar *translated=NULL;gint size=0;
  xmlDocDumpMemoryEnc(document,&translated,&size,"UTF-8");
  gboolean ok=translated && gtk_builder_add_from_string(builder,(const gchar *)translated,size,error);
  xmlFree(translated);xmlFreeDoc(document);return ok;
}
GtkBuilder *panel_utils_builder_new(XfcePanelPlugin *plugin, const gchar *path, GObject **out) {
  g_type_ensure(XFCE_TYPE_TITLED_DIALOG);
  g_autoptr(GtkBuilder) builder = gtk_builder_new();
  g_autoptr(GError) error = NULL;
  gtk_builder_set_translation_domain(builder, GETTEXT_PACKAGE);
  if (!add_translated_resource(builder, path, &error)) {
    g_warning("Clock preferences: %s", error->message);
    return NULL;
  }
  GObject *dialog = gtk_builder_get_object(builder, "dialog");
  g_return_val_if_fail(GTK_IS_WINDOW(dialog), NULL);
  xfce_panel_plugin_take_window(plugin, GTK_WINDOW(dialog));
  xfce_panel_plugin_block_menu(plugin);
  xfce_panel_plugin_block_autohide(plugin, TRUE);
  g_object_weak_ref(dialog, destroyed, plugin);
  g_object_set_data_full(dialog, "builder", builder, g_object_unref);
  g_signal_connect_swapped(gtk_builder_get_object(builder, "close-button"),
    "clicked", G_CALLBACK(gtk_widget_destroy), dialog);
  g_signal_connect(gtk_builder_get_object(builder, "help-button"), "clicked", G_CALLBACK(help), dialog);
  *out = dialog;
  return g_steal_pointer(&builder);
}

#if !HAVE_XFCE_PANEL_POPUP_WINDOW
typedef struct {
  GWeakRef plugin;
  GtkWindow *window;
  GdkSeat *seat;
  guint position_id,positions;
  gboolean locked,grabbed;
} CwcPopup;
static void popup_release(CwcPopup *popup) {
  if(popup->position_id) { g_source_remove(popup->position_id); popup->position_id=0; }
  if(popup->grabbed) { gdk_seat_ungrab(popup->seat); popup->grabbed=FALSE; }
  if(popup->locked) {
    g_autoptr(GObject) plugin=g_weak_ref_get(&popup->plugin);
    if(plugin) xfce_panel_plugin_block_autohide(XFCE_PANEL_PLUGIN(plugin),FALSE);
    popup->locked=FALSE;
  }
}
static void popup_free(gpointer data) {
  CwcPopup *popup=data; popup_release(popup); g_clear_object(&popup->seat); g_weak_ref_clear(&popup->plugin); g_free(popup);
}
static void popup_hidden(GtkWidget *window G_GNUC_UNUSED,CwcPopup *popup) { popup_release(popup); }
static gboolean popup_position(gpointer data) {
  CwcPopup *popup=data; g_autoptr(GObject) plugin=g_weak_ref_get(&popup->plugin);
  if(plugin && gtk_widget_get_visible(GTK_WIDGET(popup->window))) {
    gint x,y; xfce_panel_plugin_position_widget(XFCE_PANEL_PLUGIN(plugin),GTK_WIDGET(popup->window),NULL,&x,&y); gtk_window_move(popup->window,x,y);
    if(++popup->positions<4) return G_SOURCE_CONTINUE;
  }
  popup->position_id=0; return G_SOURCE_REMOVE;
}
static gboolean popup_button(GtkWidget *window,GdkEventButton *event,gpointer data G_GNUC_UNUSED) {
  gint x,y,width,height; gtk_window_get_position(GTK_WINDOW(window),&x,&y); gtk_window_get_size(GTK_WINDOW(window),&width,&height);
  if(event->type==GDK_BUTTON_PRESS && (event->x_root<x || event->y_root<y || event->x_root>=x+width || event->y_root>=y+height)) { gtk_widget_hide(window); return TRUE; }
  return FALSE;
}
static gboolean popup_key(GtkWidget *window,GdkEventKey *event,gpointer data G_GNUC_UNUSED) {
  if(event->keyval==GDK_KEY_Escape) { gtk_widget_hide(window); return TRUE; } return FALSE;
}
static gboolean popup_focus_out(GtkWidget *window,GdkEventFocus *event G_GNUC_UNUSED,CwcPopup *popup) {
  if(!popup->grabbed) gtk_widget_hide(window);
  return FALSE;
}
#endif
/* Panel placement reads the minimum requisition. Synchronize it with a
 * font-driven allocation before clamping the popup to its current monitor. */
static void popup_resized(GtkWidget *window,GtkAllocation *allocation,XfcePanelPlugin *plugin) {
  if(!gtk_widget_get_visible(window)) return;
  gint width,height;gtk_widget_get_size_request(window,&width,&height);
  if(width==allocation->width && height==allocation->height) return;
  gtk_widget_set_size_request(window,allocation->width,allocation->height);
  gint x,y;xfce_panel_plugin_position_widget(plugin,window,NULL,&x,&y);
#if HAVE_CWC_LAYER_SHELL
  if(gtk_layer_is_layer_window(GTK_WINDOW(window))) {
    GdkRectangle geometry;gdk_monitor_get_geometry(gtk_layer_get_monitor(GTK_WINDOW(window)),&geometry);
    gtk_layer_set_margin(GTK_WINDOW(window),GTK_LAYER_SHELL_EDGE_LEFT,x-geometry.x);
    gtk_layer_set_margin(GTK_WINDOW(window),GTK_LAYER_SHELL_EDGE_TOP,y-geometry.y);
  } else
#endif
    gtk_window_move(GTK_WINDOW(window),x,y);
}
void cwc_panel_popup_window(XfcePanelPlugin *plugin,GtkWindow *window) {
  if(gtk_widget_get_visible(GTK_WIDGET(window))) return;
  if(!g_object_get_data(G_OBJECT(window),"cwc-position-on-resize")) {
    g_signal_connect_object(window,"size-allocate",G_CALLBACK(popup_resized),plugin,0);
    g_object_set_data(G_OBJECT(window),"cwc-position-on-resize",GINT_TO_POINTER(1));
  }
  /* Panel placement uses the minimum requisition of this fixed-size popup. */
  GtkRequisition natural;gtk_widget_set_size_request(GTK_WIDGET(window),-1,-1);
  gtk_widget_get_preferred_size(GTK_WIDGET(window),NULL,&natural);
  gtk_widget_set_size_request(GTK_WIDGET(window),natural.width,natural.height);gtk_window_resize(window,natural.width,natural.height);
#if HAVE_XFCE_PANEL_POPUP_WINDOW
  xfce_panel_plugin_popup_window(plugin,window,NULL);

#else
  CwcPopup *popup=g_object_get_data(G_OBJECT(window),"cwc-panel-popup");
  if(!popup) {
    popup=g_new0(CwcPopup,1); popup->window=window; g_weak_ref_init(&popup->plugin,plugin);
    popup->seat=g_object_ref(gdk_display_get_default_seat(gtk_widget_get_display(GTK_WIDGET(window))));
    g_object_set_data_full(G_OBJECT(window),"cwc-panel-popup",popup,popup_free);
    g_signal_connect(window,"hide",G_CALLBACK(popup_hidden),popup); g_signal_connect(window,"button-press-event",G_CALLBACK(popup_button),popup); g_signal_connect(window,"key-press-event",G_CALLBACK(popup_key),popup); g_signal_connect(window,"focus-out-event",G_CALLBACK(popup_focus_out),popup);
    gtk_window_set_type_hint(window,GDK_WINDOW_TYPE_HINT_UTILITY); gtk_window_set_decorated(window,FALSE); gtk_window_set_resizable(window,FALSE); gtk_window_set_skip_taskbar_hint(window,TRUE); gtk_window_set_skip_pager_hint(window,TRUE); gtk_window_set_keep_above(window,TRUE); gtk_window_stick(window);
  }
  xfce_panel_plugin_block_autohide(plugin,TRUE); popup->locked=TRUE; popup->positions=0;
  gtk_widget_show(GTK_WIDGET(window)); popup_position(popup); popup->position_id=g_timeout_add(50,popup_position,popup); gtk_window_present(window);
  for(guint tries=0;tries<25;tries++) {
    if(gdk_seat_grab(popup->seat,gtk_widget_get_window(GTK_WIDGET(window)),GDK_SEAT_CAPABILITY_ALL,TRUE,NULL,NULL,NULL,NULL)==GDK_GRAB_SUCCESS) { popup->grabbed=TRUE; break; }
    g_usleep(10000);
  }
#endif
}
