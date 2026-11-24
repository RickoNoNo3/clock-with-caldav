/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
#include "calendar/free-busy.h"
CwcFreeBusy *cwc_calendar_free_busy(ECalClient *,gint64,gint64,GCancellable *,GError **);
/* A result per unique address; individual provider errors remain on the result.
 * Cancellation and invalid inputs fail the whole request. */
GPtrArray *cwc_participants_free_busy(ECalClient *,const gchar *const *,gint64,gint64,GCancellable *,GError **);
gchar *cwc_free_busy_email(const gchar *,GError **);

GPtrArray *cwc_participants_free_busy_as(ECalClient *,const gchar *,const gchar *const *,gint64,gint64,GCancellable *,GError **);
/* Current VEVENT and stored VFREEBUSY data, excluding computed availability. */
CwcFreeBusy *cwc_calendar_scheduled_busy(ECalClient *,gint64,gint64,GCancellable *,GError **);
