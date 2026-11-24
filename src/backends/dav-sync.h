/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/dav-collections.h"
typedef struct {
  gchar *uid;
  ICalComponentKind kind;
  GHashTable *instances; /* recurrence identifier; empty string is the master */
} CwcDavIdentity;
void cwc_dav_identity_free(CwcDavIdentity *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcDavIdentity,cwc_dav_identity_free)
CwcDavIdentity *cwc_dav_identity_copy(const CwcDavIdentity *);
gboolean cwc_dav_identity_valid(const CwcDavIdentity *);
CwcDavIdentity *cwc_dav_identity_parse(const gchar *,gsize,GError **);
typedef struct {
  gchar *token;
  GHashTable *changes; /* canonical resource URL -> ETag; NULL means deleted */
  GHashTable *identities; /* optional canonical URL -> CwcDavIdentity */
  gboolean reset, truncated;
  guint pages;
} CwcDavDelta;
void cwc_dav_delta_free(CwcDavDelta *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcDavDelta,cwc_dav_delta_free)
CwcDavDelta *cwc_dav_delta_parse(const gchar *,const gchar *,gsize,GError **);
/* Returns a complete change set. A reset replaces the caller's prior inventory. */
CwcDavDelta *cwc_dav_delta_fetch(EWebDAVSession *,const gchar *,const gchar *,GCancellable *,GError **);
/* A complete inventory has a token and only live resources with entity tags. */
gboolean cwc_dav_delta_is_inventory(const gchar *,const CwcDavDelta *,GError **);
/* Apply a complete report to a prior inventory; deletion entries remove resources. */
CwcDavDelta *cwc_dav_delta_apply(const CwcDavDelta *,const CwcDavDelta *,GError **);
/* Collection-scoped REPORT transport; endpoint changes require rediscovery. */
GByteArray *cwc_dav_sync_report(EWebDAVSession *,const gchar *,EXmlDocument *,GCancellable *,GError **);
gchar *cwc_dav_sync_resource_uri(const gchar *,const gchar *,GError **);
/* Populate missing resource identities with batched, version-checked multiget. */
gboolean cwc_dav_sync_identify(EWebDAVSession *,const gchar *,CwcDavDelta *,GCancellable *,GError **);
/* A false match is a valid observation while EDS is still applying changes. */
gboolean cwc_dav_sync_objects_match(const CwcDavDelta *,ICalComponentKind,const GSList *,gboolean *,GError **);
gboolean cwc_dav_sync_cache_matches(const CwcDavDelta *,ECalClient *,GCancellable *,gboolean *,GError **);
