/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <glib/gi18n-lib.h>
/* Resolve messages in the plugin's own domain, including panel hosts whose
 * catalog uses a different language. The host retains its gettext domain. */
static inline const gchar *cwc_pgettext(const gchar *context,const gchar *message) {
  g_autofree gchar *key=g_strconcat(context,"\004",message,NULL);
  const gchar *translated=dgettext(GETTEXT_PACKAGE,key);
  return translated==key ? message:translated;
}
#undef _
#define _(String) ((char *) dgettext(GETTEXT_PACKAGE,String))
#undef C_
#define C_(Context,String) cwc_pgettext(Context,String)
