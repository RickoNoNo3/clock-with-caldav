/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
#define CWC_TYPE_INBOX_MONITOR (cwc_inbox_monitor_get_type())
G_DECLARE_FINAL_TYPE(CwcInboxMonitor,cwc_inbox_monitor,CWC,INBOX_MONITOR,GObject)
CwcInboxMonitor *cwc_inbox_monitor_new(ESourceRegistry *);
void cwc_inbox_monitor_stop(CwcInboxMonitor *);
/* A manual refresh includes enabled sources with automatic refresh disabled. */
void cwc_inbox_monitor_refresh(CwcInboxMonitor *);
GError *cwc_inbox_monitor_dup_error(CwcInboxMonitor *,const gchar *);
gint64 cwc_inbox_monitor_updated(CwcInboxMonitor *,const gchar *);
