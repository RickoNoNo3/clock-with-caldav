/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
#include "backends/dav-components.h"
typedef struct {
  gboolean known, write_properties, bind, unbind, delete_known, remove;
} CwcDavAccess;
typedef struct {
  GPtrArray *calendars; /* EWebDAVDiscoveredSource */
  GPtrArray *homes; /* advertised homes and parents of directly addressed calendars */
  GHashTable *access; /* URL to CwcDavAccess */
  GString *warnings;
} CwcDavCatalog;
EWebDAVSession *cwc_dav_session_open(ESourceRegistry *, ESource *, GCancellable *, GError **);
void cwc_dav_catalog_free(CwcDavCatalog *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcDavCatalog, cwc_dav_catalog_free)
gboolean cwc_dav_collection_access(ESourceRegistry *, ESource *, CwcDavAccess *, GCancellable *, GError **);
CwcDavCatalog *cwc_dav_catalog_load(ESourceRegistry *, ESource *, GCancellable *, GError **);
const CwcDavAccess *cwc_dav_catalog_access(CwcDavCatalog *, const gchar *);
gchar *cwc_dav_collection_create(ESourceRegistry *, ESource *, const gchar *, const gchar *, const gchar *, const gchar *, guint32, GCancellable *, GError **);
gboolean cwc_dav_collection_update(ESourceRegistry *, ESource *, const gchar *, const gchar *, const gchar *, const gchar *, GCancellable *, GError **);
gboolean cwc_dav_collection_delete(ESourceRegistry *, ESource *, const gchar *, GCancellable *, GError **);
gboolean cwc_dav_sources_refresh(ESourceRegistry *, ESource *, GCancellable *, GError **);
