/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/collections.h"
#include "backends/dav-collections.h"
#include "backends/source-settings.h"
#include <glib/gi18n-lib.h>
typedef enum { LOAD, CREATE, UPDATE, DELETE } Action;
typedef struct {
  GtkWidget *dialog, *list, *form, *home, *name, *description, *color, *address, *permission, *status, *save, *remove, *fresh, *refresh;
  GtkWidget *components[4];
  gchar *uid, *selected, *notice;
  GCancellable *cancel;
  CwcDavCatalog *catalog;
  gboolean destroyed, busy;
  GCallback changed;
  gpointer changed_data;
} Manager;
typedef struct {
  Action action;
  gchar *uid, *url, *home, *name, *description, *color;
  guint32 supports;
} Work;
typedef struct { CwcDavCatalog *catalog; gchar *created, *notice, *uid; } Result;
static const guint32 types[] = {E_WEBDAV_RESOURCE_SUPPORTS_EVENTS, E_WEBDAV_RESOURCE_SUPPORTS_TASKS, E_WEBDAV_RESOURCE_SUPPORTS_MEMOS,CWC_DAV_SUPPORTS_AVAILABILITY};
static void start(Manager *, Action);
static void free_manager(gpointer data) {
  Manager *m = data; g_free(m->uid); g_free(m->selected); g_free(m->notice); cwc_dav_catalog_free(m->catalog); g_clear_object(&m->cancel); g_free(m);
}
static void free_work(gpointer data) {
  Work *w = data; g_free(w->uid); g_free(w->url); g_free(w->home); g_free(w->name); g_free(w->description); g_free(w->color); g_free(w);
}
static void free_result(gpointer data) {
  Result *r = data; cwc_dav_catalog_free(r->catalog); g_free(r->created); g_free(r->notice); g_free(r->uid); g_free(r);
}
static void work(GTask *task, gpointer object G_GNUC_UNUSED, gpointer data, GCancellable *cancel) {
  Work *w = data; g_autoptr(GError) error = NULL;
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(cancel, &error);
  g_autoptr(ESource) source = registry ? e_source_registry_ref_source(registry, w->uid) : NULL;
  if (!source) {
    if (!error) g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("This account or calendar has been removed"));
    g_task_return_error(task, g_steal_pointer(&error)); return;
  }
  g_autoptr(ESource) account = e_source_registry_find_extension(registry, source, E_SOURCE_EXTENSION_COLLECTION);
  if (account && e_source_has_extension(account, E_SOURCE_EXTENSION_WEBDAV_BACKEND)) { g_clear_object(&source); source = g_steal_pointer(&account); }
  Result *result = g_new0(Result, 1); result->uid = e_source_dup_uid(source); gboolean ok = FALSE;
  switch (w->action) {
    case LOAD: result->catalog = cwc_dav_catalog_load(registry, source, cancel, &error); ok = result->catalog != NULL; break;
    case CREATE:
      result->created = cwc_dav_collection_create(registry, source, w->home, w->name, w->description, w->color, w->supports, cancel, &error);
      ok = result->created != NULL; break;
    case UPDATE: ok = cwc_dav_collection_update(registry, source, w->url, w->name, w->description, w->color, cancel, &error); break;
    case DELETE: ok = cwc_dav_collection_delete(registry, source, w->url, cancel, &error); break;
  }
  if (!ok) { free_result(result); g_task_return_error(task, g_steal_pointer(&error)); return; }
  if (w->action != LOAD && !cwc_dav_sources_refresh(registry, source, cancel, &error))
    result->notice = g_strdup_printf(_("Saved on the server. Refresh the account to update local calendars: %s"), error->message);
  g_task_return_pointer(task, result, free_result);
}
static void controls(Manager *m, gboolean busy) {
  const gchar *home = gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(m->home))));
  const CwcDavAccess *access = cwc_dav_catalog_access(m->catalog, m->selected ?: home);
  gboolean writable = !access || !access->known || (m->selected ? access->write_properties : access->bind);
  gboolean removable = m->selected && (!access || !access->delete_known || access->remove);
  m->busy = busy; gtk_widget_set_sensitive(m->form, !busy); gtk_widget_set_sensitive(m->list, !busy);
  gtk_widget_set_sensitive(m->save, !busy && writable); gtk_widget_set_sensitive(m->remove, !busy && removable);
  gtk_widget_set_sensitive(m->name, !busy && writable); gtk_widget_set_sensitive(m->description, !busy && writable); gtk_widget_set_sensitive(m->color, !busy && writable);
  gtk_label_set_text(GTK_LABEL(m->permission), writable ? "" : _("The server restricts changes to this calendar or calendar home."));
  gtk_widget_set_sensitive(m->fresh, !busy); gtk_widget_set_sensitive(m->refresh, !busy);
  gtk_widget_set_sensitive(m->home, !busy && !m->selected);
  for (guint i = 0; i < G_N_ELEMENTS(types); i++) gtk_widget_set_sensitive(m->components[i], !busy && !m->selected);
  gtk_button_set_label(GTK_BUTTON(m->save), m->selected ? _("Save changes on server") : _("Create calendar on server"));
}
static void selected(GtkListBox *list G_GNUC_UNUSED, GtkListBoxRow *row, Manager *m) {
  EWebDAVDiscoveredSource *source = row ? g_object_get_data(G_OBJECT(row), "calendar") : NULL;
  g_free(m->selected); m->selected = source ? g_strdup(source->href) : NULL;
  gtk_entry_set_text(GTK_ENTRY(m->name), source && source->display_name ? source->display_name : "");
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(m->description)), source && source->description ? source->description : "", -1);
  gtk_label_set_text(GTK_LABEL(m->address), source ? source->href : _("A unique address will be created in the selected calendar home"));
  GdkRGBA color; if (!source || !gdk_rgba_parse(&color, source->color ?: "")) gdk_rgba_parse(&color, "#3584e4");
  gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(m->color), &color);
  for (guint i = 0; i < G_N_ELEMENTS(types); i++) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(m->components[i]), source ? (source->supports & types[i]) != 0 : i == 0);
  controls(m, m->busy);
}
static void clear(GtkWidget *widget, gpointer data G_GNUC_UNUSED) { gtk_widget_destroy(widget); }
static void done(GObject *dialog, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  Manager *m = g_object_get_data(dialog, "collections"); Work *w = g_task_get_task_data(G_TASK(result));
  g_autoptr(GError) error = NULL; Result *r = g_task_propagate_pointer(G_TASK(result), &error);
  if (m->destroyed) { if (r) free_result(r); return; }
  controls(m, FALSE);
  if (error) { gtk_label_set_text(GTK_LABEL(m->status), error->message); return; }
  g_free(m->uid); m->uid = g_strdup(r->uid);
  if (w->action == LOAD) {
    cwc_dav_catalog_free(m->catalog); m->catalog = r->catalog; r->catalog = NULL;
    g_autofree gchar *wanted = g_strdup(m->selected);
    gtk_container_foreach(GTK_CONTAINER(m->list), clear, NULL);
    GtkWidget *home_entry = gtk_bin_get_child(GTK_BIN(m->home));
    g_autofree gchar *previous_home = g_strdup(gtk_entry_get_text(GTK_ENTRY(home_entry)));
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(m->home));
    for (guint i = 0; i < m->catalog->homes->len; i++) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(m->home), m->catalog->homes->pdata[i]);
    if (*previous_home) gtk_entry_set_text(GTK_ENTRY(home_entry), previous_home);
    else gtk_combo_box_set_active(GTK_COMBO_BOX(m->home), m->catalog->homes->len ? 0 : -1);
    GtkListBoxRow *chosen = NULL;
    for (guint i = 0; i < m->catalog->calendars->len; i++) {
      EWebDAVDiscoveredSource *source = m->catalog->calendars->pdata[i];
      GtkWidget *row = gtk_list_box_row_new();
      g_autofree gchar *title = g_strdup_printf("%s\n%s", source->display_name ?: _("Calendar"), source->href);
      GtkWidget *label = gtk_label_new(title); gtk_label_set_xalign(GTK_LABEL(label), 0);
      gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_MIDDLE); gtk_label_set_max_width_chars(GTK_LABEL(label), 28);
      gtk_widget_set_margin_start(label, 6); gtk_widget_set_margin_top(label, 8); gtk_widget_set_margin_bottom(label, 8);
      gtk_container_add(GTK_CONTAINER(row), label);
      g_object_set_data_full(G_OBJECT(row), "calendar", e_webdav_discovered_source_copy(source), (GDestroyNotify)e_webdav_discovered_source_free);
      gtk_container_add(GTK_CONTAINER(m->list), row);
      if (!g_strcmp0(source->href, wanted)) chosen = GTK_LIST_BOX_ROW(row);
    }
    gtk_widget_show_all(m->list);
    if (chosen) gtk_list_box_select_row(GTK_LIST_BOX(m->list), chosen); else selected(GTK_LIST_BOX(m->list), NULL, m);
    g_autofree gchar *status = g_strjoin("\n", m->notice ?: "", m->catalog->warnings->str, NULL);
    gtk_label_set_text(GTK_LABEL(m->status), status);
  } else {
    if (w->action == CREATE) { g_free(m->selected); m->selected = g_strdup(r->created); }
    if (w->action == DELETE) g_clear_pointer(&m->selected, g_free);
    g_free(m->notice); m->notice = g_strdup(r->notice);
    if (m->changed) ((void (*)(gpointer))m->changed)(m->changed_data);
    start(m, LOAD);
  }
  free_result(r);
}
static void start(Manager *m, Action action) {
  if (m->busy) return;
  Work *w = g_new0(Work, 1); w->action = action; w->uid = g_strdup(m->uid); w->url = g_strdup(m->selected);
  w->name = g_strdup(gtk_entry_get_text(GTK_ENTRY(m->name)));
  w->home = g_strdup(gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(m->home)))));
  GtkTextIter a, b; GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(m->description)); gtk_text_buffer_get_bounds(buffer, &a, &b);
  w->description = gtk_text_buffer_get_text(buffer, &a, &b, FALSE);
  GdkRGBA color; gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(m->color), &color);
  w->color = g_strdup_printf("#%02x%02x%02x%02x", (guint)(color.red*255+.5), (guint)(color.green*255+.5), (guint)(color.blue*255+.5), (guint)(color.alpha*255+.5));
  for (guint i = 0; i < G_N_ELEMENTS(types); i++) if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(m->components[i]))) w->supports |= types[i];
  controls(m, TRUE); gtk_label_set_text(GTK_LABEL(m->status), _("Working…"));
  GTask *task = g_task_new(m->dialog, m->cancel, done, NULL); g_task_set_task_data(task, w, free_work); g_task_run_in_thread(task, work); g_object_unref(task);
}
static void fresh(GtkButton *button G_GNUC_UNUSED, Manager *m) { gtk_list_box_unselect_all(GTK_LIST_BOX(m->list)); selected(GTK_LIST_BOX(m->list), NULL, m); gtk_widget_grab_focus(m->name); }
static void save(GtkButton *button G_GNUC_UNUSED, Manager *m) { start(m, m->selected ? UPDATE : CREATE); }
static void refresh(GtkButton *button G_GNUC_UNUSED, Manager *m) { g_clear_pointer(&m->notice, g_free); start(m, LOAD); }
static void home_changed(GtkEntry *entry G_GNUC_UNUSED, Manager *m) { controls(m, m->busy); }
static void remove_calendar(GtkButton *button G_GNUC_UNUSED, Manager *m) {
  if (!m->selected) return;
  GtkWidget *confirm = gtk_message_dialog_new(GTK_WINDOW(m->dialog), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_OK_CANCEL,
    "%s", _("Permanently delete this calendar and all its items from the server?"));
  gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(confirm), "%s\n%s", gtk_entry_get_text(GTK_ENTRY(m->name)), m->selected);
  gint answer = gtk_dialog_run(GTK_DIALOG(confirm)); gtk_widget_destroy(confirm); if (answer == GTK_RESPONSE_OK) start(m, DELETE);
}
static void destroy(GtkWidget *widget G_GNUC_UNUSED, Manager *m) { m->destroyed = TRUE; g_cancellable_cancel(m->cancel); }
static GtkWidget *attach(GtkGrid *grid, gint row, const gchar *caption, const gchar *name, GtkWidget *widget) {
  GtkWidget *label = gtk_label_new_with_mnemonic(caption); gtk_label_set_xalign(GTK_LABEL(label), 0); gtk_label_set_mnemonic_widget(GTK_LABEL(label), widget);
  gtk_widget_set_name(widget, name); gtk_widget_set_hexpand(widget, TRUE); gtk_grid_attach(grid, label, 0, row, 1, 1); gtk_grid_attach(grid, widget, 1, row, 1, 1); return widget;
}
GtkWidget *cwc_collections_open(GtkWindow *parent, ESource *source, GCallback callback, gpointer data) {
  Manager *m = g_new0(Manager, 1); m->uid = e_source_dup_uid(source); m->cancel = g_cancellable_new(); m->changed = callback; m->changed_data = data;
  m->dialog = gtk_dialog_new_with_buttons(_("Server calendars"), parent, GTK_DIALOG_DESTROY_WITH_PARENT | GTK_DIALOG_MODAL, _("Close"), GTK_RESPONSE_CLOSE, NULL);
  gtk_widget_set_name(m->dialog, "server-calendars"); gtk_window_set_default_size(GTK_WINDOW(m->dialog), 850, 580);
  g_object_set_data_full(G_OBJECT(m->dialog), "collections", m, free_manager);
  GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(m->dialog)); gtk_container_set_border_width(GTK_CONTAINER(content), 12);
  GtkWidget *hint = gtk_label_new(_("Changes here are saved on the server and apply to all connected clients.")); gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
  gtk_box_pack_start(GTK_BOX(content), hint, FALSE, FALSE, 8);
  GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL), *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  m->list = gtk_list_box_new(); gtk_widget_set_name(m->list, "collections-list");
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL); gtk_container_add(GTK_CONTAINER(scroll), m->list); gtk_widget_set_size_request(scroll, 240, 300);
  gtk_box_pack_start(GTK_BOX(left), scroll, TRUE, TRUE, 0);
  m->fresh = gtk_button_new_with_label(_("New server calendar")); gtk_widget_set_name(m->fresh, "collection-new");
  m->refresh = gtk_button_new_with_label(_("Refresh")); gtk_widget_set_name(m->refresh, "collection-refresh");
  gtk_box_pack_start(GTK_BOX(left), m->fresh, FALSE, FALSE, 0); gtk_box_pack_start(GTK_BOX(left), m->refresh, FALSE, FALSE, 0);
  m->form = gtk_grid_new(); gtk_widget_set_margin_start(m->form, 12); GtkGrid *grid = GTK_GRID(m->form); gtk_grid_set_row_spacing(grid, 10); gtk_grid_set_column_spacing(grid, 10);
  m->home = attach(grid, 0, _("Calendar _home"), "collection-home-choice", gtk_combo_box_text_new_with_entry());
  GtkWidget *home_entry = gtk_bin_get_child(GTK_BIN(m->home)); gtk_widget_set_name(home_entry, "collection-home"); gtk_entry_set_placeholder_text(GTK_ENTRY(home_entry), "https://calendar.example.org/user/");
  m->name = attach(grid, 1, _("_Name"), "collection-name", gtk_entry_new());
  m->color = attach(grid, 2, _("_Color"), "collection-color", gtk_color_button_new()); gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(m->color), TRUE);
  GtkWidget *components = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6); const gchar *labels[] = {_("Events"), _("Tasks"), _("Journals"), _("Availability")};
  for (guint i = 0; i < G_N_ELEMENTS(types); i++) { m->components[i] = gtk_check_button_new_with_label(labels[i]);g_autofree gchar *id=g_strdup_printf("collection-component-%u",i);gtk_widget_set_name(m->components[i],id); gtk_box_pack_start(GTK_BOX(components), m->components[i], FALSE, FALSE, 0); }
  attach(grid, 3, _("Components"), "collection-components", components);
  m->description = gtk_text_view_new(); gtk_widget_set_name(m->description, "collection-description"); gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(m->description), GTK_WRAP_WORD_CHAR);
  GtkWidget *body = gtk_scrolled_window_new(NULL, NULL); gtk_container_add(GTK_CONTAINER(body), m->description); gtk_widget_set_size_request(body, -1, 130);
  attach(grid, 4, _("Description"), "collection-description-scroll", body);
  m->address = gtk_label_new(NULL); gtk_label_set_selectable(GTK_LABEL(m->address), TRUE); gtk_label_set_line_wrap(GTK_LABEL(m->address), TRUE); gtk_label_set_max_width_chars(GTK_LABEL(m->address), 48);
  gtk_grid_attach(grid, m->address, 0, 5, 2, 1);
  m->permission = gtk_label_new(NULL); gtk_label_set_line_wrap(GTK_LABEL(m->permission), TRUE); gtk_grid_attach(grid, m->permission, 0, 6, 2, 1);
  m->save = gtk_button_new_with_label(_("Create calendar on server")); gtk_widget_set_name(m->save, "collection-save");
  m->remove = gtk_button_new_with_label(_("Delete from server…")); gtk_widget_set_name(m->remove, "collection-delete");
  gtk_style_context_add_class(gtk_widget_get_style_context(m->save), "suggested-action");
  gtk_style_context_add_class(gtk_widget_get_style_context(m->remove), "destructive-action");
  gtk_grid_attach(grid, m->save, 0, 7, 2, 1); gtk_grid_attach(grid, m->remove, 0, 8, 2, 1);
  gtk_paned_pack1(GTK_PANED(paned), left, FALSE, FALSE); gtk_paned_pack2(GTK_PANED(paned), m->form, TRUE, FALSE); gtk_box_pack_start(GTK_BOX(content), paned, TRUE, TRUE, 0);
  m->status = gtk_label_new(NULL); gtk_widget_set_name(m->status, "collection-status"); gtk_label_set_line_wrap(GTK_LABEL(m->status), TRUE); gtk_box_pack_start(GTK_BOX(content), m->status, FALSE, FALSE, 8);
  selected(GTK_LIST_BOX(m->list), NULL, m);
  g_signal_connect(m->list, "row-selected", G_CALLBACK(selected), m); g_signal_connect(m->fresh, "clicked", G_CALLBACK(fresh), m);
  g_signal_connect(home_entry, "changed", G_CALLBACK(home_changed), m);
  g_signal_connect(m->refresh, "clicked", G_CALLBACK(refresh), m); g_signal_connect(m->save, "clicked", G_CALLBACK(save), m); g_signal_connect(m->remove, "clicked", G_CALLBACK(remove_calendar), m);
  g_signal_connect_swapped(m->dialog, "response", G_CALLBACK(gtk_widget_destroy), m->dialog); g_signal_connect(m->dialog, "destroy", G_CALLBACK(destroy), m);
  gtk_widget_show_all(m->dialog); start(m, LOAD); return m->dialog;
}
