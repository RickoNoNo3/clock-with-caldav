/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/replay.h"
#define CWC_TYPE_SYNCHRONIZATION (cwc_synchronization_get_type())
G_DECLARE_FINAL_TYPE(CwcSynchronization, cwc_synchronization, CWC, SYNCHRONIZATION, GObject)
gchar *cwc_synchronization_error_summary(const GError *error);
CwcSynchronization *cwc_synchronization_new(ESourceRegistry *);
void cwc_synchronization_stop(CwcSynchronization *);
gint64 cwc_synchronization_collection_updated(CwcSynchronization *,const gchar *);
GError *cwc_synchronization_collection_error(CwcSynchronization *,const gchar *);
