/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/oauth-source.h"
#include "app/oauth-login.h"
#include "app/authenticate.h"
#include "backends/source-settings.h"
#include "backends/dav-collections.h"
#include <libedataserverui/libedataserverui.h>
#include <glib/gi18n-lib.h>
typedef struct {
  gchar *uid;
  ESourceRegistry *registry;
  ESource *source;
  ECredentialsPrompter *prompter;
  ENamedParameters *credentials;
  gboolean trust_attempted, prompt_only, authorization_only, prompt_active;
  GPtrArray *dialogs;
  gulong map_hook;
} Login;
typedef struct { GError *error; gchar *certificate; GTlsCertificateFlags certificate_errors; } Verification;
static void login_free(gpointer data) {
  Login *l = data;
  g_free(l->uid); g_clear_object(&l->registry); g_clear_object(&l->source); g_clear_object(&l->prompter);
  if (l->map_hook) g_signal_remove_emission_hook(g_signal_lookup("map", GTK_TYPE_WIDGET), l->map_hook);
  g_ptr_array_unref(l->dialogs); e_named_parameters_free(l->credentials); g_free(l);
}
static void verification_free(gpointer data) {
  Verification *v = data; g_clear_error(&v->error); g_free(v->certificate); g_free(v);
}
static GtkWindow *parent(ECredentialsPrompter *prompter G_GNUC_UNUSED, GTask *task) { return g_task_get_source_object(task); }
static void verify(GTask *task);
static void refresh_worker(GTask *task, gpointer object, gpointer data G_GNUC_UNUSED, GCancellable *cancel) {
  Login *l = g_task_get_task_data(G_TASK(object)); g_autoptr(GError) error = NULL;
  if (cwc_dav_sources_refresh(l->registry, l->source, cancel, &error)) g_task_return_boolean(task, TRUE);
  else { g_prefix_error(&error, "%s", _("Signed in, but refreshing calendars failed: ")); g_task_return_error(task, g_steal_pointer(&error)); }
}
static void refreshed(GObject *object, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  g_autoptr(GError) error = NULL;
  if (g_task_propagate_boolean(G_TASK(result), &error)) g_task_return_boolean(G_TASK(object), TRUE);
  else g_task_return_error(G_TASK(object), g_steal_pointer(&error));
}
static void invoked(GObject *source, GAsyncResult *result, gpointer data) {
  GTask *task = data; g_autoptr(GError) error = NULL;
  if (e_source_invoke_authenticate_finish(E_SOURCE(source), result, &error)) {
    GTask *refresh = g_task_new(task, g_task_get_cancellable(task), refreshed, NULL); g_task_run_in_thread(refresh, refresh_worker); g_object_unref(refresh);
  }
  else g_task_return_error(task, g_steal_pointer(&error));
  g_object_unref(task);
}
static void trusted(GObject *source, GAsyncResult *result, gpointer data) {
  GTask *task = data; Login *l=g_task_get_task_data(task); l->prompt_active=FALSE;g_autoptr(GError) error = NULL; ETrustPromptResponse response;
  if (!e_trust_prompt_run_for_source_finish(E_SOURCE(source), result, &response, &error)) g_task_return_error(task, g_steal_pointer(&error));
  else if (response == E_TRUST_PROMPT_RESPONSE_ACCEPT || response == E_TRUST_PROMPT_RESPONSE_ACCEPT_TEMPORARILY) {
    if(l->prompt_only) g_task_return_boolean(task,TRUE); else verify(task);
  }
  else g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_CANCELLED, "%s", _("The server certificate was not accepted"));
  g_object_unref(task);
}
static void verified(GObject *object, GAsyncResult *result, gpointer data G_GNUC_UNUSED) {
  GTask *task = G_TASK(object); Login *l = g_task_get_task_data(task);
  g_autoptr(GError) error = NULL; Verification *v = g_task_propagate_pointer(G_TASK(result), &error);
  if (g_task_return_error_if_cancelled(task)) { if (v) verification_free(v); return; }
  if (!v) { g_task_return_error(task, g_steal_pointer(&error)); return; }
  if (v->error && v->certificate && !l->trust_attempted) {
    l->trust_attempted = TRUE;l->prompt_active=TRUE;
    e_trust_prompt_run_for_source(parent(NULL, task), l->source, v->certificate, v->certificate_errors, v->error->message,
      TRUE, g_task_get_cancellable(task), trusted, g_object_ref(task));
  } else if (v->error) g_task_return_error(task, g_steal_pointer(&v->error));
  else e_source_invoke_authenticate(l->source, l->credentials, g_task_get_cancellable(task), invoked, g_object_ref(task));
  verification_free(v);
}
static void verify_worker(GTask *task, gpointer object, gpointer data G_GNUC_UNUSED, GCancellable *cancel) {
  Login *l = g_task_get_task_data(G_TASK(object)); Verification *v = g_new0(Verification, 1);
  g_autoptr(CwcSourceSettings) settings = cwc_source_settings_read(l->registry, l->source);
  g_autoptr(ESource) transport=cwc_oauth_source_ref(l->registry,l->source,&v->error);
  if(!transport) {g_task_return_pointer(task,v,verification_free);return;}
  g_autoptr(EWebDAVSession) session = e_webdav_session_new(transport);
  if(!cwc_proxy_configure_session(SOUP_SESSION(session),l->registry,l->source,&v->error)) {g_task_return_pointer(task,v,verification_free);return;}
  e_soup_session_set_credentials(E_SOUP_SESSION(session), l->credentials);
  GSList *resources = NULL;
  if (!e_webdav_session_list_sync(session, settings->url, E_WEBDAV_DEPTH_THIS, E_WEBDAV_LIST_NONE, &resources, cancel, &v->error))
    e_soup_session_get_ssl_error_details(E_SOUP_SESSION(session), &v->certificate, &v->certificate_errors);
  g_slist_free_full(resources, e_webdav_resource_free);
  g_task_return_pointer(task, v, verification_free);
}
static void verify(GTask *task) {
  if (g_task_return_error_if_cancelled(task)) return;
  GTask *check = g_task_new(task, g_task_get_cancellable(task), verified, NULL);
  g_task_run_in_thread(check, verify_worker); g_object_unref(check);
}
static gboolean release_prompt_task(gpointer data) { g_object_unref(data); return G_SOURCE_REMOVE; }
static void prompted(GObject *source, GAsyncResult *result, gpointer data) {
  GTask *task = data; Login *l = g_task_get_task_data(task); l->prompt_active=FALSE;g_autoptr(GError) error = NULL;
  if (!e_credentials_prompter_prompt_finish(E_CREDENTIALS_PROMPTER(source), result, NULL, &l->credentials, &error)) g_task_return_error(task, g_steal_pointer(&error));
  else if (l->authorization_only) {
    if (!g_task_return_error_if_cancelled(task)) g_task_return_boolean(task, TRUE);
  } else verify(task);
  /* Native cancellation can complete a task inside the prompter's signal emission. */
  g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, release_prompt_task, task, NULL);
}
static void oauth_authorized(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data) {
  GTask *task=data;Login *login=g_task_get_task_data(task);login->prompt_active=FALSE;g_autoptr(GError) error=NULL;
  if(!cwc_oauth_login_finish(result,&error)) g_task_return_error(task,g_steal_pointer(&error));
  else if(login->authorization_only) {if(!g_task_return_error_if_cancelled(task)) g_task_return_boolean(task,TRUE);}
  else {login->credentials=e_named_parameters_new();verify(task);}
  g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,release_prompt_task,task,NULL);
}
static void registry_ready(GObject *object G_GNUC_UNUSED, GAsyncResult *result, gpointer data) {
  GTask *task = data; Login *l = g_task_get_task_data(task); g_autoptr(GError) error = NULL;
  l->registry = e_source_registry_new_finish(result, &error);
  if (g_task_return_error_if_cancelled(task)) { g_object_unref(task); return; }
  if (l->registry) l->source = e_source_registry_ref_source(l->registry, l->uid);
  if (l->registry && !l->source) g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("This account or calendar has been removed"));
  if (error) { g_task_return_error(task, g_steal_pointer(&error)); g_object_unref(task); return; }
  if (!e_source_has_extension(l->source, E_SOURCE_EXTENSION_WEBDAV_BACKEND)) {
    g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "%s", _("Select a CalDAV account or calendar")); g_object_unref(task); return;
  }
  if(!cwc_oauth_source_check_uri(l->registry,l->source,NULL,&error)) {g_task_return_error(task,g_steal_pointer(&error));g_object_unref(task);return;}
  if (l->authorization_only) {
    g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(l->registry,l->source);
    g_autofree gchar *scheme=g_uri_parse_scheme(settings->url ?: "");
    g_autoptr(ESource) owner=cwc_oauth_credentials_ref(l->registry,l->source);
    const gchar *username=e_source_authentication_get_user(e_source_get_extension(owner,E_SOURCE_EXTENSION_AUTHENTICATION));
    if (!username || !*username) {
      g_task_return_new_error(task,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,"%s",_("Enter an account username before authorization"));
      g_object_unref(task);return;
    }
    if (!scheme || g_ascii_strcasecmp(scheme,"https")) {
      g_task_return_new_error(task,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,"%s",_("Use an HTTPS CalDAV address for OAuth authorization"));
      g_object_unref(task);return;
    }
    g_autoptr(EOAuth2Service) service = e_oauth2_services_find(e_source_registry_get_oauth2_services(l->registry), l->source);
    if (!service) {
      g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "%s", _("Select an available OAuth provider"));
      g_object_unref(task); return;
    }
    const gchar *client=e_oauth2_service_get_client_id(service,l->source);
    if (!client || !*client) {
      g_task_return_new_error(task,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,"%s",_("OAuth provider has no client identifier configured"));
      g_object_unref(task);return;
    }
  }
  g_autoptr(EOAuth2Service) provider=e_oauth2_services_find(e_source_registry_get_oauth2_services(l->registry),l->source);
  if(provider) {
    l->prompt_active=TRUE;
    cwc_oauth_login_async(parent(NULL,task),l->registry,l->source,g_task_get_cancellable(task),oauth_authorized,g_object_ref(task));
    g_object_unref(task);return;
  }
  l->prompter = e_credentials_prompter_new(l->registry); e_credentials_prompter_set_auto_prompt(l->prompter, FALSE);
  g_signal_connect_object(l->prompter, "get-dialog-parent", G_CALLBACK(parent), task, 0);
  l->prompt_active=TRUE;
  e_credentials_prompter_prompt(l->prompter, l->source, NULL, E_CREDENTIALS_PROMPTER_PROMPT_FLAG_ALLOW_SOURCE_SAVE, prompted, g_object_ref(task));
  g_object_unref(task);
}
static void remember_dialog(GTask *task,GtkWidget *dialog) {
  Login *l=g_task_get_task_data(task);
  /* Native modal routines disconnect browser signals after their response.
   * Their widgets stay intact until that routine performs its own cleanup. */
  gtk_window_set_destroy_with_parent(GTK_WINDOW(dialog),FALSE);
  if(!g_ptr_array_find(l->dialogs,dialog,NULL)) g_ptr_array_add(l->dialogs,g_object_ref(dialog));
}
static gboolean cancel_prompt(gpointer data) {
  GTask *task=data;
  if(g_task_get_completed(task)) return G_SOURCE_REMOVE;
  Login *l=g_task_get_task_data(task);if(!l->prompt_active) return G_SOURCE_CONTINUE;
  GtkWindow *window=g_task_get_source_object(task);
  g_autoptr(GPtrArray) dialogs=g_ptr_array_new_with_free_func(g_object_unref);
  for(guint i=0;i<l->dialogs->len;i++) if(gtk_widget_get_visible(l->dialogs->pdata[i])) g_ptr_array_add(dialogs,g_object_ref(l->dialogs->pdata[i]));
  GList *windows=gtk_window_list_toplevels();
  for(GList *it=windows;it;it=it->next) if(GTK_IS_DIALOG(it->data) && gtk_widget_get_visible(it->data) &&
      gtk_window_get_transient_for(GTK_WINDOW(it->data))==window && !g_ptr_array_find(dialogs,it->data,NULL)) g_ptr_array_add(dialogs,g_object_ref(it->data));
  g_list_free(windows);
  for(guint i=0;i<dialogs->len;i++) gtk_dialog_response(GTK_DIALOG(dialogs->pdata[i]),GTK_RESPONSE_CANCEL);
  return G_SOURCE_CONTINUE;
}
static gboolean schedule_cancel(gpointer data) {
  g_timeout_add_full(G_PRIORITY_DEFAULT, 20, cancel_prompt, data, g_object_unref); return G_SOURCE_REMOVE;
}
static void cancelled(GCancellable *cancel G_GNUC_UNUSED, GTask *task) { g_main_context_invoke(NULL, schedule_cancel, g_object_ref(task)); }
static void parent_destroyed(GtkWidget *window,GTask *task) {
  Login *l=g_task_get_task_data(task);
  if(l->prompt_active) {
    GList *windows=gtk_window_list_toplevels();
    for(GList *it=windows;it;it=it->next) if(GTK_IS_DIALOG(it->data) && gtk_window_get_transient_for(GTK_WINDOW(it->data))==GTK_WINDOW(window)) remember_dialog(task,it->data);
    g_list_free(windows);
  }
  g_cancellable_cancel(g_task_get_cancellable(task));
}
static gboolean dialog_mapped(GSignalInvocationHint *hint G_GNUC_UNUSED, guint n G_GNUC_UNUSED, const GValue *values, gpointer data) {
  GtkWidget *dialog=g_value_get_object(values);GTask *task=data;Login *l=g_task_get_task_data(task);
  if(l->prompt_active && GTK_IS_DIALOG(dialog) && gtk_window_get_transient_for(GTK_WINDOW(dialog))==g_task_get_source_object(task)) remember_dialog(task,dialog);
  return TRUE;
}
static GTask *prompt_task_new(GtkWindow *window,GCancellable *cancel,GAsyncReadyCallback callback,gpointer data) {
  g_autoptr(GCancellable) owned_cancel = cancel ? g_object_ref(cancel) : g_cancellable_new();
  GTask *task = g_task_new(window, owned_cancel, callback, data); Login *l = g_new0(Login, 1); l->dialogs = g_ptr_array_new_with_free_func(g_object_unref);
  g_task_set_task_data(task, l, login_free);
  l->map_hook = g_signal_add_emission_hook(g_signal_lookup("map", GTK_TYPE_WIDGET), 0, dialog_mapped, task, NULL);
  g_signal_connect_object(owned_cancel, "cancelled", G_CALLBACK(cancelled), task, 0);
  g_signal_connect_object(window, "destroy", G_CALLBACK(parent_destroyed), task, 0);
  return task;
}
void cwc_authenticate_async(GtkWindow *window, const gchar *uid, GCancellable *cancel, GAsyncReadyCallback callback, gpointer data) {
  g_return_if_fail(GTK_IS_WINDOW(window));
  GTask *task=prompt_task_new(window,cancel,callback,data); Login *l=g_task_get_task_data(task); l->uid=g_strdup(uid);
  g_task_set_source_tag(task,cwc_authenticate_async);
  e_source_registry_new(g_task_get_cancellable(task),registry_ready,g_object_ref(task)); g_object_unref(task);
}
void cwc_authorize_async(GtkWindow *window, const gchar *uid, GCancellable *cancel, GAsyncReadyCallback callback, gpointer data) {
  g_return_if_fail(GTK_IS_WINDOW(window));
  GTask *task=prompt_task_new(window,cancel,callback,data); Login *l=g_task_get_task_data(task);
  l->uid=g_strdup(uid); l->authorization_only=TRUE; g_task_set_source_tag(task,cwc_authorize_async);
  e_source_registry_new(g_task_get_cancellable(task),registry_ready,g_object_ref(task)); g_object_unref(task);
}
gboolean cwc_authorize_finish(GAsyncResult *result, GError **error) {
  g_return_val_if_fail(g_async_result_is_tagged(result,cwc_authorize_async),FALSE);
  return g_task_propagate_boolean(G_TASK(result),error);
}
void cwc_trust_source_async(GtkWindow *window,ESource *source,const gchar *certificate,GTlsCertificateFlags errors,
                            const gchar *message,GCancellable *cancel,GAsyncReadyCallback callback,gpointer data) {
  g_return_if_fail(GTK_IS_WINDOW(window)); g_return_if_fail(E_IS_SOURCE(source));
  GTask *task=prompt_task_new(window,cancel,callback,data); Login *l=g_task_get_task_data(task);
  l->source=g_object_ref(source);l->prompt_only=TRUE;g_task_set_source_tag(task,cwc_trust_source_async);
  if(!g_task_return_error_if_cancelled(task)) {
    l->prompt_active=TRUE;
    e_trust_prompt_run_for_source(window,source,certificate,errors,message,FALSE,g_task_get_cancellable(task),trusted,g_object_ref(task));
  }
  g_object_unref(task);
}
gboolean cwc_trust_source_finish(GAsyncResult *result,GError **error) {
  g_return_val_if_fail(g_async_result_is_tagged(result,cwc_trust_source_async),FALSE);
  return g_task_propagate_boolean(G_TASK(result),error);
}
gboolean cwc_authenticate_finish(GAsyncResult *result, GError **error) {
  g_return_val_if_fail(g_async_result_is_tagged(result, cwc_authenticate_async), FALSE);
  return g_task_propagate_boolean(G_TASK(result), error);
}
