/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
/* Application component flags are never passed as EDS discovery filter bits. */
#define CWC_DAV_SUPPORTS_AVAILABILITY ((guint32)1 << 16)
typedef struct {gboolean calendar,known;guint32 supports;} CwcDavComponents;
gboolean cwc_dav_components_read(EWebDAVSession *,const gchar *,CwcDavComponents *,GCancellable *,GError **);
gboolean cwc_dav_components_create(EWebDAVSession *,const gchar *,const gchar *,const gchar *,const gchar *,guint32,GCancellable *,GError **);
