/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>

/* Widget snapshots use a dedicated image target. GDK window surfaces can
 * share cached image data, so capture renders into its own Cairo surface.
 * Foreign/root windows retain the screen capture path. */
static inline GdkPixbuf *cwc_test_pixbuf_from_window(GdkWindow *window,gint x,gint y,gint width,gint height) {
  if(gdk_window_get_window_type(window)==GDK_WINDOW_ROOT) return gdk_pixbuf_get_from_window(window,x,y,width,height);
  gpointer widget=NULL; gdk_window_get_user_data(window,&widget);
  if(!widget) return gdk_pixbuf_get_from_window(window,x,y,width,height);
  if(!GTK_IS_WIDGET(widget) || !gtk_widget_is_drawable(widget) || width<=0 || height<=0) return NULL;
  if(GTK_IS_CONTAINER(widget)) gtk_container_check_resize(GTK_CONTAINER(widget));
  cairo_surface_t *surface=cairo_image_surface_create(CAIRO_FORMAT_ARGB32,width,height);
  if(cairo_surface_status(surface)!=CAIRO_STATUS_SUCCESS) { cairo_surface_destroy(surface); return NULL; }
  cairo_t *context=cairo_create(surface); cairo_translate(context,-x,-y); gtk_widget_draw(GTK_WIDGET(widget),context); cairo_destroy(context);
  GdkPixbuf *image=gdk_pixbuf_get_from_surface(surface,0,0,width,height); cairo_surface_destroy(surface); return image;
}
