/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/outbox.h"
gboolean cwc_overlay_apply(ECalClient *, GPtrArray *, const GPtrArray *, GCancellable *, GError **);
void cwc_overlay_event(CwcEvent *);
