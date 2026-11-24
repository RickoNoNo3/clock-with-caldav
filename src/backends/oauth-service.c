/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/oauth-service.h"
#include <string.h>
typedef struct {GObject parent;EOAuth2Service *provider;gchar *verifier,*client_id,*client_secret,*token_uri,*redirect_uri;} CwcOAuthService;
typedef struct {GObjectClass parent;} CwcOAuthServiceClass;
static void iface_init(EOAuth2ServiceInterface *);
G_DEFINE_TYPE_WITH_CODE(CwcOAuthService,cwc_oauth_service,G_TYPE_OBJECT,G_IMPLEMENT_INTERFACE(E_TYPE_OAUTH2_SERVICE,iface_init))
static EOAuth2Service *provider(EOAuth2Service *self) {return ((CwcOAuthService *)self)->provider;}
static gboolean can_process(EOAuth2Service *self,ESource *source) {return e_oauth2_service_can_process(provider(self),source);}
static gboolean guess(EOAuth2Service *self,const gchar *protocol,const gchar *host) {return e_oauth2_service_guess_can_process(provider(self),protocol,host);}
static guint32 flags(EOAuth2Service *self) {return e_oauth2_service_get_flags(provider(self));}
#define DELEGATE_NAME(FIELD) static const gchar *FIELD(EOAuth2Service *self) {return e_oauth2_service_##FIELD(provider(self));}
DELEGATE_NAME(get_name)
DELEGATE_NAME(get_display_name)
#define DELEGATE_SOURCE(FIELD) static const gchar *FIELD(EOAuth2Service *self,ESource *source) {return E_OAUTH2_SERVICE_GET_INTERFACE(provider(self))->FIELD ? e_oauth2_service_##FIELD(provider(self),source):NULL;}
DELEGATE_SOURCE(get_authentication_uri)
static const gchar *get_client_id(EOAuth2Service *self,ESource *source) {CwcOAuthService *s=(CwcOAuthService *)self;return s->verifier ? s->client_id:(E_OAUTH2_SERVICE_GET_INTERFACE(provider(self))->get_client_id ? e_oauth2_service_get_client_id(provider(self),source):NULL);}
static const gchar *get_client_secret(EOAuth2Service *self,ESource *source) {CwcOAuthService *s=(CwcOAuthService *)self;return s->verifier ? s->client_secret:e_oauth2_service_get_client_secret(provider(self),source);}
static const gchar *get_refresh_uri(EOAuth2Service *self,ESource *source) {CwcOAuthService *s=(CwcOAuthService *)self;return s->verifier ? s->token_uri:(E_OAUTH2_SERVICE_GET_INTERFACE(provider(self))->get_refresh_uri ? e_oauth2_service_get_refresh_uri(provider(self),source):NULL);}
static const gchar *get_redirect_uri(EOAuth2Service *self,ESource *source) {CwcOAuthService *s=(CwcOAuthService *)self;return s->verifier ? s->redirect_uri:e_oauth2_service_get_redirect_uri(provider(self),source);}
static void auth_query(EOAuth2Service *self,ESource *source,GHashTable *query) {e_oauth2_service_prepare_authentication_uri_query(provider(self),source,query);}
static EOAuth2ServiceNavigationPolicy policy(EOAuth2Service *self,ESource *source,const gchar *uri) {return e_oauth2_service_get_authentication_policy(provider(self),source,uri);}
static gboolean extract_code(EOAuth2Service *self,ESource *source,const gchar *title,const gchar *uri,const gchar *content,gchar **code) {return e_oauth2_service_extract_authorization_code(provider(self),source,title,uri,content,code);}
#if EDS_CHECK_VERSION(3,48,0)
static gboolean extract_error(EOAuth2Service *self,ESource *source,const gchar *title,const gchar *uri,const gchar *content,gchar **error) {return e_oauth2_service_extract_error_message(provider(self),source,title,uri,content,error);}
#endif
static void token_form(EOAuth2Service *self,ESource *source,const gchar *code,GHashTable *form) {
  e_oauth2_service_prepare_get_token_form(provider(self),source,code,form);CwcOAuthService *s=(CwcOAuthService *)self;
  if(s->verifier) {
    e_oauth2_service_util_set_to_form(form,"code_verifier",s->verifier);
    e_oauth2_service_util_set_to_form(form,"client_id",s->client_id);
    e_oauth2_service_util_set_to_form(form,"redirect_uri",s->redirect_uri);
    if(s->client_secret) e_oauth2_service_util_set_to_form(form,"client_secret",s->client_secret);else g_hash_table_remove(form,"client_secret");
  }
}
static void refresh_form(EOAuth2Service *self,ESource *source,const gchar *token,GHashTable *form) {
  e_oauth2_service_prepare_refresh_token_form(provider(self),source,token,form);CwcOAuthService *s=(CwcOAuthService *)self;
  if(s->verifier) {
    e_oauth2_service_util_set_to_form(form,"client_id",s->client_id);
    if(s->client_secret) e_oauth2_service_util_set_to_form(form,"client_secret",s->client_secret);else g_hash_table_remove(form,"client_secret");
  }
}
static void token_message(EOAuth2Service *self,ESource *source,SoupMessage *message) {
  e_oauth2_service_prepare_get_token_message(provider(self),source,message);
  /* Redirect bodies can replace a token response even when libsoup changes
   * POST to GET. Bind the response to the configured token endpoint. */
  soup_message_set_flags(message,soup_message_get_flags(message)|SOUP_MESSAGE_NO_REDIRECT);
  /* Token bodies contain credentials, including when protocol debugging is on. */
  soup_message_disable_feature(message,SOUP_TYPE_LOGGER);
}
static void refresh_message(EOAuth2Service *self,ESource *source,SoupMessage *message) {
  e_oauth2_service_prepare_refresh_token_message(provider(self),source,message);
  soup_message_set_flags(message,soup_message_get_flags(message)|SOUP_MESSAGE_NO_REDIRECT);
  /* Token bodies contain credentials, including when protocol debugging is on. */
  soup_message_disable_feature(message,SOUP_TYPE_LOGGER);
}
#if EDS_CHECK_VERSION(3,54,0)
static GSList *cookies(EOAuth2Service *self,ESource *source,GCancellable *cancel) {return e_oauth2_service_dup_credentials_prompter_cookies_sync(provider(self),source,cancel);}
#endif
static void iface_init(EOAuth2ServiceInterface *iface) {
  iface->can_process=can_process;iface->guess_can_process=guess;iface->get_flags=flags;
  iface->get_name=get_name;iface->get_display_name=get_display_name;iface->get_client_id=get_client_id;iface->get_client_secret=get_client_secret;
  iface->get_authentication_uri=get_authentication_uri;iface->get_refresh_uri=get_refresh_uri;iface->get_redirect_uri=get_redirect_uri;
  iface->prepare_authentication_uri_query=auth_query;iface->get_authentication_policy=policy;
  iface->extract_authorization_code=extract_code;
#if EDS_CHECK_VERSION(3,48,0)
  iface->extract_error_message=extract_error;
#endif
  iface->prepare_get_token_form=token_form;iface->prepare_refresh_token_form=refresh_form;
  iface->prepare_get_token_message=token_message;iface->prepare_refresh_token_message=refresh_message;
#if EDS_CHECK_VERSION(3,54,0)
  iface->dup_credentials_prompter_cookies_sync=cookies;
#endif
}
static void safe_free(gchar *text) {if(text) {volatile gchar *at=text;gsize size=strlen(text);while(size--) *at++=0;g_free(text);}}
static void dispose(GObject *object) {CwcOAuthService *self=(CwcOAuthService *)object;g_clear_pointer(&self->verifier,safe_free);g_clear_pointer(&self->client_secret,safe_free);g_clear_pointer(&self->client_id,g_free);g_clear_pointer(&self->token_uri,g_free);g_clear_pointer(&self->redirect_uri,g_free);g_clear_object(&self->provider);G_OBJECT_CLASS(cwc_oauth_service_parent_class)->dispose(object);}
static void cwc_oauth_service_class_init(CwcOAuthServiceClass *klass) {G_OBJECT_CLASS(klass)->dispose=dispose;}
static void cwc_oauth_service_init(CwcOAuthService *self G_GNUC_UNUSED) {}
EOAuth2Service *cwc_oauth_service_ref(EOAuth2Service *original) {
  g_return_val_if_fail(E_IS_OAUTH2_SERVICE(original),NULL);
  if(G_TYPE_CHECK_INSTANCE_TYPE(original,cwc_oauth_service_get_type())) return g_object_ref(original);
  CwcOAuthService *self=g_object_new(cwc_oauth_service_get_type(),NULL);self->provider=g_object_ref(original);return E_OAUTH2_SERVICE(self);
}
EOAuth2Service *cwc_oauth_service_for_grant(EOAuth2Service *original,const gchar *client,const gchar *secret,const gchar *token,const gchar *redirect,const gchar *verifier) {
  g_return_val_if_fail(E_IS_OAUTH2_SERVICE(original) && client && token && redirect && verifier,NULL);
  CwcOAuthService *self=g_object_new(cwc_oauth_service_get_type(),NULL);self->provider=g_object_ref(original);self->client_id=g_strdup(client);self->client_secret=g_strdup(secret);self->token_uri=g_strdup(token);self->redirect_uri=g_strdup(redirect);self->verifier=g_strdup(verifier);return E_OAUTH2_SERVICE(self);
}
