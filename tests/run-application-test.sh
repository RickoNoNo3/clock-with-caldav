#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
app=$1
"$app" --background > "$XDG_RUNTIME_DIR/application.log" 2>&1 &
app_pid=$!
trap 'kill "$app_pid" 2>/dev/null || :; wait "$app_pid" 2>/dev/null || :' EXIT HUP INT TERM
/usr/bin/gdbus wait --session --timeout 10 org.xfce.ClockWithCalDAV
kill -0 "$app_pid"
for invalid in date timezone operation; do
  case "$invalid" in
    date) set -- --date 2026-02-30 ;;
    timezone) set -- --new-event --timezone Invalid/Zone ;;
    operation) set -- --timezone UTC ;;
  esac
  result=0
  "$app" "$@" > "$XDG_RUNTIME_DIR/invalid-$invalid.log" 2>&1 || result=$?
  test "$result" -eq 2
  test -s "$XDG_RUNTIME_DIR/invalid-$invalid.log"
  kill -0 "$app_pid"
done
"$app" --date 2026-11-19
"$app" --preferences
"$app" --background
kill -0 "$app_pid"
"$app" --quit
wait "$app_pid"
cat "$XDG_RUNTIME_DIR/application.log"

mkdir -p "$XDG_CONFIG_HOME/clock-with-caldav"
cat > "$XDG_CONFIG_HOME/clock-with-caldav/preferences.ini" <<EOF
[General]
Version=1
[Background]
KeepRunning=false
Reminders=false
EOF
/usr/bin/timeout 10 "$app" --background
printf '%s\n' 'ok background-disabled launch exits'
"$app" --preferences > "$XDG_RUNTIME_DIR/preferences-launch.log" 2>&1 &
app_pid=$!
/usr/bin/gdbus wait --session --timeout 10 org.xfce.ClockWithCalDAV
kill -0 "$app_pid"
"$app" --quit
wait "$app_pid"
printf '%s\n' 'ok preferences window keeps a foreground-only application running'
