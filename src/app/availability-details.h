/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include "calendar/availability-fields.h"
/* Returns a complete calendar on Apply; cancellation leaves the draft intact. */
gchar *cwc_availability_details_edit(GtkWindow *,const gchar *,CwcAvailabilityFlags,GError **);
