/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "service/authentication.h"
struct _CwcAuthentication { GObject parent; ESourceRegistry *registry; ESourceCredentialsProvider *provider; GCancellable *cancel; GHashTable *pending; };
G_DEFINE_TYPE(CwcAuthentication, cwc_authentication, G_TYPE_OBJECT)
typedef struct { CwcAuthentication *self; ESource *source; } Request;
static void request_free(Request *r) {
  g_hash_table_remove(r->self->pending, e_source_get_uid(r->source)); g_object_unref(r->source); g_object_unref(r->self); g_free(r);
}
static gboolean relevant(ESource *source) {
  if (e_source_has_extension(source, E_SOURCE_EXTENSION_COLLECTION))
    return e_source_collection_get_calendar_enabled(e_source_get_extension(source, E_SOURCE_EXTENSION_COLLECTION));
  return e_source_has_extension(source, E_SOURCE_EXTENSION_CALENDAR) || e_source_has_extension(source, E_SOURCE_EXTENSION_TASK_LIST) || e_source_has_extension(source, E_SOURCE_EXTENSION_MEMO_LIST);
}
static void invoked(GObject *source, GAsyncResult *result, gpointer data) {
  g_autoptr(GError) error = NULL; e_source_invoke_authenticate_finish(E_SOURCE(source), result, &error); request_free(data);
}
static void credentials_ready(GObject *provider, GAsyncResult *result, gpointer data) {
  Request *r = data; g_autoptr(GError) error = NULL; ENamedParameters *credentials = NULL;
  if (e_source_credentials_provider_lookup_finish(E_SOURCE_CREDENTIALS_PROVIDER(provider), result, &credentials, &error) &&
      credentials && e_named_parameters_count(credentials) && !g_cancellable_is_cancelled(r->self->cancel) &&
      e_source_registry_check_enabled(r->self->registry, r->source)) {
    e_source_invoke_authenticate(r->source, credentials, r->self->cancel, invoked, r);
  } else request_free(r);
  e_named_parameters_free(credentials);
}
static void required(ESourceRegistry *registry, ESource *source, ESourceCredentialsReason reason,
                     const gchar *certificate G_GNUC_UNUSED, GTlsCertificateFlags flags G_GNUC_UNUSED,
                     const GError *error G_GNUC_UNUSED, CwcAuthentication *self) {
  if (reason != E_SOURCE_CREDENTIALS_REASON_REQUIRED || !relevant(source) || !e_source_registry_check_enabled(registry, source) ||
      g_hash_table_contains(self->pending, e_source_get_uid(source))) return;
  g_hash_table_add(self->pending, e_source_dup_uid(source));
  Request *r = g_new0(Request, 1); r->self = g_object_ref(self); r->source = g_object_ref(source);
  e_source_credentials_provider_lookup(self->provider, source, self->cancel, credentials_ready, r);
}
static void awaiting(GObject *source, GAsyncResult *result, gpointer data) {
  CwcAuthentication *self = data; ESourceCredentialsReason reason; gchar *certificate = NULL;
  GTlsCertificateFlags flags; GError *op_error = NULL; g_autoptr(GError) error = NULL;
  if (e_source_get_last_credentials_required_arguments_finish(E_SOURCE(source), result, &reason, &certificate, &flags, &op_error, &error) &&
      !g_cancellable_is_cancelled(self->cancel)) required(self->registry, E_SOURCE(source), reason, certificate, flags, op_error, self);
  g_free(certificate); g_clear_error(&op_error); g_object_unref(self);
}
static void dispose(GObject *object) {
  CwcAuthentication *self = CWC_AUTHENTICATION(object);
  if (self->cancel) g_cancellable_cancel(self->cancel);
  if (self->registry) g_signal_handlers_disconnect_by_data(self->registry, self);
  g_clear_object(&self->registry); g_clear_object(&self->provider); g_clear_object(&self->cancel);
  G_OBJECT_CLASS(cwc_authentication_parent_class)->dispose(object);
}
static void finalize(GObject *object) { g_hash_table_unref(CWC_AUTHENTICATION(object)->pending); G_OBJECT_CLASS(cwc_authentication_parent_class)->finalize(object); }
static void cwc_authentication_class_init(CwcAuthenticationClass *klass) { G_OBJECT_CLASS(klass)->dispose = dispose; G_OBJECT_CLASS(klass)->finalize = finalize; }
static void cwc_authentication_init(CwcAuthentication *self) { self->cancel = g_cancellable_new(); self->pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL); }
CwcAuthentication *cwc_authentication_new(ESourceRegistry *registry) {
  CwcAuthentication *self = g_object_new(CWC_TYPE_AUTHENTICATION, NULL); self->registry = g_object_ref(registry);
  self->provider = e_source_credentials_provider_new(registry); g_signal_connect(registry, "credentials-required", G_CALLBACK(required), self);
  GList *sources = e_source_registry_list_enabled(registry, NULL);
  for (GList *it = sources; it; it = it->next) if (relevant(it->data) && e_source_get_connection_status(it->data) == E_SOURCE_CONNECTION_STATUS_AWAITING_CREDENTIALS)
    e_source_get_last_credentials_required_arguments(it->data, self->cancel, awaiting, g_object_ref(self));
  g_list_free_full(sources, g_object_unref); return self;
}
