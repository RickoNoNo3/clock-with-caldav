/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/oauth-request.h"
#include <string.h>
#include <locale.h>
#include <libintl.h>
static gint64 offset;
gint64 __real_g_get_monotonic_time(void);
gint64 __wrap_g_get_monotonic_time(void) {return __real_g_get_monotonic_time()+offset;}
static CwcOAuthRequestConfig config(void) {
  return (CwcOAuthRequestConfig){.provider="Synthetic provider",.client_id="synthetic-client",.authorization_uri="https://issuer.invalid/authorize?resource=calendar",.token_uri="https://issuer.invalid/token",.redirect_uri="https://callback.invalid/complete?account=calendar",.source_identity="source-and-credential-owner-identity"};
}
static CwcOAuthRequest *request(void) {CwcOAuthRequestConfig c=config();g_autoptr(GError) error=NULL;CwcOAuthRequest *r=cwc_oauth_request_new(&c,&error);g_assert_no_error(error);g_assert_nonnull(r);return r;}
static GHashTable *query(const gchar *uri) {
  g_autoptr(GUri) parsed=g_uri_parse(uri,G_URI_FLAGS_NONE,NULL);g_assert_nonnull(parsed);
  GHashTable *fields=g_uri_parse_params(g_uri_get_query(parsed),-1,"&",G_URI_PARAMS_WWW_FORM,NULL);g_assert_nonnull(fields);return fields;
}
static gchar *response(CwcOAuthRequest *r,const gchar *extra) {
  g_autoptr(GHashTable) fields=query(cwc_oauth_request_get_uri(r));return g_strdup_printf("https://callback.invalid/complete?account=calendar&state=%s&%s",(gchar *)g_hash_table_lookup(fields,"state"),extra);
}
static void expect_accept_failure(CwcOAuthRequest *r,const gchar *uri,const gchar *identity) {
  g_autoptr(GError) error=NULL;g_assert_false(cwc_oauth_request_accept(r,uri,identity,&error));g_assert_nonnull(error);g_clear_error(&error);
  g_autoptr(CwcOAuthGrant) grant=cwc_oauth_request_take_grant(r,config().source_identity,&error);g_assert_null(grant);g_assert_nonnull(error);
}
static void pkce(void) {
  g_autoptr(CwcOAuthRequest) r=request();g_autoptr(GHashTable) fields=query(cwc_oauth_request_get_uri(r));
  g_assert_cmpstr(g_hash_table_lookup(fields,"resource"),==,"calendar");g_assert_cmpstr(g_hash_table_lookup(fields,"client_id"),==,config().client_id);g_assert_cmpstr(g_hash_table_lookup(fields,"redirect_uri"),==,config().redirect_uri);g_assert_cmpstr(g_hash_table_lookup(fields,"response_type"),==,"code");g_assert_cmpstr(g_hash_table_lookup(fields,"code_challenge_method"),==,"S256");
  const gchar *state=g_hash_table_lookup(fields,"state"),*challenge=g_hash_table_lookup(fields,"code_challenge");g_assert_cmpuint(strlen(state),==,43);g_assert_cmpuint(strlen(challenge),==,43);g_assert_null(g_hash_table_lookup(fields,"code_verifier"));
  g_autofree gchar *uri=response(r,"code=synthetic-code%2Bwith%2Fescapes");g_autoptr(GError) error=NULL;g_assert_true(cwc_oauth_request_accept(r,uri,config().source_identity,&error));g_assert_no_error(error);
  g_autoptr(CwcOAuthGrant) grant=cwc_oauth_request_take_grant(r,config().source_identity,&error);g_assert_no_error(error);g_assert_nonnull(grant);
  g_assert_cmpstr(grant->provider,==,config().provider);g_assert_cmpstr(grant->client_id,==,config().client_id);g_assert_cmpstr(grant->token_uri,==,config().token_uri);g_assert_cmpstr(grant->redirect_uri,==,config().redirect_uri);g_assert_cmpstr(grant->source_identity,==,config().source_identity);g_assert_cmpstr(grant->code,==,"synthetic-code+with/escapes");g_assert_cmpuint(strlen(grant->verifier),==,43);
  for(const gchar *at=grant->verifier;*at;at++) g_assert_true(g_ascii_isalnum(*at) || *at=='-' || *at=='_');
  g_autofree gchar *encoded=g_strconcat(challenge,"=",NULL);for(gchar *at=encoded;*at;at++) {if(*at=='-') *at='+';else if(*at=='_') *at='/';}
  gsize length=0;g_autofree guchar *digest=g_base64_decode(encoded,&length);g_assert_cmpuint(length,==,32);GString *hex=g_string_new(NULL);for(gsize i=0;i<length;i++) g_string_append_printf(hex,"%02x",digest[i]);g_autofree gchar *expected=g_compute_checksum_for_string(G_CHECKSUM_SHA256,grant->verifier,-1);g_assert_cmpstr(hex->str,==,expected);g_string_free(hex,TRUE);
  g_autoptr(CwcOAuthGrant) duplicate=cwc_oauth_request_take_grant(r,config().source_identity,&error);g_assert_null(duplicate);g_assert_nonnull(error);g_clear_error(&error);g_assert_false(cwc_oauth_request_accept(r,uri,config().source_identity,&error));g_assert_nonnull(error);
}
static void uniqueness(void) {
  g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  for(guint i=0;i<256;i++) {
    g_autoptr(CwcOAuthRequest) r=request();g_autoptr(GHashTable) fields=query(cwc_oauth_request_get_uri(r));
    const gchar *keys[]={"state","code_challenge"};for(guint k=0;k<G_N_ELEMENTS(keys);k++) {const gchar *value=g_hash_table_lookup(fields,keys[k]);g_assert_cmpuint(strlen(value),==,43);g_assert_false(g_hash_table_contains(seen,value));g_hash_table_add(seen,g_strdup(value));}
  }
}
static void bad_configs(void) {
  const gchar *invalid_https[]={"http://issuer.invalid/authorize","https:/authorize","https:///authorize","https://issuer.invalid/authorize#fragment","https://user:secret@issuer.invalid/authorize","javascript:alert(1)",NULL};
  for(guint i=0;invalid_https[i];i++) for(guint field=0;field<2;field++) {
    CwcOAuthRequestConfig c=config();if(field) c.token_uri=invalid_https[i];else c.authorization_uri=invalid_https[i];g_autoptr(GError) error=NULL;g_autoptr(CwcOAuthRequest) r=cwc_oauth_request_new(&c,&error);g_assert_null(r);g_assert_nonnull(error);
  }
  const gchar *invalid_callbacks[]={"http://callback.invalid/complete","http://localhost/complete","file:///complete","urn:ietf:wg:oauth:2.0:oob","https://user@callback.invalid/complete","https://callback.invalid/complete#fragment","https://callback.invalid/complete?state=fixed","https://callback.invalid/complete?code=fixed","https://callback.invalid/complete?account=one&account=two","https://callback.invalid/complete?client_secret=secret",NULL};
  for(guint i=0;invalid_callbacks[i];i++) {CwcOAuthRequestConfig c=config();c.redirect_uri=invalid_callbacks[i];g_autoptr(GError) error=NULL;g_autoptr(CwcOAuthRequest) r=cwc_oauth_request_new(&c,&error);g_assert_null(r);g_assert_nonnull(error);}
  for(guint field=0;field<3;field++) {CwcOAuthRequestConfig c=config();if(!field) c.provider="";else if(field==1) c.client_id=NULL;else c.source_identity="";g_autoptr(GError) error=NULL;g_autoptr(CwcOAuthRequest) r=cwc_oauth_request_new(&c,&error);g_assert_null(r);g_assert_nonnull(error);}
}
static void parameters(void) {
  const gchar *keys[]={"client_id","redirect_uri","response_type","client_secret","code","access_token","error"};
  for(guint i=0;i<G_N_ELEMENTS(keys);i++) {
    g_autoptr(GHashTable) fields=g_hash_table_new(g_str_hash,g_str_equal);g_hash_table_insert(fields,(gpointer)keys[i],"conflicting-value");CwcOAuthRequestConfig c=config();c.parameters=fields;g_autoptr(GError) error=NULL;g_autoptr(CwcOAuthRequest) r=cwc_oauth_request_new(&c,&error);g_assert_null(r);g_assert_nonnull(error);
  }
  g_autoptr(GHashTable) fields=g_hash_table_new(g_str_hash,g_str_equal);g_hash_table_insert(fields,"scope","calendar contacts");g_hash_table_insert(fields,"state","provider-default");g_hash_table_insert(fields,"code_challenge","provider-default");g_hash_table_insert(fields,"code_challenge_method","plain");g_hash_table_insert(fields,"code_verifier","provider-default");CwcOAuthRequestConfig c=config();c.parameters=fields;g_autoptr(GError) error=NULL;g_autoptr(CwcOAuthRequest) r=cwc_oauth_request_new(&c,&error);g_assert_no_error(error);g_assert_nonnull(r);g_autoptr(GHashTable) generated=query(cwc_oauth_request_get_uri(r));g_assert_cmpstr(g_hash_table_lookup(generated,"scope"),==,"calendar contacts");g_assert_cmpstr(g_hash_table_lookup(generated,"state"),!=,"provider-default");g_assert_cmpstr(g_hash_table_lookup(generated,"code_challenge_method"),==,"S256");g_assert_null(g_hash_table_lookup(generated,"code_verifier"));
  c.authorization_uri="https://issuer.invalid/authorize?client_id=other-client";g_clear_pointer(&r,cwc_oauth_request_free);r=cwc_oauth_request_new(&c,&error);g_assert_null(r);g_assert_nonnull(error);
}
static void callbacks(void) {
  const gchar *bases[]={"http://callback.invalid/complete","https://callback.invalid/complete/","https://callback.invalid/complete.evil","https://callback.invalid/complete%2f","https://callback.invalid/other/../complete","https://callback.invalid:443/complete","https://callback.invalid.evil/complete","https://user@callback.invalid/complete",NULL};
  for(guint i=0;bases[i];i++) {g_autoptr(CwcOAuthRequest) r=request();g_autoptr(GHashTable) fields=query(cwc_oauth_request_get_uri(r));g_autofree gchar *uri=g_strdup_printf("%s?account=calendar&state=%s&code=synthetic",bases[i],(gchar *)g_hash_table_lookup(fields,"state"));g_assert_false(cwc_oauth_request_is_callback(r,uri));expect_accept_failure(r,uri,config().source_identity);}
  const gchar *bad_fields[]={"code=first&code=second","c%6fde=first&code=second","code=synthetic&state=extra","code=synthetic#fragment","code=synthetic#","code=synthetic&account=calendar","code=synthetic&%73tate=extra","code=synthetic&empty","code=%00synthetic","code=synthetic%0d%0a","code=synthetic&foo=%","code=synthetic&error=access_denied","code=synthetic&error_description=secret","code=synthetic&access_token=secret","code=synthetic&id_token=secret","code=","error=",NULL};
  for(guint i=0;bad_fields[i];i++) {g_autoptr(CwcOAuthRequest) r=request();g_autofree gchar *uri=response(r,bad_fields[i]);expect_accept_failure(r,uri,config().source_identity);}
  {g_autoptr(CwcOAuthRequest) r=request();expect_accept_failure(r,"synthetic-bare-code",config().source_identity);}
  {g_autoptr(CwcOAuthRequest) r=request();expect_accept_failure(r,"https://callback.invalid/complete?account=calendar&state=wrong&code=synthetic",config().source_identity);}
  {g_autoptr(CwcOAuthRequest) r=request();expect_accept_failure(r,"https://callback.invalid/complete?account=calendar&code=synthetic",config().source_identity);}
  {g_autoptr(CwcOAuthRequest) r=request();g_autofree gchar *uri=response(r,"code=synthetic");gchar *value=strstr(uri,"account=calendar");memcpy(value,"account=changed!",16);expect_accept_failure(r,uri,config().source_identity);}
}
static void source_binding(void) {
  g_autoptr(CwcOAuthRequest) first=request(),second=request();g_autofree gchar *uri=response(first,"code=synthetic");expect_accept_failure(second,uri,config().source_identity);
  expect_accept_failure(first,uri,"another-source-or-owner");
  g_autoptr(CwcOAuthRequest) third=request();g_autofree gchar *valid=response(third,"code=synthetic");g_autoptr(GError) error=NULL;g_assert_true(cwc_oauth_request_accept(third,valid,config().source_identity,&error));g_assert_no_error(error);g_autoptr(CwcOAuthGrant) grant=cwc_oauth_request_take_grant(third,"changed-after-callback",&error);g_assert_null(grant);g_assert_nonnull(error);g_clear_error(&error);grant=cwc_oauth_request_take_grant(third,config().source_identity,&error);g_assert_null(grant);g_assert_nonnull(error);
}
static void expiry(void) {
  g_autoptr(CwcOAuthRequest) r=request();g_autofree gchar *uri=response(r,"code=synthetic");offset=11*60*G_USEC_PER_SEC;expect_accept_failure(r,uri,config().source_identity);offset=0;
  g_autoptr(CwcOAuthRequest) other=request();g_autofree gchar *valid=response(other,"code=synthetic");g_autoptr(GError) error=NULL;g_assert_true(cwc_oauth_request_accept(other,valid,config().source_identity,&error));g_assert_no_error(error);offset=11*60*G_USEC_PER_SEC;g_autoptr(CwcOAuthGrant) grant=cwc_oauth_request_take_grant(other,config().source_identity,&error);offset=0;g_assert_null(grant);g_assert_nonnull(error);
}
static void denial_and_cancel(void) {
  g_autoptr(CwcOAuthRequest) r=request();g_autofree gchar *uri=response(r,"error=access_denied&error_description=synthetic-secret");g_autoptr(GError) error=NULL;g_assert_false(cwc_oauth_request_accept(r,uri,config().source_identity,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_assert_null(strstr(error->message,"synthetic-secret"));g_clear_error(&error);
  g_autoptr(CwcOAuthRequest) cancelled=request();g_autofree gchar *valid=response(cancelled,"code=synthetic");cwc_oauth_request_cancel(cancelled);expect_accept_failure(cancelled,valid,config().source_identity);
  g_autoptr(CwcOAuthRequest) accepted=request();g_autofree gchar *ready=response(accepted,"code=synthetic");g_assert_true(cwc_oauth_request_accept(accepted,ready,config().source_identity,&error));g_assert_no_error(error);cwc_oauth_request_cancel(accepted);g_autoptr(CwcOAuthGrant) grant=cwc_oauth_request_take_grant(accepted,config().source_identity,&error);g_assert_null(grant);g_assert_nonnull(error);
}
static gint consumed;
static gpointer consume(gpointer data) {g_autoptr(GError) error=NULL;g_autoptr(CwcOAuthGrant) grant=cwc_oauth_request_take_grant(data,config().source_identity,&error);if(grant) {g_assert_no_error(error);g_atomic_int_inc(&consumed);} else g_assert_nonnull(error);return NULL;}
static void concurrent(void) {g_autoptr(CwcOAuthRequest) r=request();g_autofree gchar *uri=response(r,"code=synthetic");g_autoptr(GError) error=NULL;g_assert_true(cwc_oauth_request_accept(r,uri,config().source_identity,&error));g_assert_no_error(error);GThread *threads[16];for(guint i=0;i<G_N_ELEMENTS(threads);i++) threads[i]=g_thread_new("grant-consumer",consume,r);for(guint i=0;i<G_N_ELEMENTS(threads);i++) g_thread_join(threads[i]);g_assert_cmpint(consumed,==,1);}
static void invalid_order(void) {
  g_autoptr(CwcOAuthRequest) early=request();g_autofree gchar *callback=response(early,"code=synthetic");g_autoptr(GError) error=NULL;
  g_autoptr(CwcOAuthGrant) grant=cwc_oauth_request_take_grant(early,config().source_identity,&error);g_assert_null(grant);g_assert_nonnull(error);g_clear_error(&error);expect_accept_failure(early,callback,config().source_identity);
  g_autoptr(CwcOAuthRequest) duplicate=request();g_autofree gchar *valid=response(duplicate,"code=synthetic");g_assert_true(cwc_oauth_request_accept(duplicate,valid,config().source_identity,&error));g_assert_no_error(error);expect_accept_failure(duplicate,valid,config().source_identity);
}
static void native_callbacks(void) {
  const gchar *callbacks[]={"http://127.0.0.1:12345/callback","http://[::1]:12345/callback","com.example.calendar:/oauth2redirect",NULL};
  for(guint i=0;callbacks[i];i++) {CwcOAuthRequestConfig c=config();c.redirect_uri=callbacks[i];g_autoptr(GError) error=NULL;g_autoptr(CwcOAuthRequest) r=cwc_oauth_request_new(&c,&error);g_assert_no_error(error);g_assert_nonnull(r);g_autoptr(GHashTable) fields=query(cwc_oauth_request_get_uri(r));g_autofree gchar *uri=g_strdup_printf("%s?state=%s&code=synthetic",callbacks[i],(gchar *)g_hash_table_lookup(fields,"state"));g_assert_true(cwc_oauth_request_accept(r,uri,c.source_identity,&error));g_assert_no_error(error);g_autoptr(CwcOAuthGrant) grant=cwc_oauth_request_take_grant(r,c.source_identity,&error);g_assert_no_error(error);g_assert_nonnull(grant);g_assert_cmpstr(grant->redirect_uri,==,callbacks[i]);}
}
int main(int argc,char **argv) {
  g_test_init(&argc,&argv,NULL);
  if(g_getenv("CWC_TEST_LOCALEDIR")) {g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain(GETTEXT_PACKAGE,g_getenv("CWC_TEST_LOCALEDIR"));bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");g_assert_cmpstr(g_dgettext(GETTEXT_PACKAGE,"The OAuth response has an unexpected callback address"),==,"OAuth 响应中的回调地址与预期不符");}
  g_test_add_func("/oauth-request/pkce-and-single-use",pkce);g_test_add_func("/oauth-request/unique-transactions",uniqueness);g_test_add_func("/oauth-request/provider-configuration",bad_configs);g_test_add_func("/oauth-request/provider-parameters",parameters);g_test_add_func("/oauth-request/exact-callback-and-fields",callbacks);g_test_add_func("/oauth-request/source-and-transaction-binding",source_binding);g_test_add_func("/oauth-request/expiration",expiry);g_test_add_func("/oauth-request/denial-and-cancellation",denial_and_cancel);g_test_add_func("/oauth-request/concurrent-single-use",concurrent);g_test_add_func("/oauth-request/native-callbacks",native_callbacks);g_test_add_func("/oauth-request/invalid-call-order",invalid_order);return g_test_run();
}
