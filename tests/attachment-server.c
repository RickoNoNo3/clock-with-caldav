/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "attachment-server.h"
#include <string.h>
static gpointer serve(gpointer data) {
  CwcAttachmentServer *s=data;
  while(!g_cancellable_is_cancelled(s->cancel)) {
    g_autoptr(GError) error=NULL; g_autoptr(GSocketConnection) connection=g_socket_listener_accept(s->listener,NULL,s->cancel,&error); if(!connection && g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED)) break; g_assert_no_error(error);
    g_socket_set_timeout(g_socket_connection_get_socket(connection),10); g_autoptr(GDataInputStream) input=g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
    g_autofree gchar *request=g_data_input_stream_read_line(input,NULL,NULL,&error); g_assert_no_error(error); if(!request) continue;
    g_auto(GStrv) parts=g_strsplit(request," ",3); g_autoptr(GHashTable) headers=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free); gsize length=0;
    for(;;) { g_autofree gchar *line=g_data_input_stream_read_line(input,NULL,NULL,&error); g_assert_no_error(error); g_assert_nonnull(line); if(!*line || !g_strcmp0(line,"\r")) break; gchar *colon=strchr(line,':'); if(!colon) continue; *colon=0; g_autofree gchar *key=g_ascii_strdown(line,-1); gchar *value=g_strdup(g_strstrip(colon+1)); if(!g_strcmp0(key,"content-length")) length=g_ascii_strtoull(value,NULL,10); g_hash_table_replace(headers,g_strdup(key),value); }
    g_assert_cmpuint(length,<,100000); g_autofree gchar *body=g_malloc0(length+1); gsize read=0; g_assert_true(g_input_stream_read_all(G_INPUT_STREAM(input),body,length,&read,NULL,&error)); g_assert_no_error(error);
    guint status=200; g_autofree gchar *document=NULL,*extra=NULL; const gchar *type="application/xml";
    if(!g_strcmp0(parts[0],"OPTIONS")) { g_atomic_int_inc(&s->options); if(s->scenario>=12) g_assert_cmpstr(parts[1],==,s->scenario==15 ? "/":"/home/"); extra=g_strdup_printf("DAV: 1, calendar-access%s%s\r\nAllow: OPTIONS, PROPFIND, POST, GET\r\n",s->scenario==1 ? "":", calendar-managed-attachments",s->scenario==2 ? ", calendar-managed-attachments-no-recurrence":""); document=g_strdup(""); if(s->scenario==18) { status=307; g_free(extra); extra=g_strdup_printf("Location: %shome/\r\n",s->other_url); } }
    else if(!g_strcmp0(parts[0],"PROPFIND")) {
      g_atomic_int_inc(&s->propfinds);
      if(s->scenario==19) { status=302; extra=g_strdup("Location: file:///invalid\r\n"); document=g_strdup(""); }
      else if(s->scenario>=12 && strstr(body,"calendar-home-set")) {
        const gchar *properties=s->scenario==13 && g_strcmp0(parts[1],"/principal/") ? "<D:current-user-principal><D:href>/principal/</D:href></D:current-user-principal>":s->scenario==14 ? "<C:calendar-home-set><D:href>/a/</D:href><D:href>/b/</D:href></C:calendar-home-set>":s->scenario==15 ? "<C:calendar-home-set><D:href>/wrong/</D:href><D:href>/</D:href></C:calendar-home-set>":s->scenario==16 ? "":"<C:calendar-home-set><D:href>/home/</D:href></C:calendar-home-set>";
        status=207; document=g_strdup_printf("<D:multistatus xmlns:D=\"DAV:\" xmlns:C=\"urn:ietf:params:xml:ns:caldav\"><D:response><D:href>%s</D:href><D:propstat><D:prop>%s</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>",parts[1],properties);
      } else {
      status=207; g_autofree gchar *base=s->scenario==4 ? g_strdup("<C:managed-attachments-server-URL/>") : s->scenario==5 ? g_strdup_printf("<C:managed-attachments-server-URL><D:href>%.*s</D:href></C:managed-attachments-server-URL>",(gint)strlen(s->url)-1,s->url):s->scenario>=12 ? (s->scenario==17 ? g_strdup_printf("<C:managed-attachments-server-URL><D:href>%.*s</D:href></C:managed-attachments-server-URL>",(gint)strlen(s->other_url)-1,s->other_url):g_strdup("<C:managed-attachments-server-URL/>")):g_strdup("");
      document=g_strdup_printf("<D:multistatus xmlns:D=\"DAV:\" xmlns:C=\"urn:ietf:params:xml:ns:caldav\"><D:response><D:href>/home/</D:href><D:propstat><D:prop>%s<C:max-attachment-size>%s</C:max-attachment-size><C:max-attachments-per-resource>2</C:max-attachments-per-resource></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>",base,s->scenario==3 ? "-1":"1024");
      }
    } else if(!g_strcmp0(parts[0],"POST")) {
      g_atomic_int_inc(&s->posts); g_assert_cmpstr(g_hash_table_lookup(headers,"if-match"),==,"\"version-1\""); g_assert_cmpstr(g_hash_table_lookup(headers,"prefer"),==,"return=representation");
      if(s->scenario==7) continue;
      if(s->scenario==8 || s->scenario==9 || s->scenario==10 || s->scenario==11) { status=s->scenario==8 ? 412:s->scenario==9 ? 403:s->scenario==10 ? 503:307; document=g_strdup("denied"); if(s->scenario==10) extra=g_strdup("Retry-After: 1\r\n"); if(s->scenario==11) extra=g_strdup("Location: file:///forbidden\r\n"); }
      else {
        if(strstr(parts[1],"action=attachment-update")) g_assert_nonnull(strstr(parts[1],"managed-id=id%20old"));
        if(strstr(parts[1],"action=attachment-remove") && s->scenario!=2) g_assert_nonnull(strstr(parts[1],"rid=M%2C20300102T100000Z"));
        if(s->scenario==0 && strstr(parts[1],"action=attachment-add")) { g_assert_nonnull(strstr(g_hash_table_lookup(headers,"content-type"),"charset=utf-8")); g_assert_nonnull(strstr(g_hash_table_lookup(headers,"content-disposition"),"filename*=UTF-8''%E6%9D%90%E6%96%99.bin")); }
        gboolean remove=strstr(parts[1],"action=attachment-remove")!=NULL; g_assert_true(remove || length==7); if(!remove) { g_assert_cmpmem(body,length,"abc\0def",7); g_assert_nonnull(g_hash_table_lookup(headers,"content-disposition")); }
        document=g_strdup_printf("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:managed-test\r\nDTSTAMP:20261120T000000Z\r\nDTSTART:20300101T100000Z\r\nDTEND:20300101T110000Z\r\n%sEND:VEVENT\r\nEND:VCALENDAR\r\n",remove ? "":"ATTACH;MANAGED-ID=id-new;FILENAME=agenda.bin:http://attachment.invalid/agenda.bin\r\n");
        type="text/calendar"; status=remove ? 200:201; extra=g_strdup_printf("ETag: \"version-2\"\r\n%s",s->scenario==6 || remove ? "":"Cal-Managed-ID: id-new\r\n");
      }
    } else if(!g_strcmp0(parts[0],"GET")) {
      g_atomic_int_inc(&s->gets); if(g_hash_table_contains(headers,"authorization")) g_atomic_int_inc(&s->authorized_gets); if(g_hash_table_contains(headers,"authorization") && g_strcmp0(parts[1],"/authenticated") && g_strcmp0(parts[1],"/redirect-other")) g_atomic_int_inc(&s->credential_leaks);
      if(!g_strcmp0(parts[1],"/authenticated") && g_strcmp0(g_hash_table_lookup(headers,"authorization"),"Basic dGVzdDphdHRhY2htZW50LXNlY3JldA==")) { status=401; extra=g_strdup("WWW-Authenticate: Basic realm=\"Attachment fixture\"\r\n"); document=g_strdup("Authentication required"); }
      else if(!g_strcmp0(parts[1],"/redirect-other")) { status=302; extra=g_strdup_printf("Location: %sfile.bin\r\n",s->other_url); document=g_strdup(""); }
      else if(!g_strcmp0(parts[1],"/redirect")) { status=302; extra=g_strdup("Location: /file.bin\r\n"); document=g_strdup(""); }
      else if(!g_strcmp0(parts[1],"/bad-redirect")) { status=302; extra=g_strdup("Location: file:///etc/passwd\r\n"); document=g_strdup(""); }
      else if(!g_strcmp0(parts[1],"/missing")) { status=404; document=g_strdup("missing"); }
      else { document=g_strdup("downloaded bytes"); type="application/octet-stream"; }
    } else { status=405; document=g_strdup(""); }
    g_autofree gchar *reply=g_strdup_printf("HTTP/1.1 %u Fixture\r\nContent-Type: %s\r\nContent-Length: %" G_GSIZE_FORMAT "\r\nConnection: close\r\n%s\r\n",status,type,strlen(document),extra ?: ""); GOutputStream *out=g_io_stream_get_output_stream(G_IO_STREAM(connection)); g_assert_true(g_output_stream_write_all(out,reply,strlen(reply),NULL,NULL,&error)); g_assert_no_error(error); g_assert_true(g_output_stream_write_all(out,document,strlen(document),NULL,NULL,&error)); g_assert_no_error(error); g_output_stream_flush(out,NULL,NULL);
  }
  return NULL;
}
CwcAttachmentServer *cwc_attachment_server_start(guint scenario) { CwcAttachmentServer *s=g_new0(CwcAttachmentServer,1); s->scenario=scenario; s->listener=g_socket_listener_new(); s->cancel=g_cancellable_new(); g_autoptr(GError) error=NULL; g_autoptr(GInetAddress) loop=g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4); g_autoptr(GSocketAddress) address=g_inet_socket_address_new(loop,0),effective=NULL; g_assert_true(g_socket_listener_add_address(s->listener,address,G_SOCKET_TYPE_STREAM,G_SOCKET_PROTOCOL_TCP,NULL,&effective,&error)); g_assert_no_error(error); guint16 port=g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective)); s->url=g_strdup_printf("http://127.0.0.1:%u/",port); s->thread=g_thread_new("attachment-fixture",serve,s); return s; }
void cwc_attachment_server_stop(CwcAttachmentServer *s) { if(!s) return; g_cancellable_cancel(s->cancel); g_socket_listener_close(s->listener); g_thread_join(s->thread); g_object_unref(s->listener); g_object_unref(s->cancel); g_free(s->url); g_free(s->other_url); g_free(s); }
