/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
typedef enum {
  CWC_PERSON_ADDRESS,CWC_PERSON_NAME,CWC_PERSON_ROLE,CWC_PERSON_STATUS,
  CWC_PERSON_TYPE,CWC_PERSON_RSVP,CWC_PERSON_SENT_BY,CWC_PERSON_DIRECTORY,
  CWC_PERSON_LANGUAGE,CWC_PERSON_FIELDS
} CwcPersonField;
/* NULL denotes an ambiguous field, which the form preserves on the raw page. */
gchar *cwc_person_value(ICalProperty *,CwcPersonField);
/* NULL field inputs retain existing values and all unedited parameters. */
ICalProperty *cwc_person_build(ICalProperty *,gboolean,const gchar *const *,GError **);
gboolean cwc_people_replace(ICalComponent *,const GPtrArray *,GError **);

/* Restore quoted participant CN values from an original content line or VEVENT. */
ICalProperty *cwc_person_parse(const gchar *);
void cwc_people_restore_text(ICalComponent *,const gchar *);

gboolean cwc_people_has_participants(ICalComponent *);
void cwc_people_restore_resource(ICalComponent *,const gchar *);

/* Local EDS transport: preserve trimmed CN whitespace with a bound suffix. */
void cwc_people_prepare_local(ICalComponent *);
void cwc_people_restore_local(ICalComponent *);
