/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "backends/eds.h"
#define CWC_TYPE_AUTHENTICATION (cwc_authentication_get_type())
G_DECLARE_FINAL_TYPE(CwcAuthentication, cwc_authentication, CWC, AUTHENTICATION, GObject)
CwcAuthentication *cwc_authentication_new(ESourceRegistry *);
