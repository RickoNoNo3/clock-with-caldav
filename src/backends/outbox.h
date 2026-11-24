/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
#include "calendar/meeting.h"

typedef enum { CWC_AVAILABILITY_RESOURCE=1,CWC_AVAILABILITY_PROPERTY=2 } CwcAvailabilityOperation;
typedef struct {
  CwcAvailabilityOperation kind;
  gchar *collection,*inbox,*target,*binding,*original;
  gboolean present,zones,attempted;
} CwcAvailabilityChange;
typedef struct {
  CwcAvailabilityChange *availability;
  gchar *id, *calendar_uid, *revision, *last_error, *split_plan;
  ICalComponent *base, *draft;
  /* Owned VCALENDAR for whole-UID creation; draft identifies that family. */
  ICalComponent *resource;
  /* Typed whole-resource operations retain their original full family. */
  ICalComponentKind record_kind;
  ICalComponent *record_base;
  gchar *record_binding,*record_href,*record_connection;
  /* A move creates the whole target family before conditional source deletion. */
  gchar *meeting_identity, *schedule_tag;
  CwcMeetingAction meeting_action;
  gchar *move_calendar, *move_revision;
  guint move_stage;
  ECalObjModType scope;
  gboolean create, remove, copy;
  gboolean blocked;
  guint attempts;
  gint64 retry_at;
  guint64 generation;
  gint64 created, updated;
} CwcPending;

void cwc_pending_free(CwcPending *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcPending, cwc_pending_free)
/* NULL uses the user's XDG data directory. A supplied directory is an isolated store. */
gboolean cwc_outbox_store(const gchar *, CwcPending *, GError **);
CwcPending *cwc_outbox_read(const gchar *, const gchar *, GError **);
GPtrArray *cwc_outbox_list(const gchar *, GError **);
gboolean cwc_outbox_remove(const gchar *, const gchar *, guint64, GError **);
typedef struct _CwcOutboxLease CwcOutboxLease;
CwcOutboxLease *cwc_outbox_claim(const gchar *, const gchar *, GError **);
CwcOutboxLease *cwc_outbox_lease_ref(CwcOutboxLease *);
void cwc_outbox_lease_unref(CwcOutboxLease *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcOutboxLease, cwc_outbox_lease_unref)
