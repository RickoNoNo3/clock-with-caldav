/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "screenshot.h"
#include <libintl.h>
#include <locale.h>
#include <glib/gstdio.h>
#include "backends/attachment.h"
#include "app/source-properties.h"
#include "app/proxy-editor.h"
#include "backends/dav-collections.h"
static void pump(void) { while(g_main_context_iteration(NULL,FALSE)); }
static GtkWidget *named(GtkWidget *w,const gchar *name) {
  if(!g_strcmp0(gtk_widget_get_name(w),name)) return w;
  if(GTK_IS_CONTAINER(w)) { GList *children=gtk_container_get_children(GTK_CONTAINER(w)); GtkWidget *found=NULL;
    for(GList *it=children;it && !found;it=it->next) found=named(it->data,name);
    g_list_free(children); if(found) return found; }
  return NULL;
}
static GtkWidget *widget(GtkWidget *root,const gchar *name) { GtkWidget *w=named(root,name); g_assert_nonnull(w); return w; }
static guint requests(void) {
  g_autofree gchar *text=NULL; if(!g_file_get_contents(g_getenv("CWC_TEST_PROXY_LOG"),&text,NULL,NULL)) return 0;
  guint n=0; for(gchar *p=text;*p;p++) if(*p=='\n') n++; return n;
}
static void lookup(ESourceRegistry *registry,ESource *source,const gchar *url,const gchar *expected) {
  g_autoptr(GError) error=NULL; g_autoptr(GProxyResolver) resolver=cwc_proxy_ref_resolver(registry,source,&error); g_assert_no_error(error); g_assert_nonnull(resolver);
  g_auto(GStrv) proxies=g_proxy_resolver_lookup(resolver,url,NULL,&error); g_assert_no_error(error); g_assert_nonnull(proxies); g_assert_cmpstr(proxies[0],==,expected);
}
static void settings_and_requests(void) {
  g_autoptr(GError) error=NULL; g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error); g_assert_no_error(error);
  const gchar *url=g_getenv("CWC_TEST_DAV_URL"),*user=g_getenv("CWC_TEST_DAV_USER"),*password=g_getenv("CWC_TEST_DAV_PASSWORD");
  guint port=g_ascii_strtoull(g_getenv("CWC_TEST_PROXY_PORT"),NULL,10);
  CwcProxySettings proxy={.mode=CWC_PROXY_MANUAL,.http_host="127.0.0.1",.http_port=port,.https_host="https.proxy.invalid",.https_port=8443,.socks_host="::1",.socks_port=1080,.ignore_hosts="example.test, 192.0.2.0/24"};
  g_assert_true(cwc_proxy_settings_validate(&proxy,&error)); g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_dav(registry,"Proxy fixture",url,user,password,NULL,&error);g_assert_no_error(error);g_assert_nonnull(source);
  g_autofree gchar *source_uid=e_source_dup_uid(source);g_clear_object(&source);source=e_source_registry_ref_source(registry,source_uid);g_assert_nonnull(source);
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  cwc_proxy_settings_clear(&settings->proxy);
  settings->proxy=proxy;
  /* Settings own copies while the input fixture uses immutable strings. */
  settings->proxy.http_host=g_strdup(proxy.http_host);settings->proxy.https_host=g_strdup(proxy.https_host);settings->proxy.socks_host=g_strdup(proxy.socks_host);settings->proxy.ignore_hosts=g_strdup(proxy.ignore_hosts);
  gboolean saved_settings=cwc_source_settings_save(registry,source,settings,NULL,&error);g_assert_no_error(error);g_assert_true(saved_settings);
  g_autofree gchar *http=g_strdup_printf("http://127.0.0.1:%u",port);
  lookup(registry,source,url,http);lookup(registry,source,"https://calendar.test/","http://https.proxy.invalid:8443");
  lookup(registry,source,"http://example.test/","direct://");lookup(registry,source,"http://192.0.2.8/","direct://");
  g_autoptr(ESourceRegistry) fresh=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) registered=e_source_registry_ref_source(fresh,e_source_get_uid(source));g_assert_nonnull(registered);
  g_autoptr(CwcSourceSettings) reread=cwc_source_settings_read(fresh,registered);
  g_assert_cmpint(reread->proxy.mode,==,CWC_PROXY_MANUAL);g_assert_cmpstr(reread->proxy.http_host,==,"127.0.0.1");g_assert_cmpuint(reread->proxy.http_port,==,port);
  guint before=requests();
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(fresh,registered,NULL,&error);g_assert_no_error(error);g_assert_nonnull(session);
  g_autoptr(CwcHttpMessage) request=e_webdav_session_new_message(session,"OPTIONS",url,&error);g_assert_no_error(error);
  g_autoptr(GByteArray) response=e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session),request,NULL,&error);g_assert_no_error(error);g_assert_nonnull(response);g_assert_cmpuint(requests(),>,before);
  before=requests();g_autoptr(GPtrArray) found=cwc_account_discover_with_proxy(url,user,password,&proxy,NULL,&error);g_assert_no_error(error);g_assert_nonnull(found);g_assert_cmpuint(found->len,>,0);g_assert_cmpuint(requests(),>,before);
  /* EDS checks origin reachability separately from its HTTP proxy resolver. */
  g_free(reread->url);reread->url=g_strdup(g_getenv("CWC_TEST_PROXY_ORIGIN"));
  gboolean moved=cwc_source_settings_save(fresh,registered,reread,NULL,&error);g_assert_no_error(error);g_assert_true(moved);
  before=requests();g_autofree gchar *download_dir=g_dir_make_tmp("cwc-proxy-download-XXXXXX",&error);g_assert_no_error(error);
  g_autofree gchar *download_path=g_build_filename(download_dir,"attachment.bin",NULL);g_autoptr(GFile) download_file=g_file_new_for_path(download_path);
  g_autoptr(ICalProperty) attachment=cwc_attachment_link(NULL,"http://cwc-proxy.invalid/__cwc_public_attachment",NULL,NULL,&error);g_assert_no_error(error);
  g_assert_true(cwc_attachment_save_file(fresh,registered,attachment,download_file,NULL,&error));g_assert_no_error(error);g_assert_cmpuint(requests(),>,before);
  g_autofree gchar *downloaded=NULL;g_assert_true(g_file_get_contents(download_path,&downloaded,NULL,&error));g_assert_no_error(error);g_assert_cmpstr(downloaded,==,"proxy attachment bytes");
  g_assert_cmpint(g_remove(download_path),==,0);g_assert_cmpint(g_rmdir(download_dir),==,0);
  before=requests();g_autoptr(ECalClient) client=cwc_calendar_connect(registered,NULL,&error);g_assert_no_error(error);g_assert_nonnull(client);
  g_autoptr(ICalComponent) event=i_cal_component_new(I_CAL_VEVENT_COMPONENT);i_cal_component_set_uid(event,"cwc-proxy-event");i_cal_component_set_summary(event,"Proxy persisted ✓");
  g_autoptr(ICalTime) start=i_cal_time_new_from_string("20261201T090000Z"),end=i_cal_time_new_from_string("20261201T100000Z");i_cal_component_set_dtstart(event,start);i_cal_component_set_dtend(event,end);
  g_autofree gchar *uid=NULL;g_assert_true(e_cal_client_create_object_sync(client,event,E_CAL_OPERATION_FLAG_NONE,&uid,NULL,&error));g_assert_no_error(error);
  gint64 upload_deadline=g_get_monotonic_time()+15*G_USEC_PER_SEC;gboolean uploaded=FALSE;
  while(g_get_monotonic_time()<upload_deadline && !uploaded) {
    g_autofree gchar *log=NULL;g_file_get_contents(g_getenv("CWC_TEST_PROXY_LOG"),&log,NULL,NULL);
    if(log) { g_auto(GStrv) lines=g_strsplit(log,"\n",-1);for(guint i=0;lines[i];i++) if(g_str_has_prefix(lines[i],"PUT ") && strstr(lines[i],"cwc-proxy-event")) uploaded=TRUE; }
    if(!uploaded) g_usleep(10000);
  }
  g_assert_true(uploaded);g_assert_cmpuint(requests(),>,before);
  g_autoptr(ICalComponent) actual=NULL;g_assert_true(e_cal_client_get_object_sync(client,uid,NULL,&actual,NULL,&error));g_assert_no_error(error);g_assert_cmpstr(i_cal_component_get_summary(actual),==,"Proxy persisted ✓");
  g_assert_true(cwc_calendar_remove(client,actual,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  g_autoptr(CwcProxySync) sync=cwc_proxy_sync_new(fresh);
  before=requests();
  g_autoptr(ESource) account=cwc_account_create_with_proxy(fresh,"Proxy account",g_getenv("CWC_TEST_PROXY_ORIGIN"),user,password,&proxy,NULL,&error);g_assert_no_error(error);g_assert_nonnull(account);
  g_autoptr(ESource) child=NULL;gint64 deadline=g_get_monotonic_time()+15*G_USEC_PER_SEC;
  while(!child && g_get_monotonic_time()<deadline) {
    GList *sources=e_source_registry_list_sources(fresh,E_SOURCE_EXTENSION_CALENDAR);
    for(GList *it=sources;it && !child;it=it->next) if(!g_strcmp0(e_source_get_parent(it->data),e_source_get_uid(account))) child=g_object_ref(it->data);
    g_list_free_full(sources,g_object_unref);if(!child) {pump();g_usleep(10000);}
  }
  g_assert_nonnull(child);g_assert_cmpuint(requests(),>,before);
  deadline=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(g_strcmp0(e_source_authentication_get_proxy_uid(e_source_get_extension(child,E_SOURCE_EXTENSION_AUTHENTICATION)),e_source_get_uid(account)) && g_get_monotonic_time()<deadline) {pump();g_usleep(10000);}
  ESourceAuthentication *child_auth=e_source_get_extension(child,E_SOURCE_EXTENSION_AUTHENTICATION);
  g_assert_cmpstr(e_source_authentication_get_proxy_uid(child_auth),==,e_source_get_uid(account));
  lookup(fresh,child,url,http);
  g_autoptr(EWebDAVSession) child_session=cwc_dav_session_open(fresh,child,NULL,&error);g_assert_no_error(error);g_assert_nonnull(child_session);
  g_autoptr(CwcSourceSettings) child_settings=cwc_source_settings_read(fresh,child);
  g_assert_cmpint(child_settings->proxy.mode,==,CWC_PROXY_INHERIT);
  cwc_proxy_settings_clear(&child_settings->proxy);child_settings->proxy.mode=CWC_PROXY_DIRECT;
  g_assert_true(cwc_source_settings_save(fresh,child,child_settings,NULL,&error));g_assert_no_error(error);
  g_autoptr(CwcSourceSettings) account_settings=cwc_source_settings_read(fresh,account);
  cwc_proxy_settings_clear(&account_settings->proxy);account_settings->proxy.mode=CWC_PROXY_SYSTEM;
  g_assert_true(cwc_source_settings_save(fresh,account,account_settings,NULL,&error));g_assert_no_error(error);
  deadline=g_get_monotonic_time()+400000;while(g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}
  lookup(fresh,child,url,"direct://");g_assert_cmpstr(e_source_authentication_get_proxy_uid(child_auth),==,e_source_get_uid(child));
  child_settings->proxy.mode=CWC_PROXY_INHERIT;
  g_assert_true(cwc_source_settings_save(fresh,child,child_settings,NULL,&error));g_assert_no_error(error);
  account_settings->proxy.mode=CWC_PROXY_DIRECT;
  g_assert_true(cwc_source_settings_save(fresh,account,account_settings,NULL,&error));g_assert_no_error(error);
  deadline=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(g_strcmp0(e_source_authentication_get_proxy_uid(child_auth),e_source_get_uid(account)) && g_get_monotonic_time()<deadline) {pump();g_usleep(10000);}
  g_assert_cmpstr(e_source_authentication_get_proxy_uid(child_auth),==,e_source_get_uid(account));lookup(fresh,child,url,"direct://");
  g_assert_true(e_source_remove_sync(account,NULL,&error));g_assert_no_error(error);
  g_autoptr(ESource) foreign=cwc_account_create(fresh,"External proxy account",g_getenv("CWC_TEST_PROXY_ORIGIN"),user,password,NULL,&error);g_assert_no_error(error);g_assert_nonnull(foreign);
  g_autoptr(ESource) foreign_child=NULL;deadline=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(!foreign_child && g_get_monotonic_time()<deadline) {
    GList *sources=e_source_registry_list_sources(fresh,E_SOURCE_EXTENSION_CALENDAR);
    for(GList *it=sources;it && !foreign_child;it=it->next) if(!g_strcmp0(e_source_get_parent(it->data),e_source_get_uid(foreign))) foreign_child=g_object_ref(it->data);
    g_list_free_full(sources,g_object_unref);if(!foreign_child) {pump();g_usleep(10000);}
  }
  g_assert_nonnull(foreign_child);
  ESourceProxy *foreign_proxy=e_source_get_extension(foreign,E_SOURCE_EXTENSION_PROXY);
  e_source_proxy_set_method(foreign_proxy,E_PROXY_METHOD_MANUAL);e_source_proxy_set_http_host(foreign_proxy,"127.0.0.1");e_source_proxy_set_http_port(foreign_proxy,port);
  ESourceAuthentication *foreign_auth=e_source_get_extension(foreign,E_SOURCE_EXTENSION_AUTHENTICATION);e_source_authentication_set_proxy_uid(foreign_auth,e_source_get_uid(foreign));
  g_assert_true(e_source_write_sync(foreign,NULL,&error));g_assert_no_error(error);
  deadline=g_get_monotonic_time()+400000;while(g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}
  g_autoptr(CwcSourceSettings) cancelled_settings=cwc_source_settings_read(fresh,foreign);
  g_assert_false(cancelled_settings->proxy.policy_managed);
  g_free(cancelled_settings->proxy.http_host);cancelled_settings->proxy.http_host=g_strdup("cancelled.proxy.invalid");
  g_autoptr(GCancellable) cancelled=g_cancellable_new();g_cancellable_cancel(cancelled);
  g_assert_false(cwc_source_settings_save(fresh,foreign,cancelled_settings,cancelled,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);g_clear_error(&error);
  g_autoptr(CwcSourceSettings) after_cancel=cwc_source_settings_read(fresh,foreign);
  g_assert_false(after_cancel->proxy.policy_managed);g_assert_cmpstr(after_cancel->proxy.http_host,==,"127.0.0.1");
  g_free(after_cancel->name);after_cancel->name=g_strdup("Renamed external account");
  g_assert_true(cwc_source_settings_save(fresh,foreign,after_cancel,NULL,&error));g_assert_no_error(error);
  g_autoptr(CwcSourceSettings) after_rename=cwc_source_settings_read(fresh,foreign);g_assert_false(after_rename->proxy.policy_managed);
  deadline=g_get_monotonic_time()+400000;while(g_get_monotonic_time()<deadline) {pump();g_usleep(1000);}
  g_autoptr(ESource) system=e_source_registry_ref_builtin_proxy(fresh);
  ESourceAuthentication *foreign_child_auth=e_source_get_extension(foreign_child,E_SOURCE_EXTENSION_AUTHENTICATION);
  g_assert_cmpstr(e_source_authentication_get_proxy_uid(foreign_child_auth),==,e_source_get_uid(system));
  g_autoptr(CwcSourceSettings) foreign_settings=cwc_source_settings_read(fresh,foreign_child);
  g_assert_cmpint(foreign_settings->proxy.mode,==,CWC_PROXY_SYSTEM);foreign_settings->proxy.mode=CWC_PROXY_INHERIT;
  g_assert_true(cwc_source_settings_save(fresh,foreign_child,foreign_settings,NULL,&error));g_assert_no_error(error);lookup(fresh,foreign_child,url,http);
  g_assert_true(e_source_remove_sync(foreign,NULL,&error));g_assert_no_error(error);
  CwcProxySettings invalid=proxy;invalid.http_port=65536;g_assert_false(cwc_proxy_settings_validate(&invalid,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_clear_error(&error);
  invalid=proxy;invalid.http_host="user:password@proxy";g_assert_false(cwc_proxy_settings_validate(&invalid,&error));g_clear_error(&error);
  invalid=proxy;invalid.mode=CWC_PROXY_AUTO;invalid.pac_url="https://user:secret@proxy/pac";g_assert_false(cwc_proxy_settings_validate(&invalid,&error));g_clear_error(&error);
  cwc_proxy_settings_clear(&reread->proxy);reread->proxy.mode=CWC_PROXY_DIRECT;g_assert_true(cwc_source_settings_save(fresh,registered,reread,NULL,&error));g_assert_no_error(error);lookup(fresh,registered,url,"direct://");
  ESourceAuthentication *auth=e_source_get_extension(registered,E_SOURCE_EXTENSION_AUTHENTICATION);e_source_authentication_set_proxy_uid(auth,"missing-profile");
  g_autoptr(GProxyResolver) missing=cwc_proxy_ref_resolver(fresh,registered,&error);g_assert_null(missing);g_assert_error(error,G_IO_ERROR,G_IO_ERROR_NOT_FOUND);g_clear_error(&error);
  g_assert_true(e_source_remove_sync(registered,NULL,&error));g_assert_no_error(error);
}
static void ui(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_calendar_create_dav(registry,"Proxy GUI",g_getenv("CWC_TEST_DAV_URL"),g_getenv("CWC_TEST_DAV_USER"),g_getenv("CWC_TEST_DAV_PASSWORD"),NULL,&error);g_assert_no_error(error);
  g_autofree gchar *source_uid=e_source_dup_uid(source);g_clear_object(&source);source=e_source_registry_ref_source(registry,source_uid);g_assert_nonnull(source);
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);
  GtkWidget *dialog=cwc_source_properties_open(NULL,source,settings,NULL,NULL);g_object_ref(dialog);
  gtk_expander_set_expanded(GTK_EXPANDER(widget(dialog,"source-proxy")),TRUE);
  GtkWidget *mode=widget(dialog,"source-proxy-mode"),*http=widget(dialog,"source-proxy-http");
  gtk_combo_box_set_active(GTK_COMBO_BOX(mode),CWC_PROXY_MANUAL);
  if(g_str_has_prefix(g_getenv("LANGUAGE") ?: "","zh")) {g_autofree gchar *caption=gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(mode));g_assert_cmpstr(caption,==,"手动代理");}
  g_assert_true(gtk_widget_is_sensitive(http));g_assert_false(gtk_widget_is_sensitive(widget(dialog,"source-proxy-pac")));
  gtk_entry_set_text(GTK_ENTRY(http),"http://bad-host");gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);
  gint64 until=g_get_monotonic_time()+10*G_USEC_PER_SEC;while(!gtk_widget_get_sensitive(widget(dialog,"source-form")) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}
  g_assert_true(gtk_widget_get_visible(dialog));g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(widget(dialog,"source-error"))),!=,"");
  gtk_entry_set_text(GTK_ENTRY(http),"127.0.0.1");gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(dialog,"source-proxy-http-port")),g_ascii_strtoull(g_getenv("CWC_TEST_PROXY_PORT"),NULL,10));
  const gchar *art=g_getenv("CWC_TEST_ARTIFACTS");if(art) {
    until=g_get_monotonic_time()+200000;while(g_get_monotonic_time()<until) {pump();g_usleep(1000);}
    GtkWidget *scroll=gtk_widget_get_ancestor(widget(dialog,"source-proxy"),GTK_TYPE_SCROLLED_WINDOW);
    GtkAdjustment *adjustment=gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
    gtk_adjustment_set_value(adjustment,gtk_adjustment_get_upper(adjustment)-gtk_adjustment_get_page_size(adjustment));
    until=g_get_monotonic_time()+200000;while(g_get_monotonic_time()<until) {pump();g_usleep(1000);}
    gint w,h;gtk_window_get_size(GTK_WINDOW(dialog),&w,&h);g_autoptr(GdkPixbuf) image=cwc_test_pixbuf_from_window(gtk_widget_get_window(dialog),0,0,w,h);
    g_autofree gchar *path=g_build_filename(art,g_str_has_prefix(g_getenv("LANGUAGE") ?: "","zh") ? "proxy-settings-zh.png":"proxy-settings.png",NULL);g_assert_true(gdk_pixbuf_save(image,path,"png",&error,NULL));g_assert_no_error(error);
  }
  gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);until=g_get_monotonic_time()+10*G_USEC_PER_SEC;
  while(gtk_widget_get_visible(dialog) && g_get_monotonic_time()<until) {pump();g_usleep(1000);}g_assert_false(gtk_widget_get_visible(dialog));g_object_unref(dialog);
  g_autoptr(ESourceRegistry) fresh=cwc_registry_open(NULL,&error);g_assert_no_error(error);g_autoptr(ESource) saved=e_source_registry_ref_source(fresh,e_source_get_uid(source));
  g_autoptr(CwcSourceSettings) actual=cwc_source_settings_read(fresh,saved);g_assert_cmpint(actual->proxy.mode,==,CWC_PROXY_MANUAL);g_assert_cmpstr(actual->proxy.http_host,==,"127.0.0.1");
  dialog=cwc_source_properties_open(NULL,saved,actual,NULL,NULL);g_assert_cmpint(gtk_combo_box_get_active(GTK_COMBO_BOX(widget(dialog,"source-proxy-mode"))),==,CWC_PROXY_MANUAL);gtk_widget_destroy(dialog);
  g_assert_true(e_source_remove_sync(saved,NULL,&error));g_assert_no_error(error);
}
static void socks(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  const gchar *url=g_getenv("CWC_TEST_DAV_URL"),*user=g_getenv("CWC_TEST_DAV_USER"),*password=g_getenv("CWC_TEST_DAV_PASSWORD");
  guint port=g_ascii_strtoull(g_getenv("CWC_TEST_SOCKS_PORT"),NULL,10);
  CwcProxySettings proxy={.mode=CWC_PROXY_MANUAL,.socks_host="127.0.0.1",.socks_port=port};
  guint before=requests();g_autoptr(GPtrArray) found=cwc_account_discover_with_proxy(url,user,password,&proxy,NULL,&error);g_assert_no_error(error);g_assert_nonnull(found);g_assert_cmpuint(found->len,>,0);g_assert_cmpuint(requests(),>,before);
  g_autoptr(ESource) created=cwc_calendar_create_dav(registry,"SOCKS fixture",g_getenv("CWC_TEST_PROXY_ORIGIN"),user,password,NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(created));g_assert_nonnull(source);
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);cwc_proxy_settings_clear(&settings->proxy);settings->proxy.mode=CWC_PROXY_MANUAL;settings->proxy.socks_host=g_strdup("127.0.0.1");settings->proxy.socks_port=port;
  g_assert_true(cwc_source_settings_save(registry,source,settings,NULL,&error));g_assert_no_error(error);
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,NULL,&error);g_assert_no_error(error);
  g_autoptr(CwcHttpMessage) message=e_webdav_session_new_message(session,"OPTIONS",url,&error);g_assert_no_error(error);
  g_autoptr(GByteArray) response=e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session),message,NULL,&error);g_assert_no_error(error);g_assert_nonnull(response);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);
  g_autoptr(ICalComponent) event=i_cal_component_new(I_CAL_VEVENT_COMPONENT);i_cal_component_set_uid(event,"cwc-socks-event");i_cal_component_set_summary(event,"SOCKS transport");
  g_autoptr(ICalTime) start=i_cal_time_new_from_string("20261202T090000Z"),end=i_cal_time_new_from_string("20261202T100000Z");i_cal_component_set_dtstart(event,start);i_cal_component_set_dtend(event,end);
  g_autofree gchar *uid=NULL;g_assert_true(e_cal_client_create_object_sync(client,event,E_CAL_OPERATION_FLAG_NONE,&uid,NULL,&error));g_assert_no_error(error);
  gint64 deadline=g_get_monotonic_time()+15*G_USEC_PER_SEC;gboolean uploaded=FALSE;
  while(!uploaded && g_get_monotonic_time()<deadline) {
    g_autofree gchar *log=NULL;g_file_get_contents(g_getenv("CWC_TEST_PROXY_LOG"),&log,NULL,NULL);
    if(log) {g_auto(GStrv) lines=g_strsplit(log,"\n",-1);for(guint i=0;lines[i];i++) if(g_str_has_prefix(lines[i],"PUT ") && strstr(lines[i],"cwc-socks-event")) uploaded=TRUE;}
    if(!uploaded) {pump();g_usleep(10000);}
  }
  g_assert_true(uploaded);g_autofree gchar *log=NULL;g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_PROXY_LOG"),&log,NULL,&error));g_assert_no_error(error);g_assert_nonnull(strstr(log,"SOCKS5 CONNECT cwc-proxy.invalid:80"));
  g_autoptr(ICalComponent) actual=NULL;g_assert_true(e_cal_client_get_object_sync(client,uid,NULL,&actual,NULL,&error));g_assert_no_error(error);g_assert_cmpstr(i_cal_component_get_summary(actual),==,"SOCKS transport");
  g_assert_true(cwc_calendar_remove(client,actual,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);
  g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);
}
static GByteArray *observer_get(EWebDAVSession *observer,const gchar *url,GError **error) {
  g_autoptr(CwcHttpMessage) message=e_webdav_session_new_message(observer,"GET",url,error);if(!message) return NULL;
  return e_soup_session_send_message_simple_sync(E_SOUP_SESSION(observer),message,NULL,error);
}
static void wait_server_resource(EWebDAVSession *observer,const gchar *url,const gchar *expected) {
  gint64 deadline=g_get_monotonic_time()+15*G_USEC_PER_SEC;gboolean matched=FALSE;
  while(!matched && g_get_monotonic_time()<deadline) {
    g_autoptr(GError) error=NULL;g_autoptr(GByteArray) data=observer_get(observer,url,&error);
    matched=expected ? data && g_strstr_len((const gchar *)data->data,data->len,expected)!=NULL:g_error_matches(error,E_SOUP_SESSION_ERROR,404);
    if(!matched) {pump();g_usleep(10000);}
  }
  g_assert_true(matched);
}
static void pac_transport(gconstpointer data) {
  const gchar *kind=data,*url=g_getenv("CWC_TEST_DAV_URL"),*origin=g_getenv("CWC_TEST_PROXY_ORIGIN"),*user=g_getenv("CWC_TEST_DAV_USER"),*password=g_getenv("CWC_TEST_DAV_PASSWORD");
  CwcProxySettings proxy={.mode=CWC_PROXY_AUTO,.pac_url=(gchar *)g_getenv(!g_strcmp0(kind,"file") ? "CWC_TEST_PAC_FILE":"CWC_TEST_PAC_URL")};
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(GPtrArray) found=cwc_account_discover_with_proxy(url,user,password,&proxy,NULL,&error);g_assert_no_error(error);g_assert_nonnull(found);g_assert_cmpuint(found->len,>,0);
  g_autoptr(ESource) created=cwc_calendar_create_dav(registry,"PAC fixture",origin,user,password,NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(created));g_assert_nonnull(source);
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);cwc_proxy_settings_clear(&settings->proxy);
  settings->proxy.mode=CWC_PROXY_AUTO;settings->proxy.pac_url=g_strdup(proxy.pac_url);
  g_assert_true(cwc_source_settings_save(registry,source,settings,NULL,&error));g_assert_no_error(error);
  g_autofree gchar *expected=g_strdup_printf("http://127.0.0.1:%s",g_getenv("CWC_TEST_PROXY_PORT"));
  lookup(registry,source,url,expected);lookup(registry,source,origin,expected);
  g_autofree gchar *site=g_uri_resolve_relative(origin,"/",G_URI_FLAGS_NONE,&error);g_assert_no_error(error);
  lookup(registry,source,site,expected);lookup(registry,source,"http://direct.fixture/","direct://");
  g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,NULL,&error);g_assert_no_error(error);
  g_autoptr(CwcHttpMessage) options=e_webdav_session_new_message(session,"OPTIONS",url,&error);g_assert_no_error(error);
  g_autoptr(GByteArray) response=e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session),options,NULL,&error);g_assert_no_error(error);g_assert_nonnull(response);
  g_autoptr(ESource) observation=cwc_dav_source("Independent PAC observer",origin,user,&error);g_assert_no_error(error);
  g_autoptr(EWebDAVSession) observer=e_webdav_session_new(observation);g_autoptr(GProxyResolver) direct=g_simple_proxy_resolver_new(NULL,NULL);
  g_object_set(observer,"proxy-resolver",direct,NULL);ENamedParameters *credentials=e_named_parameters_new();
  e_named_parameters_set(credentials,E_SOURCE_CREDENTIAL_USERNAME,user);e_named_parameters_set(credentials,E_SOURCE_CREDENTIAL_PASSWORD,password);
  e_soup_session_set_credentials(E_SOUP_SESSION(observer),credentials);e_named_parameters_free(credentials);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);
  g_autoptr(ICalComponent) event=i_cal_component_new(I_CAL_VEVENT_COMPONENT);g_autofree gchar *id=g_strdup_printf("cwc-pac-%s",kind);
  i_cal_component_set_uid(event,id);i_cal_component_set_summary(event,"PAC created");
  g_autoptr(ICalTime) start=i_cal_time_new_from_string("20261204T090000Z"),end=i_cal_time_new_from_string("20261204T100000Z");i_cal_component_set_dtstart(event,start);i_cal_component_set_dtend(event,end);
  g_autofree gchar *uid=NULL;gboolean ok=e_cal_client_create_object_sync(client,event,E_CAL_OPERATION_FLAG_NONE,&uid,NULL,&error);g_assert_no_error(error);g_assert_true(ok);
  g_autofree gchar *resource=g_strdup_printf("%s%s.ics",origin,uid);wait_server_resource(observer,resource,"PAC created");
  i_cal_component_set_summary(event,"PAC modified");ok=e_cal_client_modify_object_sync(client,event,E_CAL_OBJ_MOD_ALL,E_CAL_OPERATION_FLAG_NONE,NULL,&error);g_assert_no_error(error);g_assert_true(ok);
  wait_server_resource(observer,resource,"PAC modified");
  g_autoptr(ICalComponent) actual=NULL;g_assert_true(e_cal_client_get_object_sync(client,uid,NULL,&actual,NULL,&error));g_assert_no_error(error);
  g_assert_cmpstr(i_cal_component_get_summary(actual),==,"PAC modified");
  g_assert_true(cwc_calendar_remove(client,actual,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);wait_server_resource(observer,resource,NULL);
  g_autofree gchar *log=NULL;g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_PROXY_LOG"),&log,NULL,&error));g_assert_no_error(error);
  g_autofree gchar *put=g_strdup_printf("PUT %s%s.ics",origin,uid),*remove=g_strdup_printf("DELETE %s%s.ics",origin,uid);
  guint writes=0;for(const gchar *match=log;(match=strstr(match,put));match+=strlen(put)) writes++;
  g_assert_cmpuint(writes,>=,2);g_assert_nonnull(strstr(log,remove));
  if(!g_strcmp0(kind,"http")) {g_autofree gchar *fetch=NULL;g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_PAC_LOG"),&fetch,NULL,&error));g_assert_no_error(error);g_assert_nonnull(strstr(fetch,"GET /proxy.pac"));}
  g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);
}
static void connect_tls(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  const gchar *url=g_getenv("CWC_TEST_DAV_URL"),*origin=g_getenv("CWC_TEST_PROXY_ORIGIN"),*user=g_getenv("CWC_TEST_DAV_USER"),*password=g_getenv("CWC_TEST_DAV_PASSWORD");
  guint port=g_ascii_strtoull(g_getenv("CWC_TEST_PROXY_PORT"),NULL,10);
  g_autoptr(ESource) created=cwc_calendar_create_dav(registry,"CONNECT fixture",url,user,password,NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=e_source_registry_ref_source(registry,e_source_get_uid(created));g_assert_nonnull(source);
  g_autoptr(CwcSourceSettings) settings=cwc_source_settings_read(registry,source);cwc_proxy_settings_clear(&settings->proxy);settings->proxy.mode=CWC_PROXY_MANUAL;settings->proxy.https_host=g_strdup("127.0.0.1");settings->proxy.https_port=port;
  g_assert_true(cwc_source_settings_save(registry,source,settings,NULL,&error));g_assert_no_error(error);
  ESourceWebdav *dav=e_source_get_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND);g_autoptr(GTlsCertificate) certificate=NULL;
  for(guint stage=0;stage<4;stage++) {
    g_test_message("TLS trust stage %u",stage);
    g_autoptr(EWebDAVSession) session=cwc_dav_session_open(registry,source,NULL,&error);g_assert_no_error(error);
    g_autoptr(CwcHttpMessage) request=e_webdav_session_new_message(session,"OPTIONS",url,&error);g_assert_no_error(error);
    g_autoptr(GByteArray) result=e_soup_session_send_message_simple_sync(E_SOUP_SESSION(session),request,NULL,&error);
    if(stage<2) {
      g_assert_null(result);g_assert_nonnull(error);g_clear_error(&error);
      if(stage==0) {
        gchar *pem=NULL;GTlsCertificateFlags flags=0;
        g_assert_true(e_soup_session_get_ssl_error_details(E_SOUP_SESSION(session),&pem,&flags));g_assert_nonnull(pem);g_assert_true((flags&G_TLS_CERTIFICATE_UNKNOWN_CA)!=0);
        certificate=g_tls_certificate_new_from_pem(pem,-1,&error);g_free(pem);g_assert_no_error(error);
      }
      e_source_webdav_update_ssl_trust(dav,"cwc-proxy.invalid",certificate,stage==0 ? E_TRUST_PROMPT_RESPONSE_REJECT:E_TRUST_PROMPT_RESPONSE_ACCEPT);
      g_assert_true(e_source_write_sync(source,NULL,&error));g_assert_no_error(error);
    } else {g_assert_no_error(error);g_assert_nonnull(result);}
  }
  e_source_webdav_update_ssl_trust(dav,"127.0.0.1",certificate,E_TRUST_PROMPT_RESPONSE_ACCEPT);
  g_free(settings->url);settings->url=g_strdup(origin);
  g_assert_true(cwc_source_settings_save(registry,source,settings,NULL,&error));g_assert_no_error(error);
  g_autoptr(ESource) observer_source=cwc_dav_source("Direct observer",g_getenv("CWC_TEST_PROXY_REAL_ORIGIN"),user,&error);g_assert_no_error(error);
  e_source_webdav_update_ssl_trust(e_source_get_extension(observer_source,E_SOURCE_EXTENSION_WEBDAV_BACKEND),"127.0.0.1",certificate,E_TRUST_PROMPT_RESPONSE_ACCEPT);
  g_autoptr(EWebDAVSession) observer=e_webdav_session_new(observer_source);g_autoptr(GProxyResolver) direct=g_simple_proxy_resolver_new(NULL,NULL);g_object_set(observer,"proxy-resolver",direct,NULL);
  ENamedParameters *credentials=e_named_parameters_new();e_named_parameters_set(credentials,E_SOURCE_CREDENTIAL_USERNAME,user);e_named_parameters_set(credentials,E_SOURCE_CREDENTIAL_PASSWORD,password);e_soup_session_set_credentials(E_SOUP_SESSION(observer),credentials);e_named_parameters_free(credentials);
  g_autoptr(ECalClient) client=cwc_calendar_connect(source,NULL,&error);g_assert_no_error(error);g_assert_nonnull(client);
  g_autoptr(ICalComponent) event=i_cal_component_new(I_CAL_VEVENT_COMPONENT);i_cal_component_set_uid(event,"cwc-connect-event");i_cal_component_set_summary(event,"CONNECT created");
  g_autoptr(ICalTime) start=i_cal_time_new_from_string("20261203T090000Z"),end=i_cal_time_new_from_string("20261203T100000Z");i_cal_component_set_dtstart(event,start);i_cal_component_set_dtend(event,end);
  g_autofree gchar *uid=NULL;g_assert_true(e_cal_client_create_object_sync(client,event,E_CAL_OPERATION_FLAG_NONE,&uid,NULL,&error));g_assert_no_error(error);
  g_autofree gchar *resource=g_strconcat(g_getenv("CWC_TEST_PROXY_REAL_ORIGIN"),"cwc-connect-event.ics",NULL);wait_server_resource(observer,resource,"CONNECT created");
  i_cal_component_set_summary(event,"CONNECT updated");g_assert_true(e_cal_client_modify_object_sync(client,event,E_CAL_OBJ_MOD_ALL,E_CAL_OPERATION_FLAG_NONE,NULL,&error));g_assert_no_error(error);wait_server_resource(observer,resource,"CONNECT updated");
  g_autoptr(ICalComponent) actual=NULL;g_assert_true(e_cal_client_get_object_sync(client,uid,NULL,&actual,NULL,&error));g_assert_no_error(error);g_assert_cmpstr(i_cal_component_get_summary(actual),==,"CONNECT updated");
  g_assert_true(cwc_calendar_remove(client,actual,E_CAL_OBJ_MOD_ALL,NULL,&error));g_assert_no_error(error);wait_server_resource(observer,resource,NULL);
  g_autofree gchar *log=NULL;g_assert_true(g_file_get_contents(g_getenv("CWC_TEST_PROXY_LOG"),&log,NULL,&error));g_assert_no_error(error);g_assert_nonnull(strstr(log,"CONNECT cwc-proxy.invalid:443"));
  g_autofree gchar *authority=NULL;
#if EDS_CHECK_VERSION(3,46,0)
  g_autoptr(GUri) parsed=g_uri_parse(origin,G_URI_FLAGS_NONE,&error);g_assert_no_error(error);authority=g_strdup_printf("CONNECT 127.0.0.1:%d",g_uri_get_port(parsed));
#else
  SoupURI *parsed=soup_uri_new(origin);g_assert_nonnull(parsed);authority=g_strdup_printf("CONNECT 127.0.0.1:%u",parsed->port);soup_uri_free(parsed);
#endif
  g_assert_nonnull(strstr(log,authority));g_assert_true(e_source_remove_sync(source,NULL,&error));g_assert_no_error(error);
}
static void validation(void) {
  g_autoptr(GError) error=NULL;g_autoptr(ESourceRegistry) registry=cwc_registry_open(NULL,&error);g_assert_no_error(error);
  g_autoptr(ESource) source=cwc_dav_source("Proxy validation","https://calendar.test/",NULL,&error);g_assert_no_error(error);
  CwcProxySettings settings={.mode=CWC_PROXY_MANUAL,.http_host="[::1]",.http_port=8080,.https_host="代理.example",.https_port=8443,.socks_port=1080};
  g_assert_true(cwc_proxy_settings_validate(&settings,&error));g_assert_no_error(error);cwc_proxy_settings_apply(registry,source,&settings);
  lookup(registry,source,"http://calendar.test/","http://[::1]:8080");
  settings.mode=CWC_PROXY_DIRECT;cwc_proxy_settings_apply(registry,source,&settings);lookup(registry,source,"https://calendar.test/","direct://");
  const gchar *invalid[]={"http://proxy", "user@proxy", "proxy:8080", "[not-ipv6]", "proxy\nInjected", ""};
  settings.mode=CWC_PROXY_MANUAL;
  for(guint i=0;i<G_N_ELEMENTS(invalid);i++) {settings.http_host=(gchar *)invalid[i];settings.https_host=NULL;g_assert_false(cwc_proxy_settings_validate(&settings,&error));g_assert_error(error,G_IO_ERROR,G_IO_ERROR_INVALID_ARGUMENT);g_clear_error(&error);}
  settings.mode=CWC_PROXY_AUTO;const gchar *bad_pac[]={"javascript:alert(1)","https://user:secret@host/pac","https:///pac","relative/path","file://remote.test/proxy.pac"};
  for(guint i=0;i<G_N_ELEMENTS(bad_pac);i++) {settings.pac_url=(gchar *)bad_pac[i];g_test_message("invalid PAC case %u",i);g_assert_false(cwc_proxy_settings_validate(&settings,&error));g_clear_error(&error);}
  settings.pac_url="https://example.test/proxy.pac";g_assert_true(cwc_proxy_settings_validate(&settings,&error));g_assert_no_error(error);cwc_proxy_settings_apply(registry,source,&settings);
  ESourceProxy *proxy=e_source_get_extension(source,E_SOURCE_EXTENSION_PROXY);g_assert_cmpint(e_source_proxy_get_method(proxy),==,E_PROXY_METHOD_AUTO);g_assert_cmpstr(e_source_proxy_get_autoconfig_url(proxy),==,settings.pac_url);
  e_source_proxy_set_http_use_auth(proxy,TRUE);e_source_proxy_set_http_auth_user(proxy,"fixture");e_source_proxy_set_http_auth_password(proxy,"private-fixture-password");
  CwcProxySettings existing={0};cwc_proxy_settings_read(registry,source,&existing);g_assert_cmpint(existing.mode,==,CWC_PROXY_KEEP);cwc_proxy_settings_apply(registry,source,&existing);
  g_assert_true(e_source_proxy_get_http_use_auth(proxy));g_assert_cmpstr(e_source_proxy_get_http_auth_password(proxy),==,"private-fixture-password");cwc_proxy_settings_clear(&existing);
}
int main(int argc,char **argv) {
  gtk_test_init(&argc,&argv,NULL);const gchar *locale=g_getenv("CWC_TEST_LOCALEDIR");if(locale) {g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain("clock-with-caldav",locale);bind_textdomain_codeset("clock-with-caldav","UTF-8");}
  if(g_getenv("CWC_TEST_PAC")) {g_test_add_data_func("/proxy/pac-file","file",pac_transport);g_test_add_data_func("/proxy/pac-http","http",pac_transport);}
  else if(g_getenv("CWC_TEST_PROXY_TLS")) g_test_add_func("/proxy/connect-tls",connect_tls);
  else {g_test_add_func("/proxy/validation",validation);g_test_add_func("/proxy/settings-and-requests",settings_and_requests);g_test_add_func("/proxy/ui",ui);g_test_add_func("/proxy/socks",socks);}
  return g_test_run();
}
