/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
typedef enum { CWC_BUSY_FREE, CWC_BUSY_TENTATIVE, CWC_BUSY_BUSY, CWC_BUSY_UNAVAILABLE, CWC_BUSY_OTHER } CwcBusyKind;
typedef struct { gint64 start,end; CwcBusyKind kind; } CwcBusyPeriod;
typedef struct { gchar *address,*message; gint64 start,end; gboolean complete; GArray *periods; GArray *coverage; } CwcFreeBusy;
CwcFreeBusy *cwc_free_busy_new(const gchar *,gint64,gint64);
CwcFreeBusy *cwc_free_busy_from_events(const GPtrArray *,gint64,gint64);
void cwc_free_busy_free(CwcFreeBusy *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcFreeBusy,cwc_free_busy_free)
/* Add a VFREEBUSY or VCALENDAR atomically. Explicit UTC DTSTART/DTEND
 * coverage distinguishes a confirmed empty calendar from missing data. */
gboolean cwc_free_busy_add(CwcFreeBusy *,ICalComponent *,GError **);
CwcFreeBusy *cwc_free_busy_parse(const gchar *,const gchar *,gint64,gint64,GError **);
/* Returns free intervals only when every subject has complete coverage. */
GArray *cwc_free_busy_common(const GPtrArray *,GError **);
