/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
#include "backends/edit.h"
typedef struct {
  gboolean supported,per_instance,max_size_known,max_count_known,download_rebase;
  guint64 max_size,max_count;
  gchar *home,*download_origin;
} CwcManagedAttachments;
void cwc_managed_attachments_free(CwcManagedAttachments *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcManagedAttachments,cwc_managed_attachments_free)
CwcManagedAttachments *cwc_managed_attachments_discover(EWebDAVSession *,const gchar *,GCancellable *,GError **);
CwcManagedAttachments *cwc_managed_attachments_for_source(ESourceRegistry *,ESource *,GCancellable *,GError **);
gboolean cwc_managed_attachments_limits(EWebDAVSession *,CwcManagedAttachments *,const gchar *,GCancellable *,GError **);
typedef enum { CWC_ATTACHMENT_ADD,CWC_ATTACHMENT_UPDATE,CWC_ATTACHMENT_REMOVE } CwcAttachmentAction;
typedef struct {
  gboolean committed,indeterminate,reload;
  gchar *managed_id,*etag;
  ICalComponent *calendar; /* Protocol representation; callers validate UID and affected instances. */
  GError *problem;
} CwcManagedAttachmentResult;
void cwc_managed_attachment_result_free(CwcManagedAttachmentResult *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcManagedAttachmentResult,cwc_managed_attachment_result_free)
/* A transport failure after submitting a POST has an indeterminate outcome.
 * Callers reload and reconcile before offering another mutation. */
CwcManagedAttachmentResult *cwc_managed_attachment_change(EWebDAVSession *,const CwcManagedAttachments *,const gchar *,const gchar *,CwcAttachmentAction,const gchar *,const gchar *,GBytes *,const gchar *,const gchar *,guint64,GCancellable *,GError **);
gchar *cwc_managed_attachment_download_uri(const CwcManagedAttachments *,const gchar *,GError **);

/* Checks the saved family revision and persists an attempt before submission.
 * current is the authoritative resource read after the single POST. Pending
 * attempts block another submission until explicit acknowledgement. */
typedef struct {
  CwcManagedAttachmentResult *request;
  CwcFamily *current;
  GError *problem;
} CwcManagedChange;
void cwc_managed_change_free(CwcManagedChange *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcManagedChange,cwc_managed_change_free)
CwcManagedChange *cwc_managed_attachment_apply(ECalClient *,const gchar *,const gchar *,CwcAttachmentAction,const gchar *,const gchar *,GBytes *,const gchar *,const gchar *,GCancellable *,GError **);

/* Complete resource adapters preserve the client component type. */
ICalComponentKind cwc_managed_client_kind(ECalClient *);
ICalComponentKind cwc_managed_calendar_kind(ICalComponent *);
CwcFamily *cwc_managed_family_read(ECalClient *,const gchar *,GCancellable *,GError **);
