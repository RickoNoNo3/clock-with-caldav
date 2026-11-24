/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/accounts.h"
#include "backends/eds.h"
#include "backends/oauth-setup.h"
#include "backends/dav-collections.h"
#include "backends/resource-cache.h"
#include "backends/inbox-cache.h"
#include "backends/records-cache.h"
#include "backends/availability-cache.h"
#include "backends/inbox-actions.h"
#include "backends/dav-sync-state.h"
#include "app/source-properties.h"
#include "app/proxy-editor.h"
#include "app/collections.h"
#include "app/availability.h"
#include "app/authenticate.h"
#include <libsecret/secret.h>
#include <glib/gi18n-lib.h>
typedef struct {
  GtkWidget *dialog, *list, *name, *url, *user, *password, *status, *results, *proxy, *method, *discover, *add, *oauth_hint;
  gchar *notice;
  ESourceRegistry *registry;
  GCancellable *cancel;
  gboolean destroyed;
  GCallback changed;
  gpointer changed_data;
} Accounts;
typedef enum { LOAD, DISCOVER, ADD_ACCOUNT, ADD_LOCAL, TOGGLE, REMOVE_LOCAL, PREPARE_OAUTH, FINISH_OAUTH } Action;
typedef struct { gint refs; Action action; ESourceRegistry *registry; ESource *source; gchar *certificate; GTlsCertificateFlags certificate_errors; gboolean trust_attempted; gchar *name, *url, *user, *password, *method, *identity; gboolean removed; CwcProxySettings proxy; } Work;
static void start(Accounts *, Action);
static void authorize(Accounts *, Work *);
static const gchar *connection_status(ESource *source) {
  if (cwc_source_authorization_pending_get(source)) return _("Authorization pending");
  switch (e_source_get_connection_status(source)) {
    case E_SOURCE_CONNECTION_STATUS_AWAITING_CREDENTIALS: return _("Sign-in required");
    case E_SOURCE_CONNECTION_STATUS_SSL_FAILED: return _("Certificate verification required");
    case E_SOURCE_CONNECTION_STATUS_CONNECTING: return _("Connecting…");
    case E_SOURCE_CONNECTION_STATUS_CONNECTED: return _("Connected");
    default: return _("Disconnected");
  }
}
static void update_row(ESource *source, GParamSpec *param G_GNUC_UNUSED, GtkListBoxRow *row) {
  gboolean collection = e_source_has_extension(source, E_SOURCE_EXTENSION_COLLECTION);
  const gchar *extension=cwc_source_selectable_extension(source);
  gboolean active=e_source_get_enabled(source) && (collection || (extension && e_source_selectable_get_selected(e_source_get_extension(source,extension))));
  const gchar *kind=collection ? _("Account") : !g_strcmp0(extension,E_SOURCE_EXTENSION_TASK_LIST) ? _("Task list") : !g_strcmp0(extension,E_SOURCE_EXTENSION_MEMO_LIST) ? _("Journal list") : _("Calendar");
  const gchar *status = e_source_has_extension(source, E_SOURCE_EXTENSION_WEBDAV_BACKEND) ? connection_status(source) : "";
  g_autofree gchar *text = g_strdup_printf("%s  %s\n%s%s%s", active ? "●" : "○", e_source_get_display_name(source), kind, *status ? " · " : "", status);
  gtk_label_set_text(GTK_LABEL(gtk_bin_get_child(GTK_BIN(row))), text);
}
static void free_accounts(gpointer data) {
  Accounts *a = data; g_clear_object(&a->cancel); g_clear_object(&a->registry); g_free(a->notice); g_free(a);
}
static void free_work(gpointer data) {
  Work *w = data; if(!g_atomic_int_dec_and_test(&w->refs)) return;
  g_clear_object(&w->registry); g_clear_object(&w->source); g_free(w->certificate);
  g_free(w->method); g_free(w->identity); g_free(w->name); g_free(w->url); g_free(w->user); secret_password_free(w->password); cwc_proxy_settings_clear(&w->proxy); g_free(w);
}
static void work(GTask *task, gpointer object G_GNUC_UNUSED, gpointer data, GCancellable *cancel) {
  Work *w = data;
  g_autoptr(GError) error = NULL;
  if (w->action==PREPARE_OAUTH || w->action==FINISH_OAUTH) {
    if (!w->registry) w->registry=cwc_registry_open(cancel,&error);
    if (w->registry && w->action==PREPARE_OAUTH) {
      w->source=cwc_oauth_setup_prepare(w->registry,w->name,w->url,w->user,w->method,&w->proxy,cancel,&error);
      if (w->source) w->identity=cwc_oauth_setup_identity(w->registry,w->source);
    } else if (w->registry) {
      g_clear_pointer(&w->certificate,g_free);w->certificate_errors=0;
      if (cwc_oauth_setup_finish_full(w->registry,w->source,w->identity,&w->certificate,&w->certificate_errors,cancel,&error)) {
        ENamedParameters *credentials=e_named_parameters_new();
        ESourceAuthentication *auth=e_source_get_extension(w->source,E_SOURCE_EXTENSION_AUTHENTICATION);
        e_named_parameters_set(credentials,E_SOURCE_CREDENTIAL_USERNAME,e_source_authentication_get_user(auth));
        gboolean invoked=e_source_invoke_authenticate_sync(w->source,credentials,cancel,&error);
        e_named_parameters_free(credentials);
        if (invoked) cwc_dav_sources_refresh(w->registry,w->source,cancel,&error);
      }
    }
    if (error) g_task_return_error(task,g_steal_pointer(&error)); else g_task_return_pointer(task,NULL,NULL);
    return;
  }
  if(w->action==DISCOVER || w->action==ADD_ACCOUNT) {
    if(!w->registry) w->registry=cwc_registry_open(cancel,&error);
    if(w->registry && !w->source) w->source=cwc_account_prepare(w->registry,*w->name ? w->name : _("Calendar discovery"),w->url,w->user,&w->proxy,&error);
    g_clear_pointer(&w->certificate,g_free);w->certificate_errors=0;
    GPtrArray *found=w->source ? cwc_account_discover_source(w->registry,w->source,w->password,&w->certificate,&w->certificate_errors,cancel,&error):NULL;
    if(found && w->action==ADD_ACCOUNT) {
      if(!found->len) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("No calendars were discovered at this address"));
      else {g_autoptr(ESource) source=cwc_account_commit(w->registry,w->source,w->password,cancel,&error);}
      g_ptr_array_unref(found);found=NULL;
    }
    if(error) {if(found) g_ptr_array_unref(found);g_task_return_error(task,g_steal_pointer(&error));}
    else g_task_return_pointer(task,found,(GDestroyNotify)g_ptr_array_unref);
    return;
  }
  g_autoptr(ESourceRegistry) registry = cwc_registry_open(cancel, &error);
  if (!registry) { g_task_return_error(task, g_steal_pointer(&error)); return; }
  if (w->action == LOAD) {
    g_set_object(&w->registry,registry);
    GPtrArray *sources = g_ptr_array_new_with_free_func(g_object_unref);
    GList *list = e_source_registry_list_sources(registry, NULL);
    for (GList *it = list; it; it = it->next) {
      ESource *source = it->data;
      if (e_source_has_extension(source, E_SOURCE_EXTENSION_COLLECTION) || cwc_source_selectable_extension(source)) {
        g_object_set_data_full(G_OBJECT(source), "settings", cwc_source_settings_read(registry, source), (GDestroyNotify)cwc_source_settings_free);
        g_ptr_array_add(sources, g_object_ref(source));
      }
    }
    g_list_free_full(list, g_object_unref); g_task_return_pointer(task, sources, (GDestroyNotify)g_ptr_array_unref); return;
  }
  if (w->action == ADD_LOCAL) {
    g_autoptr(ESource) source = cwc_calendar_create_local(registry, w->name, cancel, &error);
  } else if (w->action == TOGGLE) {
    if (cwc_source_authorization_pending_get(w->source)) {
      g_task_return_new_error(task,G_IO_ERROR,G_IO_ERROR_PENDING,"%s",_("Sign in to finish setting up this account")); return;
    }
    const gchar *extension=cwc_source_selectable_extension(w->source);
    if (extension) {
      ESourceSelectable *sel = e_source_get_extension(w->source, extension);
      e_source_selectable_set_selected(sel, !e_source_selectable_get_selected(sel));
    } else e_source_set_enabled(w->source, !e_source_get_enabled(w->source));
    e_source_write_sync(w->source, cancel, &error);
  } else if (w->action == REMOVE_LOCAL) {
    g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,w->source);
    gboolean needs_secret=settings->password_auth && g_strcmp0(settings->auth_method,"none");
    g_autoptr(GPtrArray) removed = g_ptr_array_new_with_free_func(g_free);
    GList *sources = e_source_registry_list_sources(registry, NULL);
    for (GList *it = sources; it; it = it->next) {
      g_autoptr(ESource) ancestor = g_object_ref(it->data);
      g_autoptr(GHashTable) visited = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
      while (ancestor && g_hash_table_add(visited, g_strdup(e_source_get_uid(ancestor)))) {
        if (e_source_equal(ancestor, w->source)) { g_ptr_array_add(removed, g_strdup(e_source_get_uid(it->data))); break; }
        g_autofree gchar *parent = g_strdup(e_source_get_parent(ancestor)); g_clear_object(&ancestor);
        if (parent) ancestor = e_source_registry_ref_source(registry, parent);
      }
    }
    g_list_free_full(sources, g_object_unref);
    if (!needs_secret || e_source_delete_password_sync(w->source, cancel, &error)) w->removed = e_source_remove_sync(w->source, cancel, &error);
    if (w->removed) {
      /* Cleanup finishes even when the dialog closes after the source was removed. */
      for (guint i = 0; i < removed->len; i++) {
        g_autoptr(GError) cleanup = NULL;
        if (!cwc_resource_cache_forget(removed->pdata[i], NULL, &cleanup) && !error) error = g_steal_pointer(&cleanup);
        g_clear_error(&cleanup);
        if (!cwc_inbox_cache_forget(removed->pdata[i], NULL, &cleanup) && !error) error = g_steal_pointer(&cleanup);
        g_clear_error(&cleanup);
        if (!cwc_records_cache_forget(removed->pdata[i], NULL, &cleanup) && !error) error = g_steal_pointer(&cleanup);
        g_clear_error(&cleanup);
        if (!cwc_availability_cache_forget(removed->pdata[i], NULL, &cleanup) && !error) error = g_steal_pointer(&cleanup);
        g_clear_error(&cleanup);
        if (!cwc_inbox_acks_forget(removed->pdata[i], &cleanup) && !error) error = g_steal_pointer(&cleanup);
        g_clear_error(&cleanup);
        if (!cwc_dav_sync_state_forget(removed->pdata[i], NULL, &cleanup) && !error) error = g_steal_pointer(&cleanup);
      }
    }
  }
  if (error) g_task_return_error(task, g_steal_pointer(&error)); else g_task_return_pointer(task, NULL, NULL);
}
static void clear(GtkWidget *child, gpointer data G_GNUC_UNUSED) { gtk_widget_destroy(child); }
static void done(GObject *,GAsyncResult *,gpointer);
static void run_work(Accounts *a,Work *w) {
  GTask *task=g_task_new(a->dialog,a->cancel,done,NULL);g_atomic_int_inc(&w->refs);
  g_task_set_task_data(task,w,free_work);g_task_run_in_thread(task,work);g_object_unref(task);
}
static void discovery_trusted(GObject *dialog,GAsyncResult *result,gpointer data) {
  GTask *attempt=data;Work *w=g_task_get_task_data(attempt);Accounts *a=g_object_get_data(dialog,"accounts");
  g_autoptr(GError) error=NULL;gboolean accepted=cwc_trust_source_finish(result,&error);
  if(!a->destroyed) {
    if(accepted) run_work(a,w);
    else {gtk_widget_set_sensitive(a->dialog,TRUE);gtk_label_set_text(GTK_LABEL(a->status),error->message);}
  }
  g_object_unref(attempt);
}
static void authorized(GObject *dialog,GAsyncResult *result,gpointer data) {
  GTask *attempt=data; Work *w=g_task_get_task_data(attempt); Accounts *a=g_object_get_data(dialog,"accounts");
  g_autoptr(GError) error=NULL; gboolean ok=cwc_authorize_finish(result,&error);
  if (!a->destroyed) {
    if (ok) {w->action=FINISH_OAUTH;run_work(a,w);}
    else {g_free(a->notice);a->notice=g_strdup(error->message);start(a,LOAD);}
  }
  g_object_unref(attempt);
}
static void authorize(Accounts *a,Work *w) {
  GTask *attempt=g_task_new(a->dialog,a->cancel,NULL,NULL); g_atomic_int_inc(&w->refs);g_task_set_task_data(attempt,w,free_work);
  gtk_label_set_text(GTK_LABEL(a->status),_("Signing in…"));
  cwc_authorize_async(GTK_WINDOW(a->dialog),e_source_get_uid(w->source),a->cancel,authorized,attempt);
}
static void done(GObject *dialog, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  Accounts *a = g_object_get_data(dialog, "accounts");
  Work *w = g_task_get_task_data(G_TASK(result));
  g_autoptr(GError) error = NULL;
  g_autoptr(GPtrArray) result_data = g_task_propagate_pointer(G_TASK(result), &error);
  if (a->destroyed) return;
  if(error && w->certificate && !w->trust_attempted && !g_cancellable_is_cancelled(a->cancel)) {
    w->trust_attempted=TRUE;
    cwc_trust_source_async(GTK_WINDOW(a->dialog),w->source,w->certificate,w->certificate_errors,error->message,a->cancel,
      discovery_trusted,g_object_ref(result));
    return;
  }
  if (!error && w->action==PREPARE_OAUTH) {authorize(a,w);return;}
  gtk_widget_set_sensitive(a->dialog, TRUE);
  if (error) {
    if (w->action==PREPARE_OAUTH || w->action==FINISH_OAUTH) {
      g_free(a->notice);a->notice=g_strdup(error->message);start(a,LOAD);return;
    }
    if (w->removed && a->changed) ((void (*)(gpointer))a->changed)(a->changed_data);
    gtk_label_set_text(GTK_LABEL(a->status), error->message); return;
  }
  gtk_label_set_text(GTK_LABEL(a->status), "");
  if (w->action == LOAD) {
    g_set_object(&a->registry,w->registry);
    gtk_container_foreach(GTK_CONTAINER(a->list), clear, NULL);
    for (guint i = 0; i < result_data->len; i++) {
      ESource *source = result_data->pdata[i];
      GtkWidget *row = gtk_list_box_row_new(), *label = gtk_label_new(NULL);
      gtk_label_set_xalign(GTK_LABEL(label), 0); gtk_widget_set_margin_start(label, 8); gtk_widget_set_margin_top(label, 6); gtk_widget_set_margin_bottom(label, 6);
      gtk_container_add(GTK_CONTAINER(row), label);
      gtk_label_set_max_width_chars(GTK_LABEL(label), 32); gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
      update_row(source, NULL, GTK_LIST_BOX_ROW(row)); g_signal_connect_object(source, "notify::connection-status", G_CALLBACK(update_row), row, 0);
      g_object_set_data_full(G_OBJECT(row), "source", g_object_ref(source), g_object_unref);
      gtk_container_add(GTK_CONTAINER(a->list), row);
    }
    gtk_widget_show_all(a->list);
    if (a->notice) {gtk_label_set_text(GTK_LABEL(a->status),a->notice);g_clear_pointer(&a->notice,g_free);}
  } else if (w->action == DISCOVER) {
    GString *text = g_string_new(NULL);
    for (guint i = 0; i < result_data->len; i++) {
      EWebDAVDiscoveredSource *source = result_data->pdata[i];
      g_string_append_printf(text, "%s\n%s\n\n", source->display_name ?: _("Calendar"), source->href);
    }
    gtk_label_set_text(GTK_LABEL(a->results), text->str); g_string_free(text, TRUE);
  } else {
    gtk_entry_set_text(GTK_ENTRY(a->password), "");
    if (a->changed) ((void (*)(gpointer))a->changed)(a->changed_data);
    start(a, LOAD);
  }
}
static void start(Accounts *a, Action action) {
  if (a->destroyed) return;
  Work *w = g_new0(Work, 1); w->refs=1; w->action = action;
  w->name = g_strdup(gtk_entry_get_text(GTK_ENTRY(a->name)));
  w->url = g_strdup(gtk_entry_get_text(GTK_ENTRY(a->url)));
  w->user = g_strdup(gtk_entry_get_text(GTK_ENTRY(a->user)));
  w->password = g_strdup(gtk_entry_get_text(GTK_ENTRY(a->password)));
  w->method=g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(a->method)));
  if (action==ADD_ACCOUNT && g_strcmp0(w->method,"password")) {w->action=PREPARE_OAUTH;secret_password_free(w->password);w->password=NULL;}
  cwc_proxy_editor_read(a->proxy,&w->proxy);
  if (action == TOGGLE || action == REMOVE_LOCAL) {
    GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(a->list));
    ESource *source = row ? g_object_get_data(G_OBJECT(row), "source") : NULL;
    if (!source) { free_work(w); return; }
    w->source = g_object_ref(source);
    if (action == REMOVE_LOCAL) {
      if (!e_source_get_removable(source)) { gtk_label_set_text(GTK_LABEL(a->status), _("This source is managed by its account provider")); free_work(w); return; }
      GtkWidget *confirm = gtk_message_dialog_new(GTK_WINDOW(a->dialog), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
        GTK_BUTTONS_OK_CANCEL, "%s", _("Remove this account or calendar from this computer? Server data will be retained."));
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(confirm),"%s",_("Pending changes are retained locally. Review them from Pending changes in the calendar menu."));
      gint answer = gtk_dialog_run(GTK_DIALOG(confirm)); gtk_widget_destroy(confirm);
      if (answer != GTK_RESPONSE_OK) { free_work(w); return; }
    }
  }
  if ((action == ADD_ACCOUNT || action == ADD_LOCAL) && !*w->name) {
    gtk_label_set_text(GTK_LABEL(a->status), _("Enter a name")); free_work(w); return;
  }
  gtk_widget_set_sensitive(a->dialog, FALSE); gtk_label_set_text(GTK_LABEL(a->status), _("Working…"));
  run_work(a,w);free_work(w);
}
static void clicked(GtkButton *button, Accounts *a) { start(a, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "action"))); }
static GtkWidget *button(Accounts *a, const gchar *label, Action action) {
  GtkWidget *widget = gtk_button_new_with_label(label); g_object_set_data(G_OBJECT(widget), "action", GINT_TO_POINTER(action));
  if (action == DISCOVER) gtk_widget_set_name(widget,"accounts-discover");
  if (action == ADD_ACCOUNT) gtk_widget_set_name(widget,"accounts-add");
  if (action == REMOVE_LOCAL) gtk_widget_set_name(widget, "accounts-remove");
  if (action == TOGGLE) gtk_widget_set_name(widget,"accounts-toggle");
  if (action == LOAD) gtk_widget_set_name(widget,"accounts-refresh");
  g_signal_connect(widget, "clicked", G_CALLBACK(clicked), a); return widget;
}
static GtkWidget *field(GtkGrid *grid, guint row, const gchar *label) {
  GtkWidget *entry = gtk_entry_new(), *name = gtk_label_new(label); gtk_label_set_xalign(GTK_LABEL(name), 0);
  gtk_widget_set_hexpand(entry, TRUE); gtk_grid_attach(grid, name, 0, row, 1, 1); gtk_grid_attach(grid, entry, 1, row, 1, 1); return entry;
}
static void destroy(GtkWidget *widget G_GNUC_UNUSED, Accounts *a) { a->destroyed = TRUE; g_cancellable_cancel(a->cancel); }
static void settings_saved(gpointer data) {
  Accounts *a = data;
  if (a->destroyed) return;
  if (a->changed) ((void (*)(gpointer))a->changed)(a->changed_data);
  start(a, LOAD);
}
static void properties(GtkButton *button G_GNUC_UNUSED, Accounts *a) {
  GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(a->list));
  ESource *source = row ? g_object_get_data(G_OBJECT(row), "source") : NULL;
  if (source) cwc_source_properties_open(GTK_WINDOW(a->dialog), source, g_object_get_data(G_OBJECT(source), "settings"), G_CALLBACK(settings_saved), a);
}
static void child_closed(GtkWidget *child G_GNUC_UNUSED, GtkWidget *dialog) {
  Accounts *a = g_object_get_data(G_OBJECT(dialog), "accounts");
  if (!a || a->destroyed || gtk_widget_in_destruction(dialog)) return;
  gtk_widget_set_sensitive(dialog, TRUE);
}
static void availability_clicked(GtkButton *button G_GNUC_UNUSED,Accounts *a) {
  if(a->destroyed || !gtk_widget_get_sensitive(a->dialog)) return;
  GtkListBoxRow *row=gtk_list_box_get_selected_row(GTK_LIST_BOX(a->list));ESource *source=row ? g_object_get_data(G_OBJECT(row),"source"):NULL;
  CwcSourceSettings *settings=source ? g_object_get_data(G_OBJECT(source),"settings"):NULL;
  if(!source || !settings || !settings->remote || !settings->url || !*settings->url) {gtk_label_set_text(GTK_LABEL(a->status),_("Select a CalDAV calendar, task list or journal list"));return;}
  GtkWidget *child=cwc_availability_open(GTK_WINDOW(a->dialog),e_source_get_uid(source),settings->url);gtk_widget_set_sensitive(a->dialog,FALSE);g_signal_connect_object(child,"destroy",G_CALLBACK(child_closed),a->dialog,0);
}
static void server_calendars(GtkButton *button G_GNUC_UNUSED, Accounts *a) {
  GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(a->list));
  ESource *source = row ? g_object_get_data(G_OBJECT(row), "source") : NULL;
  if (source && e_source_has_extension(source, E_SOURCE_EXTENSION_WEBDAV_BACKEND))
    cwc_collections_open(GTK_WINDOW(a->dialog), source, G_CALLBACK(settings_saved), a);
  else gtk_label_set_text(GTK_LABEL(a->status), _("Select a CalDAV account or calendar"));
}
static void provider_closed(GtkWidget *child G_GNUC_UNUSED,GtkWidget *parent) {
  Accounts *a=g_object_get_data(G_OBJECT(parent),"accounts");if(a && !a->destroyed) gtk_widget_set_sensitive(parent,TRUE);
}
static void provider_website(GtkButton *button,gpointer data) {
  g_autoptr(GtkWidget) status=g_object_ref(data);g_autoptr(GError) error=NULL;
  gboolean ok=gtk_show_uri_on_window(GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(button))),g_object_get_data(G_OBJECT(button),"uri"),GDK_CURRENT_TIME,&error);
  if(!gtk_widget_in_destruction(status)) gtk_label_set_text(GTK_LABEL(status),ok ? "":error ? error->message:_("Could not open the provider's website"));
}
static void provider_link(GtkBox *box,GtkWidget *status,const gchar *label,const gchar *name,const gchar *uri) {
  GtkWidget *button=gtk_button_new_with_label(label);gtk_widget_set_name(button,name);g_object_set_data(G_OBJECT(button),"uri",(gpointer)uri);g_signal_connect(button,"clicked",G_CALLBACK(provider_website),status);gtk_box_pack_start(box,button,FALSE,FALSE,0);
}
static void provider_authorization(GtkButton *button G_GNUC_UNUSED,Accounts *a) {
  GtkListBoxRow *row=gtk_list_box_get_selected_row(GTK_LIST_BOX(a->list));ESource *source=row ? g_object_get_data(G_OBJECT(row),"source"):NULL;
  CwcSourceSettings *settings=source ? g_object_get_data(G_OBJECT(source),"settings"):NULL;
  if(!settings || !settings->remote || settings->password_auth) {gtk_label_set_text(GTK_LABEL(a->status),_("Select an OAuth account or calendar"));return;}
  GtkWidget *dialog=gtk_dialog_new_with_buttons(_("Provider authorization"),GTK_WINDOW(a->dialog),GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,NULL);gtk_widget_set_name(dialog,"provider-authorization");
  gtk_window_set_default_size(GTK_WINDOW(dialog),480,-1);GtkWidget *content=gtk_dialog_get_content_area(GTK_DIALOG(dialog));gtk_container_set_border_width(GTK_CONTAINER(content),12);gtk_box_set_spacing(GTK_BOX(content),12);
  g_autofree gchar *identity=g_strdup_printf(_("Provider: %s\nAccount: %s"),settings->auth_name ?: settings->auth_method,settings->user ?: "");
  GtkWidget *label=gtk_label_new(identity);gtk_widget_set_name(label,"provider-authorization-identity");gtk_label_set_xalign(GTK_LABEL(label),0);gtk_label_set_selectable(GTK_LABEL(label),TRUE);gtk_label_set_line_wrap(GTK_LABEL(label),TRUE);gtk_label_set_line_wrap_mode(GTK_LABEL(label),PANGO_WRAP_WORD_CHAR);gtk_label_set_max_width_chars(GTK_LABEL(label),60);gtk_box_pack_start(GTK_BOX(content),label,FALSE,FALSE,0);
  label=gtk_label_new(_("Review or revoke access on the provider's website. Choose the application you authorized for this account; other applications may share that authorization."));gtk_label_set_line_wrap(GTK_LABEL(label),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(label),60);gtk_label_set_xalign(GTK_LABEL(label),0);gtk_box_pack_start(GTK_BOX(content),label,FALSE,FALSE,0);
  GtkWidget *status=gtk_label_new(NULL);gtk_widget_set_name(status,"provider-authorization-status");gtk_label_set_line_wrap(GTK_LABEL(status),TRUE);gtk_label_set_xalign(GTK_LABEL(status),0);
  if(!g_strcmp0(settings->auth_method,"Google")) provider_link(GTK_BOX(content),status,_("Open Google linked apps"),"provider-authorization-website","https://myaccount.google.com/linkedapps");
  else if(!g_strcmp0(settings->auth_method,"Outlook")) {
    provider_link(GTK_BOX(content),status,_("Open Microsoft personal account permissions"),"provider-authorization-personal","https://account.live.com/consent/Manage");
    provider_link(GTK_BOX(content),status,_("Open work or school application permissions"),"provider-authorization-organization","https://myapplications.microsoft.com/");
  } else if(!g_strcmp0(settings->auth_method,"Yahoo")) provider_link(GTK_BOX(content),status,_("Open Yahoo account security"),"provider-authorization-website","https://login.yahoo.com/account/security");
  else gtk_label_set_text(GTK_LABEL(status),_("Open your provider's account settings to review application access."));
  gtk_box_pack_start(GTK_BOX(content),status,FALSE,FALSE,0);gtk_widget_set_sensitive(a->dialog,FALSE);
  g_signal_connect_swapped(dialog,"response",G_CALLBACK(gtk_widget_destroy),dialog);g_signal_connect_object(dialog,"destroy",G_CALLBACK(provider_closed),a->dialog,0);gtk_widget_show_all(dialog);
}
static void signed_in(GObject *dialog, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  Accounts *a = g_object_get_data(dialog, "accounts"); g_autoptr(GError) error = NULL;
  gboolean ok = cwc_authenticate_finish(result, &error); if (a->destroyed) return;
  gtk_widget_set_sensitive(a->dialog, TRUE);
  if (ok) settings_saved(a); else gtk_label_set_text(GTK_LABEL(a->status), error->message);
}
static void sign_in(GtkButton *button G_GNUC_UNUSED, Accounts *a) {
  GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(a->list));
  ESource *source = row ? g_object_get_data(G_OBJECT(row), "source") : NULL;
  if (!source || !e_source_has_extension(source, E_SOURCE_EXTENSION_WEBDAV_BACKEND)) {
    gtk_label_set_text(GTK_LABEL(a->status), _("Select a CalDAV account or calendar")); return;
  }
  gtk_widget_set_sensitive(a->dialog, FALSE); gtk_label_set_text(GTK_LABEL(a->status), _("Signing in…"));
  if (cwc_source_authorization_pending_get(source)) {
    Work *w=g_new0(Work,1);w->refs=1;w->source=g_object_ref(source);
    w->registry=g_object_ref(a->registry);
    w->identity=cwc_oauth_setup_identity(w->registry,source);authorize(a,w);free_work(w);return;
  }
  cwc_authenticate_async(GTK_WINDOW(a->dialog), e_source_get_uid(source), a->cancel, signed_in, NULL);
}
static void method_changed(GtkComboBox *combo,Accounts *a) {
  gboolean password=!g_strcmp0(gtk_combo_box_get_active_id(combo),"password");
  gtk_widget_set_sensitive(a->password,password);gtk_widget_set_sensitive(a->discover,password);
  if (!password) gtk_entry_set_text(GTK_ENTRY(a->password),"");
  gtk_widget_set_visible(a->oauth_hint,!password);
  gtk_button_set_label(GTK_BUTTON(a->add),password ? _("Add CalDAV account") : _("Authorize and add account"));
}
GtkWidget *cwc_accounts_open(GtkWindow *parent, GCallback changed, gpointer data) {
  Accounts *a = g_new0(Accounts, 1); a->cancel = g_cancellable_new(); a->changed = changed; a->changed_data = data;
  a->dialog = gtk_dialog_new_with_buttons(_("Accounts and calendars"), parent, GTK_DIALOG_DESTROY_WITH_PARENT, _("Close"), GTK_RESPONSE_CLOSE, NULL);
  gtk_window_set_default_size(GTK_WINDOW(a->dialog), 780, 580);
  g_object_set_data_full(G_OBJECT(a->dialog), "accounts", a, free_accounts);
  GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(a->dialog)); gtk_container_set_border_width(GTK_CONTAINER(content), 12);
  GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL), *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6), *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL); a->list = gtk_list_box_new(); gtk_widget_set_name(a->list, "accounts-list"); gtk_container_add(GTK_CONTAINER(scroll), a->list);
  gtk_widget_set_size_request(scroll, 230, 180); gtk_box_pack_start(GTK_BOX(left), scroll, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(left), button(a, _("Show / hide or enable / disable"), TOGGLE), FALSE, FALSE, 0);
  GtkWidget *edit = gtk_button_new_with_label(_("Settings")); gtk_widget_set_name(edit, "accounts-settings");
  g_signal_connect(edit, "clicked", G_CALLBACK(properties), a); gtk_box_pack_start(GTK_BOX(left), edit, FALSE, FALSE, 0);
  GtkWidget *server = gtk_button_new_with_label(_("Manage server calendars")); gtk_widget_set_name(server, "accounts-server-calendars");
  g_signal_connect(server, "clicked", G_CALLBACK(server_calendars), a); gtk_box_pack_start(GTK_BOX(left), server, FALSE, FALSE, 0);
  GtkWidget *availability=gtk_button_new_with_label(_("Availability settings…"));gtk_widget_set_name(availability,"accounts-availability");g_signal_connect(availability,"clicked",G_CALLBACK(availability_clicked),a);gtk_box_pack_start(GTK_BOX(left),availability,FALSE,FALSE,0);
  GtkWidget *login = gtk_button_new_with_label(_("Sign in / Reconnect")); gtk_widget_set_name(login, "accounts-sign-in");
  g_signal_connect(login, "clicked", G_CALLBACK(sign_in), a); gtk_box_pack_start(GTK_BOX(left), login, FALSE, FALSE, 0);
  GtkWidget *authorization=gtk_button_new_with_label(_("Manage provider authorization…"));gtk_widget_set_name(authorization,"accounts-provider-authorization");g_signal_connect(authorization,"clicked",G_CALLBACK(provider_authorization),a);gtk_box_pack_start(GTK_BOX(left),authorization,FALSE,FALSE,0);
  gtk_box_pack_start(GTK_BOX(left), button(a, _("Remove locally"), REMOVE_LOCAL), FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(left), button(a, _("Refresh accounts"), LOAD), FALSE, FALSE, 0);
  GtkWidget *grid = gtk_grid_new(); gtk_grid_set_row_spacing(GTK_GRID(grid), 8); gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
  a->name = field(GTK_GRID(grid), 0, _("Name")); a->url = field(GTK_GRID(grid), 1, _("CalDAV address")); a->user = field(GTK_GRID(grid), 2, _("Username")); a->password = field(GTK_GRID(grid), 3, _("Password")); gtk_entry_set_visibility(GTK_ENTRY(a->password), FALSE);
  gtk_widget_set_name(a->name,"accounts-name");gtk_widget_set_name(a->url,"accounts-url");
  gtk_widget_set_name(a->user,"accounts-user");gtk_widget_set_name(a->password,"accounts-password");
  a->method=gtk_combo_box_text_new();gtk_widget_set_name(a->method,"accounts-authentication");
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(a->method),"password",_("Password"));
  g_autoptr(EOAuth2Services) services=e_oauth2_services_new();GSList *providers=e_oauth2_services_list(services);
  for (GSList *it=providers;it;it=it->next) gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(a->method),e_oauth2_service_get_name(it->data),e_oauth2_service_get_display_name(it->data));
  g_slist_free_full(providers,g_object_unref);
  GtkWidget *auth_label=gtk_label_new(_("Authentication"));gtk_label_set_xalign(GTK_LABEL(auth_label),0);
  gtk_grid_attach(GTK_GRID(grid),auth_label,0,4,1,1);gtk_grid_attach(GTK_GRID(grid),a->method,1,4,1,1);
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(a->method),"password");
  gtk_entry_set_placeholder_text(GTK_ENTRY(a->url), "https://calendar.example.org/");
  gtk_box_pack_start(GTK_BOX(right), grid, FALSE, FALSE, 0);
  CwcProxySettings proxy={.mode=CWC_PROXY_SYSTEM,.http_port=8080,.https_port=8080,.socks_port=1080};
  a->proxy=cwc_proxy_editor_new(&proxy); gtk_box_pack_start(GTK_BOX(right),a->proxy,FALSE,FALSE,0);
  a->discover=button(a, _("Discover calendars"), DISCOVER);gtk_box_pack_start(GTK_BOX(right),a->discover,FALSE,FALSE,0);
  a->add=button(a, _("Add CalDAV account"), ADD_ACCOUNT);gtk_box_pack_start(GTK_BOX(right),a->add,FALSE,FALSE,0);
  a->oauth_hint=gtk_label_new(_("Enter your username and HTTPS CalDAV address, then authorize to discover your calendars. Interrupted setup can be resumed with Sign in / Reconnect."));
  gtk_label_set_line_wrap(GTK_LABEL(a->oauth_hint),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(a->oauth_hint),48);
  gtk_label_set_xalign(GTK_LABEL(a->oauth_hint),0);gtk_widget_set_no_show_all(a->oauth_hint,TRUE);
  gtk_box_pack_start(GTK_BOX(right),a->oauth_hint,FALSE,FALSE,0);
  g_signal_connect(a->method,"changed",G_CALLBACK(method_changed),a);
  gtk_box_pack_start(GTK_BOX(right), button(a, _("Add local calendar"), ADD_LOCAL), FALSE, FALSE, 0);
  a->results = gtk_label_new(NULL);gtk_widget_set_name(a->results,"accounts-results"); gtk_label_set_xalign(GTK_LABEL(a->results), 0); gtk_label_set_line_wrap(GTK_LABEL(a->results), TRUE); gtk_label_set_max_width_chars(GTK_LABEL(a->results), 48);
  GtkWidget *results_scroll = gtk_scrolled_window_new(NULL, NULL); gtk_container_add(GTK_CONTAINER(results_scroll), a->results); gtk_box_pack_start(GTK_BOX(right), results_scroll, TRUE, TRUE, 0);
  gtk_paned_pack1(GTK_PANED(paned), left, FALSE, FALSE); gtk_paned_pack2(GTK_PANED(paned), right, TRUE, FALSE);
  gtk_box_pack_start(GTK_BOX(content), paned, TRUE, TRUE, 0);
  a->status = gtk_label_new(NULL); gtk_widget_set_name(a->status, "accounts-status"); gtk_label_set_line_wrap(GTK_LABEL(a->status), TRUE); gtk_box_pack_start(GTK_BOX(content), a->status, FALSE, FALSE, 8);
  g_signal_connect_swapped(a->dialog, "response", G_CALLBACK(gtk_widget_destroy), a->dialog); g_signal_connect(a->dialog, "destroy", G_CALLBACK(destroy), a);
  gtk_widget_show_all(a->dialog); start(a, LOAD); return a->dialog;
}
