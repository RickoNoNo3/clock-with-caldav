/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "backends/attachment.h"
#include "backends/dav-collections.h"
#include "backends/source-settings.h"
#include "backends/managed-attachments.h"
#include <glib/gi18n-lib.h>
static void response_headers(SoupMessage *message,gpointer data G_GNUC_UNUSED) {
#if EDS_CHECK_VERSION(3,46,0)
  guint status=soup_message_get_status(message); SoupMessageHeaders *headers=soup_message_get_response_headers(message);
#else
  guint status=message->status_code; SoupMessageHeaders *headers=message->response_headers;
#endif
  const gchar *location=status>=300 && status<400 ? soup_message_headers_get_one(headers,"Location"):NULL;
  g_object_set_data_full(G_OBJECT(message),"cwc-attachment-redirect",g_strdup(location),g_free);
  /* EDS follows redirects above libsoup, independently of NO_REDIRECT. */
  if(location) soup_message_headers_remove(headers,"Location");
  soup_message_headers_remove(headers,"Retry-After");
}
void cwc_attachment_http_single_request(SoupMessage *message) {
  if(g_object_get_data(G_OBJECT(message),"cwc-attachment-single-request")) return;
  g_object_set_data(G_OBJECT(message),"cwc-attachment-single-request",GINT_TO_POINTER(1));
  soup_message_set_flags(message,soup_message_get_flags(message)|SOUP_MESSAGE_NO_REDIRECT);
  g_signal_connect(message,"got-headers",G_CALLBACK(response_headers),NULL);
}
const gchar *cwc_attachment_http_redirect(SoupMessage *message) { return g_object_get_data(G_OBJECT(message),"cwc-attachment-redirect"); }
static GBytes *read_bounded(GInputStream *stream,gsize limit,GCancellable *cancel,GError **error) {
  g_autoptr(GByteArray) data=g_byte_array_new(); guint8 buffer[32768]; gssize count;
  while((count=g_input_stream_read(stream,buffer,sizeof buffer,cancel,error))>0) {
    if(data->len+(gsize)count>limit) { g_set_error(error,G_IO_ERROR,G_IO_ERROR_NO_SPACE,_("Choose an attachment up to %u MiB"),(guint)(limit/(1024*1024))); return NULL; }
    g_byte_array_append(data,buffer,count);
  }
  if(count<0) return NULL;
  return g_byte_array_free_to_bytes(g_steal_pointer(&data));
}
ICalProperty *cwc_attachment_read_file(ICalProperty *old,GFile *file,GCancellable *cancel,GError **error) {
  g_autoptr(GFileInputStream) stream=g_file_read(file,cancel,error); if(!stream) return NULL;
  g_autoptr(GBytes) data=read_bounded(G_INPUT_STREAM(stream),CWC_ATTACHMENT_INLINE_LIMIT,cancel,error); if(!data) return NULL;
  g_autofree gchar *name=g_file_get_basename(file); gsize size=0; const guint8 *bytes=g_bytes_get_data(data,&size);
  g_autofree gchar *content=g_content_type_guess(name,bytes,MIN(size,4096),NULL),*type=content ? g_content_type_get_mime_type(content):g_strdup("application/octet-stream");
  return cwc_attachment_embed(old,data,name,type,error);
}
gboolean cwc_attachment_same_origin(const gchar *a,const gchar *b) {
#if EDS_CHECK_VERSION(3,46,0)
  g_autoptr(GUri) x=g_uri_parse(a,G_URI_FLAGS_NONE,NULL),y=g_uri_parse(b,G_URI_FLAGS_NONE,NULL);
  if(!x || !y || !g_uri_get_scheme(x) || !g_uri_get_scheme(y) || !g_uri_get_host(x) || !g_uri_get_host(y)) return FALSE;
  gint xp=g_uri_get_port(x),yp=g_uri_get_port(y); if(xp<0) xp=!g_ascii_strcasecmp(g_uri_get_scheme(x),"https") ? 443:80; if(yp<0) yp=!g_ascii_strcasecmp(g_uri_get_scheme(y),"https") ? 443:80;
  return !g_ascii_strcasecmp(g_uri_get_scheme(x) ?: "",g_uri_get_scheme(y) ?: "") && !g_ascii_strcasecmp(g_uri_get_host(x) ?: "",g_uri_get_host(y) ?: "") && xp==yp;
#else
  SoupURI *x=soup_uri_new(a),*y=soup_uri_new(b); gboolean match=x && y && !g_strcmp0(x->scheme,y->scheme) && !g_ascii_strcasecmp(x->host ?: "",y->host ?: "") && x->port==y->port; if(x) soup_uri_free(x); if(y) soup_uri_free(y); return match;
#endif
}
static gchar *redirect_uri(const gchar *base,const gchar *location) {
#if EDS_CHECK_VERSION(3,46,0)
  return g_uri_resolve_relative(base,location,G_URI_FLAGS_NONE,NULL);
#else
  SoupURI *x=soup_uri_new(base),*y=x ? soup_uri_new_with_base(x,location):NULL; gchar *text=y ? soup_uri_to_string(y,FALSE):NULL; if(y) soup_uri_free(y); if(x) soup_uri_free(x); return text;
#endif
}
static GBytes *download(ESourceRegistry *registry,ESource *source,const gchar *uri,GCancellable *cancel,GError **error) {
  g_autofree gchar *current=g_strdup(uri); g_autoptr(CwcSourceSettings) settings=source ? cwc_source_settings_read(registry,source):NULL;
  for(guint hops=0;hops<=5;hops++) {
    g_autoptr(ESource) anonymous=cwc_dav_source(_("Attachment download"),current,NULL,error); if(!anonymous) return NULL;
    gboolean account=settings && settings->url && cwc_attachment_same_origin(settings->url,current);
    if(account && registry && !e_source_registry_check_enabled(registry,source)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PERMISSION_DENIED,_("Enable the account before downloading this attachment")); return NULL; }
    /* Calendar credentials are used only for its own origin, including after
     * redirects. External attachment servers receive an anonymous request. */
    g_autoptr(EWebDAVSession) session=account ? cwc_dav_session_open(registry,source,cancel,error):e_webdav_session_new(anonymous); if(!session) return NULL;
    if(!account && !cwc_proxy_configure_session(SOUP_SESSION(session),registry,source,error)) return NULL;
    g_autoptr(CwcHttpMessage) message=e_webdav_session_new_message(session,"GET",current,error); if(!message) return NULL;
    cwc_attachment_http_single_request(message);
    g_autoptr(GInputStream) stream=e_soup_session_send_message_sync(E_SOUP_SESSION(session),message,cancel,error);
#if EDS_CHECK_VERSION(3,46,0)
    guint status=soup_message_get_status(message);
#else
    guint status=message->status_code;
#endif
    if(status>=300 && status<400 && status!=304) {
      if(error && *error) g_clear_error(error);
      const gchar *location=cwc_attachment_http_redirect(message); g_autofree gchar *next=location ? redirect_uri(current,location):NULL;
      if(!next || hops==5 || (!g_ascii_strncasecmp(current,"https:",6) && g_ascii_strncasecmp(next,"https:",6)!=0)) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The attachment server returned an invalid redirect")); return NULL; }
      g_free(current); current=g_steal_pointer(&next); continue;
    }
    if(!stream) return NULL;
    if(status!=200) { if(!error || !*error) g_set_error(error,G_IO_ERROR,G_IO_ERROR_FAILED,_("Attachment download failed (HTTP %u)"),status); return NULL; }
    return read_bounded(stream,CWC_ATTACHMENT_DOWNLOAD_LIMIT,cancel,error);
  }
  return NULL;
}
gboolean cwc_attachment_save_file(ESourceRegistry *registry,ESource *source,ICalProperty *property,GFile *file,GCancellable *cancel,GError **error) {
  g_autofree gchar *uri=cwc_attachment_uri(property); g_autoptr(GBytes) bytes=NULL;
  if(uri && g_ascii_strncasecmp(uri,"data:",5)!=0) {
    g_autofree gchar *id=cwc_attachment_parameter(property,I_CAL_MANAGEDID_PARAMETER);
    g_autofree gchar *mapped=NULL;
    if(id && source && registry && e_source_has_extension(source,E_SOURCE_EXTENSION_WEBDAV_BACKEND)) {
      g_autoptr(CwcManagedAttachments) caps=cwc_managed_attachments_for_source(registry,source,cancel,error); if(!caps) return FALSE;
      mapped=cwc_managed_attachment_download_uri(caps,uri,error); if(!mapped) return FALSE;
    }
    bytes=download(registry,source,mapped ?: uri,cancel,error);
  }
  else bytes=cwc_attachment_data(property,error);
  if(!bytes) return FALSE;
  gsize size=0; const gchar *data=g_bytes_get_data(bytes,&size);
  return g_file_replace_contents(file,data ?: "",size,NULL,FALSE,G_FILE_CREATE_PRIVATE,NULL,cancel,error);
}
