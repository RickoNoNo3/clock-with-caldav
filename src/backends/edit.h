/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
#include "calendar/meeting.h"
typedef struct { ICalComponent *component; gchar *revision, *schedule_tag; } CwcEditVersion;
void cwc_edit_version_free(CwcEditVersion *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcEditVersion, cwc_edit_version_free)
gboolean cwc_calendar_refresh_for_edit(ECalClient *, GCancellable *, GError **);
CwcEditVersion *cwc_calendar_edit_version(ECalClient *, ICalComponent *, ECalObjModType, GCancellable *, GError **);
CwcEditVersion *cwc_calendar_receipt(ECalClient *, const gchar *, GCancellable *, GError **);
gboolean cwc_calendar_save_revision(ECalClient *, ICalComponent *, gboolean, ECalObjModType, const gchar *, GCancellable *, GError **);
gboolean cwc_calendar_remove_revision(ECalClient *, ICalComponent *, ECalObjModType, const gchar *, GCancellable *, GError **);
gboolean cwc_calendar_is_conflict(const GError *);
gboolean cwc_calendar_recover_cached(ECalClient *, GPtrArray *, CwcQueryInfo *, GCancellable *, GError **);
/* Remote href is absolute; etag is the unquoted strong entity tag. */
typedef struct { ICalComponent *calendar; GPtrArray *family; gchar *revision, *schedule_tag, *href, *etag; } CwcFamily;
void cwc_family_free(CwcFamily *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcFamily, cwc_family_free)
CwcFamily *cwc_calendar_family_read(ECalClient *, const gchar *, GCancellable *, GError **);
gboolean cwc_calendar_family_write(ECalClient *, const gchar *, ICalComponent *, const gchar *, GCancellable *, GError **);
ICalComponent *cwc_calendar_family_calendar(ECalClient *, ICalComponent *, const GPtrArray *);
gboolean cwc_calendar_family_wait(ECalClient *, const gchar *, ICalComponent *, GCancellable *, GError **);

gboolean cwc_calendar_family_write_scheduled(ECalClient *, const gchar *, ICalComponent *, const gchar *, GCancellable *, GError **);
gboolean cwc_calendar_family_write_meeting(ECalClient *, const gchar *, ICalComponent *, const gchar *, GCancellable *, GError **);

gboolean cwc_calendar_save_meeting_revision(ECalClient *,ICalComponent *,gboolean,ECalObjModType,const gchar *,const gchar *,CwcMeetingAction,GCancellable *,GError **);
