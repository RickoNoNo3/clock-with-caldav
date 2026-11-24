/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/proxy.h"
#include <glib/gi18n-lib.h>
static GMutex source_mutex;
GMutex *cwc_proxy_source_mutex(void) {return &source_mutex;}
#define PROXY_EXTENSION "Clock with CalDAV Proxy"
typedef struct { ESourceExtension parent; gboolean follow_parent,managed,override_parent; } CwcProxyPolicy;
typedef struct { ESourceExtensionClass parent; } CwcProxyPolicyClass;
G_DEFINE_TYPE(CwcProxyPolicy,cwc_proxy_policy,E_TYPE_SOURCE_EXTENSION)
static void policy_get(GObject *object,guint id,GValue *value,GParamSpec *spec) {
  if(id!=1 && id!=2 && id!=3) {G_OBJECT_WARN_INVALID_PROPERTY_ID(object,id,spec);return;}
  e_source_extension_property_lock(E_SOURCE_EXTENSION(object));g_value_set_boolean(value,id==1 ? ((CwcProxyPolicy *)object)->follow_parent:id==2 ? ((CwcProxyPolicy *)object)->managed:((CwcProxyPolicy *)object)->override_parent);e_source_extension_property_unlock(E_SOURCE_EXTENSION(object));
}
static void policy_set(GObject *object,guint id,const GValue *value,GParamSpec *spec) {
  if(id!=1 && id!=2 && id!=3) {G_OBJECT_WARN_INVALID_PROPERTY_ID(object,id,spec);return;}
  e_source_extension_property_lock(E_SOURCE_EXTENSION(object));if(id==1) ((CwcProxyPolicy *)object)->follow_parent=g_value_get_boolean(value);else if(id==2) ((CwcProxyPolicy *)object)->managed=g_value_get_boolean(value);else ((CwcProxyPolicy *)object)->override_parent=g_value_get_boolean(value);e_source_extension_property_unlock(E_SOURCE_EXTENSION(object));
}
static void cwc_proxy_policy_class_init(CwcProxyPolicyClass *klass) {
  GObjectClass *object=G_OBJECT_CLASS(klass);object->get_property=policy_get;object->set_property=policy_set;
  E_SOURCE_EXTENSION_CLASS(klass)->name=PROXY_EXTENSION;
  g_object_class_install_property(object,1,g_param_spec_boolean("follow-parent","Follow parent","Use the account proxy",TRUE,G_PARAM_READWRITE|G_PARAM_STATIC_STRINGS|E_SOURCE_PARAM_SETTING));
  g_object_class_install_property(object,2,g_param_spec_boolean("managed","Managed","Proxy inheritance configured by the application",FALSE,G_PARAM_READWRITE|G_PARAM_STATIC_STRINGS|E_SOURCE_PARAM_SETTING));
  g_object_class_install_property(object,3,g_param_spec_boolean("override-parent","Override parent","Explicit inheritance selection",FALSE,G_PARAM_READWRITE|G_PARAM_STATIC_STRINGS|E_SOURCE_PARAM_SETTING));
}
static void cwc_proxy_policy_init(CwcProxyPolicy *self) {self->follow_parent=TRUE;}
static ESource *proxy_parent(ESourceRegistry *registry,ESource *source) {
  g_autoptr(GHashTable) seen=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
  g_autoptr(ESource) current=g_object_ref(source);
  while(current && g_hash_table_add(seen,e_source_dup_uid(current))) {
    g_autofree gchar *uid=e_source_dup_parent(current);g_clear_object(&current);
    if(uid) current=e_source_registry_ref_source(registry,uid);
    if(current && e_source_has_extension(current,E_SOURCE_EXTENSION_COLLECTION) && e_source_has_extension(current,E_SOURCE_EXTENSION_AUTHENTICATION)) return g_steal_pointer(&current);
  }
  return NULL;
}
static gboolean follows_parent(ESourceRegistry *registry,ESource *source,ESource *parent) {
  if(!parent) return FALSE;
  g_type_ensure(cwc_proxy_policy_get_type());
  if(e_source_has_extension(source,PROXY_EXTENSION)) {
    gboolean follow=TRUE,configured=FALSE;g_object_get(e_source_get_extension(source,PROXY_EXTENSION),"follow-parent",&follow,"override-parent",&configured,NULL);if(configured) return follow;
  }
  gboolean managed=FALSE;
  if(e_source_has_extension(parent,PROXY_EXTENSION)) g_object_get(e_source_get_extension(parent,PROXY_EXTENSION),"managed",&managed,NULL);
  if(!managed) return FALSE;
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION),*parent_auth=e_source_get_extension(parent,E_SOURCE_EXTENSION_AUTHENTICATION);
  const gchar *uid=e_source_authentication_get_proxy_uid(auth);
  g_autoptr(ESource) system=e_source_registry_ref_builtin_proxy(registry);
  return uid && ((!g_strcmp0(uid,e_source_authentication_get_proxy_uid(parent_auth))) || (system && !g_strcmp0(uid,e_source_get_uid(system))));
}
static void set_follow(ESource *source,gboolean follow) {
  g_type_ensure(cwc_proxy_policy_get_type());g_object_set(e_source_get_extension(source,PROXY_EXTENSION),"follow-parent",follow,"override-parent",TRUE,NULL);
}
void cwc_proxy_settings_clear(CwcProxySettings *s) {
  g_free(s->uid); g_free(s->http_host); g_free(s->https_host); g_free(s->socks_host); g_free(s->pac_url); g_free(s->ignore_hosts);
  memset(s,0,sizeof *s);
}
void cwc_proxy_settings_read(ESourceRegistry *registry, ESource *source, CwcProxySettings *s) {
  g_type_ensure(cwc_proxy_policy_get_type());s->policy_follow=TRUE;
  if(e_source_has_extension(source,PROXY_EXTENSION)) g_object_get(e_source_get_extension(source,PROXY_EXTENSION),"managed",&s->policy_managed,"follow-parent",&s->policy_follow,"override-parent",&s->policy_override,NULL);
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);
  s->uid=e_source_authentication_dup_proxy_uid(auth);
  g_autoptr(ESource) system=e_source_registry_ref_builtin_proxy(registry);
  s->mode=!s->uid || !*s->uid ? CWC_PROXY_DIRECT:system && !g_strcmp0(s->uid,e_source_get_uid(system)) ? CWC_PROXY_SYSTEM:CWC_PROXY_KEEP;
  g_autoptr(ESource) parent=proxy_parent(registry,source);s->can_inherit=parent!=NULL;
  if(follows_parent(registry,source,parent)) {s->mode=CWC_PROXY_INHERIT;return;}
  s->http_port=8080; s->https_port=8080; s->socks_port=1080;
  if(g_strcmp0(s->uid,e_source_get_uid(source)) || !e_source_has_extension(source,E_SOURCE_EXTENSION_PROXY)) return;
  ESourceProxy *proxy=e_source_get_extension(source,E_SOURCE_EXTENSION_PROXY);
  /* Existing authenticated profiles retain all of their original properties. */
  if(e_source_proxy_get_http_use_auth(proxy)) { s->mode=CWC_PROXY_KEEP; return; }
  switch(e_source_proxy_get_method(proxy)) {
    case E_PROXY_METHOD_DEFAULT:s->mode=CWC_PROXY_SYSTEM;break;
    case E_PROXY_METHOD_NONE:s->mode=CWC_PROXY_DIRECT;break;
    case E_PROXY_METHOD_MANUAL:s->mode=CWC_PROXY_MANUAL;break;
    case E_PROXY_METHOD_AUTO:s->mode=CWC_PROXY_AUTO;break;
    default:s->mode=CWC_PROXY_KEEP;return;
  }
  s->http_host=e_source_proxy_dup_http_host(proxy); s->http_port=e_source_proxy_get_http_port(proxy);
  s->https_host=e_source_proxy_dup_https_host(proxy); s->https_port=e_source_proxy_get_https_port(proxy);
  s->socks_host=e_source_proxy_dup_socks_host(proxy); s->socks_port=e_source_proxy_get_socks_port(proxy);
  s->pac_url=e_source_proxy_dup_autoconfig_url(proxy);
  g_auto(GStrv) ignore=e_source_proxy_dup_ignore_hosts(proxy); s->ignore_hosts=ignore ? g_strjoinv(", ",ignore):NULL;
}
static gboolean host_valid(const gchar *host,guint port) {
  if(!host || !*host) return TRUE;
  if(port<1 || port>65535 || strpbrk(host," /\\\t\r\n@?#")) return FALSE;
  g_autofree gchar *unbracketed=host[0]=='[' && host[strlen(host)-1]==']' ? g_strndup(host+1,strlen(host)-2):g_strdup(host);
  g_autoptr(GInetAddress) address=g_inet_address_new_from_string(unbracketed);
  if(address) return TRUE;
  if(strchr(host,':') || strchr(host,'[') || strchr(host,']')) return FALSE;
  g_autofree gchar *ascii=g_hostname_to_ascii(host);
  if(!ascii || !*ascii) return FALSE;
  for(const gchar *p=ascii;*p;p++) if(!g_ascii_isalnum(*p) && *p!='-' && *p!='.' && *p!='_') return FALSE;
  return TRUE;
}
gboolean cwc_proxy_settings_validate(const CwcProxySettings *s,GError **error) {
  if(s->mode< CWC_PROXY_KEEP || s->mode>CWC_PROXY_INHERIT) goto invalid;
  if(s->mode==CWC_PROXY_INHERIT && !s->can_inherit) goto invalid;
  if(s->mode==CWC_PROXY_MANUAL) {
    if((!s->http_host || !*s->http_host) && (!s->https_host || !*s->https_host) && (!s->socks_host || !*s->socks_host)) goto invalid;
    if(!host_valid(s->http_host,s->http_port) || !host_valid(s->https_host,s->https_port) || !host_valid(s->socks_host,s->socks_port)) goto invalid;
    if(s->ignore_hosts && strpbrk(s->ignore_hosts,"\r\n")) goto invalid;
  }
  if(s->mode==CWC_PROXY_AUTO) {
    if(!s->pac_url || !*s->pac_url || strpbrk(s->pac_url,"\r\n")) goto invalid;
    g_autofree gchar *scheme=g_uri_parse_scheme(s->pac_url);
    if(!scheme || (g_ascii_strcasecmp(scheme,"http") && g_ascii_strcasecmp(scheme,"https") && g_ascii_strcasecmp(scheme,"file"))) goto invalid;
    if(g_ascii_strcasecmp(scheme,"file")) {
      g_autoptr(ESource) check=cwc_dav_source("PAC",s->pac_url,NULL,NULL); if(!check) goto invalid;
    } else {
      g_autofree gchar *host=NULL,*file=g_filename_from_uri(s->pac_url,&host,NULL);
      if(!file || (host && *host && g_ascii_strcasecmp(host,"localhost"))) goto invalid;
    }
  }
  return TRUE;
invalid:
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT,_("Enter valid proxy hosts and ports, or a valid HTTP, HTTPS or file PAC address")); return FALSE;
}
static gchar *proxy_host(const gchar *host) {
  if(!host || !*host) return g_strdup("");
  g_autoptr(GInetAddress) address=g_inet_address_new_from_string(host);
  if(address && g_inet_address_get_family(address)==G_SOCKET_FAMILY_IPV6) return g_strdup_printf("[%s]",host);
  return host[0]=='[' ? g_strdup(host):g_hostname_to_ascii(host);
}
void cwc_proxy_settings_apply(ESourceRegistry *registry,ESource *source,const CwcProxySettings *s) {
  ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION);
  g_autoptr(ESource) parent=proxy_parent(registry,source);
  if(e_source_has_extension(source,E_SOURCE_EXTENSION_COLLECTION) && s->mode!=CWC_PROXY_KEEP) {
    g_type_ensure(cwc_proxy_policy_get_type());g_object_set(e_source_get_extension(source,PROXY_EXTENSION),"managed",TRUE,NULL);
  }
  if(s->mode==CWC_PROXY_INHERIT && parent) {
    set_follow(source,TRUE);ESourceAuthentication *parent_auth=e_source_get_extension(parent,E_SOURCE_EXTENSION_AUTHENTICATION);
    e_source_authentication_set_proxy_uid(auth,e_source_authentication_get_proxy_uid(parent_auth));return;
  }
  if(parent && s->mode!=CWC_PROXY_KEEP) set_follow(source,FALSE);
  if(s->mode==CWC_PROXY_KEEP) { e_source_authentication_set_proxy_uid(auth,s->uid); return; }
  if(s->mode==CWC_PROXY_SYSTEM) {
    g_autoptr(ESource) system=e_source_registry_ref_builtin_proxy(registry);
    e_source_authentication_set_proxy_uid(auth,system ? e_source_get_uid(system):NULL); return;
  }
  /* Co-locating the proxy extension makes the settings and reference one atomic
   * source write. Removing the account also removes its private proxy profile. */
  ESourceProxy *proxy=e_source_get_extension(source,E_SOURCE_EXTENSION_PROXY);
  e_source_proxy_set_method(proxy,s->mode==CWC_PROXY_DIRECT ? E_PROXY_METHOD_NONE:s->mode==CWC_PROXY_AUTO ? E_PROXY_METHOD_AUTO:E_PROXY_METHOD_MANUAL);
  if(s->mode==CWC_PROXY_MANUAL) {
    g_autofree gchar *http=proxy_host(s->http_host),*https=proxy_host(s->https_host),*socks=proxy_host(s->socks_host);
    e_source_proxy_set_http_host(proxy,http); e_source_proxy_set_http_port(proxy,s->http_port);
    e_source_proxy_set_https_host(proxy,https); e_source_proxy_set_https_port(proxy,s->https_port);
    e_source_proxy_set_socks_host(proxy,socks); e_source_proxy_set_socks_port(proxy,s->socks_port);
    e_source_proxy_set_http_use_auth(proxy,FALSE);
    g_auto(GStrv) parts=g_strsplit(s->ignore_hosts ?: "",",",-1);
    g_autoptr(GPtrArray) ignore=g_ptr_array_new();
    for(guint i=0;parts[i];i++) { g_strstrip(parts[i]); if(*parts[i]) g_ptr_array_add(ignore,parts[i]); }
    g_ptr_array_add(ignore,NULL); e_source_proxy_set_ignore_hosts(proxy,(const gchar * const *)ignore->pdata);
  } else if(s->mode==CWC_PROXY_AUTO) e_source_proxy_set_autoconfig_url(proxy,s->pac_url);
  e_source_authentication_set_proxy_uid(auth,e_source_get_uid(source));
}
void cwc_proxy_settings_restore_policy(ESource *source,const CwcProxySettings *s) {
  g_type_ensure(cwc_proxy_policy_get_type());
  g_object_set(e_source_get_extension(source,PROXY_EXTENSION),"managed",s->policy_managed,"follow-parent",s->policy_follow,"override-parent",s->policy_override,NULL);
}
GProxyResolver *cwc_proxy_ref_resolver(ESourceRegistry *registry,ESource *source,GError **error) {
  g_autoptr(ESource) auth_source=e_source_registry_find_extension(registry,source,E_SOURCE_EXTENSION_AUTHENTICATION);
  if(!auth_source) return g_simple_proxy_resolver_new(NULL,NULL);
  g_autoptr(ESource) parent=proxy_parent(registry,auth_source);
  if(follows_parent(registry,auth_source,parent)) g_set_object(&auth_source,parent);
  ESourceAuthentication *auth=e_source_get_extension(auth_source,E_SOURCE_EXTENSION_AUTHENTICATION);
  g_autofree gchar *uid=e_source_authentication_dup_proxy_uid(auth);
  if(!uid || !*uid) return g_simple_proxy_resolver_new(NULL,NULL);
  g_autoptr(ESource) proxy=!g_strcmp0(uid,e_source_get_uid(source)) ? g_object_ref(source):e_source_registry_ref_source(registry,uid);
  if(!proxy || !g_proxy_resolver_is_supported(G_PROXY_RESOLVER(proxy))) {
    g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND,_("The selected proxy profile is unavailable; choose a proxy in the account settings")); return NULL;
  }
  return g_object_ref(G_PROXY_RESOLVER(proxy));
}

