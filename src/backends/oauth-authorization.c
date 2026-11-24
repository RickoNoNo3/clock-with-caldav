/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/oauth-authorization.h"
#include "backends/oauth-service.h"
#include "backends/oauth-setup.h"
#include <glib/gi18n-lib.h>
#include <string.h>
struct _CwcOAuthAuthorization {
  ESourceRegistry *registry;
  EOAuth2Service *service;
  ESource *credentials;
  CwcOAuthRequest *request;
  gchar *uid,*secret;
};
static void safe_free(gchar *text) {if(text) {volatile gchar *at=text;gsize size=strlen(text);while(size--) *at++=0;g_free(text);}}
static void checksum_add(GChecksum *sum,const gchar *text) {const gchar *value=text ?: "";g_checksum_update(sum,(const guchar *)value,strlen(value)+1);}
static gchar *binding(ESourceRegistry *registry,ESource *selected,ESource *credentials,EOAuth2Service *service) {
  g_autoptr(GChecksum) sum=g_checksum_new(G_CHECKSUM_SHA256);g_autofree gchar *identity=cwc_oauth_setup_identity(registry,selected);
  checksum_add(sum,e_source_get_uid(selected));checksum_add(sum,identity);checksum_add(sum,e_source_get_uid(credentials));
  ESourceAuthentication *auth=e_source_get_extension(credentials,E_SOURCE_EXTENSION_AUTHENTICATION);
  g_autofree gchar *user=e_source_authentication_dup_user(auth),*method=e_source_authentication_dup_method(auth);
  checksum_add(sum,user);checksum_add(sum,method);checksum_add(sum,e_oauth2_service_get_name(service));checksum_add(sum,e_oauth2_service_get_client_id(service,credentials));checksum_add(sum,e_oauth2_service_get_authentication_uri(service,credentials));checksum_add(sum,e_oauth2_service_get_refresh_uri(service,credentials));checksum_add(sum,e_oauth2_service_get_redirect_uri(service,credentials));
  return g_strdup(g_checksum_get_string(sum));
}
static gchar *current_binding(CwcOAuthAuthorization *authorization) {
  g_autoptr(ESource) selected=e_source_registry_ref_source(authorization->registry,authorization->uid);if(!selected) return NULL;
  g_autoptr(ESource) credentials=cwc_oauth_credentials_ref(authorization->registry,selected);
  g_autoptr(EOAuth2Service) service=e_oauth2_services_find(e_source_registry_get_oauth2_services(authorization->registry),selected);
  if(!service || !E_OAUTH2_SERVICE_GET_INTERFACE(service)->get_authentication_uri || !E_OAUTH2_SERVICE_GET_INTERFACE(service)->get_client_id || !E_OAUTH2_SERVICE_GET_INTERFACE(service)->get_refresh_uri) return NULL;
  if(g_strcmp0(authorization->secret,e_oauth2_service_get_client_secret(service,credentials))) return NULL;
  return binding(authorization->registry,selected,credentials,service);
}
static gboolean unique_redirect(ESourceRegistry *registry,ESource *source,EOAuth2Service *selected,GError **error) {
  GSList *services=e_oauth2_services_list(e_source_registry_get_oauth2_services(registry));gboolean unique=TRUE;
  const gchar *name=e_oauth2_service_get_name(selected),*redirect=e_oauth2_service_get_redirect_uri(selected,source);
  for(GSList *it=services;it && unique;it=it->next) {
    EOAuth2Service *other=it->data;
    if(!g_strcmp0(name,e_oauth2_service_get_name(other)) || !E_OAUTH2_SERVICE_GET_INTERFACE(other)->get_client_id) continue;
    const gchar *client=e_oauth2_service_get_client_id(other,source);
    if(client && *client && !g_strcmp0(redirect,e_oauth2_service_get_redirect_uri(other,source))) unique=FALSE;
  }
  g_slist_free_full(services,g_object_unref);
  if(!unique) g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("OAuth providers must use distinct callback addresses"));
  return unique;
}
CwcOAuthAuthorization *cwc_oauth_authorization_new(ESourceRegistry *registry,ESource *selected,GError **error) {
  g_autoptr(ESource) registered=e_source_registry_ref_source(registry,e_source_get_uid(selected));
  if(!registered) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("This account or calendar has been removed"));return NULL;}
  selected=registered;
  if(!cwc_oauth_source_check_uri(registry,selected,NULL,error)) return NULL;
  g_autoptr(EOAuth2Service) service=e_oauth2_services_find(e_source_registry_get_oauth2_services(registry),selected);
  if(!service) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("Select an available OAuth provider"));return NULL;}
  EOAuth2ServiceInterface *iface=E_OAUTH2_SERVICE_GET_INTERFACE(service);
  if(!iface->get_authentication_uri || !iface->get_client_id || !iface->get_refresh_uri) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED,_("The OAuth provider must supply HTTPS endpoints, a client identifier and a valid callback address"));return NULL;}
  g_autoptr(ESource) credentials=cwc_oauth_credentials_ref(registry,selected);if(!unique_redirect(registry,credentials,service,error)) return NULL;
  g_autoptr(GHashTable) parameters=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);e_oauth2_service_prepare_authentication_uri_query(service,credentials,parameters);
  g_autofree gchar *identity=binding(registry,selected,credentials,service);
  CwcOAuthRequestConfig config={.provider=e_oauth2_service_get_name(service),.client_id=e_oauth2_service_get_client_id(service,credentials),.authorization_uri=e_oauth2_service_get_authentication_uri(service,credentials),.token_uri=e_oauth2_service_get_refresh_uri(service,credentials),.redirect_uri=e_oauth2_service_get_redirect_uri(service,credentials),.source_identity=identity,.parameters=parameters};
  g_autoptr(CwcOAuthRequest) request=cwc_oauth_request_new(&config,error);if(!request) return NULL;
  g_autoptr(ESource) frozen=cwc_oauth_credentials_snapshot(registry,selected,error);if(!frozen) return NULL;
  CwcOAuthAuthorization *authorization=g_new0(CwcOAuthAuthorization,1);authorization->registry=g_object_ref(registry);authorization->service=cwc_oauth_service_ref(service);authorization->credentials=g_steal_pointer(&frozen);authorization->request=g_steal_pointer(&request);authorization->uid=g_strdup(e_source_get_uid(selected));authorization->secret=g_strdup(e_oauth2_service_get_client_secret(service,credentials));return authorization;
}
const gchar *cwc_oauth_authorization_get_uri(CwcOAuthAuthorization *authorization) {return cwc_oauth_request_get_uri(authorization->request);}
gboolean cwc_oauth_authorization_is_callback(CwcOAuthAuthorization *authorization,const gchar *uri) {return cwc_oauth_request_is_callback(authorization->request,uri);}
gboolean cwc_oauth_authorization_accept(CwcOAuthAuthorization *authorization,const gchar *uri,GError **error) {
  g_autofree gchar *identity=current_binding(authorization);return cwc_oauth_request_accept(authorization->request,uri,identity,error);
}
gboolean cwc_oauth_authorization_exchange_sync(CwcOAuthAuthorization *authorization,GCancellable *cancel,GError **error) {
  if(g_cancellable_set_error_if_cancelled(cancel,error)) {cwc_oauth_authorization_cancel(authorization);return FALSE;}
  g_autofree gchar *identity=current_binding(authorization);g_autoptr(CwcOAuthGrant) grant=cwc_oauth_request_take_grant(authorization->request,identity,error);if(!grant) return FALSE;
  g_autoptr(EOAuth2Service) service=cwc_oauth_service_for_grant(authorization->service,grant->client_id,authorization->secret,grant->token_uri,grant->redirect_uri,grant->verifier);
  if(!cwc_oauth_receive_token_sync(authorization->registry,authorization->credentials,service,grant->code,cancel,error)) return FALSE;
  g_autofree gchar *after=current_binding(authorization);
  if(g_strcmp0(after,grant->source_identity)) {g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The account connection changed during OAuth authorization"));return FALSE;}
  return TRUE;
}
void cwc_oauth_authorization_cancel(CwcOAuthAuthorization *authorization) {cwc_oauth_request_cancel(authorization->request);}
void cwc_oauth_authorization_free(CwcOAuthAuthorization *authorization) {
  if(!authorization) return;
  g_clear_object(&authorization->registry);g_clear_object(&authorization->service);g_clear_object(&authorization->credentials);cwc_oauth_request_free(authorization->request);g_free(authorization->uid);safe_free(authorization->secret);g_free(authorization);
}
