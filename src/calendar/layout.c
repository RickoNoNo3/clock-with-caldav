/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/layout.h"
#include <string.h>
#if HAVE_NL_TIME_WEEK_INFO
#include <langinfo.h>
#endif
/* Match GtkCalendar's locale week origin; Sunday is numbered zero. */
guint cwc_locale_week_start(void) {
#if HAVE_NL_TIME_WEEK_INFO
  guint first=(guchar)nl_langinfo(_NL_TIME_FIRST_WEEKDAY)[0];
  const gchar *encoded=nl_langinfo(_NL_TIME_WEEK_1STDAY);guint32 origin;memcpy(&origin,&encoded,sizeof origin);
  if(first>=1 && first<=7 && (origin==19971130 || origin==19971201)) return ((origin==19971201 ? 1:0)+first-1)%7;
#endif
  const gchar *text=g_dgettext("gtk30","calendar:week_start:0");
  return g_str_has_prefix(text,"calendar:week_start:") && strlen(text)==21 && text[20]>='0' && text[20]<='6' ? text[20]-'0':0;
}
static gint order(gconstpointer a, gconstpointer b) {
  const CwcSpan *x = a, *y = b;
  if (x->start != y->start) return x->start < y->start ? -1 : 1;
  return x->end > y->end ? -1 : x->end < y->end ? 1 : 0;
}
void cwc_layout_spans(GArray *spans) {
  g_array_sort(spans, order);
  guint first = 0;
  while (first < spans->len) {
    guint last = first + 1;
    gint64 end = g_array_index(spans, CwcSpan, first).end;
    while (last < spans->len && g_array_index(spans, CwcSpan, last).start < end) {
      end = MAX(end, g_array_index(spans, CwcSpan, last).end);
      last++;
    }
    g_autoptr(GArray) lanes = g_array_new(FALSE, FALSE, sizeof(gint64));
    for (guint i = first; i < last; i++) {
      CwcSpan *s = &g_array_index(spans, CwcSpan, i);
      guint lane = 0;
      while (lane < lanes->len && g_array_index(lanes, gint64, lane) > s->start) lane++;
      if (lane == lanes->len) g_array_append_val(lanes, s->end);
      else g_array_index(lanes, gint64, lane) = s->end;
      s->lane = lane;
    }
    for (guint i = first; i < last; i++) g_array_index(spans, CwcSpan, i).lanes = lanes->len;
    first = last;
  }
}
static gint64 nominal_midnight(const GDate *date) {
  g_autoptr(GDateTime) utc=g_date_time_new_utc(g_date_get_year(date),g_date_get_month(date),g_date_get_day(date),0,0,0);
  return g_date_time_to_unix(utc);
}
static gint interval_at(GTimeZone *zone,gint64 instant) {return g_time_zone_find_interval(zone,G_TIME_TYPE_UNIVERSAL,instant);}
static gint64 interval_end(GTimeZone *zone,gint64 from,gint64 limit) {
  gint current=interval_at(zone,from);
  if(interval_at(zone,limit-1)==current) return limit;
  gint64 low=from+1,high=limit-1;
  while(low<high) {gint64 middle=low+(high-low)/2;if(interval_at(zone,middle)==current) low=middle+1;else high=middle;}
  return low;
}
GArray *cwc_layout_day_pieces(GTimeZone *zone,const GDate *date,gint64 start,gint64 end) {
  GArray *pieces=g_array_new(FALSE,FALSE,sizeof(CwcDayPiece));
  g_return_val_if_fail(zone && date && g_date_valid(date),pieces);
  if(end<start) return pieces;
  gint64 nominal=nominal_midnight(date),center=nominal-g_time_zone_get_offset(zone,interval_at(zone,nominal));
  /* Center on the observed offset; the surrounding days include civil jumps
   * and both occurrences of a repeated midnight. */
  gint64 cursor=center-2*86400,limit=center+3*86400;
  while(cursor<limit) {
    gint offset=g_time_zone_get_offset(zone,interval_at(zone,cursor));gint64 next=interval_end(zone,cursor,limit);
    gint64 lower=MAX(cursor,nominal-offset),upper=MIN(next,nominal+86400-offset);
    gint64 from=MAX(start,lower),to=MIN(end,upper);
    if(to>from || (start==end && start>=lower && start<upper)) {
      CwcDayPiece piece={from,to,offset,(from+offset-nominal)/60.0,(to+offset-nominal)/60.0,from>start,to<end};
      CwcDayPiece *previous=pieces->len ? &g_array_index(pieces,CwcDayPiece,pieces->len-1):NULL;
      if(previous && previous->end==from && previous->offset==offset) {previous->end=to;previous->end_minute=piece.end_minute;previous->after=piece.after;}
      else g_array_append_val(pieces,piece);
    }
    cursor=next;
  }
  return pieces;
}
GDateTime *cwc_layout_wall_time(GTimeZone *zone,const GDate *date,gint minute,gint preferred,gboolean prefer) {
  g_return_val_if_fail(zone && date && g_date_valid(date),NULL);
  gint64 wall=nominal_midnight(date)+(gint64)minute*60;
  gint64 center=wall-g_time_zone_get_offset(zone,interval_at(zone,wall));
  gint first=interval_at(zone,center-2*86400),last=interval_at(zone,center+2*86400);gint64 chosen=G_MAXINT64;
  for(gint interval=first;interval<=last;interval++) {
    gint offset=g_time_zone_get_offset(zone,interval);gint64 candidate=wall-offset;
    if(interval_at(zone,candidate)!=interval) continue;
    if(prefer && offset==preferred) {chosen=candidate;break;}
    chosen=MIN(chosen,candidate);
  }
  if(chosen==G_MAXINT64) {gint interval=g_time_zone_adjust_time(zone,G_TIME_TYPE_STANDARD,&wall);chosen=wall-g_time_zone_get_offset(zone,interval);}
  g_autoptr(GDateTime) utc=g_date_time_new_from_unix_utc(chosen);return utc ? g_date_time_to_timezone(utc,zone):NULL;
}
