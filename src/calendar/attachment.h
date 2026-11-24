/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "calendar/event.h"
gchar *cwc_attachment_name(ICalProperty *);
gchar *cwc_attachment_uri(ICalProperty *);
gchar *cwc_attachment_parameter(ICalProperty *,ICalParameterKind);
ICalProperty *cwc_attachment_link(ICalProperty *,const gchar *,const gchar *,const gchar *,GError **);
ICalProperty *cwc_attachment_embed(ICalProperty *,GBytes *,const gchar *,const gchar *,GError **);
GBytes *cwc_attachment_data(ICalProperty *,GError **);
