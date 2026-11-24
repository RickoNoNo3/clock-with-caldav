/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
/* EDS CalDAV edits carry the transport metadata from the current resource. */
static gboolean reminder_save(ECalClient *client,ICalComponent *comp,gboolean create,ECalObjModType mode,GCancellable *cancel,GError **error) {
  if(!create && !cwc_calendar_is_local(client)) {
    g_autoptr(ICalComponent) current=NULL;
    if(!e_cal_client_get_object_sync(client,i_cal_component_get_uid(comp),NULL,&current,cancel,error)) return FALSE;
    const gchar *names[]={"X-EVOLUTION-CALDAV-ETAG","X-EVOLUTION-CALDAV-HREF"};
    for(guint i=0;i<G_N_ELEMENTS(names);i++) {
      g_autofree gchar *value=e_cal_util_component_dup_x_property(current,names[i]);
      if(value) e_cal_util_component_set_x_property(comp,names[i],value);
    }
  }
  return cwc_calendar_save(client,comp,create,mode,cancel,error);
}
