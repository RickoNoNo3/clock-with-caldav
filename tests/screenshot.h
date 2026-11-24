/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>

static inline void cwc_test_prepare_ui_environment(void) {
  const gchar *theme=g_getenv("CWC_TEST_THEME_NAME"),*font=g_getenv("CWC_TEST_FONT_NAME");
  GtkSettings *settings=gtk_settings_get_default();
  if(theme && *theme) g_object_set(settings,"gtk-theme-name",theme,NULL);
  if(font && *font) g_object_set(settings,"gtk-font-name",font,NULL);
  gtk_widget_set_default_direction(g_getenv("CWC_TEST_RTL") ? GTK_TEXT_DIR_RTL:GTK_TEXT_DIR_LTR);
}

static inline gboolean cwc_test_custom_widget_name(GtkWidget *widget) {
  const gchar *name=gtk_widget_get_name(widget);
  return name && *name && !g_str_has_prefix(name,"Gtk") && g_strcmp0(name,"gtk-tooltip");
}

static inline void cwc_test_assert_accessible_tree(GtkWidget *widget,guint *focusable) {
  if(!gtk_widget_get_visible(widget)) return;
  if(gtk_widget_get_can_focus(widget) && gtk_widget_is_sensitive(widget)) {
    (*focusable)++;
    if(cwc_test_custom_widget_name(widget)) {
      AtkObject *accessible=gtk_widget_get_accessible(widget);
      const gchar *name=accessible ? atk_object_get_name(accessible):NULL;
      if(!name || !*name) g_error("Focusable widget %s has no accessible name",gtk_widget_get_name(widget));
    }
  }
  if(GTK_IS_CONTAINER(widget)) {
    GList *children=gtk_container_get_children(GTK_CONTAINER(widget));
    for(GList *item=children;item;item=item->next) cwc_test_assert_accessible_tree(item->data,focusable);
    g_list_free(children);
  }
}

static inline void cwc_test_assert_ui_matrix(GtkWidget *widget) {
  GtkWidget *root=gtk_widget_get_toplevel(widget);guint focusable=0;
  cwc_test_assert_accessible_tree(root,&focusable);
  if(!focusable) g_error("Visible test window has no keyboard-focusable controls");
  if(GTK_IS_WINDOW(root) && gtk_widget_get_window(root)) {
    gint width=0,height=0;gtk_window_get_size(GTK_WINDOW(root),&width,&height);
    GdkDisplay *display=gtk_widget_get_display(root);GdkMonitor *monitor=gdk_display_get_monitor_at_window(display,gtk_widget_get_window(root));
    if(monitor) {GdkRectangle work;gdk_monitor_get_workarea(monitor,&work);if(width>work.width || height>work.height) g_error("Window %dx%d exceeds monitor work area %dx%d",width,height,work.width,work.height);}
  }
}

/* Widget snapshots use a dedicated image target. GDK window surfaces can
 * share cached image data, so capture renders into its own Cairo surface.
 * Foreign/root windows retain the screen capture path. */
static inline GdkPixbuf *cwc_test_pixbuf_from_window(GdkWindow *window,gint x,gint y,gint width,gint height) {
  if(gdk_window_get_window_type(window)==GDK_WINDOW_ROOT) return gdk_pixbuf_get_from_window(window,x,y,width,height);
  gpointer widget=NULL; gdk_window_get_user_data(window,&widget);
  if(!widget) return gdk_pixbuf_get_from_window(window,x,y,width,height);
  if(!GTK_IS_WIDGET(widget) || !gtk_widget_is_drawable(widget) || width<=0 || height<=0) return NULL;
  if(g_getenv("CWC_TEST_UI_MATRIX")) cwc_test_assert_ui_matrix(GTK_WIDGET(widget));
  if(GTK_IS_CONTAINER(widget)) gtk_container_check_resize(GTK_CONTAINER(widget));
  cairo_surface_t *surface=cairo_image_surface_create(CAIRO_FORMAT_ARGB32,width,height);
  if(cairo_surface_status(surface)!=CAIRO_STATUS_SUCCESS) { cairo_surface_destroy(surface); return NULL; }
  cairo_t *context=cairo_create(surface); cairo_translate(context,-x,-y); gtk_widget_draw(GTK_WIDGET(widget),context); cairo_destroy(context);
  GdkPixbuf *image=gdk_pixbuf_get_from_surface(surface,0,0,width,height); cairo_surface_destroy(surface); return image;
}
