/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/edit.h"
typedef struct {
  gint refs;
  gchar *source, *principal, *inbox, *href, *etag, *text, *uid, *summary, *method;
  ICalComponent *calendar, *identity;
  GError *error;
} CwcInboxMessage;
CwcInboxMessage *cwc_inbox_message_new(const gchar *, const gchar *, const gchar *, const gchar *, const gchar *);
CwcInboxMessage *cwc_inbox_message_ref(CwcInboxMessage *);
void cwc_inbox_message_unref(CwcInboxMessage *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcInboxMessage,cwc_inbox_message_unref)
/* Resolve a direct child of the advertised inbox on the same HTTP origin. */
gchar *cwc_inbox_resource_uri(const gchar *,const gchar *,GError **);
GPtrArray *cwc_inbox_read(ECalClient *,GCancellable *,GError **);
gboolean cwc_inbox_acknowledge(ECalClient *,const CwcInboxMessage *,GCancellable *,GError **);
/* Absence counts as completion only after verified discovery and conditional DELETE. */
gboolean cwc_inbox_acknowledge_if_present(ECalClient *,const CwcInboxMessage *,GCancellable *,GError **);

typedef struct {
  gchar *calendar_uid,*name,*url,*color;
  gboolean writable;
  CwcEditVersion *version;
  ICalTimezone *start_zone,*end_zone;
} CwcInboxEvent;
typedef struct { GPtrArray *events; GString *errors; } CwcInboxSearch;
void cwc_inbox_search_free(CwcInboxSearch *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcInboxSearch,cwc_inbox_search_free)
CwcInboxSearch *cwc_inbox_find_events(ECalClient *,const CwcInboxMessage *,GCancellable *,GError **);
