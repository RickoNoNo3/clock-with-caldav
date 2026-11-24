/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/managed-attachments.h"
#include "backends/outbox.h"
typedef struct {
  gchar *id,*source,*uid,*href,*etag,*revision,*managed_id,*rid,*filename,*type,*digest;
  ICalComponentKind kind;
  CwcAttachmentAction action;
  guint64 size;
  ICalComponent *base;
} CwcManagedAttempt;
void cwc_managed_attempt_free(CwcManagedAttempt *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcManagedAttempt,cwc_managed_attempt_free)
CwcOutboxLease *cwc_managed_attempt_claim(const gchar *,const gchar *,GError **);
CwcManagedAttempt *cwc_managed_attempt_read(const gchar *,const gchar *,GError **);
/* The caller holds the per-resource lease through submission and confirmation. */
CwcManagedAttempt *cwc_managed_attempt_begin(const gchar *,const gchar *,const CwcFamily *,CwcAttachmentAction,const gchar *,const gchar *,GBytes *,const gchar *,const gchar *,GError **);
gboolean cwc_managed_attempt_clear(const CwcManagedAttempt *,GError **);
/* Explicit acknowledgement checks the attempt identity under the lease. */
gboolean cwc_managed_attempt_acknowledge(const gchar *,const gchar *,const gchar *,GError **);

/* Fingerprints bind exports and removal to the selected file snapshot. */
typedef struct {
  gchar *key,*fingerprint,*source,*uid,*id,*title,*filename,*href;
  ICalComponentKind kind;
  CwcAttachmentAction action;
  GError *problem;
} CwcManagedEntry;
void cwc_managed_entry_free(CwcManagedEntry *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcManagedEntry,cwc_managed_entry_free)
gchar *cwc_managed_attempt_directory(void);
GPtrArray *cwc_managed_attempt_list(GCancellable *,GError **);
GBytes *cwc_managed_attempt_bytes(const gchar *,const gchar *,GError **);
gboolean cwc_managed_attempt_forget(const gchar *,const gchar *,GError **);
