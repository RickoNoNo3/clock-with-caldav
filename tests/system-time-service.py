#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Private SystemToolsBackends and PolicyKit endpoints for real time-admin UI tests."""
import datetime as dt
import json
import os
from pathlib import Path
from gi.repository import Gio, GLib

assert os.environ.get('CWC_TEST_ISOLATED') == '1'
assert os.environ.get('DBUS_SYSTEM_BUS_ADDRESS') == os.environ['DBUS_SESSION_BUS_ADDRESS']
root = Path(os.environ['XDG_RUNTIME_DIR'])
mode = root / 'time-auth-mode'
log = root / 'time-service.jsonl'
bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
registrations = []
authorized = False

def record(method, values, path):
    print(json.dumps({'method': method, 'values': values, 'path': path}), flush=True)
    with log.open('a') as output:
        output.write(json.dumps({'method': method, 'values': values, 'path': path}) + '\n')

def callback(connection, sender, path, interface, method, params, invocation):
    global authorized
    values = params.unpack()
    record(interface + '.' + method, values, path)
    if method == 'CheckAuthorization':
        action, flags = values[1], values[3]
        assert action == 'org.freedesktop.systemtoolsbackends.set', action
        if flags & 1:
            if mode.read_text().strip() == 'cancel':
                invocation.return_dbus_error('org.freedesktop.PolicyKit1.Error.Cancelled', 'Authentication cancelled')
                return
            authorized = mode.read_text().strip() == 'allow'
        invocation.return_value(GLib.Variant('((bba{ss}))', ((authorized, not authorized, {'polkit.retains_authorization_after_challenge': 'true'}),)))
    elif method == 'getPlatform': invocation.return_value(GLib.Variant('(s)', ('debian',)))
    elif method == 'getPlatformList': invocation.return_value(GLib.Variant('(a(ssss))', ([('Debian', 'Debian GNU/Linux', '', 'debian')],)))
    elif method == 'getFiles': invocation.return_value(GLib.Variant('(as)', ([],)))
    elif method == 'get' and path.endswith('/TimeConfig'):
        now = dt.datetime.now()
        invocation.return_value(GLib.Variant('(iiiiiis)', (now.year, now.month, now.day, now.hour, now.minute, now.second, 'Asia/Singapore')))
    elif method == 'get' and path.endswith('/ServicesConfig'): invocation.return_value(GLib.Variant('(assa(sa(sii)))', (['2'], '2', [])))
    elif method == 'get' and path.endswith('/NTPConfig'): invocation.return_value(GLib.Variant('(as)', ([],)))
    elif method == 'set':
        invocation.return_dbus_error('org.freedesktop.DBus.Error.AccessDenied', 'The test backend rejects system changes')
    elif method in ('CancelCheckAuthorization', 'setPlatform'): invocation.return_value(GLib.Variant('()', ()))
    else: invocation.return_dbus_error('org.freedesktop.DBus.Error.UnknownMethod', method)

def register(name, path, interface, methods):
    bus.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', 'RequestName', GLib.Variant('(su)', (name, 0)), GLib.VariantType.new('(u)'), Gio.DBusCallFlags.NONE, -1, None)
    info = Gio.DBusNodeInfo.new_for_xml('<node><interface name="' + interface + '">' + methods + '</interface></node>')
    registrations.append((info, bus.register_object(path, info.interfaces[0], callback, None, None)))

prefix = 'org.freedesktop.SystemToolsBackends'
bus.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', 'RequestName', GLib.Variant('(su)', (prefix, 0)), GLib.VariantType.new('(u)'), Gio.DBusCallFlags.NONE, -1, None)
base = '/org/freedesktop/SystemToolsBackends'
register(prefix + '.Platform', base + '/Platform', prefix + '.Platform', '<method name="getPlatform"><arg type="s" direction="out"/></method><method name="getPlatformList"><arg type="a(ssss)" direction="out"/></method><method name="setPlatform"><arg type="s" direction="in"/></method>')
for name, signature in [('TimeConfig', 'iiiiiis'), ('NTPConfig', ['as']), ('ServicesConfig', ['as', 's', 'a(sa(sii))'])]:
    args = list(signature) if isinstance(signature, str) else signature
    methods = ''.join('<method name="' + method + '">' + ''.join('<arg type="' + arg + '" direction="' + direction + '"/>' for arg in args) + '</method>' for method, direction in [('get', 'out'), ('set', 'in')])
    register(prefix + '.' + name, base + '/' + name, prefix, methods + '<method name="getFiles"><arg type="as" direction="out"/></method>')
register('org.freedesktop.PolicyKit1', '/org/freedesktop/PolicyKit1/Authority', 'org.freedesktop.PolicyKit1.Authority', '<method name="CheckAuthorization"><arg type="(sa{sv})" direction="in"/><arg type="s" direction="in"/><arg type="a{ss}" direction="in"/><arg type="u" direction="in"/><arg type="s" direction="in"/><arg type="(bba{ss})" direction="out"/></method><method name="CancelCheckAuthorization"><arg type="s" direction="in"/></method><signal name="Changed"/>')
(root / 'time-service-ready').touch()
GLib.MainLoop().run()
