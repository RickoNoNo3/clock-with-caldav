/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <glib.h>
guint cwc_locale_week_start(void);
typedef struct { gint64 start, end; guint lane, lanes; gpointer data; } CwcSpan;
void cwc_layout_spans(GArray *);
/* Each piece has a constant display offset and occupies wall-clock minutes.
 * The date is a calendar date independent of the instant at its midnight. */
typedef struct {
  gint64 start,end;
  gint offset;
  double minute,end_minute;
  gboolean before,after;
} CwcDayPiece;
GArray *cwc_layout_day_pieces(GTimeZone *,const GDate *,gint64,gint64);
GDateTime *cwc_layout_wall_time(GTimeZone *,const GDate *,gint,gint,gboolean);
