#!/usr/bin/python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Private notification daemon with controllable capabilities and failures."""
import argparse
import json
from pathlib import Path
from gi.repository import Gio, GLib

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("output", type=Path)
parser.add_argument("--manual", action="store_true")
parser.add_argument("--no-actions", action="store_true")
args = parser.parse_args()
output = args.output
interfaces = Gio.DBusNodeInfo.new_for_xml('''<node><interface name="org.freedesktop.Notifications">
<method name="GetCapabilities"><arg direction="out" type="as"/></method>
<method name="GetServerInformation"><arg direction="out" type="s"/><arg direction="out" type="s"/><arg direction="out" type="s"/><arg direction="out" type="s"/></method>
<method name="Notify"><arg direction="in" type="s"/><arg direction="in" type="u"/><arg direction="in" type="s"/><arg direction="in" type="s"/><arg direction="in" type="s"/><arg direction="in" type="as"/><arg direction="in" type="a{sv}"/><arg direction="in" type="i"/><arg direction="out" type="u"/></method>
<method name="CloseNotification"><arg direction="in" type="u"/></method>
<signal name="ActionInvoked"><arg type="u"/><arg type="s"/></signal>
<signal name="NotificationClosed"><arg type="u"/><arg type="u"/></signal>
</interface>
<interface name="org.xfce.ClockWithCalDAV.TestNotifications">
<method name="FailNext"><arg direction="in" type="u"/></method>
<method name="GetAttempts"><arg direction="out" type="u"/></method>
<method name="ConfirmAll"/>
<method name="Confirm"><arg direction="in" type="u"/></method>
<method name="GetActive"><arg direction="out" type="a{u(ss)}"/></method>
<method name="FailNextClose"><arg direction="in" type="u"/></method>
<method name="GetCloseAttempts"><arg direction="out" type="u"/></method>
</interface></node>''').interfaces
bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
counter = 0
attempts = 0
failures = 0
close_failures = 0
close_attempts = 0
active = {}
path_name = "/org/freedesktop/Notifications"
notification_interface = "org.freedesktop.Notifications"

def close(ident, reason):
    entry = active.pop(ident, None)
    if entry:
        bus.emit_signal(entry["sender"], path_name, notification_interface, "NotificationClosed", GLib.Variant("(uu)", (ident, reason)))

def confirm(ident):
    entry = active.get(ident)
    if entry:
        if args.no_actions:
            close(ident, 1)
        else:
            bus.emit_signal(entry["sender"], path_name, notification_interface, "ActionInvoked", GLib.Variant("(us)", (ident, "ok")))
    return False

def call(connection, sender, path, iface, method, params, invocation):
    global counter, attempts, failures, close_failures, close_attempts
    if method == "GetCapabilities":
        invocation.return_value(GLib.Variant("(as)", (["body"] if args.no_actions else ["actions", "body"],)))
    elif method == "GetServerInformation":
        invocation.return_value(GLib.Variant("(ssss)", ("CWC test daemon", "CWC", "1.0", "1.2")))
    elif method == "FailNext":
        failures = params.unpack()[0]
        invocation.return_value(GLib.Variant("()", ()))
    elif method == "GetAttempts":
        invocation.return_value(GLib.Variant("(u)", (attempts,)))
    elif method == "GetActive":
        state = {ident: (entry["summary"], entry["body"]) for ident, entry in active.items()}
        invocation.return_value(GLib.Variant("(a{u(ss)})", (state,)))
    elif method == "FailNextClose":
        close_failures = params.unpack()[0]
        invocation.return_value(GLib.Variant("()", ()))
    elif method == "GetCloseAttempts":
        invocation.return_value(GLib.Variant("(u)", (close_attempts,)))
    elif method == "Confirm":
        confirm(params.unpack()[0])
        invocation.return_value(GLib.Variant("()", ()))
    elif method == "ConfirmAll":
        for ident in list(active):
            confirm(ident)
        invocation.return_value(GLib.Variant("()", ()))
    elif method == "Notify":
        attempts += 1
        if failures:
            failures -= 1
            invocation.return_dbus_error("org.freedesktop.Notifications.Error.Failed", "Temporary test failure")
            return
        values = params.unpack()
        replaces = values[1]
        if replaces in active and active[replaces]["sender"] == sender:
            ident = replaces
        else:
            counter += 1
            ident = counter
        active[ident] = {"sender": sender, "summary": values[3], "body": values[4]}
        with output.open("a") as stream:
            stream.write(json.dumps({"summary": values[3], "body": values[4], "actions": values[5], "id": ident, "replaces": replaces}, ensure_ascii=False) + "\n")
        invocation.return_value(GLib.Variant("(u)", (ident,)))
        if not args.manual:
            GLib.timeout_add(100, confirm, ident)
    elif method == "CloseNotification":
        close_attempts += 1
        if close_failures:
            close_failures -= 1
            invocation.return_dbus_error("org.freedesktop.Notifications.Error.Failed", "Temporary close failure")
            return
        ident = params.unpack()[0]
        invocation.return_value(GLib.Variant("()", ()))
        close(ident, 3)

for interface in interfaces:
    bus.register_object(path_name, interface, call, None, None)
owner = Gio.bus_own_name_on_connection(bus, notification_interface, Gio.BusNameOwnerFlags.NONE, None, None)
GLib.MainLoop().run()
