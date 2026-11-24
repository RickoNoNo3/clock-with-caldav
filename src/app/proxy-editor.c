/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "app/proxy-editor.h"
#include <glib/gi18n-lib.h>
typedef struct {
  GtkWidget *proxy_mode, *proxy_manual, *proxy_http, *proxy_http_port, *proxy_https, *proxy_https_port, *proxy_socks, *proxy_socks_port, *proxy_ignore, *proxy_pac;
  gchar *proxy_uid;
  gboolean can_inherit;
} ProxyEditor;
static void editor_free(gpointer data) { ProxyEditor *p=data; g_free(p->proxy_uid); g_free(p); }
static GtkWidget *entry(GtkGrid *grid,guint row,const gchar *caption,const gchar *name,const gchar *text) {
  GtkWidget *widget=gtk_entry_new(),*label=gtk_label_new_with_mnemonic(caption);
  gtk_widget_set_name(widget,name); gtk_entry_set_text(GTK_ENTRY(widget),text ?: ""); gtk_widget_set_hexpand(widget,TRUE);
  gtk_label_set_mnemonic_widget(GTK_LABEL(label),widget); gtk_label_set_xalign(GTK_LABEL(label),0);
  gtk_grid_attach(grid,label,0,row,1,1); gtk_grid_attach(grid,widget,1,row,1,1); return widget;
}
static void proxy_changed(GtkComboBox *combo,ProxyEditor *p) {
  const gchar *id=gtk_combo_box_get_active_id(combo);
  gint mode=id ? g_ascii_strtoll(id,NULL,10):CWC_PROXY_SYSTEM;
  gtk_widget_set_sensitive(p->proxy_manual,mode==CWC_PROXY_MANUAL);
  gtk_widget_set_sensitive(p->proxy_pac,mode==CWC_PROXY_AUTO);
}
static GtkWidget *proxy_host(GtkGrid *grid,guint row,const gchar *caption,const gchar *name,const gchar *host,const gchar *port_name,guint port,GtkWidget **spin) {
  GtkWidget *box=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6),*text=gtk_entry_new();
  gtk_widget_set_name(text,name); gtk_entry_set_text(GTK_ENTRY(text),host ?: "");
  gtk_widget_set_hexpand(text,TRUE); gtk_box_pack_start(GTK_BOX(box),text,TRUE,TRUE,0);
  GtkWidget *label=gtk_label_new(_("Port")); gtk_box_pack_start(GTK_BOX(box),label,FALSE,FALSE,0);
  *spin=gtk_spin_button_new_with_range(1,65535,1); gtk_widget_set_name(*spin,port_name);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(*spin),port ? port:8080); gtk_box_pack_start(GTK_BOX(box),*spin,FALSE,FALSE,0);
  GtkWidget *title=gtk_label_new_with_mnemonic(caption); gtk_label_set_xalign(GTK_LABEL(title),0);
  gtk_label_set_mnemonic_widget(GTK_LABEL(title),text); gtk_grid_attach(grid,title,0,row,1,1); gtk_grid_attach(grid,box,1,row,1,1);
  return text;
}
GtkWidget *cwc_proxy_editor_new(const CwcProxySettings *settings) {
  ProxyEditor *p=g_new0(ProxyEditor,1);
  p->proxy_uid=g_strdup(settings->uid);p->can_inherit=settings->can_inherit;
  GtkWidget *expander=gtk_expander_new(_("Network proxy")),*box=gtk_box_new(GTK_ORIENTATION_VERTICAL,8);
  gtk_widget_set_name(expander,"source-proxy"); gtk_container_add(GTK_CONTAINER(expander),box);
  g_object_set_data_full(G_OBJECT(expander),"proxy-editor",p,editor_free);
  p->proxy_mode=gtk_combo_box_text_new(); gtk_widget_set_name(p->proxy_mode,"source-proxy-mode");
  const gchar *modes[]={_("Keep current proxy profile"),_("Use system proxy settings"),_("Connect directly"),_("Manual proxy"),_("Automatic proxy configuration (PAC)"),_("Use account proxy")};
  for(guint i=settings->uid ? 0:1;i<G_N_ELEMENTS(modes);i++) {
    if(i==CWC_PROXY_INHERIT && !settings->can_inherit) continue;
    g_autofree gchar *id=g_strdup_printf("%u",i);gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->proxy_mode),id,modes[i]);
  }
  gtk_box_pack_start(GTK_BOX(box),p->proxy_mode,FALSE,FALSE,0);
  p->proxy_manual=gtk_grid_new(); GtkGrid *manual=GTK_GRID(p->proxy_manual); gtk_grid_set_row_spacing(manual,8); gtk_grid_set_column_spacing(manual,8);
  p->proxy_http=proxy_host(manual,0,_("_HTTP proxy"),"source-proxy-http",settings->http_host,"source-proxy-http-port",settings->http_port,&p->proxy_http_port);
  p->proxy_https=proxy_host(manual,1,_("H_TTPS proxy"),"source-proxy-https",settings->https_host,"source-proxy-https-port",settings->https_port,&p->proxy_https_port);
  p->proxy_socks=proxy_host(manual,2,_("_SOCKS proxy"),"source-proxy-socks",settings->socks_host,"source-proxy-socks-port",settings->socks_port ?: 1080,&p->proxy_socks_port);
  p->proxy_ignore=entry(manual,3,_("_Bypass proxy for"),"source-proxy-ignore",settings->ignore_hosts);
  gtk_entry_set_placeholder_text(GTK_ENTRY(p->proxy_ignore),_("Comma-separated hosts or address ranges"));
  gtk_box_pack_start(GTK_BOX(box),p->proxy_manual,FALSE,FALSE,0);
  GtkWidget *pac_grid=gtk_grid_new(); gtk_grid_set_column_spacing(GTK_GRID(pac_grid),8);
  p->proxy_pac=entry(GTK_GRID(pac_grid),0,_("_PAC address"),"source-proxy-pac",settings->pac_url); gtk_box_pack_start(GTK_BOX(box),pac_grid,FALSE,FALSE,0);
  GtkWidget *hint=gtk_label_new(_("Proxy changes apply to new connections. Use Reconnect to renew an active connection."));
  gtk_label_set_line_wrap(GTK_LABEL(hint),TRUE); gtk_label_set_xalign(GTK_LABEL(hint),0); gtk_label_set_max_width_chars(GTK_LABEL(hint),60);
  gtk_box_pack_start(GTK_BOX(box),hint,FALSE,FALSE,0);
  g_autofree gchar *active_id=g_strdup_printf("%u",settings->mode);
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(p->proxy_mode),active_id);
  g_signal_connect(p->proxy_mode,"changed",G_CALLBACK(proxy_changed),p); proxy_changed(GTK_COMBO_BOX(p->proxy_mode),p);
  gtk_expander_set_expanded(GTK_EXPANDER(expander),settings->mode!=CWC_PROXY_SYSTEM);
  return expander;
}
void cwc_proxy_editor_read(GtkWidget *editor,CwcProxySettings *settings) {
  ProxyEditor *p=g_object_get_data(G_OBJECT(editor),"proxy-editor");
  const gchar *id=gtk_combo_box_get_active_id(GTK_COMBO_BOX(p->proxy_mode));
  settings->mode=id ? g_ascii_strtoll(id,NULL,10):CWC_PROXY_SYSTEM;
  settings->uid=g_strdup(p->proxy_uid);settings->can_inherit=p->can_inherit;
  settings->http_host=g_strdup(gtk_entry_get_text(GTK_ENTRY(p->proxy_http)));
  settings->https_host=g_strdup(gtk_entry_get_text(GTK_ENTRY(p->proxy_https)));
  settings->socks_host=g_strdup(gtk_entry_get_text(GTK_ENTRY(p->proxy_socks)));
  settings->http_port=gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(p->proxy_http_port));
  settings->https_port=gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(p->proxy_https_port));
  settings->socks_port=gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(p->proxy_socks_port));
  settings->ignore_hosts=g_strdup(gtk_entry_get_text(GTK_ENTRY(p->proxy_ignore)));
  settings->pac_url=g_strdup(gtk_entry_get_text(GTK_ENTRY(p->proxy_pac)));
}
