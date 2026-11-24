/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
/* NULL without an error means the reminder no longer occurs at this time. */
EReminderData *cwc_reminder_current(ECalClient *,const EReminderData *,ICalTimezone *,GCancellable *,GError **);
