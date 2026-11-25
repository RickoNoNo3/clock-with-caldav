/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
ESourceRegistry *cwc_registry_open(GCancellable *, GError **);
ESource *cwc_calendar_create_local(ESourceRegistry *, const gchar *, GCancellable *, GError **);
ESource *cwc_dav_source_for_extension(const gchar *,const gchar *,const gchar *,const gchar *,GError **);
ESource *cwc_dav_source(const gchar *, const gchar *, const gchar *, GError **);
ESource *cwc_calendar_create_dav(ESourceRegistry *, const gchar *, const gchar *, const gchar *, const gchar *, GCancellable *, GError **);
ESource *cwc_account_create(ESourceRegistry *, const gchar *, const gchar *, const gchar *, const gchar *, GCancellable *, GError **);
GPtrArray *cwc_account_discover(const gchar *, const gchar *, const gchar *, GCancellable *, GError **);
ECalClient *cwc_calendar_connect(ESource *, GCancellable *, GError **);
ECalClient *cwc_calendar_connect_cached(ESource *, GCancellable *, GError **);
GPtrArray *cwc_calendar_query_cached(ECalClient *, gint64, gint64, const GPtrArray *, GCancellable *, GError **);
GPtrArray *cwc_calendar_query(ECalClient *, gint64, gint64, GCancellable *, GError **);
typedef struct { gboolean saved_copy; gchar *message; GQuark error_domain; gint error_code; } CwcQueryInfo;
GPtrArray *cwc_calendar_query_pending_full(ECalClient *, gint64, gint64, const GPtrArray *, CwcQueryInfo *, GCancellable *, GError **);
GPtrArray *cwc_calendar_query_pending(ECalClient *, gint64, gint64, const GPtrArray *, GCancellable *, GError **);
gboolean cwc_calendar_is_local(ECalClient *);
gboolean cwc_calendar_save(ECalClient *, ICalComponent *, gboolean, ECalObjModType, GCancellable *, GError **);
gboolean cwc_calendar_remove(ECalClient *, ICalComponent *, ECalObjModType, GCancellable *, GError **);
ICalComponent *cwc_calendar_prepare_edit(ECalClient *, ICalComponent *, ECalObjModType, GCancellable *, GError **);

guint cwc_source_timeout_get(ESource *);
void cwc_source_timeout_set(ESource *,guint);

gboolean cwc_source_authorization_pending_get(ESource *);
void cwc_source_authorization_pending_set(ESource *,gboolean);
