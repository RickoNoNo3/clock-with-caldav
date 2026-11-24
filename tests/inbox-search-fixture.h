/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/inbox.h"
gchar *cwc_test_inbox_collection(ESourceRegistry *,ESource *,const gchar *);
ESource *cwc_test_inbox_source(ESourceRegistry *,const gchar *,const gchar *,const gchar *);
ICalComponent *cwc_test_inbox_calendar(const gchar *,const gchar *);
