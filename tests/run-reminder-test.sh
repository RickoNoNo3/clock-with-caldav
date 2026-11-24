#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
tests_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
notification_log="$XDG_RUNTIME_DIR/notifications.jsonl"
/usr/bin/python3 "$tests_dir/notification-server.py" "$notification_log" > "$XDG_RUNTIME_DIR/mock-notifications.log" 2>&1 &
mock_pid=$!
trap 'kill "$mock_pid" 2>/dev/null || :; wait "$mock_pid" 2>/dev/null || :' EXIT HUP INT TERM
/usr/bin/gdbus wait --session --timeout 10 org.freedesktop.Notifications
"$@" "$notification_log"
