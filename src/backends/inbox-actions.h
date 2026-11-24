/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/inbox.h"
#include "backends/replay.h"
typedef struct {
  gint refs;
  gchar *id,*binding,*fingerprint,*last_error,*error_domain;
  CwcInboxMessage *message;
  gboolean blocked;
  guint attempts; gint error_code;
  gint64 created,retry_at;
} CwcInboxAck;
CwcInboxAck *cwc_inbox_ack_ref(CwcInboxAck *);
void cwc_inbox_ack_unref(CwcInboxAck *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcInboxAck,cwc_inbox_ack_unref)
GPtrArray *cwc_inbox_acks_list(const gchar *,GError **);
/* TRUE means the confirmation is durably saved; unresolved requests remain listed.
 * Submit and replay verify the source binding before connecting. */
gboolean cwc_inbox_ack_submit(ESourceRegistry *,ESource *,CwcInboxMessage *,const gchar *,GCancellable *,GError **);
gboolean cwc_inbox_ack_cancel(CwcInboxAck *,GError **);
CwcReplayResult *cwc_inbox_acks_replay(ESourceRegistry *,GCancellable *,GError **);
gboolean cwc_inbox_acks_forget(const gchar *,GError **);
