/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"
#include <gtk/gtk.h>
#include <locale.h>
#include <libintl.h>
void availability_ui_register(void);
int main(int argc,char **argv) {
  g_test_init(&argc,&argv,NULL);if(g_strcmp0(g_getenv("CWC_TEST_ISOLATED"),"1")) return 77;
  gtk_init(&argc,&argv);const gchar *locale=g_getenv("CWC_TEST_LOCALEDIR");
  if(locale) {g_assert_nonnull(setlocale(LC_ALL,""));bindtextdomain(GETTEXT_PACKAGE,locale);bind_textdomain_codeset(GETTEXT_PACKAGE,"UTF-8");}
  availability_ui_register();return g_test_run();
}
