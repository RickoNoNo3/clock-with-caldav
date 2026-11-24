/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
#include "calendar/attachment.h"
#define CWC_ATTACHMENT_INLINE_LIMIT (16*1024*1024)
#define CWC_ATTACHMENT_DOWNLOAD_LIMIT (64*1024*1024)
ICalProperty *cwc_attachment_read_file(ICalProperty *,GFile *,GCancellable *,GError **);
gboolean cwc_attachment_save_file(ESourceRegistry *,ESource *,ICalProperty *,GFile *,GCancellable *,GError **);

/* Suppress EDS redirects and response-driven retries for this message. */
void cwc_attachment_http_single_request(SoupMessage *);
const gchar *cwc_attachment_http_redirect(SoupMessage *);

/* Scheme, host and effective port define a credential origin. */
gboolean cwc_attachment_same_origin(const gchar *,const gchar *);
