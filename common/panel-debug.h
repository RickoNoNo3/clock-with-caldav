/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <glib.h>
#define PANEL_DEBUG_CLOCK 0
#define panel_debug(category, ...) g_debug (__VA_ARGS__)
