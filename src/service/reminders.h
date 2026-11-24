/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
#define CWC_TYPE_REMINDERS (cwc_reminders_get_type())
G_DECLARE_FINAL_TYPE(CwcReminders, cwc_reminders, CWC, REMINDERS, GObject)
CwcReminders *cwc_reminders_new(ESourceRegistry *);
void cwc_reminders_recheck(CwcReminders *);
