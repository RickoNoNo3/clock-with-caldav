/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "config.h"
#include <libecal/libecal.h>

/* Both duration APIs express signed seconds. */
static inline gint cwc_ical_duration_seconds(ICalDuration *duration) {
#if HAVE_I_CAL_DURATION_AS_SECONDS
  return i_cal_duration_as_seconds(duration);
#else
  return i_cal_duration_as_int(duration);
#endif
}
static inline ICalDuration *cwc_ical_duration_new_seconds(gint seconds) {
#if HAVE_I_CAL_DURATION_NEW_FROM_SECONDS
  return i_cal_duration_new_from_seconds(seconds);
#else
  return i_cal_duration_new_from_int(seconds);
#endif
}

/* EDS switched its HTTP API from SoupRequestHTTP to SoupMessage with Soup 3.
 * The scoped message owner also releases the legacy request, including when
 * a caller leaves before sending. The request itself retains the message. */
typedef SoupMessage CwcHttpMessage;
static inline void cwc_http_message_unref(CwcHttpMessage *message) {
#if !EDS_CHECK_VERSION(3,46,0)
  gpointer request=g_object_steal_data(G_OBJECT(message),"cwc-legacy-http-request");
  if(request) g_object_unref(request);
#endif
  g_object_unref(message);
}
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcHttpMessage,cwc_http_message_unref)

#if !EDS_CHECK_VERSION(3,46,0)
static inline SoupMessage *cwc_webdav_message_new(EWebDAVSession *session,const gchar *method,const gchar *url,GError **error) {
  SoupRequestHTTP *request=e_webdav_session_new_request(session,method,url,error);
  if(!request) return NULL;
  SoupMessage *message=soup_request_http_get_message(request);
  g_object_set_data_full(G_OBJECT(message),"cwc-legacy-http-request",request,g_object_unref);
  return message;
}
static inline SoupRequestHTTP *cwc_legacy_http_request(SoupMessage *message) {
  return g_object_get_data(G_OBJECT(message),"cwc-legacy-http-request");
}
static inline GByteArray *cwc_soup_send_message_simple(ESoupSession *session,SoupMessage *message,GCancellable *cancel,GError **error) {
  return e_soup_session_send_request_simple_sync(session,cwc_legacy_http_request(message),cancel,error);
}
static inline GInputStream *cwc_soup_send_message(ESoupSession *session,SoupMessage *message,GCancellable *cancel,GError **error) {
  return e_soup_session_send_request_sync(session,cwc_legacy_http_request(message),cancel,error);
}
#define e_webdav_session_new_message cwc_webdav_message_new
#define e_soup_session_send_message_simple_sync cwc_soup_send_message_simple
#define e_soup_session_send_message_sync cwc_soup_send_message
#define e_source_webdav_dup_uri e_source_webdav_dup_soup_uri
#define e_source_webdav_set_uri e_source_webdav_set_soup_uri
#define E_SOUP_SESSION_ERROR SOUP_HTTP_ERROR
#endif
