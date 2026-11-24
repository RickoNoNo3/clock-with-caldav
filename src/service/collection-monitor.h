/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
#define CWC_TYPE_COLLECTION_MONITOR (cwc_collection_monitor_get_type())
G_DECLARE_FINAL_TYPE(CwcCollectionMonitor,cwc_collection_monitor,CWC,COLLECTION_MONITOR,GObject)
CwcCollectionMonitor *cwc_collection_monitor_new(ESourceRegistry *);
void cwc_collection_monitor_stop(CwcCollectionMonitor *);
/* A manual refresh includes enabled sources with automatic refresh disabled. */
void cwc_collection_monitor_refresh(CwcCollectionMonitor *);
GError *cwc_collection_monitor_dup_error(CwcCollectionMonitor *,const gchar *);
gint64 cwc_collection_monitor_updated(CwcCollectionMonitor *,const gchar *);

/* Returns the root ESource identity shared by every calendar under one account. */
gchar *cwc_collection_monitor_account_id(ESourceRegistry *,ESource *);
guint cwc_collection_monitor_account_retry_seconds(guint failures);
