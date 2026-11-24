/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/free-busy.h"
typedef struct { GSocketListener *listener; GCancellable *cancel; GThread *thread; gchar *url; guint scenario; gint posts; gint64 start,end; } CwcTestScheduling;
gchar *cwc_test_scheduling_reply(const gchar *,guint);
CwcTestScheduling *cwc_test_scheduling_start(guint);
CwcTestScheduling *cwc_test_scheduling_start_range(guint,gint64,gint64);
void cwc_test_scheduling_stop(CwcTestScheduling *);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CwcTestScheduling,cwc_test_scheduling_stop)
