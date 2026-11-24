/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/free-busy.h"
typedef enum {CWC_AVAILABILITY_SINGLE=1,CWC_AVAILABILITY_ZONE_REFERENCES=2} CwcAvailabilityFlags;
/* Zone references require server negotiation; strict resources carry definitions. */
gboolean cwc_availability_validate(ICalComponent *,CwcAvailabilityFlags,GError **);
/* Monday is bit 0; the date bounds the profile and anchors its first occurrence. */
ICalComponent *cwc_availability_weekly(const gchar *,const gchar *,guint,guint,guint,GError **);
/* Complete, clipped, nonoverlapping periods include FREE and busy intervals. */
GArray *cwc_availability_periods(ICalComponent *,gint64,gint64,GCancellable *,GError **);
/* Sources retain independent timezone definitions; duplicate profile UIDs fail. */
GArray *cwc_availability_periods_many(const GPtrArray *,gint64,gint64,GCancellable *,GError **);
/* Only complete scheduled coverage can establish combined free intervals. */
GArray *cwc_availability_overlay(const GArray *,const CwcFreeBusy *,gint64,gint64,GCancellable *,GError **);
