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
#include "backends/dav-sync-source.h"
#include "app/source-properties.h"
#include "app/proxy-editor.h"
#include "app/collections.h"
#include "app/authenticate.h"
#include <libsecret/secret.h>
#include <glib/gi18n-lib.h>
typedef enum { ACCOUNTS_IDLE, ACCOUNTS_LOADING, ACCOUNTS_CONFIRM, ACCOUNTS_WRITING, ACCOUNTS_AUTHORIZING, ACCOUNTS_TRUST, ACCOUNTS_CHILD, ACCOUNTS_CLOSED } AccountsState;
typedef struct {
  GtkWidget *dialog, *list, *name, *url, *user, *password, *status, *proxy, *method, *add, *controls;
  GtkWidget *pages, *details, *detail_name, *detail_status, *detail_error, *error_details, *toggle, *login, *edit, *server, *authorization, *remove;
  GtkWidget *form, *form_title, *form_hint, *add_button, *refresh_button, *child, *color, *color_row;
  guint provider;
  gchar *notice, *wanted_uid;
  AccountsState state;
  guint generation;
  ESourceRegistry *registry;
  GCancellable *cancel;
  gboolean destroyed;
  GCallback changed;
  gpointer changed_data;
} Accounts;
typedef enum { LOAD, ADD_ACCOUNT, ADD_SUBSCRIPTION, TOGGLE, SET_COLOR, REMOVE_LOCAL, PREPARE_OAUTH, FINISH_OAUTH } Action;
typedef struct { gint refs; guint generation; Action action; ESourceRegistry *registry; ESource *source; gchar *certificate; GTlsCertificateFlags certificate_errors; gboolean trust_attempted; gchar *name, *url, *user, *password, *method, *identity, *color, *previous_color; gboolean removed; CwcProxySettings proxy; } Work;
static void start(Accounts *, Action);
static void authorize(Accounts *, Work *);
static void selected(GtkListBox *, GtkListBoxRow *, Accounts *);
static void show_sources(Accounts *, GPtrArray *);
static void provider_closed(GtkWidget *,GtkWidget *);
static void state(Accounts *a,AccountsState next,const gchar *message) {
  if (a->destroyed) return;
  a->state=next;gtk_widget_set_sensitive(a->controls,next==ACCOUNTS_IDLE);
  if (message) gtk_label_set_text(GTK_LABEL(a->status),message);
}
static const gchar *connection_status(ESource *source) {
  if (cwc_source_authorization_pending_get(source)) return _("Authorization pending");
  if (!e_source_get_enabled(source)) return _("Disabled");
  if(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(source),"effective-enabled"))==1) return _("Account disabled");
  if (g_object_get_data(G_OBJECT(source),"sync-error")) return _("Needs attention");
  switch (e_source_get_connection_status(source)) {
    case E_SOURCE_CONNECTION_STATUS_AWAITING_CREDENTIALS: return _("Sign-in required");
    case E_SOURCE_CONNECTION_STATUS_SSL_FAILED: return _("Certificate verification required");
    case E_SOURCE_CONNECTION_STATUS_CONNECTING: return _("Connecting…");
    case E_SOURCE_CONNECTION_STATUS_CONNECTED: return _("Connected");
    default: return e_source_has_extension(source,E_SOURCE_EXTENSION_COLLECTION) ? _("Enabled") : _("Disconnected");
  }
}
static void update_row(ESource *source, GParamSpec *param G_GNUC_UNUSED, GtkListBoxRow *row) {
  gboolean collection = e_source_has_extension(source, E_SOURCE_EXTENSION_COLLECTION);
  const gchar *extension=cwc_source_selectable_extension(source);
  gboolean active=e_source_get_enabled(source) && GPOINTER_TO_INT(g_object_get_data(G_OBJECT(source),"effective-enabled"))!=1 && (collection || (extension && e_source_selectable_get_selected(e_source_get_extension(source,extension))));
  const gchar *kind=collection ? _("Account") : _("Calendar");
  const gchar *status = e_source_has_extension(source, E_SOURCE_EXTENSION_WEBDAV_BACKEND) ? connection_status(source) : "";
  const gchar *prefix=collection ? (active ? "●  ":"○  ") : active ? "":"○  ";
  g_autofree gchar *text = g_strdup_printf("%s%s\n%s%s%s",prefix,e_source_get_display_name(source),kind,*status ? " · ":"",status);
  gtk_label_set_text(GTK_LABEL(g_object_get_data(G_OBJECT(row),"label")),text);
}
static gboolean draw_color(GtkWidget *widget,cairo_t *cr,ESource *source) {
  ESourceSelectable *selectable=e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR);
  GdkRGBA color;if(!gdk_rgba_parse(&color,e_source_selectable_get_color(selectable) ?: "")) gdk_rgba_parse(&color,"#3584e4");
  double x=gtk_widget_get_allocated_width(widget)/2.0,y=gtk_widget_get_allocated_height(widget)/2.0;
  gdk_cairo_set_source_rgba(cr,&color);cairo_arc(cr,x,y,6.5,0,2*G_PI);cairo_fill_preserve(cr);
  GdkRGBA edge;gtk_style_context_get_color(gtk_widget_get_style_context(widget),GTK_STATE_FLAG_NORMAL,&edge);edge.alpha=.35;gdk_cairo_set_source_rgba(cr,&edge);cairo_set_line_width(cr,1);cairo_stroke(cr);
  return FALSE;
}
static void free_accounts(gpointer data) {
  Accounts *a = data; g_clear_object(&a->cancel); g_clear_object(&a->registry); g_free(a->notice);g_free(a->wanted_uid); g_free(a);
}
static void free_work(gpointer data) {
  Work *w = data; if(!g_atomic_int_dec_and_test(&w->refs)) return;
  g_clear_object(&w->registry); g_clear_object(&w->source); g_free(w->certificate);
  g_free(w->method); g_free(w->identity); g_free(w->name); g_free(w->url); g_free(w->user);g_free(w->color);g_free(w->previous_color);secret_password_free(w->password); cwc_proxy_settings_clear(&w->proxy); g_free(w);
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
  if(w->action==ADD_ACCOUNT) {
    if(!w->registry) w->registry=cwc_registry_open(cancel,&error);
    if(w->registry && !w->source) w->source=cwc_account_prepare(w->registry,*w->name ? w->name : _("Calendar discovery"),w->url,w->user,&w->proxy,&error);
    g_clear_pointer(&w->certificate,g_free);w->certificate_errors=0;
    GPtrArray *found=w->source ? cwc_account_discover_source(w->registry,w->source,w->password,&w->certificate,&w->certificate_errors,cancel,&error):NULL;
    if(found) {
      if(!found->len) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("No calendars were discovered at this address"));
      else {g_autoptr(ESource) source=cwc_account_commit(w->registry,w->source,w->password,cancel,&error);if(source) g_set_object(&w->source,source);}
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
        g_object_set_data(G_OBJECT(source),"effective-enabled",GINT_TO_POINTER(e_source_registry_check_enabled(registry,source) ? 2:1));
        g_object_set_data_full(G_OBJECT(source), "settings", cwc_source_settings_read(registry, source), (GDestroyNotify)cwc_source_settings_free);
        g_autoptr(CwcDavSyncContext) context=cwc_dav_sync_context_new(registry,source,NULL);
        GError *failure=context ? cwc_dav_sync_state_dup_error(context->source,context->binding,context->collection):NULL;
        g_object_set_data_full(G_OBJECT(source),"sync-error",failure,(GDestroyNotify)g_error_free);
        gint64 *updated=g_new0(gint64,1);*updated=context ? cwc_dav_sync_state_last_success(context->source,context->binding,context->collection):0;
        g_object_set_data_full(G_OBJECT(source),"last-synced",updated,g_free);
        g_ptr_array_add(sources, g_object_ref(source));
      }
    }
    g_list_free_full(list, g_object_unref); g_task_return_pointer(task, sources, (GDestroyNotify)g_ptr_array_unref); return;
  }
  if (w->action == ADD_SUBSCRIPTION) {
    w->source = cwc_calendar_create_subscription(registry, w->name, w->url, &w->proxy, cancel, &error);
  } else if(w->action==SET_COLOR) {
    g_autoptr(GMutexLocker) lock=g_mutex_locker_new(cwc_proxy_source_mutex());
    g_autoptr(ESource) current=e_source_registry_ref_source(registry,e_source_get_uid(w->source));
    if(!current || !e_source_has_extension(current,E_SOURCE_EXTENSION_CALENDAR)) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("The calendar is no longer available"));
    else if(!e_source_get_writable(current)) g_set_error_literal(&error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("These settings are managed by the account provider"));
    else {
      ESourceSelectable *selectable=e_source_get_extension(current,E_SOURCE_EXTENSION_CALENDAR);g_autofree gchar *previous=e_source_selectable_dup_color(selectable);
      e_source_selectable_set_color(selectable,w->color);if(!e_source_write_sync(current,cancel,&error)) e_source_selectable_set_color(selectable,previous);
    }
  } else if (w->action == TOGGLE) {
    if (cwc_source_authorization_pending_get(w->source)) {
      g_task_return_new_error(task,G_IO_ERROR,G_IO_ERROR_PENDING,"%s",_("Sign in to finish setting up this account")); return;
    }
    const gchar *extension=cwc_source_selectable_extension(w->source);
    gboolean previous;
    if (extension) {
      ESourceSelectable *sel = e_source_get_extension(w->source, extension);
      previous=e_source_selectable_get_selected(sel);e_source_selectable_set_selected(sel,!previous);
    } else {previous=e_source_get_enabled(w->source);e_source_set_enabled(w->source,!previous);}
    if(!e_source_write_sync(w->source,cancel,&error)) {
      if(extension) e_source_selectable_set_selected(e_source_get_extension(w->source,extension),previous);
      else e_source_set_enabled(w->source,previous);
    }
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
  if(!a->destroyed && a->generation==w->generation) {
    if(accepted) {state(a,ACCOUNTS_WRITING,_("Connecting…"));run_work(a,w);}
    else {gtk_widget_set_sensitive(a->dialog,TRUE);state(a,ACCOUNTS_IDLE,error->message);}
  }
  g_object_unref(attempt);
}
static void authorized(GObject *dialog,GAsyncResult *result,gpointer data) {
  GTask *attempt=data; Work *w=g_task_get_task_data(attempt); Accounts *a=g_object_get_data(dialog,"accounts");
  g_autoptr(GError) error=NULL; gboolean ok=cwc_authorize_finish(result,&error);
  if (!a->destroyed && a->generation==w->generation) {
    if (ok) {w->action=FINISH_OAUTH;state(a,ACCOUNTS_WRITING,_("Connecting…"));run_work(a,w);}
    else {g_free(a->notice);a->notice=g_strdup(error->message);state(a,ACCOUNTS_IDLE,NULL);start(a,LOAD);}
  }
  g_object_unref(attempt);
}
static void authorize(Accounts *a,Work *w) {
  GTask *attempt=g_task_new(a->dialog,a->cancel,NULL,NULL); g_atomic_int_inc(&w->refs);g_task_set_task_data(attempt,w,free_work);
  state(a,ACCOUNTS_AUTHORIZING,_("Signing in…"));
  cwc_authorize_async(GTK_WINDOW(a->dialog),e_source_get_uid(w->source),a->cancel,authorized,attempt);
}
static void done(GObject *dialog, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  Accounts *a = g_object_get_data(dialog, "accounts");
  Work *w = g_task_get_task_data(G_TASK(result));
  g_autoptr(GError) error = NULL;
  g_autoptr(GPtrArray) result_data = g_task_propagate_pointer(G_TASK(result), &error);
  if (a->destroyed || a->generation!=w->generation) return;
  if(error && w->certificate && !w->trust_attempted && !g_cancellable_is_cancelled(a->cancel)) {
    w->trust_attempted=TRUE;
    state(a,ACCOUNTS_TRUST,NULL);
    cwc_trust_source_async(GTK_WINDOW(a->dialog),w->source,w->certificate,w->certificate_errors,error->message,a->cancel,
      discovery_trusted,g_object_ref(result));
    return;
  }
  if (!error && w->action==PREPARE_OAUTH) {authorize(a,w);return;}
  gtk_widget_set_sensitive(a->dialog, TRUE);
  state(a,a->child ? ACCOUNTS_CHILD:ACCOUNTS_IDLE,NULL);
  if (error) {
    if(w->action==SET_COLOR) {GdkRGBA previous;if(gdk_rgba_parse(&previous,w->previous_color ?: "#3584e4")) gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(a->color),&previous);}
    if (w->action==PREPARE_OAUTH || w->action==FINISH_OAUTH) {
      g_free(a->notice);a->notice=g_strdup(error->message);start(a,LOAD);return;
    }
    if (w->removed) {
      if(a->changed) ((void (*)(gpointer))a->changed)(a->changed_data);
      g_free(a->notice);a->notice=g_strdup(error->message);start(a,LOAD);return;
    }
    gtk_label_set_text(GTK_LABEL(a->status), error->message); return;
  }
  gtk_label_set_text(GTK_LABEL(a->status), "");
  if (w->action == LOAD) {
    g_set_object(&a->registry,w->registry);
    show_sources(a,result_data);
    if (a->notice) {gtk_label_set_text(GTK_LABEL(a->status),a->notice);g_clear_pointer(&a->notice,g_free);}
  } else {
    gtk_entry_set_text(GTK_ENTRY(a->password), "");
    if (w->source && (w->action==ADD_ACCOUNT || w->action==ADD_SUBSCRIPTION || w->action==FINISH_OAUTH)) {g_free(a->wanted_uid);a->wanted_uid=e_source_dup_uid(w->source);}
    gtk_stack_set_visible_child_name(GTK_STACK(a->pages),"details");
    if (a->changed) ((void (*)(gpointer))a->changed)(a->changed_data);
    start(a, LOAD);
  }
}
static void start(Accounts *a, Action action) {
  if (a->destroyed || a->state!=ACCOUNTS_IDLE) return;
  g_autoptr(GtkWidget) owner=g_object_ref(a->dialog);
  Work *w = g_new0(Work, 1); w->refs=1; w->action = action;w->generation=++a->generation;
  w->name = g_strdup(gtk_entry_get_text(GTK_ENTRY(a->name)));
  w->url = g_strdup(gtk_entry_get_text(GTK_ENTRY(a->url)));
  w->user = g_strdup(gtk_entry_get_text(GTK_ENTRY(a->user)));
  w->password = g_strdup(gtk_entry_get_text(GTK_ENTRY(a->password)));
  w->method=g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(a->method)));
  if (action==ADD_ACCOUNT) {
    g_strstrip(w->user); g_strstrip(w->url); g_strstrip(w->name);
    if (a->provider==0) {
      if (!*w->user || !strchr(w->user,'@')) {gtk_label_set_text(GTK_LABEL(a->status),_("Enter your account email address"));free_work(w);return;}
      g_autofree gchar *escaped=g_uri_escape_string(w->user,NULL,FALSE);
      /* Google documents /user as the principal discovery endpoint. */
      g_free(w->url);w->url=g_strdup_printf("https://apidata.googleusercontent.com/caldav/v2/%s/user",escaped);
    } else if (a->provider==1) {g_free(w->url);w->url=g_strdup("https://caldav.icloud.com/");}
    if (!*w->name) {g_free(w->name);w->name=g_strdup(*w->user ? w->user:_("Calendar"));}
    if (a->provider==3) w->action=action=ADD_SUBSCRIPTION;
    else if (a->provider==1 && (!*w->user || !*w->password)) {gtk_label_set_text(GTK_LABEL(a->status),_("Enter your username and password"));free_work(w);return;}
  }
  if (action==ADD_ACCOUNT && g_strcmp0(w->method,"password")) {w->action=PREPARE_OAUTH;secret_password_free(w->password);w->password=NULL;}
  cwc_proxy_editor_read(a->proxy,&w->proxy);
  if (action == TOGGLE || action == SET_COLOR || action == REMOVE_LOCAL) {
    GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(a->list));
    ESource *source = row ? g_object_get_data(G_OBJECT(row), "source") : NULL;
    if (!source) { free_work(w); return; }
    w->source = g_object_ref(source);
    if(action==SET_COLOR) {
      if(!e_source_has_extension(source,E_SOURCE_EXTENSION_CALENDAR)) {free_work(w);return;}
      GdkRGBA color;gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(a->color),&color);
      w->color=g_strdup_printf("#%02x%02x%02x",(guint)(color.red*255+.5),(guint)(color.green*255+.5),(guint)(color.blue*255+.5));
      w->previous_color=e_source_selectable_dup_color(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR));
    }
    if (action == REMOVE_LOCAL) {
      if (!e_source_get_removable(source)) { gtk_label_set_text(GTK_LABEL(a->status), _("This source is managed by its account provider")); free_work(w); return; }
      state(a,ACCOUNTS_CONFIRM,NULL);
      GtkWidget *confirm = gtk_message_dialog_new(GTK_WINDOW(a->dialog), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_QUESTION,
        GTK_BUTTONS_OK_CANCEL, "%s", _("Remove this account or calendar from this computer? Server data will be retained."));
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(confirm),"%s",_("Pending changes are retained locally. Review them from Pending changes in the calendar menu."));
      gint answer = gtk_dialog_run(GTK_DIALOG(confirm)); gtk_widget_destroy(confirm);
      if (a->destroyed) {free_work(w);return;}
      state(a,ACCOUNTS_IDLE,NULL);
      if (answer != GTK_RESPONSE_OK) { free_work(w); return; }
    }
  }
  if ((action == ADD_ACCOUNT || action == ADD_SUBSCRIPTION) && !*w->name) {
    gtk_label_set_text(GTK_LABEL(a->status), _("Enter a name")); free_work(w); return;
  }
  const gchar *activity=action==LOAD ? _("Loading accounts…") : action==REMOVE_LOCAL ? _("Removing from this computer…") : (action==TOGGLE || action==SET_COLOR) ? _("Saving settings…") : action==ADD_SUBSCRIPTION ? _("Subscribing to calendar…"):_("Connecting account…");
  state(a,action==LOAD ? ACCOUNTS_LOADING:ACCOUNTS_WRITING,activity);
  run_work(a,w);free_work(w);
}
static void clicked(GtkButton *button, Accounts *a) { start(a, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "action"))); }
static GtkWidget *button(Accounts *a, const gchar *label, Action action) {
  GtkWidget *widget = gtk_button_new_with_label(label); g_object_set_data(G_OBJECT(widget), "action", GINT_TO_POINTER(action));
  if (action == ADD_ACCOUNT) gtk_widget_set_name(widget,"accounts-add");
  if (action == REMOVE_LOCAL) gtk_widget_set_name(widget, "accounts-remove");
  if (action == TOGGLE) gtk_widget_set_name(widget,"accounts-toggle");
  if (action == LOAD) gtk_widget_set_name(widget,"accounts-refresh");
  g_signal_connect(widget, "clicked", G_CALLBACK(clicked), a); return widget;
}
static void color_set(GtkColorButton *button G_GNUC_UNUSED,Accounts *a) {start(a,SET_COLOR);}
static GtkWidget *field(GtkGrid *grid, guint row, const gchar *label) {
  GtkWidget *entry = gtk_entry_new(), *name = gtk_label_new(label); gtk_label_set_xalign(GTK_LABEL(name), 0);
  gtk_label_set_mnemonic_widget(GTK_LABEL(name),entry);atk_object_set_name(gtk_widget_get_accessible(entry),label);
  gtk_widget_set_hexpand(entry, TRUE); gtk_grid_attach(grid, name, 0, row, 1, 1); gtk_grid_attach(grid, entry, 1, row, 1, 1); return entry;
}
static void destroy(GtkWidget *widget G_GNUC_UNUSED, Accounts *a) { a->destroyed = TRUE;a->state=ACCOUNTS_CLOSED;a->generation++;g_cancellable_cancel(a->cancel); }
static void settings_saved(gpointer data) {
  Accounts *a = data;
  if (a->destroyed) return;
  if(a->state==ACCOUNTS_CHILD) state(a,ACCOUNTS_IDLE,NULL);
  if (a->changed) ((void (*)(gpointer))a->changed)(a->changed_data);
  start(a, LOAD);
}
static void properties(GtkButton *button G_GNUC_UNUSED, Accounts *a) {
  if(a->destroyed || a->state!=ACCOUNTS_IDLE) return;
  GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(a->list));
  ESource *source = row ? g_object_get_data(G_OBJECT(row), "source") : NULL;
  if (source) {
    a->child=cwc_source_properties_open(GTK_WINDOW(a->dialog), source, g_object_get_data(G_OBJECT(source), "settings"), G_CALLBACK(settings_saved), a);
    state(a,ACCOUNTS_CHILD,NULL);
    g_signal_connect_object(a->child,"destroy",G_CALLBACK(provider_closed),a->dialog,0);
  }
}
static void server_calendars(GtkButton *button G_GNUC_UNUSED, Accounts *a) {
  if(a->destroyed || a->state!=ACCOUNTS_IDLE) return;
  GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(a->list));
  ESource *source = row ? g_object_get_data(G_OBJECT(row), "source") : NULL;
  if (source && e_source_has_extension(source, E_SOURCE_EXTENSION_WEBDAV_BACKEND)) {
    a->child=cwc_collections_open(GTK_WINDOW(a->dialog), source, G_CALLBACK(settings_saved), a);
    state(a,ACCOUNTS_CHILD,NULL);gtk_window_set_modal(GTK_WINDOW(a->child),TRUE);
    g_signal_connect_object(a->child,"destroy",G_CALLBACK(provider_closed),a->dialog,0);
  }
  else gtk_label_set_text(GTK_LABEL(a->status), _("Select a CalDAV account or calendar"));
}
static void provider_closed(GtkWidget *child G_GNUC_UNUSED,GtkWidget *parent) {
  Accounts *a=g_object_get_data(G_OBJECT(parent),"accounts");if(a && !a->destroyed) {
    a->child=NULL;gtk_widget_set_sensitive(parent,TRUE);if(a->state==ACCOUNTS_CHILD) state(a,ACCOUNTS_IDLE,NULL);
  }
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
  if(a->destroyed || a->state!=ACCOUNTS_IDLE) return;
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
  gtk_box_pack_start(GTK_BOX(content),status,FALSE,FALSE,0);a->child=dialog;state(a,ACCOUNTS_CHILD,NULL);gtk_widget_set_sensitive(a->dialog,FALSE);
  g_signal_connect_swapped(dialog,"response",G_CALLBACK(gtk_widget_destroy),dialog);g_signal_connect_object(dialog,"destroy",G_CALLBACK(provider_closed),a->dialog,0);gtk_widget_show_all(dialog);
}
static void signed_in(GObject *dialog, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  Accounts *a = g_object_get_data(dialog, "accounts"); g_autoptr(GError) error = NULL;
  gboolean ok = cwc_authenticate_finish(result, &error); if (a->destroyed) return;
  gtk_widget_set_sensitive(a->dialog, TRUE);
  state(a,ACCOUNTS_IDLE,NULL);
  if (ok) settings_saved(a); else gtk_label_set_text(GTK_LABEL(a->status), error->message);
}
static void sign_in(GtkButton *button G_GNUC_UNUSED, Accounts *a) {
  if(a->destroyed || a->state!=ACCOUNTS_IDLE) return;
  GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(a->list));
  ESource *source = row ? g_object_get_data(G_OBJECT(row), "source") : NULL;
  if (!source || !e_source_has_extension(source, E_SOURCE_EXTENSION_WEBDAV_BACKEND)) {
    gtk_label_set_text(GTK_LABEL(a->status), _("Select a CalDAV account or calendar")); return;
  }
  state(a,ACCOUNTS_AUTHORIZING,_("Signing in…"));
  if (cwc_source_authorization_pending_get(source)) {
    Work *w=g_new0(Work,1);w->refs=1;w->generation=++a->generation;w->source=g_object_ref(source);
    w->registry=g_object_ref(a->registry);
    w->identity=cwc_oauth_setup_identity(w->registry,source);authorize(a,w);free_work(w);return;
  }
  cwc_authenticate_async(GTK_WINDOW(a->dialog), e_source_get_uid(source), a->cancel, signed_in, NULL);
}
static void selected(GtkListBox *list G_GNUC_UNUSED, GtkListBoxRow *row, Accounts *a) {
  ESource *source=row ? g_object_get_data(G_OBJECT(row),"source"):NULL;
  gtk_widget_set_sensitive(a->details,source!=NULL);
  gtk_widget_set_visible(a->color_row,source && e_source_has_extension(source,E_SOURCE_EXTENSION_CALENDAR));
  gtk_label_set_text(GTK_LABEL(a->detail_name),source ? e_source_get_display_name(source):_("Select an account or calendar"));
  if (!source) {gtk_label_set_text(GTK_LABEL(a->detail_status),"");return;}
  CwcSourceSettings *s=g_object_get_data(G_OBJECT(source),"settings");
  gboolean calendar=cwc_source_selectable_extension(source)!=NULL;
  if(calendar) {
    GdkRGBA color;if(!gdk_rgba_parse(&color,e_source_selectable_get_color(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR)) ?: "")) gdk_rgba_parse(&color,"#3584e4");
    gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(a->color),&color);gtk_widget_set_sensitive(a->color,e_source_get_writable(source));
  }
  gboolean remote=e_source_has_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND);
  gboolean caldav=remote && (!calendar || !g_strcmp0(e_source_backend_get_backend_name(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR)),"caldav"));
  g_autofree gchar *text=g_strdup_printf("%s%s%s\n%s",calendar ? _("Calendar") : _("Account"),s && s->user && *s->user ? " · ":"",s && s->user ? s->user:"",remote ? connection_status(source):_("Stored on this computer"));
  gtk_label_set_text(GTK_LABEL(a->detail_status),text);
  gint64 *updated=g_object_get_data(G_OBJECT(source),"last-synced");
  if (updated && *updated) {
    g_autoptr(GDateTime) date=g_date_time_new_from_unix_local(*updated);g_autofree gchar *when=g_date_time_format(date,"%x %X");
    g_autofree gchar *synced=g_strdup_printf(_("Last synchronized: %s"),when);g_autofree gchar *full=g_strconcat(text,"\n",synced,NULL);gtk_label_set_text(GTK_LABEL(a->detail_status),full);
  }
  GError *failure=g_object_get_data(G_OBJECT(source),"sync-error");
  gtk_label_set_text(GTK_LABEL(a->detail_error),failure ? failure->message:"");gtk_widget_set_visible(a->error_details,failure!=NULL);
  gtk_button_set_label(GTK_BUTTON(a->toggle),calendar ? (s && s->selected ? _("Hide calendar"):_("Show calendar")) : (e_source_get_enabled(source) ? _("Disable account"):_("Enable account")));
  gtk_widget_set_sensitive(a->toggle,e_source_get_writable(source) && !cwc_source_authorization_pending_get(source));
  gtk_widget_set_visible(a->login,caldav);
  gtk_widget_set_sensitive(a->edit,e_source_get_writable(source));
  gtk_widget_set_visible(a->server,caldav);
  gtk_widget_set_visible(a->authorization,s && s->remote && !s->password_auth);
  gtk_widget_set_sensitive(a->remove,e_source_get_removable(source));
  gtk_stack_set_visible_child_name(GTK_STACK(a->pages),"details");
}
static void selection_status(ESource *source G_GNUC_UNUSED,GParamSpec *param G_GNUC_UNUSED,GtkWidget *row) {
  Accounts *a=g_object_get_data(G_OBJECT(gtk_widget_get_toplevel(row)),"accounts");
  if (!a) return;
  if (!a->destroyed && !g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(a->pages)),"details")) selected(GTK_LIST_BOX(a->list),gtk_list_box_get_selected_row(GTK_LIST_BOX(a->list)),a);
}
static void append_source(Accounts *a,ESource *source,guint depth) {
  GtkWidget *row=gtk_list_box_row_new(),*label=gtk_label_new(NULL),*box=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
  gtk_label_set_xalign(GTK_LABEL(label),0);gtk_label_set_max_width_chars(GTK_LABEL(label),28);gtk_label_set_ellipsize(GTK_LABEL(label),PANGO_ELLIPSIZE_END);
  gtk_widget_set_margin_start(box,8+depth*20);gtk_widget_set_margin_end(box,8);gtk_widget_set_margin_top(box,10);gtk_widget_set_margin_bottom(box,10);
  if(e_source_has_extension(source,E_SOURCE_EXTENSION_CALENDAR)) {
    GtkWidget *swatch=gtk_drawing_area_new();gtk_widget_set_size_request(swatch,16,16);gtk_widget_set_valign(swatch,GTK_ALIGN_CENTER);gtk_widget_set_name(swatch,"accounts-calendar-color");
    atk_object_set_name(gtk_widget_get_accessible(swatch),_("Calendar color"));gtk_widget_set_tooltip_text(swatch,e_source_selectable_get_color(e_source_get_extension(source,E_SOURCE_EXTENSION_CALENDAR)));
    g_signal_connect_object(swatch,"draw",G_CALLBACK(draw_color),source,0);gtk_box_pack_start(GTK_BOX(box),swatch,FALSE,FALSE,0);
  }
  gtk_box_pack_start(GTK_BOX(box),label,TRUE,TRUE,0);gtk_container_add(GTK_CONTAINER(row),box);g_object_set_data(G_OBJECT(row),"label",label);g_object_set_data_full(G_OBJECT(row),"source",g_object_ref(source),g_object_unref);
  update_row(source,NULL,GTK_LIST_BOX_ROW(row));g_signal_connect_object(source,"notify::connection-status",G_CALLBACK(update_row),row,0);
  g_signal_connect_object(source,"notify::connection-status",G_CALLBACK(selection_status),row,0);
  gtk_container_add(GTK_CONTAINER(a->list),row);
}
static ESource *source_account(Accounts *a,ESource *source) {
  g_autoptr(ESource) current=g_object_ref(source);
  g_autoptr(GHashTable) visited=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  while (current && g_hash_table_add(visited,g_strdup(e_source_get_uid(current)))) {
    if (e_source_has_extension(current,E_SOURCE_EXTENSION_COLLECTION)) return g_steal_pointer(&current);
    const gchar *parent=e_source_get_parent(current); ESource *next=parent ? e_source_registry_ref_source(a->registry,parent):NULL;
    g_clear_object(&current);current=next;
  }
  return NULL;
}
static void show_sources(Accounts *a,GPtrArray *sources) {
  GtkListBoxRow *previous=gtk_list_box_get_selected_row(GTK_LIST_BOX(a->list));
  ESource *old=previous ? g_object_get_data(G_OBJECT(previous),"source"):NULL;
  g_autofree gchar *uid=a->wanted_uid ? g_steal_pointer(&a->wanted_uid):old ? g_strdup(e_source_get_uid(old)):NULL;
  gtk_container_foreach(GTK_CONTAINER(a->list),clear,NULL);
  for (guint i=0;i<sources->len;i++) {
    ESource *account=sources->pdata[i];if (!e_source_has_extension(account,E_SOURCE_EXTENSION_COLLECTION)) continue;
    append_source(a,account,0);
    for (guint j=0;j<sources->len;j++) {
      ESource *source=sources->pdata[j];if (e_source_has_extension(source,E_SOURCE_EXTENSION_COLLECTION)) continue;
      g_autoptr(ESource) owner=source_account(a,source);if (owner && e_source_equal(owner,account)) append_source(a,source,1);
    }
  }
  for (guint i=0;i<sources->len;i++) {
    ESource *source=sources->pdata[i];g_autoptr(ESource) owner=source_account(a,source);
    if (!owner) append_source(a,source,0);
  }
  gtk_widget_show_all(a->list);
  GtkListBoxRow *chosen=gtk_list_box_get_row_at_index(GTK_LIST_BOX(a->list),0);
  GList *rows=gtk_container_get_children(GTK_CONTAINER(a->list));
  for (GList *it=rows;it;it=it->next) {ESource *source=g_object_get_data(G_OBJECT(it->data),"source");if (!g_strcmp0(uid,e_source_get_uid(source))) chosen=it->data;}
  g_list_free(rows);gtk_list_box_select_row(GTK_LIST_BOX(a->list),chosen);selected(GTK_LIST_BOX(a->list),chosen,a);
}
static void page_button(GtkButton *button,Accounts *a) {
  if(a->destroyed || a->state!=ACCOUNTS_IDLE) return;
  gtk_label_set_text(GTK_LABEL(a->status),"");
  gtk_stack_set_visible_child_name(GTK_STACK(a->pages),g_object_get_data(G_OBJECT(button),"page"));
}
static GtkWidget *page_link(Accounts *a,const gchar *label,const gchar *page) {
  GtkWidget *widget=gtk_button_new_with_label(label);g_object_set_data(G_OBJECT(widget),"page",(gpointer)page);g_signal_connect(widget,"clicked",G_CALLBACK(page_button),a);return widget;
}
static void form_row_visible(Accounts *a,gint row,gboolean visible) {
  for (gint column=0;column<2;column++) gtk_widget_set_visible(gtk_grid_get_child_at(GTK_GRID(a->form),column,row),visible);
}
static void choose_provider(GtkButton *button,Accounts *a) {
  if(a->destroyed || a->state!=ACCOUNTS_IDLE) return;
  a->provider=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button),"provider"));
  const gchar *names[]={"Google","iCloud","CalDAV",N_("iCal URL")};
  gtk_label_set_text(GTK_LABEL(a->form_title),_(names[a->provider]));
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(a->method),a->provider==0 ? "Google":"password");
  gtk_entry_set_text(GTK_ENTRY(a->name),"");gtk_entry_set_text(GTK_ENTRY(a->url),"");gtk_entry_set_text(GTK_ENTRY(a->user),"");gtk_entry_set_text(GTK_ENTRY(a->password),"");
  form_row_visible(a,1,a->provider>=2);form_row_visible(a,2,a->provider!=3);form_row_visible(a,3,a->provider==1 || a->provider==2);
  gtk_label_set_text(GTK_LABEL(gtk_grid_get_child_at(GTK_GRID(a->form),0,1)),a->provider==3 ? _("iCal URL"):_("CalDAV address"));
  gtk_label_set_text(GTK_LABEL(gtk_grid_get_child_at(GTK_GRID(a->form),0,2)),a->provider<=1 ? _("Email address"):_("Username"));
  gtk_label_set_text(GTK_LABEL(gtk_grid_get_child_at(GTK_GRID(a->form),0,3)),a->provider==1 ? _("App-specific password"):_("Password"));
  for(gint row=1;row<=3;row++) atk_object_set_name(gtk_widget_get_accessible(gtk_grid_get_child_at(GTK_GRID(a->form),1,row)),gtk_label_get_text(GTK_LABEL(gtk_grid_get_child_at(GTK_GRID(a->form),0,row))));
  const gchar *hints[]={N_("Sign in with Google in your browser to connect your calendars."),N_("Use your Apple Account email and an app-specific password."),N_("Enter your server address. Calendars are discovered automatically."),N_("Subscribe to a calendar URL. Subscribed events are read-only and refresh automatically.")};
  gtk_label_set_text(GTK_LABEL(a->form_hint),_(hints[a->provider]));
  gtk_button_set_label(GTK_BUTTON(a->add),a->provider==0 ? _("Sign in with Google"):a->provider==3 ? _("Subscribe"):_("Connect account"));
  gtk_label_set_text(GTK_LABEL(a->status),"");gtk_stack_set_visible_child_name(GTK_STACK(a->pages),"form");
  gtk_widget_grab_focus(a->provider<=1 ? a->user:a->url);
}
static void submit_form(GtkEntry *entry G_GNUC_UNUSED,Accounts *a) {
  if(!a->destroyed && !g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(a->pages)),"form")) start(a,ADD_ACCOUNT);
}
GtkWidget *cwc_accounts_open(GtkWindow *parent, GCallback changed, gpointer data) {
  GList *windows=gtk_window_list_toplevels();GtkWidget *existing=NULL;
  for(GList *it=windows;it;it=it->next) if(g_object_get_data(G_OBJECT(it->data),"accounts") && gtk_window_get_transient_for(it->data)==parent) {existing=it->data;break;}
  g_list_free(windows);if(existing) {gtk_window_present(GTK_WINDOW(existing));return existing;}
  Accounts *a=g_new0(Accounts,1);a->cancel=g_cancellable_new();a->changed=changed;a->changed_data=data;
  a->dialog=gtk_dialog_new_with_buttons(_("Accounts and calendars"),parent,GTK_DIALOG_DESTROY_WITH_PARENT,_("Close"),GTK_RESPONSE_CLOSE,NULL);
  gtk_window_set_default_size(GTK_WINDOW(a->dialog),820,540);
  g_object_set_data_full(G_OBJECT(a->dialog),"accounts",a,free_accounts);
  GtkWidget *content=gtk_dialog_get_content_area(GTK_DIALOG(a->dialog));gtk_container_set_border_width(GTK_CONTAINER(content),12);
  GtkWidget *paned=gtk_paned_new(GTK_ORIENTATION_HORIZONTAL),*left=gtk_box_new(GTK_ORIENTATION_VERTICAL,8);a->controls=paned;gtk_widget_set_name(paned,"accounts-controls");
  GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);a->list=gtk_list_box_new();gtk_widget_set_name(a->list,"accounts-list");
  gtk_container_add(GTK_CONTAINER(scroll),a->list);gtk_widget_set_size_request(scroll,270,240);gtk_box_pack_start(GTK_BOX(left),scroll,TRUE,TRUE,0);
  a->add_button=page_link(a,_("Add account"),"choose");gtk_widget_set_name(a->add_button,"accounts-add-open");
  gtk_style_context_add_class(gtk_widget_get_style_context(a->add_button),"suggested-action");
  gtk_box_pack_start(GTK_BOX(left),a->add_button,FALSE,FALSE,0);
  a->refresh_button=button(a,_("Refresh accounts"),LOAD);gtk_box_pack_start(GTK_BOX(left),a->refresh_button,FALSE,FALSE,0);
  a->pages=gtk_stack_new();gtk_stack_set_transition_type(GTK_STACK(a->pages),GTK_STACK_TRANSITION_TYPE_NONE);
  gtk_widget_set_margin_start(a->pages,20);gtk_widget_set_hexpand(a->pages,TRUE);
  a->details=gtk_box_new(GTK_ORIENTATION_VERTICAL,12);gtk_widget_set_valign(a->details,GTK_ALIGN_START);
  a->detail_name=gtk_label_new(_("Select an account or calendar"));gtk_label_set_xalign(GTK_LABEL(a->detail_name),0);gtk_label_set_line_wrap(GTK_LABEL(a->detail_name),TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(a->detail_name),"title");
  gtk_box_pack_start(GTK_BOX(a->details),a->detail_name,FALSE,FALSE,0);
  a->detail_status=gtk_label_new(NULL);gtk_label_set_xalign(GTK_LABEL(a->detail_status),0);gtk_label_set_line_wrap(GTK_LABEL(a->detail_status),TRUE);gtk_label_set_selectable(GTK_LABEL(a->detail_status),TRUE);
  gtk_box_pack_start(GTK_BOX(a->details),a->detail_status,FALSE,FALSE,0);
  a->color_row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,10);GtkWidget *color_label=gtk_label_new(_("Calendar color"));gtk_label_set_xalign(GTK_LABEL(color_label),0);
  a->color=gtk_color_button_new();gtk_widget_set_name(a->color,"accounts-color");gtk_color_button_set_title(GTK_COLOR_BUTTON(a->color),_("Calendar color"));gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(a->color),FALSE);
  atk_object_set_name(gtk_widget_get_accessible(a->color),_("Calendar color"));gtk_label_set_mnemonic_widget(GTK_LABEL(color_label),a->color);
  gtk_box_pack_start(GTK_BOX(a->color_row),color_label,TRUE,TRUE,0);gtk_box_pack_start(GTK_BOX(a->color_row),a->color,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(a->details),a->color_row,FALSE,FALSE,0);g_signal_connect(a->color,"color-set",G_CALLBACK(color_set),a);
  a->error_details=gtk_expander_new(_("Error details"));a->detail_error=gtk_label_new(NULL);gtk_label_set_line_wrap(GTK_LABEL(a->detail_error),TRUE);gtk_label_set_xalign(GTK_LABEL(a->detail_error),0);gtk_label_set_max_width_chars(GTK_LABEL(a->detail_error),42);gtk_label_set_line_wrap_mode(GTK_LABEL(a->detail_error),PANGO_WRAP_WORD_CHAR);
  GtkWidget *error_scroll=gtk_scrolled_window_new(NULL,NULL);gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(error_scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(error_scroll),120);gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(error_scroll),TRUE);gtk_container_add(GTK_CONTAINER(error_scroll),a->detail_error);gtk_container_add(GTK_CONTAINER(a->error_details),error_scroll);gtk_box_pack_start(GTK_BOX(a->details),a->error_details,FALSE,FALSE,0);
  a->toggle=button(a,_("Show calendar"),TOGGLE);gtk_box_pack_start(GTK_BOX(a->details),a->toggle,FALSE,FALSE,0);
  a->login=gtk_button_new_with_label(_("Sign in / Reconnect"));gtk_widget_set_name(a->login,"accounts-sign-in");g_signal_connect(a->login,"clicked",G_CALLBACK(sign_in),a);
  gtk_box_pack_start(GTK_BOX(a->details),a->login,FALSE,FALSE,0);
  GtkWidget *advanced=gtk_expander_new(_("Advanced settings")),*actions=gtk_box_new(GTK_ORIENTATION_VERTICAL,6);gtk_container_add(GTK_CONTAINER(advanced),actions);
  a->edit=gtk_button_new_with_label(_("Settings"));gtk_widget_set_name(a->edit,"accounts-settings");g_signal_connect(a->edit,"clicked",G_CALLBACK(properties),a);gtk_box_pack_start(GTK_BOX(a->details),a->edit,FALSE,FALSE,0);
  a->server=gtk_button_new_with_label(_("Manage server calendars"));gtk_widget_set_name(a->server,"accounts-server-calendars");g_signal_connect(a->server,"clicked",G_CALLBACK(server_calendars),a);gtk_box_pack_start(GTK_BOX(actions),a->server,FALSE,FALSE,0);
  a->authorization=gtk_button_new_with_label(_("Manage provider authorization…"));gtk_widget_set_name(a->authorization,"accounts-provider-authorization");g_signal_connect(a->authorization,"clicked",G_CALLBACK(provider_authorization),a);gtk_box_pack_start(GTK_BOX(actions),a->authorization,FALSE,FALSE,0);
  a->remove=button(a,_("Remove from this computer…"),REMOVE_LOCAL);gtk_style_context_add_class(gtk_widget_get_style_context(a->remove),"destructive-action");gtk_box_pack_start(GTK_BOX(actions),a->remove,FALSE,FALSE,0);
  gtk_box_pack_start(GTK_BOX(a->details),advanced,FALSE,FALSE,0);gtk_stack_add_named(GTK_STACK(a->pages),a->details,"details");
  GtkWidget *choose=gtk_box_new(GTK_ORIENTATION_VERTICAL,12);gtk_widget_set_valign(choose,GTK_ALIGN_START);
  gtk_box_pack_start(GTK_BOX(choose),gtk_label_new(_("Choose an account type")),FALSE,FALSE,0);
  const gchar *providers[]={"Google","iCloud","CalDAV",N_("iCal URL")};
  for (guint i=0;i<G_N_ELEMENTS(providers);i++) {GtkWidget *item=gtk_button_new_with_label(_(providers[i]));g_autofree gchar *id=g_strdup_printf("accounts-provider-%u",i);gtk_widget_set_name(item,id);g_object_set_data(G_OBJECT(item),"provider",GUINT_TO_POINTER(i));g_signal_connect(item,"clicked",G_CALLBACK(choose_provider),a);gtk_box_pack_start(GTK_BOX(choose),item,FALSE,FALSE,0);}
  gtk_box_pack_start(GTK_BOX(choose),page_link(a,_("Back"),"details"),FALSE,FALSE,0);gtk_stack_add_named(GTK_STACK(a->pages),choose,"choose");
  GtkWidget *form_box=gtk_box_new(GTK_ORIENTATION_VERTICAL,12);gtk_widget_set_valign(form_box,GTK_ALIGN_START);
  a->form_title=gtk_label_new(NULL);gtk_label_set_xalign(GTK_LABEL(a->form_title),0);gtk_box_pack_start(GTK_BOX(form_box),a->form_title,FALSE,FALSE,0);
  a->form_hint=gtk_label_new(NULL);gtk_label_set_line_wrap(GTK_LABEL(a->form_hint),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(a->form_hint),42);gtk_label_set_xalign(GTK_LABEL(a->form_hint),0);gtk_box_pack_start(GTK_BOX(form_box),a->form_hint,FALSE,FALSE,0);
  a->form=gtk_grid_new();gtk_grid_set_row_spacing(GTK_GRID(a->form),10);gtk_grid_set_column_spacing(GTK_GRID(a->form),10);
  a->name=field(GTK_GRID(a->form),0,_("Name"));a->url=field(GTK_GRID(a->form),1,_("CalDAV address"));a->user=field(GTK_GRID(a->form),2,_("Username"));a->password=field(GTK_GRID(a->form),3,_("Password"));
  gtk_entry_set_visibility(GTK_ENTRY(a->password),FALSE);gtk_entry_set_placeholder_text(GTK_ENTRY(a->name),_("Optional"));
  gtk_entry_set_placeholder_text(GTK_ENTRY(a->url),"https://calendar.example.org/");
  gtk_widget_set_name(a->name,"accounts-name");gtk_widget_set_name(a->url,"accounts-url");gtk_widget_set_name(a->user,"accounts-user");gtk_widget_set_name(a->password,"accounts-password");
  gtk_box_pack_start(GTK_BOX(form_box),a->form,FALSE,FALSE,0);
  /* Authentication follows the selected provider; credentials never choose a protocol. */
  a->method=gtk_combo_box_text_new();g_object_ref_sink(a->method);g_object_set_data_full(G_OBJECT(a->dialog),"authentication-model",a->method,g_object_unref);
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(a->method),"password",_("Password"));gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(a->method),"Google","Google");gtk_combo_box_set_active_id(GTK_COMBO_BOX(a->method),"password");
  CwcProxySettings proxy={.mode=CWC_PROXY_SYSTEM,.http_port=8080,.https_port=8080,.socks_port=1080};
  a->proxy=cwc_proxy_editor_new(&proxy);gtk_box_pack_start(GTK_BOX(form_box),a->proxy,FALSE,FALSE,0);
  a->add=button(a,_("Connect account"),ADD_ACCOUNT);gtk_style_context_add_class(gtk_widget_get_style_context(a->add),"suggested-action");gtk_box_pack_start(GTK_BOX(form_box),a->add,FALSE,FALSE,0);
  GtkWidget *entries[]={a->name,a->url,a->user,a->password};for(guint i=0;i<G_N_ELEMENTS(entries);i++) g_signal_connect(entries[i],"activate",G_CALLBACK(submit_form),a);
  gtk_box_pack_start(GTK_BOX(form_box),page_link(a,_("Back"),"choose"),FALSE,FALSE,0);gtk_stack_add_named(GTK_STACK(a->pages),form_box,"form");
  gtk_paned_pack1(GTK_PANED(paned),left,FALSE,FALSE);gtk_paned_pack2(GTK_PANED(paned),a->pages,TRUE,FALSE);gtk_box_pack_start(GTK_BOX(content),paned,TRUE,TRUE,0);
  a->status=gtk_label_new(NULL);gtk_widget_set_name(a->status,"accounts-status");gtk_label_set_line_wrap(GTK_LABEL(a->status),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(a->status),90);gtk_label_set_xalign(GTK_LABEL(a->status),0);gtk_box_pack_start(GTK_BOX(content),a->status,FALSE,FALSE,8);
  g_signal_connect(a->list,"row-selected",G_CALLBACK(selected),a);
  g_signal_connect_swapped(a->dialog,"response",G_CALLBACK(gtk_widget_destroy),a->dialog);g_signal_connect(a->dialog,"destroy",G_CALLBACK(destroy),a);
  gtk_widget_show_all(a->dialog);start(a,LOAD);return a->dialog;
}
