/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
typedef enum { CWC_MEETING_NONE, CWC_MEETING_INVITE, CWC_MEETING_ACCEPT, CWC_MEETING_TENTATIVE, CWC_MEETING_DECLINE, CWC_MEETING_CANCEL } CwcMeetingAction;
/* Select server delivery without changing participation states. */
void cwc_meeting_use_server(ICalComponent *);
gboolean cwc_meeting_address_equal(const gchar *,const gchar *);
ICalComponent *cwc_meeting_prepare(ICalComponent *,ICalComponent *,const gchar *,CwcMeetingAction,GError **);
gboolean cwc_meeting_validate_scope(ICalComponent *,ICalComponent *,const gchar *,CwcMeetingAction,ECalObjModType,GError **);
gboolean cwc_meeting_validate(ICalComponent *,ICalComponent *,const gchar *,CwcMeetingAction,GError **);
/* Normalize server-owned delivery status and the default SERVER agent for
 * semantic comparisons; version digests preserve the original parameters. */
void cwc_meeting_strip_delivery_status(ICalProperty *);

gboolean cwc_meeting_tag_valid(const gchar *);
gboolean cwc_meeting_scheduled_equal(ICalComponent *, ICalComponent *, const gchar *);
gboolean cwc_meeting_attendee_edits_mergeable(ICalComponent *, ICalComponent *, const gchar *);
gboolean cwc_meeting_scheduled_applied(ICalComponent *, ICalComponent *, ICalComponent *, const gchar *);

/* Apply participant edits while retaining each occurrence's untouched parameters. */
ICalComponent *cwc_meeting_apply_people_delta(ICalComponent *,ICalComponent *,ICalComponent *,ICalComponent *,const gchar *,CwcMeetingAction,GError **);