gboolean cwc_proxy_configure_session(SoupSession *session,ESourceRegistry *registry,ESource *source,GError **error) {
  if(!registry || !source || !e_source_has_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND)) return TRUE;
  g_autoptr(GProxyResolver) resolver=cwc_proxy_ref_resolver(registry,source,error);if(!resolver) return FALSE;
  g_object_set(session,"proxy-resolver",resolver,"timeout",cwc_source_timeout_get(source),NULL);return TRUE;
}

struct _CwcProxySync {GObject parent;ESourceRegistry *registry;GCancellable *cancel;guint timer;gboolean running,dirty,stopped;};
G_DEFINE_TYPE(CwcProxySync,cwc_proxy_sync,G_TYPE_OBJECT)
typedef struct {ESourceRegistry *registry;GWeakRef owner;} ProxyWork;
static void proxy_work_free(gpointer data) {ProxyWork *w=data;g_object_unref(w->registry);g_weak_ref_clear(&w->owner);g_free(w);}
static void sync_worker(GTask *task,gpointer object G_GNUC_UNUSED,gpointer data,GCancellable *cancel) {
  ProxyWork *w=data;g_autoptr(GError) error=NULL;
  g_autoptr(GMutexLocker) lock=g_mutex_locker_new(cwc_proxy_source_mutex());
  GList *sources=e_source_registry_list_sources(w->registry,E_SOURCE_EXTENSION_WEBDAV_BACKEND);
  for(GList *it=sources;it && !error;it=it->next) {
    ESource *source=it->data;g_autoptr(ESource) parent=proxy_parent(w->registry,source);
    if(!e_source_get_writable(source) || !follows_parent(w->registry,source,parent)) continue;
    ESourceAuthentication *auth=e_source_get_extension(source,E_SOURCE_EXTENSION_AUTHENTICATION),*parent_auth=e_source_get_extension(parent,E_SOURCE_EXTENSION_AUTHENTICATION);
    g_autofree gchar *old=e_source_authentication_dup_proxy_uid(auth),*desired=e_source_authentication_dup_proxy_uid(parent_auth);
    if(!g_strcmp0(old,desired)) continue;
    set_follow(source,TRUE);e_source_authentication_set_proxy_uid(auth,desired);
    if(!e_source_write_sync(source,cancel,&error)) e_source_authentication_set_proxy_uid(auth,old);
  }
  g_list_free_full(sources,g_object_unref);
  if(!error) g_cancellable_set_error_if_cancelled(cancel,&error);
  if(error) g_task_return_error(task,g_steal_pointer(&error));else g_task_return_boolean(task,TRUE);
}
static gboolean sync_start(gpointer);
static void sync_schedule(CwcProxySync *self,guint delay) {
  self->dirty=TRUE;if(!self->stopped && !self->running && !self->timer) self->timer=g_timeout_add(delay,sync_start,self);
}
static void sync_changed(ESourceRegistry *registry G_GNUC_UNUSED,ESource *source G_GNUC_UNUSED,CwcProxySync *self) {sync_schedule(self,100);}
static void sync_done(GObject *object G_GNUC_UNUSED,GAsyncResult *result,gpointer data G_GNUC_UNUSED) {
  ProxyWork *w=g_task_get_task_data(G_TASK(result));g_autoptr(CwcProxySync) self=g_weak_ref_get(&w->owner);g_autoptr(GError) error=NULL;
  gboolean ok=g_task_propagate_boolean(G_TASK(result),&error);if(!self || self->stopped) return;
  self->running=FALSE;if(!ok) sync_schedule(self,2000);else if(self->dirty) sync_schedule(self,100);
}
static gboolean sync_start(gpointer data) {
  CwcProxySync *self=data;self->timer=0;if(self->stopped || self->running) return G_SOURCE_REMOVE;
  self->running=TRUE;self->dirty=FALSE;ProxyWork *w=g_new0(ProxyWork,1);w->registry=g_object_ref(self->registry);g_weak_ref_init(&w->owner,self);
  g_autoptr(GTask) task=g_task_new(NULL,self->cancel,sync_done,NULL);g_task_set_task_data(task,w,proxy_work_free);g_task_run_in_thread(task,sync_worker);return G_SOURCE_REMOVE;
}
static void sync_dispose(GObject *object) {
  CwcProxySync *self=CWC_PROXY_SYNC(object);self->stopped=TRUE;if(self->timer) {g_source_remove(self->timer);self->timer=0;}
  if(self->cancel) g_cancellable_cancel(self->cancel);
  if(self->registry) g_signal_handlers_disconnect_by_data(self->registry,self);
  g_clear_object(&self->registry);g_clear_object(&self->cancel);G_OBJECT_CLASS(cwc_proxy_sync_parent_class)->dispose(object);
}
static void cwc_proxy_sync_class_init(CwcProxySyncClass *klass) {G_OBJECT_CLASS(klass)->dispose=sync_dispose;}
static void cwc_proxy_sync_init(CwcProxySync *self) {self->cancel=g_cancellable_new();}
CwcProxySync *cwc_proxy_sync_new(ESourceRegistry *registry) {
  CwcProxySync *self=g_object_new(CWC_TYPE_PROXY_SYNC,NULL);self->registry=g_object_ref(registry);
  const gchar *signals[]={"source-added","source-changed","source-removed"};
  for(guint i=0;i<G_N_ELEMENTS(signals);i++) g_signal_connect(registry,signals[i],G_CALLBACK(sync_changed),self);
  sync_schedule(self,1);return self;
}
