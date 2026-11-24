/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
typedef struct { ICalComponent *calendar; gchar *uid,*href,*version,*pending_id,*pending_binding,*pending_connection; guint64 pending_generation; gboolean pending_remove,pending_blocked; } CwcRecord;
void cwc_record_free(CwcRecord *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcRecord,cwc_record_free)
const gchar *cwc_record_extension(ICalComponentKind);
ECalClient *cwc_records_connect(ESource *,ICalComponentKind,GCancellable *,GError **);
ESource *cwc_records_create_local(ESourceRegistry *,const gchar *,ICalComponentKind,GCancellable *,GError **);
ESource *cwc_records_create_dav(ESourceRegistry *,const gchar *,const gchar *,const gchar *,const gchar *,ICalComponentKind,GCancellable *,GError **);
ICalComponent *cwc_record_primary(ICalComponent *,ICalComponentKind);
ICalComponent *cwc_record_component(const CwcRecord *,ICalComponentKind);
ICalComponent *cwc_record_new(ICalComponentKind);
gboolean cwc_record_validate(ICalComponent *,ICalComponentKind,GError **);
GPtrArray *cwc_records_load(ECalClient *,ICalComponentKind,GCancellable *,GError **);
/* Replaces or deletes one complete UID resource. Expected versions protect
 * every instance; HTTP writes additionally use conditional request headers. */
gboolean cwc_records_write(ECalClient *,ICalComponentKind,ICalComponent *,const CwcRecord *,GCancellable *,GError **);
/* Reports a server Retry-After deadline on HTTP 429/503 write failures. */
gboolean cwc_records_write_with_retry(ECalClient *,ICalComponentKind,ICalComponent *,const CwcRecord *,gint64 *,GCancellable *,GError **);
/* Display reads may use a verified saved snapshot on transport failure. Mutation
 * and managed-attachment reads use cwc_records_load for current server state. */
typedef struct { gboolean saved_copy,readonly; gint64 saved_at; gchar *message; } CwcRecordsLoadInfo;
void cwc_records_load_info_clear(CwcRecordsLoadInfo *);
GPtrArray *cwc_records_load_for_display(ECalClient *,ICalComponentKind,gboolean,CwcRecordsLoadInfo *,GCancellable *,GError **);
