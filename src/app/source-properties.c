/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/source-properties.h"
#include "app/proxy-editor.h"
#include <glib/gi18n-lib.h>

typedef struct {
  GtkWidget *dialog, *form, *name, *color, *enabled, *selected, *default_calendar;
  GtkWidget *url, *user, *password, *refresh_enabled, *refresh_minutes, *timeout, *error;
  GtkWidget *proxy;
  gchar *uid;
  GCancellable *cancel;
  gboolean destroyed;
  GCallback changed;
  gpointer changed_data;
} Properties;
static void free_properties(gpointer data) {
  Properties *p = data; g_free(p->uid); g_clear_object(&p->cancel); g_free(p);
}
static void save(GTask *task, gpointer object, gpointer data, GCancellable *cancel) {
  Properties *p = g_object_get_data(object, "properties");
  g_autoptr(GError) error = NULL;
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(cancel, &error);
  g_autoptr(ESource) source = registry ? e_source_registry_ref_source(registry, p->uid) : NULL;
  if (registry && !source) g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("This account or calendar has been removed"));
  if (!source || !cwc_source_settings_save(registry, source, data, cancel, &error)) {
    g_task_return_error(task, g_steal_pointer(&error)); return;
  }
  g_task_return_boolean(task, TRUE);
}
static void done(GObject *dialog, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  Properties *p = g_object_get_data(dialog, "properties");
  g_autoptr(GError) error = NULL; gboolean ok = g_task_propagate_boolean(G_TASK(result), &error);
  if (p->destroyed) return;
  if (ok) {
    if (p->changed) ((void (*)(gpointer))p->changed)(p->changed_data);
    gtk_widget_destroy(p->dialog);
  } else {
    gtk_widget_set_sensitive(p->form, TRUE); gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT, TRUE);
    gtk_label_set_text(GTK_LABEL(p->error), error->message);
  }
}
static void response(GtkDialog *dialog, gint id, Properties *p) {
  if (id != GTK_RESPONSE_ACCEPT) { gtk_widget_destroy(GTK_WIDGET(dialog)); return; }
  CwcSourceSettings *s = g_new0(CwcSourceSettings, 1);
  s->name = g_strdup(gtk_entry_get_text(GTK_ENTRY(p->name)));
  s->enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p->enabled));
  if (p->color) {
    GdkRGBA color; gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(p->color), &color);
    s->color = g_strdup_printf("#%02x%02x%02x", (guint)(color.red*255+.5), (guint)(color.green*255+.5), (guint)(color.blue*255+.5));
    s->selected = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p->selected));
    s->default_calendar = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p->default_calendar));
  }
  if (p->url) {
    s->url = g_strdup(gtk_entry_get_text(GTK_ENTRY(p->url))); s->user = g_strdup(gtk_entry_get_text(GTK_ENTRY(p->user)));
    if (p->password) s->password = g_strdup(gtk_entry_get_text(GTK_ENTRY(p->password)));
  }
  if (p->refresh_enabled) {
    s->refresh_enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p->refresh_enabled));
    s->refresh_minutes = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(p->refresh_minutes));
    s->timeout = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(p->timeout));
    cwc_proxy_editor_read(p->proxy,&s->proxy);
  }
  gtk_widget_set_sensitive(p->form, FALSE); gtk_dialog_set_response_sensitive(dialog, GTK_RESPONSE_ACCEPT, FALSE);
  gtk_label_set_text(GTK_LABEL(p->error), _("Saving settings…"));
  GTask *task = g_task_new(dialog, p->cancel, done, NULL);
  g_task_set_task_data(task, s, (GDestroyNotify)cwc_source_settings_free); g_task_run_in_thread(task, save); g_object_unref(task);
}
static void destroy(GtkWidget *widget G_GNUC_UNUSED, Properties *p) { p->destroyed = TRUE; g_cancellable_cancel(p->cancel); }
static GtkWidget *attach(GtkGrid *grid, guint row, const gchar *caption, const gchar *name, GtkWidget *widget) {
  GtkWidget *label = gtk_label_new_with_mnemonic(caption); gtk_label_set_xalign(GTK_LABEL(label), 0);
  gtk_label_set_mnemonic_widget(GTK_LABEL(label), widget); gtk_widget_set_name(widget, name); gtk_widget_set_hexpand(widget, TRUE);
  gtk_grid_attach(grid, label, 0, row, 1, 1); gtk_grid_attach(grid, widget, 1, row, 1, 1); return widget;
}
static GtkWidget *entry(GtkGrid *grid, guint row, const gchar *caption, const gchar *name, const gchar *text) {
  GtkWidget *widget = attach(grid, row, caption, name, gtk_entry_new()); gtk_entry_set_text(GTK_ENTRY(widget), text ?: ""); return widget;
}
static GtkWidget *check(GtkGrid *grid, guint row, const gchar *label, const gchar *name, gboolean active) {
  GtkWidget *widget = gtk_check_button_new_with_mnemonic(label); gtk_widget_set_name(widget, name);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget), active); gtk_grid_attach(grid, widget, 1, row, 1, 1); return widget;
}
GtkWidget *cwc_source_properties_open(GtkWindow *parent, ESource *source, CwcSourceSettings *s, GCallback callback, gpointer data) {
  Properties *p = g_new0(Properties, 1); p->uid = e_source_dup_uid(source); p->cancel = g_cancellable_new();
  p->changed = callback; p->changed_data = data;
  p->dialog = gtk_dialog_new_with_buttons(s->calendar ? _("Calendar settings") : !g_strcmp0(s->extension,E_SOURCE_EXTENSION_TASK_LIST) ? _("Task list settings") : s->extension ? _("Journal list settings") : _("Account settings"), parent,
    GTK_DIALOG_DESTROY_WITH_PARENT | GTK_DIALOG_MODAL, _("Cancel"), GTK_RESPONSE_CANCEL, _("Save"), GTK_RESPONSE_ACCEPT, NULL);
  gtk_widget_set_name(p->dialog, "source-properties");
  gtk_window_set_default_size(GTK_WINDOW(p->dialog), 560, -1);
  g_object_set_data_full(G_OBJECT(p->dialog), "properties", p, free_properties);
  GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(p->dialog)); gtk_container_set_border_width(GTK_CONTAINER(content), 12);
  p->form = gtk_grid_new(); gtk_widget_set_name(p->form, "source-form"); GtkGrid *grid = GTK_GRID(p->form); gtk_grid_set_row_spacing(grid, 10); gtk_grid_set_column_spacing(grid, 12);
  guint row = 0; p->name = entry(grid, row++, _("_Name"), "source-name", s->name);
  p->enabled = check(grid, row++, _("_Enabled"), "source-enabled", s->enabled);
  if (s->extension) {
    p->color = attach(grid, row++, _("_Color"), "source-color", gtk_color_button_new());
    GdkRGBA color; if (!gdk_rgba_parse(&color, s->color ?: "")) gdk_rgba_parse(&color, "#3584e4");
    gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(p->color), &color);
    p->selected = check(grid, row++, s->calendar ? _("_Show events") : _("_Show entries"), "source-selected", s->selected);
    p->default_calendar = check(grid, row++, s->calendar ? _("Default calendar for _new events") : !g_strcmp0(s->extension,E_SOURCE_EXTENSION_TASK_LIST) ? _("Default list for _new tasks") : _("Default list for _new journal entries"), "source-default", s->default_calendar);
  }
  if (s->remote) {
    GtkWidget *authentication = gtk_label_new(s->auth_name ?: s->auth_method);
    gtk_label_set_selectable(GTK_LABEL(authentication), TRUE);
    attach(grid, row++, _("Authentication"), "source-authentication", authentication);
    if (s->connection_editable) {
      p->url = entry(grid, row++, _("CalDAV _address"), "source-url", s->url);
      p->user = entry(grid, row++, _("_Username"), "source-user", s->user);
      if (s->password_auth) {
        p->password = entry(grid, row++, _("_Password"), "source-password", "");
        gtk_entry_set_visibility(GTK_ENTRY(p->password), FALSE);
        gtk_entry_set_placeholder_text(GTK_ENTRY(p->password), _("Leave empty to keep the stored password"));
      } else {
        GtkWidget *authorization = gtk_label_new(_("Use Sign in / Reconnect to authorize this account"));
        gtk_label_set_line_wrap(GTK_LABEL(authorization), TRUE);
        gtk_grid_attach(grid, authorization, 0, row++, 2, 1);
      }
    } else {
      GtkWidget *address = gtk_label_new(s->url); gtk_label_set_selectable(GTK_LABEL(address), TRUE);
      gtk_label_set_ellipsize(GTK_LABEL(address), PANGO_ELLIPSIZE_MIDDLE); attach(grid, row++, _("CalDAV address"), "source-address", address);
    }
    p->refresh_enabled = check(grid, row++, _("_Refresh automatically"), "source-refresh-enabled", s->refresh_enabled);
    p->refresh_minutes = attach(grid, row++, _("Refresh interval (minutes)"), "source-refresh-minutes", gtk_spin_button_new_with_range(1, 10080, 1));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(p->refresh_minutes), MAX(1, s->refresh_minutes));
    p->timeout = attach(grid, row++, _("Connection timeout (seconds)"), "source-timeout", gtk_spin_button_new_with_range(5, 600, 5));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(p->timeout), CLAMP(s->timeout, 5, 600));
    p->proxy=cwc_proxy_editor_new(&s->proxy); gtk_grid_attach(grid,p->proxy,0,row++,2,1);
  }
  p->error = gtk_label_new(NULL); gtk_widget_set_name(p->error, "source-error"); gtk_label_set_line_wrap(GTK_LABEL(p->error), TRUE);
  GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll),TRUE);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll),620);
  gtk_container_add(GTK_CONTAINER(scroll),p->form);
  gtk_box_pack_start(GTK_BOX(content), scroll, TRUE, TRUE, 0); gtk_box_pack_start(GTK_BOX(content), p->error, FALSE, FALSE, 8);
  if (!e_source_get_writable(source)) { gtk_widget_set_sensitive(p->form, FALSE); gtk_dialog_set_response_sensitive(GTK_DIALOG(p->dialog), GTK_RESPONSE_ACCEPT, FALSE); }
  g_signal_connect(p->dialog, "response", G_CALLBACK(response), p); g_signal_connect(p->dialog, "destroy", G_CALLBACK(destroy), p);
  gtk_widget_show_all(p->dialog); return p->dialog;
}
