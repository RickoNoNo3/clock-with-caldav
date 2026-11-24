#!/usr/bin/python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Record GDK geometry/scales and physical DRM connections during manual hotplug."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import time

import gi
gi.require_version('Gdk', '3.0')
from gi.repository import Gdk, GLib


def stamp():
    return datetime.now(timezone.utc).isoformat()


def drm_connectors():
    result = []
    for path in sorted(Path('/sys/class/drm').glob('card*-*/status')):
        try:
            edid = (path.parent / 'edid').read_bytes()
            result.append(dict(connector=path.parent.name, status=path.read_text().strip(),
                               edid_sha256=hashlib.sha256(edid).hexdigest() if edid else None))
        except OSError as error:
            result.append(dict(connector=path.parent.name, error=str(error)))
    return result


def x11_outputs():
    command = subprocess.run(['xrandr', '--current', '--props'], text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=5)
    if command.returncode:
        return [], command.stderr.strip()
    result, output, edid = [], None, False
    for line in command.stdout.splitlines():
        match = re.match(r'^(\S+) (connected|disconnected)\b(.*)', line)
        if match:
            output = dict(name=match[1], connected=match[2] == 'connected', edid='')
            geometry = re.search(r'(\d+)x(\d+)([+-]\d+)([+-]\d+)', match[3])
            if geometry:
                output['geometry'] = dict(zip(['width', 'height', 'x', 'y'], map(int, geometry.groups())))
            result.append(output)
            edid = False
        elif output is not None:
            if line.strip() == 'EDID:':
                edid = True
            elif edid and re.fullmatch(r'\s*[0-9a-fA-F]{32}\s*', line):
                output['edid'] += line.strip()
            else:
                edid = False
    for output in result:
        value = output.pop('edid')
        output['edid_sha256'] = hashlib.sha256(bytes.fromhex(value)).hexdigest() if value else None
    return result, None


def snapshot(display):
    monitors = []
    for index in range(display.get_n_monitors()):
        monitor = display.get_monitor(index)
        if monitor is None:
            continue
        bounds = monitor.get_geometry()
        monitors.append(dict(model=monitor.get_model(), manufacturer=monitor.get_manufacturer(),
                             x=bounds.x, y=bounds.y, width=bounds.width, height=bounds.height,
                             scale=monitor.get_scale_factor(), primary=monitor.is_primary(),
                             width_mm=monitor.get_width_mm(), height_mm=monitor.get_height_mm()))
    drm = drm_connectors()
    outputs, error = x11_outputs() if 'X11' in display.__class__.__name__ else ([], None)
    physical = {item.get('edid_sha256') for item in drm if item.get('status') == 'connected'} - {None}
    matched = [item['name'] for item in outputs if item.get('geometry') and item['edid_sha256'] in physical]
    return dict(backend=display.__class__.__name__, display=display.get_name(), monitors=monitors,
                drm=drm, x11_outputs=outputs, x11_error=error, physical_active_outputs=matched)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--duration', type=float, default=0, help='seconds to observe; zero takes one snapshot')
    parser.add_argument('--require-physical', type=int, default=0, help='minimum active X11 outputs matched to physical DRM EDID')
    args = parser.parse_args()
    if args.duration < 0 or args.require_physical < 0:
        parser.error('duration and required output count must be nonnegative')
    Gdk.init([])
    display = Gdk.Display.get_default()
    if display is None:
        raise SystemExit('No GDK display is available')
    started = time.monotonic()
    events, previous = [], None
    report = dict(schema=1, started=stamp(), scope='display observation', events=events)
    args.output.parent.mkdir(parents=True, exist_ok=True)

    def record(reason):
        nonlocal previous
        state = snapshot(display)
        if state != previous or not events:
            events.append(dict(time=stamp(), reason=reason, state=state))
            previous = state
            temporary = args.output.with_name(args.output.name + '.tmp')
            temporary.write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n')
            temporary.replace(args.output)
            print(json.dumps(dict(event=len(events), reason=reason, monitors=len(state['monitors']),
                                  physical_outputs=state['physical_active_outputs']), ensure_ascii=False), flush=True)
        return GLib.SOURCE_CONTINUE

    record('initial')
    initial = previous
    if len(initial['physical_active_outputs']) < args.require_physical:
        raise SystemExit('Active display outputs do not meet the required physical EDID matches')
    loop = GLib.MainLoop()
    def queued_record():
        record('GDK monitor change')
        return GLib.SOURCE_REMOVE
    def changed(_display, _monitor):
        GLib.idle_add(queued_record)
    display.connect('monitor-added', changed)
    display.connect('monitor-removed', changed)
    def stopped(*_args):
        loop.quit()
        return GLib.SOURCE_REMOVE
    signal.signal(signal.SIGINT, stopped)
    signal.signal(signal.SIGTERM, stopped)
    if args.duration:
        GLib.timeout_add(500, record, 'connection or geometry change')
        GLib.timeout_add(max(1, int(args.duration * 1000)), stopped)
        loop.run()
    record('final')
    report['finished'] = stamp()
    report['requested_duration_seconds'] = args.duration
    report['duration_seconds'] = time.monotonic() - started
    report['gdk_monitor_counts'] = sorted({len(item['state']['monitors']) for item in events})
    report['physical_connection_sets'] = sorted({tuple(item['connector'] for item in event['state']['drm']
                                                      if item.get('status') == 'connected') for event in events})
    args.output.write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n')


if __name__ == '__main__':
    main()
