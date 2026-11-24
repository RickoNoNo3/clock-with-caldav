/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/availability.h"
typedef struct {
  gchar *summary,*description,*location,*url,*classification,*busy;
  gchar *start,*end,*start_zone,*end_zone,*duration,*rule,*recurrence,*recurrence_zone,*recurrence_range;
  gint priority;
} CwcAvailabilityFields;
void cwc_availability_fields_free(CwcAvailabilityFields *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcAvailabilityFields,cwc_availability_fields_free)
/* Index -1 is the profile; nonnegative indices select AVAILABLE components. */
CwcAvailabilityFields *cwc_availability_fields_read(ICalComponent *,gint,CwcAvailabilityFlags,GError **);
ICalComponent *cwc_availability_fields_apply(ICalComponent *,gint,const CwcAvailabilityFields *,CwcAvailabilityFlags,GError **);
ICalComponent *cwc_availability_fields_insert(ICalComponent *,gint *,CwcAvailabilityFlags,GError **);
/* Removing a master removes its UID family; an exception removes only itself. */
ICalComponent *cwc_availability_fields_remove(ICalComponent *,gint,CwcAvailabilityFlags,GError **);

typedef enum {CWC_AVAIL_DATE, CWC_AVAIL_EXDATE, CWC_AVAIL_PERIOD_END, CWC_AVAIL_PERIOD_DURATION, CWC_AVAIL_DATE_ADVANCED} CwcAvailabilityDateKind;
typedef struct {CwcAvailabilityDateKind kind;gchar *start,*zone,*end,*duration,*wire;} CwcAvailabilityDate;
void cwc_availability_date_free(CwcAvailabilityDate *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcAvailabilityDate,cwc_availability_date_free)
GPtrArray *cwc_availability_dates_read(ICalComponent *,gint,CwcAvailabilityFlags,GError **);
/* Row -1 appends; a NULL date removes the selected row. */
ICalComponent *cwc_availability_dates_apply(ICalComponent *,gint,gint,const CwcAvailabilityDate *,CwcAvailabilityFlags,GError **);
ICalComponent *cwc_availability_exception_insert(ICalComponent *,gint,const gchar *,const gchar *,const gchar *,gint *,CwcAvailabilityFlags,GError **);
