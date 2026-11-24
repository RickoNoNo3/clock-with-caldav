#!/usr/bin/python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Validate installed GTK panel plugins in a private headless Wayland compositor."""
import argparse
import datetime as dt
import importlib.util
import json
import os
from pathlib import Path
import selectors
import shutil
import subprocess
import time
import xml.etree.ElementTree as ET
from zoneinfo import ZoneInfo

from dev import ROOT, environment


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--prefix', type=Path, required=True)
    parser.add_argument('--sdk', type=Path, default=ROOT / 'build/wayland-sdk')
    parser.add_argument('--build', type=Path, default=ROOT / 'build')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--locale', default='C.UTF-8')
    args = parser.parse_args()
    if os.environ.get('CWC_TEST_ISOLATED') != '1':
        parser.error('run through tests/run-isolated.sh')
    sdk, build, output, prefix = [value.resolve() for value in (args.sdk, args.build, args.output, args.prefix)]
    for executable in [sdk/'usr/bin/labwc', sdk/'usr/bin/wlr-randr', sdk/'usr/bin/wtype', build/'wayland-input', prefix/'bin/clock-with-caldav']:
        if not executable.is_file():
            parser.error('missing test dependency: ' + str(executable))
    output.mkdir(parents=True, exist_ok=True)
    probe = output / ('probe-' + str(os.getpid()))
    probe.mkdir()
    env = environment()
    libraries=[str(p) for p in (sdk/'usr/lib').glob('*-linux-gnu') if p.is_dir()]+[str(sdk/'usr/lib')]
    env.update(LD_LIBRARY_PATH=os.pathsep.join(libraries), WLR_BACKENDS='headless',
               WLR_HEADLESS_OUTPUTS='2', WLR_RENDERER='pixman', WLR_LIBINPUT_NO_DEVICES='1')
    env.pop('WAYLAND_DISPLAY', None)
    env.pop('GDK_SCALE', None)
    env.pop('GDK_DPI_SCALE', None)
    config = Path(os.environ['XDG_CONFIG_HOME'])/'labwc'
    config.mkdir()
    # A desktop click transfers focus without opening labwc's default root menu.
    (config/'rc.xml').write_text('<labwc_config><keyboard><default/></keyboard><mouse><default/>'
        '<context name="Root"><mousebind button="Left" action="Press"><action name="Unfocus"/></mousebind></context>'
        '</mouse></labwc_config>')
    processes, logs, checks = [], [], []

    def start(command, name):
        log = (output/name).open('w')
        logs.append(log)
        process = subprocess.Popen(command, env=env, stdout=log, stderr=subprocess.STDOUT)
        processes.append(process)
        return process

    def nodes():
        result = []
        for path in probe.glob('*.json'):
            try:
                state = json.loads(path.read_text())
                os.kill(state['pid'], 0)
                if time.monotonic() - state['time']/1e6 > 3:
                    continue
                result += [dict(node, pid=state['pid'], backend=state['backend'], font=state.get('font')) for node in state['nodes']]
            except (OSError, ValueError, KeyError):
                pass
        return result

    def wait(description, predicate, timeout=20):
        deadline = time.monotonic()+timeout
        while time.monotonic() < deadline:
            value = predicate(nodes())
            if value:
                return value
            time.sleep(.1)
        raise AssertionError(description + ': ' + str([(n['type'], n['text'], n['mapped']) for n in nodes()
                                                      if n['text'] or n['type'].startswith('Cwc')])[-3000:])

    def ok(description):
        checks.append(description)
        print('ok', len(checks), description, flush=True)

    def prop(key, value, kind='string'):
        command = ['xfconf-query', '-c', 'xfce4-panel', '-p', key, '-s', str(value)]
        if subprocess.run(['xfconf-query','-c','xfce4-panel','-p',key], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
            command += ['-n','-t',kind]
        subprocess.run(command, env=env, check=True)

    def plugin():
        return wait('installed clock', lambda ns: next((n for n in ns if n['type']=='XfceCwcClockPlugin'
                    and n['props'].get('unique-id')==71 and n['mapped']), None))

    def button():
        owner = plugin()
        return wait('clock toggle', lambda ns: next((n for n in ns if n['pid']==owner['pid']
                    and n['parent']==owner['id'] and n['type']=='GtkToggleButton' and n['mapped']), None))

    def agenda():
        return wait('agenda', lambda ns: next((n for n in ns if n['type']=='CwcAgenda' and n['mapped']), None))

    def closed():
        wait('agenda closed', lambda ns: not any(n['type']=='CwcAgenda' and n['mapped'] for n in ns))

    def shot(window, name):
        path = output/name
        request = probe/(str(window['pid'])+'.shot')
        request.write_text(json.dumps(dict(window=window['id'], path=str(path))))
        wait('window screenshot', lambda ns: not request.exists() and path.is_file())

    def read_line(process):
        poll = selectors.DefaultSelector()
        poll.register(process.stdout, selectors.EVENT_READ)
        try:
            if not poll.select(5):
                raise AssertionError('virtual pointer reply timed out')
            return process.stdout.readline().strip()
        finally:
            poll.close()

    def click(node=None, x=None, y=None):
        if node is not None:
            x, y = node['x']+node['width']//2, node['y']+node['height']//2
        pointer.stdin.write('move %d %d\n' % (x, y))
        pointer.stdin.flush()
        assert read_line(pointer)=='ok'
        time.sleep(.1)
        pointer.stdin.write('click %d %d\n' % (x, y))
        pointer.stdin.flush()
        assert read_line(pointer)=='ok'
        time.sleep(.3)

    def escape():
        subprocess.run([sdk/'usr/bin/wtype','-s','300','-k','Escape','-s','100'], env=env, check=True, timeout=5)

    def stop_application():
        owner = subprocess.check_output(['gdbus','call','--session','--dest','org.freedesktop.DBus',
            '--object-path','/org/freedesktop/DBus','--method','org.freedesktop.DBus.NameHasOwner',
            'org.xfce.ClockWithCalDAV'], env=env, text=True)
        if 'true' in owner:
            subprocess.run([prefix/'bin/clock-with-caldav','--quit'], env=env, check=True, timeout=10)
        wait('application closed', lambda ns: not any(n['type']=='CwcWindow' and n['mapped'] for n in ns))

    try:
        compositor = start([sdk/'usr/bin/labwc','-C',config], 'compositor.txt')
        deadline, socket = time.monotonic()+15, None
        while time.monotonic()<deadline:
            socket = next((p for p in Path(env['XDG_RUNTIME_DIR']).glob('wayland-*') if p.is_socket()), None)
            if socket or compositor.poll() is not None:
                break
            time.sleep(.1)
        assert socket, (output/'compositor.txt').read_text()
        env.update(WAYLAND_DISPLAY=socket.name, GDK_BACKEND='wayland', DISPLAY='', XDG_SESSION_TYPE='wayland',
            XDG_CURRENT_DESKTOP='XFCE', TZ='Asia/Singapore', LC_ALL=args.locale, LANGUAGE='zh_CN' if args.locale.startswith('zh') else 'en',
            GTK_MODULES=str(build/'libcwc-panel-probe.so'), CWC_PANEL_PROBE_DIR=str(probe),
            XDG_DATA_DIRS=str(prefix/'share')+':/usr/local/share:/usr/share', G_DEBUG='fatal-criticals', G_MESSAGES_DEBUG='clock-with-caldav')
        if (build/'test-locales').is_dir():
            env['LOCPATH'] = str(build/'test-locales')
        subprocess.run(['dbus-update-activation-environment','WAYLAND_DISPLAY','GDK_BACKEND','DISPLAY',
            'XDG_SESSION_TYPE','XDG_CURRENT_DESKTOP','TZ','LC_ALL','LANGUAGE','GTK_MODULES','CWC_PANEL_PROBE_DIR',
            'XDG_DATA_DIRS','LOCPATH','PATH','LD_LIBRARY_PATH'], env=env, check=True)
        subprocess.run([sdk/'usr/bin/wlr-randr','--output','HEADLESS-1','--custom-mode','1440x1000@60Hz',
            '--scale','1','--pos','0,0','--output','HEADLESS-2','--custom-mode','2880x2000@60Hz',
            '--scale','2','--pos','1440,0'], env=env, check=True)
        subprocess.run(['/usr/bin/python3',ROOT/'tools/monitor-hardware.py','--output',output/'monitors.json'], env=env, check=True)
        monitors = json.loads((output/'monitors.json').read_text())['events'][0]['state']['monitors']
        assert sorted(n['scale'] for n in monitors)==[1,2]
        spec = importlib.util.spec_from_file_location('panel_test',ROOT/'tests/test-panel.py')
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        module.profile()
        subprocess.run([build/'panel-fixture'], env=env, check=True)
        panel = start(['xfce4-panel','--disable-wm-check'], 'panel.txt')
        first = plugin()
        assert first['backend']=='GdkWaylandDisplay'
        wait('second independent clock', lambda ns: any(n['type']=='XfceCwcClockPlugin' and n['props'].get('unique-id')==72 and n['mapped'] for n in ns))
        ok('native Wayland panel and two installed clock instances')
        pointer = subprocess.Popen([build/'wayland-input','2880','1000'], env=env,
                                   stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        processes.append(pointer)
        assert read_line(pointer)=='ready'
        named = b'monitor-%d-%s' in Path(shutil.which('xfce4-panel',path=env['PATH'])).read_bytes()
        for scale in (1,2):
            index, monitor = next((i,m) for i,m in enumerate(monitors) if m['scale']==scale)
            name = 'monitor-%d-%s' % (index,monitor['model']) if named else 'monitor-%d' % index
            prop('/panels/panel-1/output-name',name)
            current = wait('panel scale '+str(scale), lambda ns: next((n for n in ns if n['type']=='XfceCwcClockPlugin'
                and n['props'].get('unique-id')==71 and n['mapped'] and n['scale']==scale), None))
            assert current['backend']=='GdkWaylandDisplay'
            ok('%dx panel moves to the configured output' % scale)
            click(button())
            box = agenda()
            popup = next(n for n in nodes() if n['id']==box['window'] and n['pid']==box['pid'])
            assert popup['layer-surface']==1 and popup['scale']==scale and popup['monitor-x']==monitor['x']
            assert popup['x']>=monitor['x'] and popup['y']>=monitor['y']
            assert popup['x']+popup['width']<=monitor['x']+monitor['width']
            assert popup['y']+popup['height']<=monitor['y']+monitor['height']
            footer = wait('calendar launcher',lambda ns: next((n for n in ns if n['name']=='agenda-open-calendar' and n['mapped']),None))
            assert footer['height']>=42 and footer['suggested']==1
            assert footer['y']+footer['height']<=popup['y']+popup['height']
            wait('cached event row',lambda ns: any('Panel integration fixture' in n['text'] and n['mapped'] for n in ns))
            shot(popup,'wayland-%dx-popup.png' % scale)
            ok('%dx popup bounds, cached event and permanent launcher' % scale)
            for size in (18,28,32,10):
                font='Sans '+str(size)
                (probe/(str(box['pid'])+'.font')).write_text(font)
                wait('font '+font,lambda ns:any(n['pid']==box['pid'] and n.get('font')==font for n in ns))
                time.sleep(.4)
                def within_monitor(ns):
                    current=next((n for n in ns if n['id']==popup['id'] and n['pid']==popup['pid']),None)
                    launcher=next((n for n in ns if n['pid']==box['pid'] and n['name']=='agenda-open-calendar' and n['mapped']),None)
                    if not current or not launcher:return None
                    if (current['x']>=monitor['x'] and current['y']>=monitor['y']
                        and current['x']+current['width']<=monitor['x']+monitor['width']
                        and current['y']+current['height']<=monitor['y']+monitor['height']
                        and launcher['height']>=42
                        and launcher['y']+launcher['height']<=current['y']+current['height']):return current
                popup=wait('resized popup within monitor',within_monitor)
                if size==32:shot(popup,'wayland-%dx-font32.png' % scale)
            ok('%dx font changes preserve popup bounds and permanent launcher' % scale)
            escape();closed();ok('%dx Escape closes the popup' % scale)
            click(button());agenda();click(button());closed();ok('%dx second clock click closes the popup' % scale)
            click(button());agenda();click(x=monitor['x']+monitor['width']-10,y=monitor['height']-10);closed()
            ok('%dx outside click closes the popup' % scale)
            click(button());agenda()
            footer = wait('launcher',lambda ns: next((n for n in ns if n['name']=='agenda-open-calendar' and n['mapped']),None))
            click(footer);closed()
            window = wait('native main window focus',lambda ns: next((n for n in ns if n['type']=='CwcWindow' and n['mapped'] and n['active']),None))
            assert window['backend']=='GdkWaylandDisplay' and window['monitor-x']==monitor['x']
            today = dt.datetime.now(ZoneInfo('Asia/Singapore')).date().isoformat()
            wait('selected date in main window',lambda ns: any(n['name']=='calendar-selected-date' and n['props'].get('selected-date')==today and n['mapped'] for n in ns))
            shot(window,'wayland-%dx-main.png' % scale)
            stop_application();ok('%dx launcher opens and focuses the selected date on Wayland' % scale)
        click(button());agenda()
        subprocess.run([sdk/'usr/bin/wlr-randr','--output','HEADLESS-2','--off'],env=env,check=True)
        closed()
        wait('one remaining output',lambda ns:any(n.get('monitor-count')==1 for n in ns))
        assert panel.poll() is None
        ok('disabled active output closes popup and keeps the panel process alive')
        subprocess.run([sdk/'usr/bin/wlr-randr','--output','HEADLESS-2','--on','--custom-mode','2880x2000@60Hz',
            '--scale','2','--pos','1440,0'],env=env,check=True)
        wait('two outputs restored',lambda ns:any(n.get('monitor-count')==2 for n in ns))
        subprocess.run(['/usr/bin/python3',ROOT/'tools/monitor-hardware.py','--output',output/'monitors-reconnected.json'],env=env,check=True)
        restored=json.loads((output/'monitors-reconnected.json').read_text())['events'][0]['state']['monitors']
        index,monitor=next((i,m) for i,m in enumerate(restored) if m['scale']==2)
        # Headless outputs share the model "Unknown"; Xfce names them by current index.
        name='monitor-%d-%s' % (index,monitor['model']) if named else 'monitor-%d' % index
        prop('/panels/panel-1/output-name',name)
        wait('reconnected output',lambda ns:any(n['type']=='XfceCwcClockPlugin'
            and n['props'].get('unique-id')==71 and n['mapped'] and n['scale']==2 for n in ns))
        click(button());box=agenda()
        popup=next(n for n in nodes() if n['id']==box['window'] and n['pid']==box['pid'])
        assert popup['scale']==2 and popup['monitor-x']==1440
        assert popup['x']>=1440 and popup['x']+popup['width']<=2880
        assert popup['y']>=0 and popup['y']+popup['height']<=1000
        escape();closed()
        ok('reselected reconnected output restores 2x popup placement and Escape handling')
        subprocess.run([ROOT/'tests/run-reminder-test.sh',build/'test-reminders'],env=env,check=True,timeout=45)
        notification_log=Path(env['XDG_RUNTIME_DIR'])/'notifications.jsonl'
        notifications=[json.loads(line) for line in notification_log.read_text().splitlines() if line.strip()]
        assert len(notifications)==2 and all('ok' in entry['actions'] and 'snooze' not in entry['actions'] for entry in notifications)
        shutil.copyfile(notification_log,output/'notifications.jsonl')
        ok('Wayland session delivers relative and absolute reminders through system Notifications with confirmation')
        assert panel.poll() is None
        report = dict(compositor=subprocess.check_output([sdk/'usr/bin/labwc','--version'],env=env,text=True).strip(),
                      backend='GdkWaylandDisplay', outputs=monitors, physical_outputs=False, locale=args.locale, checks=checks)
        (output/'wayland-panel.json').write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n')
        print('1..'+str(len(checks)),flush=True)
    finally:
        if env.get('WAYLAND_DISPLAY'):
            try:
                stop_application()
            except (OSError, subprocess.SubprocessError, AssertionError):
                pass
        for process in reversed(processes):
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill();process.wait()
        for log in logs:
            log.close()


if __name__=='__main__':
    main()
