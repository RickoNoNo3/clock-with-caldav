/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "service/synchronization.h"
#include <string.h>

static void redacts_backend_message(void) {
  g_autoptr(GError) error = g_error_new_literal(g_quark_from_static_string("cwc-test-domain"), 42,
                                                "Bearer secret-token at https://private.invalid");
  g_autofree gchar *summary = cwc_synchronization_error_summary(error);
  g_assert_cmpstr(summary, ==, "Calendar synchronization failed (cwc-test-domain, error 42)");
  g_assert_null(strstr(summary, "secret-token"));
  g_assert_null(strstr(summary, "private.invalid"));
}

static void null_error_has_no_summary(void) {
  g_assert_null(cwc_synchronization_error_summary(NULL));
}

int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/sync-safe-error/redacts-backend-message", redacts_backend_message);
  g_test_add_func("/sync-safe-error/null-error", null_error_has_no_summary);
  return g_test_run();
}
