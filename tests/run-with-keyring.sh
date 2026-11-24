#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
export GNOME_KEYRING_CONTROL="$XDG_RUNTIME_DIR/keyring"
mkdir -p "$GNOME_KEYRING_CONTROL"
printf '%s\n' 'cwc-isolated-keyring' | /usr/bin/gnome-keyring-daemon \
  --foreground --unlock --components=secrets --control-directory="$GNOME_KEYRING_CONTROL" \
  > "$XDG_RUNTIME_DIR/keyring.log" 2>&1 &
keyring_pid=$!
trap 'kill "$keyring_pid" 2>/dev/null || :; wait "$keyring_pid" 2>/dev/null || :' EXIT HUP INT TERM
/usr/bin/gdbus wait --session --timeout 10 org.freedesktop.secrets
"$@"
