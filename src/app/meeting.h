/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/meeting.h"
typedef gboolean (*CwcMeetingPrepared)(GtkWidget *,ICalComponent *,const gchar *,CwcMeetingAction,GtkWidget *);
GtkWidget *cwc_meeting_open(GtkWindow *,const gchar *,ICalComponent *,ICalComponent *,const gchar *,const gchar *,CwcMeetingAction,ECalObjModType,CwcMeetingPrepared);
ICalComponent *cwc_meeting_opened(GtkWidget *);
const gchar *cwc_meeting_action_name(CwcMeetingAction);
const gchar *cwc_meeting_schedule_tag(GtkWidget *);
