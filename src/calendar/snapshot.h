/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
typedef struct {
  gchar *uid, *name, *color;
  gboolean selected, writable, default_calendar;
} CwcCalendar;
typedef enum {
  CWC_SNAPSHOT_OFFLINE = 1 << 0,
  CWC_SNAPSHOT_SIGN_IN = 1 << 1,
  CWC_SNAPSHOT_SYNC_FAILED = 1 << 2
} CwcSnapshotState;
typedef struct {
  guint state;
  GPtrArray *calendars, *events;
  GString *errors;
  guint pending_count;
} CwcSnapshot;
CwcSnapshot *cwc_snapshot_copy_calendars(const CwcSnapshot *);
void cwc_snapshot_free(CwcSnapshot *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcSnapshot, cwc_snapshot_free)
void cwc_snapshot_load_async(gint64, gint64, const gchar *, GCancellable *, GAsyncReadyCallback, gpointer);
CwcSnapshot *cwc_snapshot_load_finish(GAsyncResult *, GError **);
CwcCalendar *cwc_snapshot_calendar(CwcSnapshot *, const gchar *);
gchar *cwc_snapshot_status(CwcSnapshot *);
