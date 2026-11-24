/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include "calendar/free-busy.h"
#include <glib/gi18n-lib.h>
CwcFreeBusy *cwc_free_busy_new(const gchar *address,gint64 start,gint64 end) {
  CwcFreeBusy *result=g_new0(CwcFreeBusy,1); result->address=g_strdup(address); result->start=start; result->end=end;
  result->periods=g_array_new(FALSE,FALSE,sizeof(CwcBusyPeriod)); result->coverage=g_array_new(FALSE,FALSE,sizeof(CwcBusyPeriod)); return result;
}
void cwc_free_busy_free(CwcFreeBusy *result) { if(!result) return; g_free(result->address); g_free(result->message); g_array_unref(result->periods); g_array_unref(result->coverage); g_free(result); }
static gint order(gconstpointer a,gconstpointer b) { const CwcBusyPeriod *x=a,*y=b; if(x->start!=y->start) return x->start<y->start ? -1:1; if(x->end!=y->end) return x->end<y->end ? -1:1; return (gint)x->kind-(gint)y->kind; }
CwcFreeBusy *cwc_free_busy_from_events(const GPtrArray *events,gint64 start,gint64 end) {
  CwcFreeBusy *result=cwc_free_busy_new(NULL,start,end); result->complete=TRUE;
  for(guint k=0;k<events->len;k++) {
    CwcEvent *event=events->pdata[k]; ICalPropertyStatus status=i_cal_component_get_status(event->component); if(status==I_CAL_STATUS_CANCELLED) continue;
    g_autoptr(ICalProperty) transp=i_cal_component_get_first_property(event->component,I_CAL_TRANSP_PROPERTY);
    if(transp && (i_cal_property_get_transp(transp)==I_CAL_TRANSP_TRANSPARENT || i_cal_property_get_transp(transp)==I_CAL_TRANSP_TRANSPARENTNOCONFLICT)) continue;
    CwcBusyPeriod period={MAX(start,event->start),MIN(end,event->end),status==I_CAL_STATUS_TENTATIVE ? CWC_BUSY_TENTATIVE:CWC_BUSY_BUSY}; if(period.start<period.end) g_array_append_val(result->periods,period);
  }
  g_array_sort(result->periods,order); return result;
}
static void append(GArray *array,gint64 start,gint64 end,CwcBusyKind kind,CwcFreeBusy *result) {
  CwcBusyPeriod value={MAX(start,result->start),MIN(end,result->end),kind}; if(value.start<value.end) g_array_append_val(array,value);
}
static gboolean utc(ICalTime *value,gint64 *stamp) {
  if(!value || i_cal_time_is_null_time(value) || !i_cal_time_is_valid_time(value) || i_cal_time_is_date(value) || !i_cal_time_is_utc(value)) return FALSE;
  *stamp=i_cal_time_as_timet_with_zone(value,i_cal_timezone_get_utc_timezone()); return TRUE;
}
static gboolean add_component(CwcFreeBusy *result,ICalComponent *component) {
  if(i_cal_component_isa(component)!=I_CAL_VFREEBUSY_COMPONENT || i_cal_component_count_errors(component) || i_cal_component_count_components(component,I_CAL_ANY_COMPONENT)) return FALSE;
  const ICalPropertyKind recurrence[]={I_CAL_RRULE_PROPERTY,I_CAL_RDATE_PROPERTY,I_CAL_EXRULE_PROPERTY,I_CAL_EXDATE_PROPERTY};
  for(guint k=0;k<G_N_ELEMENTS(recurrence);k++) if(i_cal_component_count_properties(component,recurrence[k])) return FALSE;
  if(i_cal_component_count_properties(component,I_CAL_DTSTART_PROPERTY)>1 || i_cal_component_count_properties(component,I_CAL_DTEND_PROPERTY)>1) return FALSE;
  gboolean has_start=i_cal_component_count_properties(component,I_CAL_DTSTART_PROPERTY),has_end=i_cal_component_count_properties(component,I_CAL_DTEND_PROPERTY);
  gint64 begin=0,end=0; g_autoptr(ICalTime) start=i_cal_component_get_dtstart(component),finish=i_cal_component_get_dtend(component);
  if(has_start!=has_end || (has_start && (!utc(start,&begin) || !utc(finish,&end) || end<=begin))) return FALSE;
  if(has_start) append(result->coverage,begin,end,CWC_BUSY_FREE,result);
  ICalProperty *property=i_cal_component_get_first_property(component,I_CAL_FREEBUSY_PROPERTY); gboolean valid=TRUE;
  while(property) {
    ICalPeriod *period=i_cal_property_get_freebusy(property); g_autoptr(ICalTime) from=period ? i_cal_period_get_start(period):NULL,to=period ? i_cal_period_get_end(period):NULL;
    gint64 a=0,b=0; valid=period && utc(from,&a);
    if(valid && to && !i_cal_time_is_null_time(to)) valid=utc(to,&b);
    else if(valid) { ICalDuration *duration=i_cal_period_get_duration(period); gint seconds=duration ? cwc_ical_duration_seconds(duration):0; g_clear_object(&duration); valid=seconds>0 && a<=G_MAXINT64-seconds; if(valid) b=a+seconds; }
    if(valid) valid=b>a;
    g_autoptr(ICalParameter) type=i_cal_property_get_first_parameter(property,I_CAL_FBTYPE_PARAMETER);
    ICalParameterFbtype value=type ? i_cal_parameter_get_fbtype(type):I_CAL_FBTYPE_BUSY; CwcBusyKind kind=CWC_BUSY_OTHER;
    if(value==I_CAL_FBTYPE_FREE) kind=CWC_BUSY_FREE; else if(value==I_CAL_FBTYPE_BUSY) kind=CWC_BUSY_BUSY; else if(value==I_CAL_FBTYPE_BUSYTENTATIVE) kind=CWC_BUSY_TENTATIVE; else if(value==I_CAL_FBTYPE_BUSYUNAVAILABLE) kind=CWC_BUSY_UNAVAILABLE;
    if(i_cal_property_count_parameters(property)>0) { ICalParameter *extra=i_cal_property_get_first_parameter(property,I_CAL_FBTYPE_PARAMETER); guint count=0; while(extra) { count++; g_object_unref(extra); extra=i_cal_property_get_next_parameter(property,I_CAL_FBTYPE_PARAMETER); } if(count>1) valid=FALSE; }
    if(valid) append(result->periods,a,b,kind,result);
    g_clear_object(&period); g_object_unref(property); if(!valid) return FALSE; property=i_cal_component_get_next_property(component,I_CAL_FREEBUSY_PROPERTY);
  }
  return TRUE;
}
gboolean cwc_free_busy_add(CwcFreeBusy *result,ICalComponent *component,GError **error) {
  g_autoptr(CwcFreeBusy) parsed=cwc_free_busy_new(result->address,result->start,result->end); gboolean valid=component && result->start<result->end && !i_cal_component_count_errors(component);
  if(valid && i_cal_component_isa(component)==I_CAL_VFREEBUSY_COMPONENT) valid=add_component(parsed,component);
  else if(valid && i_cal_component_isa(component)==I_CAL_VCALENDAR_COMPONENT) {
    valid=i_cal_component_count_components(component,I_CAL_VFREEBUSY_COMPONENT)>0 && i_cal_component_count_components(component,I_CAL_ANY_COMPONENT)==i_cal_component_count_components(component,I_CAL_VFREEBUSY_COMPONENT);
    ICalComponent *part=valid ? i_cal_component_get_first_component(component,I_CAL_VFREEBUSY_COMPONENT):NULL;
    while(part) { valid=add_component(parsed,part); g_object_unref(part); if(!valid) break; part=i_cal_component_get_next_component(component,I_CAL_VFREEBUSY_COMPONENT); }
  } else valid=FALSE;
  if(!valid) { g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_INVALID_DATA,_("The server returned invalid free/busy data")); return FALSE; }
  g_array_append_vals(result->periods,parsed->periods->data,parsed->periods->len); g_array_append_vals(result->coverage,parsed->coverage->data,parsed->coverage->len);
  g_array_sort(result->periods,order); g_array_sort(result->coverage,order); gint64 until=result->start;
  for(guint k=0;k<result->coverage->len;k++) { CwcBusyPeriod p=g_array_index(result->coverage,CwcBusyPeriod,k); if(p.start>until) break; until=MAX(until,p.end); }
  result->complete=until>=result->end; return TRUE;
}
CwcFreeBusy *cwc_free_busy_parse(const gchar *text,const gchar *address,gint64 start,gint64 end,GError **error) {
  g_autoptr(ICalComponent) component=text ? i_cal_component_new_from_string(text):NULL; g_autoptr(CwcFreeBusy) result=cwc_free_busy_new(address,start,end);
  if(!cwc_free_busy_add(result,component,error)) return NULL;
  return g_steal_pointer(&result);
}
GArray *cwc_free_busy_common(const GPtrArray *results,GError **error) {
  g_autoptr(GArray) blocked=NULL;
  if(!results || !results->len) goto incomplete;
  CwcFreeBusy *first=results->pdata[0]; blocked=g_array_new(FALSE,FALSE,sizeof(CwcBusyPeriod));
  for(guint k=0;k<results->len;k++) {
    CwcFreeBusy *result=results->pdata[k]; if(!result->complete || result->start!=first->start || result->end!=first->end) goto incomplete;
    for(guint j=0;j<result->periods->len;j++) { CwcBusyPeriod p=g_array_index(result->periods,CwcBusyPeriod,j); if(p.kind!=CWC_BUSY_FREE) g_array_append_val(blocked,p); }
  }
  g_array_sort(blocked,order); GArray *free=g_array_new(FALSE,FALSE,sizeof(CwcBusyPeriod)); gint64 until=first->start;
  for(guint k=0;k<blocked->len;k++) { CwcBusyPeriod p=g_array_index(blocked,CwcBusyPeriod,k); if(p.start>until) { CwcBusyPeriod gap={until,p.start,CWC_BUSY_FREE}; g_array_append_val(free,gap); } until=MAX(until,p.end); }
  if(until<first->end) { CwcBusyPeriod gap={until,first->end,CWC_BUSY_FREE}; g_array_append_val(free,gap); } return free;
incomplete:
  g_set_error_literal(error,G_IO_ERROR,G_IO_ERROR_PARTIAL_INPUT,_("Complete availability is required for every participant")); return NULL;
}
