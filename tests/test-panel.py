#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise installed plugins in an isolated real Xfce panel with XTest input."""
import argparse
import ctypes as C
import datetime as dt
import json
import os
from pathlib import Path
import shlex
import shutil
import signal
import subprocess
import time
import xml.etree.ElementTree as ET
from zoneinfo import ZoneInfo

def run(*args, **kwargs):
    return subprocess.run(list(map(str, args)), check=True, text=True, capture_output=True, **kwargs).stdout

def profile():
    root = ET.Element('channel', name='xfce4-panel', version='1.0')
    def prop(parent, name, kind, value=None):
        data = {'name': name, 'type': kind}
        if value is not None: data['value'] = str(value)
        return ET.SubElement(parent, 'property', data)
    prop(root, 'configver', 'int', 2)
    panels = prop(root, 'panels', 'array'); ET.SubElement(panels, 'value', type='int', value='1')
    panel = prop(panels, 'panel-1', 'empty')
    for name, kind, value in [('position', 'string', 'p=6;x=0;y=0'), ('position-locked', 'bool', 'true'), ('length', 'uint', 100), ('size', 'uint', 48), ('mode', 'uint', 0), ('nrows', 'uint', 1), ('autohide-behavior', 'uint', 0)]: prop(panel, name, kind, value)
    ids = prop(panel, 'plugin-ids', 'array')
    plugins = prop(root, 'plugins', 'empty')
    for uid, name, prefix in [(17, 'clock', 'SYSTEM'), (71, 'clock-with-caldav', 'CWC1'), (72, 'clock-with-caldav', 'CWC2')]:
        ET.SubElement(ids, 'value', type='int', value=str(uid)); plugin = prop(plugins, f'plugin-{uid}', 'string', name)
        for key, kind, value in [('mode', 'uint', 2), ('digital-layout', 'uint', 2), ('digital-date-format', 'string', prefix+' %H:%M'), ('timezone', 'string', 'Asia/Singapore'), ('show-week-numbers', 'bool', 'true')]: prop(plugin, key, kind, value)
    path = Path(os.environ['XDG_CONFIG_HOME'])/'xfce4/xfconf/xfce-perchannel-xml/xfce4-panel.xml'
    path.parent.mkdir(parents=True, exist_ok=True); ET.ElementTree(root).write(path, encoding='utf-8', xml_declaration=True)

class Input:
    def __init__(self):
        self.x = C.CDLL('libX11.so.6'); self.t = C.CDLL('libXtst.so.6')
        self.x.XOpenDisplay.argtypes = [C.c_char_p]; self.x.XOpenDisplay.restype = C.c_void_p; self.display = self.x.XOpenDisplay(None); assert self.display
        self.scale=int(os.environ.get('CWC_PANEL_SCALE','1')); self.x.XFlush.argtypes = [C.c_void_p]
        self.x.XKeysymToKeycode.argtypes = [C.c_void_p, C.c_ulong]; self.x.XKeysymToKeycode.restype = C.c_ubyte
        self.t.XTestFakeMotionEvent.argtypes = [C.c_void_p, C.c_int, C.c_int, C.c_int, C.c_ulong]
        self.t.XTestFakeButtonEvent.argtypes = [C.c_void_p, C.c_uint, C.c_int, C.c_ulong]
        self.t.XTestFakeKeyEvent.argtypes = [C.c_void_p, C.c_uint, C.c_int, C.c_ulong]
    def move(self, x, y):
        assert self.t.XTestFakeMotionEvent(self.display, -1, int(x*self.scale), int(y*self.scale), 0); self.x.XFlush(self.display); time.sleep(.1)
    def click(self, node, button=1):
        self.move(node['x']+node['width']/2, node['y']+node['height']/2)
        for pressed in (1, 0): self.t.XTestFakeButtonEvent(self.display, button, pressed, 0); self.x.XFlush(self.display); time.sleep(.1)
    def key(self, keysym):
        code = self.x.XKeysymToKeycode(self.display, keysym); assert code
        for pressed in (1, 0): self.t.XTestFakeKeyEvent(self.display, code, pressed, 0); self.x.XFlush(self.display); time.sleep(.1)
    def escape(self): self.key(0xff1b)
    def type(self, text):
        assert all(c.islower() or c.isdigit() or c==' ' for c in text)
        for char in text: self.key(ord(char))
    def close(self, xid):
        class Data(C.Union): _fields_ = [('bytes', C.c_char*20), ('shorts', C.c_short*10), ('longs', C.c_long*5)]
        class Event(C.Structure): _fields_ = [('type', C.c_int), ('serial', C.c_ulong), ('send_event', C.c_int), ('display', C.c_void_p), ('window', C.c_ulong), ('message_type', C.c_ulong), ('format', C.c_int), ('data', Data)]
        class Buffer(C.Union): _fields_ = [('event', Event), ('padding', C.c_long*24)]
        self.x.XInternAtom.argtypes = [C.c_void_p, C.c_char_p, C.c_int]; self.x.XInternAtom.restype = C.c_ulong
        self.x.XSendEvent.argtypes = [C.c_void_p, C.c_ulong, C.c_int, C.c_long, C.POINTER(Buffer)]
        event = Buffer(); event.event.type = 33; event.event.send_event = 1; event.event.display = self.display; event.event.window = xid
        event.event.message_type = self.x.XInternAtom(self.display, b'WM_PROTOCOLS', 0); event.event.format = 32
        event.event.data.longs[0] = self.x.XInternAtom(self.display, b'WM_DELETE_WINDOW', 0)
        self.x.XSendEvent(self.display, xid, 0, 0, C.byref(event)); self.x.XFlush(self.display)

class Session:
    def __init__(self, args):
        self.args = args; self.processes = []; self.logs = []; self.input = Input(); self.number = 0; self.manager = None
    def nodes(self):
        result = []
        for path in self.args.probe.glob('*.json'):
            try:
                state = json.loads(path.read_text()); os.kill(state['pid'], 0)
                if time.monotonic()-state['time']/1e6 > 3: continue
                for node in state['nodes']: result.append(dict(node, pid=state['pid'], program=state['program']))
            except (OSError, ValueError, KeyError): pass
        return result
    def wait(self, description, predicate, timeout=20):
        end = time.monotonic()+timeout
        while time.monotonic()<end:
            value = predicate(self.nodes())
            if value: return value
            time.sleep(.1)
        tree = [(n['pid'], n['type'], n['text'], n['mapped']) for n in self.nodes() if n['text'] or n['type'].startswith('Cwc')]
        raise AssertionError(description+' timed out: '+str(tree)[-9000:])
    def ok(self, text): self.number += 1; print(f'ok {self.number} {text}', flush=True)
    def plugin(self, uid): return self.wait(f'plugin {uid}', lambda ns: next((n for n in ns if n['props'].get('unique-id')==uid and n['type'] in ('XfceClockPlugin','XfceCwcClockPlugin') and n['mapped']), None))
    def subtree(self, nodes, parent):
        ids = {parent['id']}; result = []
        while True:
            new = [n for n in nodes if n['pid']==parent['pid'] and n['parent'] in ids and n['id'] not in ids]
            if not new: return result
            result += new; ids.update(n['id'] for n in new)
    def button(self, uid=71):
        plugin = self.plugin(uid)
        return self.wait('clock toggle', lambda ns: next((n for n in self.subtree(ns, plugin) if n['type']=='GtkToggleButton' and n['mapped'] and n['width']>1), None))
    def clock(self, kind):
        plugin = self.plugin(71)
        return self.wait(kind, lambda ns: next((n for n in self.subtree(ns, plugin) if n['type']==kind and n['mapped']), None))
    def text(self, value, pid=None, kind=None):
        return self.wait(value, lambda ns: next((n for n in ns if n['mapped'] and n['text'].replace('_','')==value and (pid is None or n['pid']==pid) and (kind is None or n['type']==kind)), None))
    def set(self, key, value, kind=None):
        args = ['xfconf-query', '-c', 'xfce4-panel', '-p', key, '-s', str(value)]
        if subprocess.run(['xfconf-query','-c','xfce4-panel','-p',key], capture_output=True).returncode: args += ['-n','-t',kind or ('bool' if value in ('true','false') else 'uint')]
        run(*args)
    def prop(self, key, value, kind=None): self.set('/plugins/plugin-71/'+key, value, kind)
    def start(self, plugin_ids=(17,71,72)):
        if self.manager is None:
            # A desktop session registers its shortcut providers before xfwm4.
            # Seed the isolated profile to avoid the 4.16 library's null prefix
            # during its first provider registration under fatal-criticals.
            run('xfconf-query', '-c', 'xfce4-keyboard-shortcuts', '-p', '/providers',
                '-n', '-a', '-t', 'string', '-s', 'xfwm4')
            log=(self.args.output/'panel-manager.txt').open('w'); self.logs.append(log)
            self.manager=subprocess.Popen(['xfwm4','--replace','--compositor=off','--sm-client-disable'],stdout=log,stderr=subprocess.STDOUT,start_new_session=True)
            self.wait('isolated window manager',lambda ns: self.manager.poll() is None and 'window id #' in run('xprop','-root','_NET_SUPPORTING_WM_CHECK'))
        log = (self.args.output/f'panel-process-{len(self.processes)}.txt').open('w'); self.logs.append(log)
        panel_env=dict(os.environ)
        # Resolve the private time-settings fixture by basename as well as path.
        panel_env["PATH"]=os.environ["XDG_RUNTIME_DIR"]+os.pathsep+panel_env.get("PATH", "")
        if os.environ.get('CWC_PANEL_HOTPLUG')=='1':panel_env['G_DEBUG']=''
        if os.environ.get('CWC_PANEL_SYSTEM_TIME')=='1':panel_env['DBUS_SYSTEM_BUS_ADDRESS']=os.environ['DBUS_SESSION_BUS_ADDRESS']
        if os.environ.get('CWC_PANEL_CLOCK_CHANGES')=='1':
            panel_env.pop('TZ',None)
            panel_env['LD_PRELOAD']=os.environ['CWC_PANEL_TIME_SHIM']
            panel_env['CWC_TEST_REALTIME']=str(Path(os.environ['XDG_RUNTIME_DIR'])/'clock-instant')
            panel_env['DBUS_SYSTEM_BUS_ADDRESS']=os.environ['DBUS_SESSION_BUS_ADDRESS']
        proc = subprocess.Popen(['xfce4-panel','--disable-wm-check'], stdout=log, stderr=subprocess.STDOUT, start_new_session=True,env=panel_env); self.processes.append(proc)
        for uid in plugin_ids: self.plugin(uid)
        return proc
    def shot(self, name):
        node = self.plugin(71); request = self.args.probe/f"{node['pid']}.shot"; path = self.args.output/name
        request.write_text(str(path)); end = time.monotonic()+5
        while request.exists() and time.monotonic()<end: time.sleep(.1)
        assert not request.exists() and path.exists(), name
    def agenda(self): return self.wait('agenda', lambda ns: next((n for n in ns if n['type']=='CwcAgenda' and n['mapped']), None))
    def no_agenda(self): self.wait('agenda closed', lambda ns: any(n['type']=='CwcAgenda' and not n['mapped'] for n in ns) and not any(n['type']=='CwcAgenda' and n['mapped'] for n in ns))
    def app_window(self): return self.wait('calendar main window', lambda ns: next((n for n in ns if n['type']=='CwcWindow' and n['mapped']), None))
    def close_app_windows(self):
        for node in list(self.nodes()):
            if node.get('xid') and node['mapped'] and node['type']=='CwcWindow': self.input.close(node['xid'])
        self.wait('main window closed', lambda ns: not any(n['type']=='CwcWindow' and n['mapped'] for n in ns))
        assert 'true' in run('gdbus','call','--session','--dest','org.freedesktop.DBus','--object-path','/org/freedesktop/DBus','--method','org.freedesktop.DBus.NameHasOwner','org.xfce.ClockWithCalDAV')
    def cleanup(self):
        (self.args.output/'panel-state.json').write_text(json.dumps(self.nodes(),ensure_ascii=False,indent=2))
        subprocess.run([str(self.args.prefix/'bin/clock-with-caldav'),'--quit'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=10)
        if any(proc.poll() is None for proc in self.processes):
            subprocess.run(['xfce4-panel','--quit'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=10)
        for proc in self.processes:
            try: proc.wait(timeout=5)
            except subprocess.TimeoutExpired: pass
            try: os.killpg(proc.pid, signal.SIGTERM)
            except ProcessLookupError: pass
        if self.manager is not None:
            try: os.killpg(self.manager.pid,signal.SIGTERM)
            except ProcessLookupError: pass
            self.manager.wait(timeout=5)
        for log in self.logs: log.close()

def exercise(s):
    profile(); fixture = run(s.args.fixture); assert 'CWC_PANEL_FIXTURE=' in fixture
    first = s.start(); assert s.plugin(71)['type']=='XfceCwcClockPlugin'; assert s.plugin(72)['type']=='XfceCwcClockPlugin'; assert s.plugin(17)['type']=='XfceClockPlugin'
    s.text('CWC1 '+dt.datetime.now(ZoneInfo('Asia/Singapore')).strftime('%H:%M')); s.text('CWC2 '+dt.datetime.now(ZoneInfo('Asia/Singapore')).strftime('%H:%M')); s.ok('native discovery: system Clock and two independent instances'); s.shot('panel-horizontal.png')
    for mode, kind, properties in [
        (0,'CwcClockAnalog',{'show-seconds':('true',1),'show-military':('true',1)}),
        (1,'CwcClockBinary',{'show-seconds':('true',1),'binary-mode':(1,1),'show-inactive':('false',0),'show-grid':('true',1)}),
        (2,'CwcClockDigital',{'digital-layout':(0,0),'digital-date-font':('Sans Regular 12','Sans Regular 12'),'digital-time-font':('Monospace 10','Monospace 10')}),
        (3,'CwcClockFuzzy',{'fuzziness':(2,2)}),
        (4,'CwcClockLcd',{'show-seconds':('true',1),'show-military':('true',1),'show-meridiem':('true',1),'flash-separators':('true',1),'show-inactive':('false',0)})]:
        s.prop('mode', mode); s.clock(kind)
        for key,(value,expected) in properties.items():
            s.prop(key,value,'string' if isinstance(expected,str) else None)
            s.wait(key, lambda ns, key=key, expected=expected: any(n['type']==kind and n['props'].get(key)==expected and n['pid']==s.plugin(71)['pid'] for n in ns))
        s.shot(f'panel-mode-{mode}.png')
    s.ok('five native clock renderers and mode-specific Xfconf bindings')
    s.prop('mode',2); s.prop('digital-layout',2); s.prop('timezone','UTC','string'); s.prop('digital-date-format','CWC1 %H:%M','string'); s.prop('tooltip-format','Tooltip %Y-%m-%d %Z','string')
    s.text('CWC1 '+dt.datetime.now(ZoneInfo('UTC')).strftime('%H:%M')); s.input.move(s.button()['x']+10,s.button()['y']+10)
    s.wait('clock tooltip',lambda ns: any(n['mapped'] and n['text'].startswith('Tooltip ') for n in ns)); s.ok('timezone output and custom tooltip')
    for action in ('again','escape','outside'):
        print('Checking agenda close: '+action,flush=True)
        s.input.click(s.button()); agenda=s.agenda(); s.wait('fixture agenda',lambda ns: any(n['pid']==agenda['pid'] and n['mapped'] and 'Panel integration fixture' in n['text'] for n in ns))
        assert agenda['x']>=0 and agenda['y']>=0 and agenda['x']+agenda['width']<=1440 and agenda['y']+agenda['height']<=1000
        if action=='again': s.shot('panel-agenda.png'); s.input.click(s.button())
        elif action=='escape': s.input.escape()
        else: s.input.move(1300,900); s.input.click({'x':1290,'y':890,'width':20,'height':20})
        s.no_agenda()
    s.ok('agenda event loading, bounds, toggle, Escape and outside click')
    s.input.click(s.button()); s.agenda()
    for enabled in (False, True, False):
        s.prop('show-week-numbers',str(enabled).lower())
        s.wait('live calendar week numbers '+str(enabled),lambda ns: any(n['type'] in ('GtkCalendar','CwcDateCalendar') and n['mapped'] and n['props'].get('show-week-numbers')==int(enabled) and n['pid']==s.plugin(71)['pid'] for n in ns))
        s.shot('panel-weeks-'+str(enabled).lower()+'.png')
    s.input.escape(); s.no_agenda(); s.input.click(s.button()); s.agenda()
    s.wait('reopened calendar week numbers',lambda ns: any(n['type'] in ('GtkCalendar','CwcDateCalendar') and n['mapped'] and n['props'].get('show-week-numbers')==0 and n['pid']==s.plugin(71)['pid'] for n in ns))
    assert s.plugin(72)['props']['show-week-numbers']==1
    s.prop('show-week-numbers','true')
    s.wait('restored calendar week numbers',lambda ns: any(n['type'] in ('GtkCalendar','CwcDateCalendar') and n['mapped'] and n['props'].get('show-week-numbers')==1 and n['pid']==s.plugin(71)['pid'] for n in ns))
    s.input.escape(); s.no_agenda()
    s.ok('live and reopened popup week numbers with independent plugin settings')
    s.input.click(s.button()); agenda=s.agenda()
    calendar=s.wait('timezone calendar',lambda ns: next((n for n in ns if n['type'] in ('GtkCalendar','CwcDateCalendar') and n['mapped'] and n['pid']==agenda['pid']),None))
    selected=tuple(calendar['props'][key] for key in ('year','month','day'))
    for zone,hour in (('Asia/Singapore',20),('Asia/Tokyo',21),('UTC',12)):
        s.prop('timezone',zone,'string')
        s.text('%02d:00:00  Panel integration fixture'%hour,agenda['pid'],'GtkButton')
        current=s.wait('selected date after timezone change',lambda ns: next((n for n in ns if n['type'] in ('GtkCalendar','CwcDateCalendar') and n['mapped'] and n['pid']==agenda['pid']),None))
        assert tuple(current['props'][key] for key in ('year','month','day'))==selected
        assert current['props']['marked-days']==[selected[2]]
        s.shot('panel-live-timezone-'+zone.replace('/','-')+'.png')
    s.prop('timezone','Pacific/Kiritimati','string')
    tomorrow=dt.date(selected[0],selected[1]+1,selected[2])+dt.timedelta(days=1)
    expected_marks=[tomorrow.day] if tomorrow.month==selected[1]+1 and tomorrow.year==selected[0] else []
    s.text('No events on this day',agenda['pid'],'GtkLabel')
    s.wait('timezone moves event mark across midnight',lambda ns: any(n['type'] in ('GtkCalendar','CwcDateCalendar') and n['mapped'] and n['pid']==agenda['pid'] and tuple(n['props'][key] for key in ('year','month','day'))==selected and n['props'].get('marked-days')==expected_marks for n in ns))
    s.shot('panel-live-timezone-cross-midnight.png')
    s.prop('timezone','UTC','string'); s.text('12:00:00  Panel integration fixture',agenda['pid'],'GtkButton')
    s.input.escape(); s.no_agenda()
    s.ok('open agenda follows configured timezone changes, cross-midnight marks and selected date')
    s.input.click(s.button()); agenda=s.agenda(); s.input.click(s.text('Open Calendar',agenda['pid'],'GtkButton')); s.app_window(); s.no_agenda(); s.shot('panel-to-calendar.png'); s.close_app_windows(); s.ok('installed launcher and close-window background lifetime')
    s.input.click(s.button()); agenda=s.agenda()
    s.wait('agenda refresh complete',lambda ns: any(n['pid']==agenda['pid'] and n['mapped'] and n['type']=='CwcAgenda' for n in ns) and not any(n['pid']==agenda['pid'] and n['mapped'] and n['text']=='Loading calendars…' for n in ns)); s.shot('panel-event-source.png')
    event=s.wait('agenda event button',lambda ns: next((n for n in ns if n['pid']==agenda['pid'] and n['mapped'] and n['type']=='GtkButton' and 'Panel integration fixture' in n['text']),None)); s.input.click(event)
    editor=s.text('Edit event',kind='GtkDialog'); s.text('Panel integration fixture',editor['pid'],'GtkEntry'); s.no_agenda(); s.shot('panel-to-editor.png')
    s.input.click(s.text('Cancel',editor['pid'],'GtkButton')); s.close_app_windows(); s.ok('agenda event opens the matching editor and releases the popup grab')
    s.input.click(s.button()); agenda=s.agenda()
    def calendar(): return s.wait('agenda calendar',lambda ns: next((n for n in ns if n['pid']==agenda['pid'] and n['mapped'] and n['name']=='agenda-calendar'),None))
    original=calendar()['props']; s.input.click(calendar(),4)
    s.wait('previous month',lambda ns: any(n['pid']==agenda['pid'] and n['mapped'] and n['name']=='agenda-calendar' and (n['props']['year'],n['props']['month'])!=(original['year'],original['month']) for n in ns))
    s.input.click(s.text('Today',agenda['pid'],'GtkButton')); now=dt.datetime.now(ZoneInfo('UTC'))
    s.wait('Today in panel timezone',lambda ns: any(n['pid']==agenda['pid'] and n['mapped'] and n['name']=='agenda-calendar' and (n['props']['year'],n['props']['month'],n['props']['day'])==(now.year,now.month-1,now.day) for n in ns))
    s.input.click(calendar(),4)
    selected=s.wait('selected previous month',lambda ns: next((n for n in ns if n['pid']==agenda['pid'] and n['mapped'] and n['name']=='agenda-calendar' and (n['props']['year'],n['props']['month'])!=(now.year,now.month-1)),None))['props']
    civil=dt.date(selected['year'],selected['month']+1,selected['day']).isoformat()
    s.input.click(s.text('New event',agenda['pid'],'GtkButton')); editor=s.text('New event',kind='GtkDialog'); s.no_agenda()
    def entry(name): return s.wait(name,lambda ns: next((n for n in ns if n['pid']==editor['pid'] and n['mapped'] and n['name']==name),None))
    assert entry('event-start')['text']==civil+' 09:00:00'; assert entry('event-end')['text']==civil+' 10:00:00'; assert entry('event-zone')['text']=='UTC'
    s.shot('panel-new-event.png'); s.input.click(entry('event-title')); s.input.type('panel quick create'); s.text('panel quick create',editor['pid'],'GtkEntry'); s.input.click(s.text('Save',editor['pid'],'GtkButton'))
    s.wait('new event saved',lambda ns: any(n['pid']==editor['pid'] and n['mapped'] and n['type']=='CwcWindow' for n in ns) and not any(n['pid']==editor['pid'] and n['mapped'] and n['type']=='GtkDialog' and n['text']=='New event' for n in ns))
    assert 'CWC_PANEL_CREATED_VERIFIED='+civil in run(s.args.fixture,'--check-created',civil)
    s.close_app_windows(); s.ok('Today navigation and quick creation preserve the selected date and panel timezone')
    marker=Path(os.environ['XDG_RUNTIME_DIR'])/'clock command marker'
    command=shlex.join(['/usr/bin/touch',str(marker)])
    # Enabling an external command dismisses an already-open popup.
    s.input.click(s.button()); s.agenda(); s.prop('command',command,'string'); s.no_agenda()
    s.input.click(s.button()); s.wait('quoted external command',lambda ns: marker.exists()); s.no_agenda()
    assert s.plugin(72)['props']['command']==''
    s.input.click(s.button(),3); s.input.click(s.text('Open Calendar',s.plugin(71)['pid'],'GtkMenuItem')); s.app_window(); s.close_app_windows()
    s.prop('command','cwc-test-command-that-does-not-exist','string'); s.input.click(s.button())
    s.text('Failed to execute clock command',s.plugin(71)['pid']); s.input.click(s.text('Close',s.plugin(71)['pid'],'GtkButton')); s.no_agenda()
    s.prop('command','','string'); s.input.click(s.button()); s.agenda(); s.input.escape(); s.no_agenda()
    s.ok('external clock command and calendar context-menu entry')
    tool=Path(os.environ['XDG_RUNTIME_DIR'])/'time-settings'; program=tool.with_name('cwc-time-tool')
    program.write_text('#!/bin/sh\nexec '+shlex.join(['/usr/bin/touch',str(tool)])+'\n'); program.chmod(0o700)
    s.prop('time-config-tool',str(program),'string')
    s.input.click(s.button(),3); s.input.click(s.text('Properties',s.plugin(71)['pid']))
    s.wait('clock preferences',lambda ns: any(n['pid']==s.plugin(71)['pid'] and n['mapped'] and n['type']=='XfceTitledDialog' for n in ns)); s.shot('panel-preferences.png')
    def tool_button(ns): return next((n for n in ns if n['pid']==s.plugin(71)['pid'] and n['type']=='GtkButton' and n['mapped'] and 'Time and Date Settings' in n['text'].replace('_','')),None)
    settings=s.wait('absolute-path time settings button',tool_button); s.input.click(settings); s.wait('absolute-path time settings tool',lambda ns: tool.exists())
    s.prop('time-config-tool','cwc-test-missing-time-tool','string'); s.wait('missing tool hides time settings button',lambda ns: not tool_button(ns))
    program.chmod(0o600); s.prop('time-config-tool',str(program),'string'); s.wait('non-executable tool hides time settings button',lambda ns: not tool_button(ns))
    program.chmod(0o700); s.prop('time-config-tool',program.name,'string'); tool.unlink()
    settings=s.wait('PATH time settings button',tool_button); s.input.click(settings); s.wait('PATH time settings tool',lambda ns: tool.exists())
    s.input.click(s.text('Close',s.plugin(71)['pid'],'GtkButton')); s.ok('native properties dialog and configured system-time tool')
    for renderer,kind in ((2,'CwcClockDigital'),(3,'CwcClockFuzzy')):
        s.prop('mode',renderer); s.clock(kind)
        for mode in (0,1,2):
            s.set('/panels/panel-1/mode',mode)
            for rotate in (False,True):
                s.prop('rotate-vertically',str(rotate).lower())
                angle=270 if mode==1 and rotate else 0
                def correct_rotation(ns):
                    plugin=s.plugin(71)
                    if plugin['props'].get('rotate-vertically')!=int(rotate): return False
                    labels=[n for n in s.subtree(ns,plugin) if n['mapped'] and (n['type']=='GtkLabel' if renderer==2 else n['type']==kind) and 'angle' in n['props']]
                    return labels if labels and all(n['props']['angle']==angle for n in labels) else False
                s.wait('renderer rotation '+str((renderer,mode,rotate,angle)),correct_rotation)
                s.shot('panel-rotation-%d-%d-%d.png'%(renderer,mode,rotate))
    s.prop('mode',2); s.clock('CwcClockDigital')
    s.ok('Digital and Fuzzy rotation in horizontal, vertical and deskbar panels for both settings')
    for mode in (1,2,0):
        s.set('/panels/panel-1/mode',mode); time.sleep(.5); s.input.click(s.button()); s.agenda(); s.shot(f'panel-orientation-{mode}.png'); s.input.escape(); s.no_agenda()
    s.set('/panels/panel-1/nrows',2); s.set('/panels/panel-1/size',64); time.sleep(.5); s.shot('panel-multiline.png'); s.ok('horizontal, vertical, deskbar and multiline panel operation')
    s.prop('command',command,'string'); marker.unlink(); tool.unlink()
    before=s.plugin(71)['pid']; run('xfce4-panel','--save'); run('xfce4-panel','--quit'); first.wait(timeout=10); s.start()
    s.wait('new wrapper',lambda ns: s.plugin(71)['pid']!=before); s.text('CWC1 '+dt.datetime.now(ZoneInfo('UTC')).strftime('%H:%M')); s.text('CWC2 '+dt.datetime.now(ZoneInfo('Asia/Singapore')).strftime('%H:%M'))
    assert s.plugin(71)['props']['show-week-numbers']==1
    assert s.plugin(71)['props']['rotate-vertically']==1
    assert s.plugin(71)['props']['command']==command
    assert s.plugin(71)['props']['time-config-tool']==program.name
    assert s.plugin(72)['props']['command']==''
    s.input.click(s.button()); s.wait('external command after restart',lambda ns: marker.exists())
    s.wait('command does not open a popup after restart',lambda ns: not any(n['type']=='CwcAgenda' and n['mapped'] for n in ns))
    s.input.click(s.button(),3); s.input.click(s.text('Properties',s.plugin(71)['pid']))
    settings=s.wait('time settings button after restart',tool_button); s.input.click(settings); s.wait('time settings tool after restart',lambda ns: tool.exists()); s.input.click(s.text('Close',s.plugin(71)['pid'],'GtkButton'))
    s.prop('command','','string'); s.input.click(s.button()); s.agenda(); s.input.escape(); s.no_agenda()
    s.shot('panel-options-restored.png')
    s.ok('panel restart restores per-instance clock configuration')
    print('1..'+str(s.number),flush=True)

def exercise_edges(s):
    width=int(os.environ.get("CWC_PANEL_WIDTH","1440")); height=int(os.environ.get("CWC_PANEL_HEIGHT","1000")); scale=int(os.environ.get("CWC_PANEL_SCALE","1"))
    profile(); run(s.args.fixture); s.start()
    s.set('/panels/panel-1/length',35); s.set('/panels/panel-1/size',48); s.set('/panels/panel-1/nrows',1)
    def panel(ns): return next((n for n in ns if n['type']=='XfcePanelWindow' and n['mapped']),None)
    def inside(n): return n and n['x']>=0 and n['y']>=0 and n['x']+n['width']<=width and n['y']+n['height']<=height
    def on_edge(n,edge):
        return inside(n) and {'top':n['y']<=1,'bottom':n['y']+n['height']>=height-1,'left':n['x']<=1,'right':n['x']+n['width']>=width-1}[edge]
    def outside(n,x,y): return not(n['x']<=x<n['x']+n['width'] and n['y']<=y<n['y']+n['height'])
    def live_button():
        def ready(ns):
            host=panel(ns);plugin=next((n for n in ns if n['props'].get('unique-id')==71 and n['type']=='XfceCwcClockPlugin'),None)
            button=next((n for n in s.subtree(ns,plugin) if n['type']=='GtkToggleButton' and n['mapped']),None) if plugin else None
            if host and button and button['x']>=host['x'] and button['y']>=host['y'] and button['x']+button['width']<=host['x']+host['width'] and button['y']+button['height']<=host['y']+host['height']:return button
        return s.wait('clock geometry follows panel movement',ready)
    locations=[('top',9,0,'top'),('bottom',10,0,'bottom'),('left',7,1,'left'),('right',3,1,'right'),('top-left',6,0,'top'),('top-right',2,0,'top'),('bottom-left',8,0,'bottom'),('bottom-right',4,0,'bottom')]
    for index,(name,snap,mode,edge) in enumerate(locations):
        for autohide in (False,True):
            s.set('/panels/panel-1/autohide-behavior',0);s.set('/panels/panel-1/mode',mode);s.set('/panels/panel-1/position',f'p={snap};x={width//2};y={height//2}','string')
            def positioned(ns):
                n=panel(ns)
                if not on_edge(n,edge):return None
                if name.endswith('-left') and n['x']>1:return None
                if name.endswith('-right') and n['x']+n['width']<width-1:return None
                if name in ('top','bottom') and abs(n['x']+n['width']/2-width/2)>2:return None
                if name in ('left','right') and abs(n['y']+n['height']/2-height/2)>2:return None
                return n
            host=s.wait('panel at '+name,positioned);button=live_button()
            reveal=(button['x']+button['width']/2,0 if edge=='top' else height-1) if mode==0 else (0 if edge=='left' else width-1,button['y']+button['height']/2)
            if autohide:
                s.input.move(width//2,height//2);s.set('/panels/panel-1/autohide-behavior',2)
                s.wait('panel hides at '+name,lambda ns: panel(ns) and not inside(panel(ns)))
                s.input.move(*reveal);s.wait('panel reveals at '+name,lambda ns: panel(ns) if on_edge(panel(ns),edge) else None)
            s.shot('panel-edge-'+name+('-autohide' if autohide else '')+'-before.png')
            target=live_button();assert target['scale']==scale
            print('Opening '+name+' '+str(autohide)+' '+str({k:target[k] for k in ('pid','x','y','width','height')}),flush=True)
            s.input.click(target);s.agenda();s.shot('panel-edge-'+name+'-opening.png')
            agenda=s.wait('popup bounds at '+name,lambda ns: next((n for n in ns if n['type']=='CwcAgenda' and n['mapped'] and inside(n)),None))
            assert agenda['scale']==scale
            launch=s.text('Open Calendar',kind='GtkButton');assert inside(launch)
            body=s.wait('agenda body viewport',lambda ns: next((n for n in ns if n['name']=='agenda-body-scroll' and n['mapped']),None))
            if body['props'].get('scroll-upper',0)>body['props'].get('scroll-page-size',0)+1:
                wheel={'x':body['x']+body['width']-6,'y':body['y']+body['height']/2,'width':1,'height':1}
                for _ in range(8):s.input.click(wheel,4)
                s.wait('body scrolls to calendar',lambda ns: any(n['id']==body['id'] and n['pid']==body['pid'] and n['props'].get('scroll-value',1)<1 for n in ns))
                for _ in range(8):s.input.click(wheel,5)
                s.wait('body scrolls to agenda list',lambda ns: any(n['id']==body['id'] and n['pid']==body['pid'] and n['props'].get('scroll-value',0)>1 for n in ns))
                assert inside(s.text('Open Calendar',kind='GtkButton'))

            host=s.wait('panel remains visible with popup',lambda ns: panel(ns) if on_edge(panel(ns),edge) else None)
            if edge=='top': assert agenda['y']>=host['y']+host['height']-1,(name,host,agenda)
            elif edge=='bottom': assert agenda['y']+agenda['height']<=host['y']+1,(name,host,agenda)
            elif edge=='left': assert agenda['x']>=host['x']+host['width']-1,(name,host,agenda)
            else: assert agenda['x']+agenda['width']<=host['x']+1,(name,host,agenda)
            s.input.move(agenda['x']+agenda['width']/2,agenda['y']+min(40,agenda['height']/2));time.sleep(.8)
            assert on_edge(panel(s.nodes()),edge);assert any(n['type']=='CwcAgenda' and n['mapped'] for n in s.nodes())
            s.shot('panel-edge-'+name+('-autohide' if autohide else '')+'.png')
            close=('escape','again','outside')[index%3]
            if close=='escape':s.input.escape()
            elif close=='again':s.input.click(live_button())
            else:
                point=next((x,y) for x,y in ((10,height-10),(width-10,height-10),(10,10),(width-10,10)) if outside(agenda,x,y) and outside(host,x,y))
                s.input.click({'x':point[0],'y':point[1],'width':1,'height':1})
            s.no_agenda();s.input.move(width//2,height//2)
            if autohide:s.wait('panel hides after popup closure',lambda ns: panel(ns) and not inside(panel(ns)))
            s.ok(name+': popup bounds, '+close+', '+('autohide blocking and release' if autohide else 'persistent panel'))
    s.set('/panels/panel-1/autohide-behavior',0);s.set('/panels/panel-1/mode',0);s.set('/panels/panel-1/position',f'p=9;x={width//2};y=0','string')
    s.wait('top panel for focus checks',lambda ns: panel(ns) if on_edge(panel(ns),'top') else None)
    focus_script=f"import gi; gi.require_version('Gtk','3.0'); from gi.repository import Gtk; w=Gtk.Window(title='CWC focus fixture'); e=Gtk.Entry(); e.set_text('focus'); e.set_position(-1); w.add(e); w.set_default_size(360,80); w.move({width//2-180},{height-100}); w.connect('destroy',Gtk.main_quit); w.show_all(); e.grab_focus(); w.present(); Gtk.main()"
    focus=subprocess.Popen(['/usr/bin/python3','-c',focus_script],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,start_new_session=True);s.processes.append(focus)
    entry=s.wait('focus fixture entry',lambda ns: next((n for n in ns if n['pid']==focus.pid and n['type']=='GtkEntry' and n['mapped']),None))
    s.input.click(entry);s.input.click(live_button());s.agenda();s.input.escape();s.no_agenda();s.input.type('a');s.text('focusa',focus.pid,'GtkEntry');s.ok('Escape restores keyboard input to the previously focused application')
    s.set('/panels/panel-1/autohide-behavior',2);s.input.move(width//2,height//2);s.wait('panel hides before launch',lambda ns: panel(ns) and not inside(panel(ns)))
    button=live_button();s.input.move(button['x']+button['width']/2,0);s.wait('panel reveals before launch',lambda ns: panel(ns) if on_edge(panel(ns),'top') else None)
    s.input.click(live_button());s.agenda();s.input.click(s.text('Open Calendar',kind='GtkButton'));s.no_agenda();window=s.app_window()
    s.wait('main calendar fits the logical screen',lambda ns: next((n for n in ns if n['type']=='CwcWindow' and n['mapped'] and inside(n)),None))
    s.wait('main calendar receives focus',lambda ns: hex(window['xid']) in run('xprop','-root','_NET_ACTIVE_WINDOW'))
    s.input.move(width-140,height-100);s.wait('panel hides after opening calendar',lambda ns: panel(ns) and not inside(panel(ns)));s.close_app_windows();s.ok('main-window launch releases the popup and panel autohide block and focuses the calendar')
    print('1..'+str(s.number),flush=True)

def configure_monitors(rectangles):
    listed=run('xrandr','--listmonitors')
    for name in ('left','right'):
        if any(line.split()[1].lstrip('+*')==name for line in listed.splitlines()[1:]):run('xrandr','--delmonitor',name)
    active=os.environ.get('CWC_PANEL_ACTIVE_OUTPUTS')=='1'
    if active:
        for index,(x,y,w,h) in enumerate(rectangles):
            mode=f'cwc-{w}x{h}'
            if mode not in run('xrandr','--query'):
                run('xrandr','--newmode',mode,f'{(w+160)*(h+45)*60/1e6:.6f}',w,w+48,w+80,w+160,h,h+3,h+9,h+45)
            run('xrandr','--addmode',f'DUMMY{index}',mode)
        x0,y0,w0,h0=rectangles[0];x1,y1,w1,h1=rectangles[1]
        run('xrandr','--output','DUMMY0','--mode',f'cwc-{w0}x{h0}','--pos',f'{x0}x{y0}','--primary','--output','DUMMY1','--mode',f'cwc-{w1}x{h1}','--pos',f'{x1}x{y1}','--fb','2880x1080')
    for index,(x,y,w,h) in enumerate(rectangles):
        output=f'DUMMY{index}' if active else 'none' if index==0 else 'screen'
        run('xrandr','--setmonitor',('left','right')[index],f'{w}/340x{h}/210+{x}+{y}',output)
    assert 'Monitors: 2' in run('xrandr','--listmonitors')

def exercise_monitors(s):
    layouts=[('side',[(0,0,1280,800),(1280,0,1600,1080)]),('stack',[(0,0,1600,600),(240,600,1280,480)])]
    layouts=[entry for entry in layouts if entry[0]==os.environ.get('CWC_PANEL_MONITOR_LAYOUT','side')]
    configure_monitors(layouts[0][1]);profile();run(s.args.fixture);s.start()
    s.set('/panels/panel-1/length',35);s.set('/panels/panel-1/size',48)
    def panel(ns):return next((n for n in ns if n['type']=='XfcePanelWindow' and n['mapped']),None)
    def inside(n,rect):
        x,y,w,h=rect;return n and n['x']>=x and n['y']>=y and n['x']+n['width']<=x+w and n['y']+n['height']<=y+h
    def on_edge(n,rect,edge):
        x,y,w,h=rect
        return inside(n,rect) and n['width']>10 and n['height']>10 and n.get('monitor-count')==2 and tuple(n.get('monitor-'+k) for k in ('x','y','width','height'))==rect and {'top':n['y']<=y+1,'bottom':n['y']+n['height']>=y+h-1,'left':n['x']<=x+1,'right':n['x']+n['width']>=x+w-1}[edge]
    def live_button(rect):
        def ready(ns):
            host=panel(ns);plugin=next((n for n in ns if n['props'].get('unique-id')==71 and n['type']=='XfceCwcClockPlugin'),None)
            button=next((n for n in s.subtree(ns,plugin) if n['type']=='GtkToggleButton' and n['mapped']),None) if plugin else None
            if host and button and inside(button,(host['x'],host['y'],host['width'],host['height'])) and inside(host,rect):return button
        return s.wait('external clock follows its monitor',ready)
    for layout,rectangles in layouts:
        s.set('/panels/panel-1/autohide-behavior',0)
        for index,rect in enumerate(rectangles):
            x,y,w,h=rect
            # Select the identifier format supported by this panel binary.
            named_monitors=b'monitor-%d-%s' in Path(shutil.which('xfce4-panel')).read_bytes()
            output=f"monitor-{index}-{('left','right')[index]}" if named_monitors else f'monitor-{index}'
            s.set('/panels/panel-1/output-name',output,'string')
            for edge,snap,mode in [('top',9,0),('bottom',10,0),('left',7,1),('right',3,1)]:
                for autohide in (False,True):
                    s.set('/panels/panel-1/autohide-behavior',0);s.set('/panels/panel-1/mode',mode);s.set('/panels/panel-1/position',f'p={snap};x={x+w//2};y={y+h//2}','string')
                    host=s.wait('panel monitor edge '+layout+str(index)+edge,lambda ns: panel(ns) if on_edge(panel(ns),rect,edge) else None)
                    assert host['monitor-count']==2 and tuple(host['monitor-'+k] for k in ('x','y','width','height'))==rect,host
                    button=live_button(rect)
                    if autohide:
                        s.input.move(x+w//2,y+h//2);s.set('/panels/panel-1/autohide-behavior',2)
                        s.wait('panel hides on monitor',lambda ns: panel(ns) and not inside(panel(ns),rect))
                        reveal=(button['x']+button['width']/2,y if edge=='top' else y+h-1) if mode==0 else (x if edge=='left' else x+w-1,button['y']+button['height']/2)
                        s.input.move(*reveal);s.wait('panel reveals on monitor',lambda ns: panel(ns) if on_edge(panel(ns),rect,edge) else None)
                    name=f'monitor-{layout}-{index}-{edge}'+('-autohide' if autohide else '')
                    s.shot(name+'-before.png');s.input.click(live_button(rect));s.agenda()
                    agenda=s.wait('popup stays on selected monitor',lambda ns: next((n for n in ns if n['type']=='CwcAgenda' and n['mapped'] and inside(n,rect)),None))
                    assert inside(s.text('Open Calendar',kind='GtkButton'),rect)
                    host=panel(s.nodes())
                    if edge=='top':assert agenda['y']>=host['y']+host['height']-1
                    elif edge=='bottom':assert agenda['y']+agenda['height']<=host['y']+1
                    elif edge=='left':assert agenda['x']>=host['x']+host['width']-1
                    else:assert agenda['x']+agenda['width']<=host['x']+1
                    s.input.move(agenda['x']+agenda['width']/2,agenda['y']+40);time.sleep(.6);assert on_edge(panel(s.nodes()),rect,edge)
                    s.shot(name+'.png');s.input.key(0xff1b);s.no_agenda()
                    if autohide:
                        s.input.move(x+w//2,y+h//2);s.wait('autohide unlocks on monitor',lambda ns: panel(ns) and not inside(panel(ns),rect))
                    s.ok(name+' popup, bounds and autohide')
            s.set('/panels/panel-1/autohide-behavior',0);s.input.click(live_button(rect));s.agenda();s.input.click(s.text('Open Calendar',kind='GtkButton'));s.no_agenda()
            window=s.app_window();s.wait('main window receives focus on selected monitor',lambda ns: hex(window['xid']) in run('xprop','-root','_NET_ACTIVE_WINDOW'));s.wait('main window stays on selected monitor',lambda ns: next((n for n in ns if n['type']=='CwcWindow' and n['mapped'] and inside(n,rect)),None));s.close_app_windows();s.ok(f'monitor-{layout}-{index} opens and focuses main window')
    print(f'1..{s.number}',flush=True)

def exercise_hotplug(s):
    assert os.environ.get('CWC_PANEL_ACTIVE_OUTPUTS')=='1'
    side=[(0,0,1280,800),(1280,0,1600,1080)];stack=[(0,0,1600,600),(240,600,1280,480)]
    configure_monitors(side);profile();run(s.args.fixture);s.start()
    s.set('/panels/panel-1/length',35);s.set('/panels/panel-1/size',48)
    named_monitors=b'monitor-%d-%s' in Path(shutil.which('xfce4-panel')).read_bytes()
    s.set('/panels/panel-1/output-name','monitor-1-right' if named_monitors else 'monitor-1','string')
    def inside(n,rect):
        x,y,w,h=rect;return n and n['x']>=x and n['y']>=y and n['x']+n['width']<=x+w and n['y']+n['height']<=y+h
    def ready(rect):
        def predicate(ns):
            host=next((n for n in ns if n['type']=='XfcePanelWindow' and n['mapped'] and n['width']>10 and n.get('monitor-count')==2 and tuple(n.get('monitor-'+k) for k in ('x','y','width','height'))==rect and inside(n,rect)),None)
            if not host:return None
            plugin=next((n for n in ns if n['props'].get('unique-id')==71 and n['type']=='XfceCwcClockPlugin'),None)
            button=next((n for n in s.subtree(ns,plugin) if n['type']=='GtkToggleButton' and n['mapped'] and inside(n,(host['x'],host['y'],host['width'],host['height']))),None) if plugin else None
            return button
        return s.wait('panel follows changed RandR output',predicate)
    def popup(rect):
        x,y,w,h=rect;s.set('/panels/panel-1/position',f'p=10;x={x+w//2};y={y+h//2}','string');button=ready(rect);s.shot('hotplug-before-open.png');s.input.click(button);s.agenda();s.wait('reopened popup fits changed output',lambda ns: next((n for n in ns if n['type']=='CwcAgenda' and n['mapped'] and inside(n,rect)),None));assert inside(s.text('Open Calendar',kind='GtkButton'),rect)
    popup(side[1])
    for label,rectangles in [('smaller',stack),('larger',side)]:
        configure_monitors(rectangles)
        s.wait('display geometry change dismisses popup',lambda ns: not any(n['type']=='CwcAgenda' and n['mapped'] for n in ns))
        popup(rectangles[1]);s.shot('hotplug-'+label+'.png');s.input.escape();s.no_agenda();s.ok(label+' output geometry dismisses and repositions popup')
        if label=='smaller':popup(rectangles[1])
    popup(side[1]);run('xrandr','--delmonitor','right');run('xrandr','--output','DUMMY1','--off','--fb','1280x800')
    s.wait('removed output releases popup',lambda ns: not any(n['type']=='CwcAgenda' and n['mapped'] for n in ns));s.ok('active output removal dismisses popup')
    configure_monitors(side);popup(side[1]);s.input.escape();s.no_agenda();s.ok('reconnected output opens calendar without a stale grab')
    script="import gi; gi.require_version('Gtk','3.0'); from gi.repository import Gtk; w=Gtk.Window(title='CWC hotplug focus'); e=Gtk.Entry(); e.set_text('hotplug'); e.set_position(-1); w.add(e); w.connect('destroy',Gtk.main_quit); w.show_all(); e.grab_focus(); w.present(); Gtk.main()"
    log=(s.args.output/'hotplug-focus.txt').open('w');s.logs.append(log);proc=subprocess.Popen(['/usr/bin/python3','-c',script],stdout=log,stderr=subprocess.STDOUT,start_new_session=True);s.processes.append(proc)
    s.text('hotplug',proc.pid,'GtkEntry');s.input.key(0xff57);s.input.type(' restored');s.text('hotplug restored',proc.pid,'GtkEntry');s.ok('keyboard input works after display changes and reconnection')
    print(f'1..{s.number}',flush=True)

def exercise_launch_date(s):
    profile();assert 'CWC_PANEL_FIXTURE=' in run(s.args.fixture);s.start()
    for uid,zone in [(71,'Pacific/Kiritimati'),(72,'America/Los_Angeles')]:
        s.set(f'/plugins/plugin-{uid}/timezone',zone,'string');s.set(f'/plugins/plugin-{uid}/show-week-numbers','false')
    width=int(os.environ['CWC_PANEL_WIDTH']);height=int(os.environ['CWC_PANEL_HEIGHT']);scale=int(os.environ['CWC_PANEL_SCALE'])
    history=[];main=None
    def named(name,pid=None):return s.wait(name,lambda ns:next((n for n in ns if n['name']==name and n['mapped'] and (pid is None or n['pid']==pid)),None))
    def inside(n):return 0<=n['x'] and 0<=n['y'] and n['x']+n['width']<=width and n['y']+n['height']<=height
    for index,view in enumerate([-1,0,1,2,3]):
        if main:
            s.input.click(named('calendar-view-'+str(view),main['pid']))
            s.wait('selected main view',lambda ns:any(n['name']=='calendar-view-'+str(view) and n['pid']==main['pid'] and n['props'].get('active')==1 for n in ns))
        uid=71 if index%2==0 else 72;s.input.click(s.button(uid));agenda=s.agenda()
        body=named('agenda-body-scroll',agenda['pid']);launch=named('agenda-open-calendar',agenda['pid'])
        assert launch['suggested']==1 and launch['sensitive'] and launch['height']>=42 and inside(launch)
        assert launch['parent']==agenda['id'] and body['parent']==agenda['id'] and launch['y']>=body['y']+body['height']
        overflow=body['props']['scroll-upper']>body['props']['scroll-page-size']+1
        if height<=480:
            assert overflow,body
            body=s.wait('allocated vertical scrollbar',lambda ns:next((n for n in ns if n['name']=='agenda-body-scroll' and n['pid']==agenda['pid'] and n['mapped'] and n['props'].get('vscroll-width',0)>1 and n['props'].get('vscroll-height',0)>1),None))
            p=body['props'];bar=dict(x=p['vscroll-x'],y=p['vscroll-y'],width=p['vscroll-width'],height=p['vscroll-height'])
            s.input.click(bar,5);s.wait('popup body scrolls',lambda ns:any(n['name']=='agenda-body-scroll' and n['pid']==agenda['pid'] and n['props']['scroll-value']>0 for n in ns))
            pinned=named('agenda-open-calendar',agenda['pid']);assert pinned['y']==launch['y'] and inside(pinned)
            for i in range(8):s.input.click(bar,4)
            s.wait('popup body returns to top',lambda ns:any(n['name']=='agenda-body-scroll' and n['pid']==agenda['pid'] and n['props']['scroll-value']==0 for n in ns))
        calendar=named('agenda-calendar',agenda['pid']);before=calendar['props']
        wheel=4 if index%2==0 else 5;s.input.click(calendar,wheel)
        calendar=s.wait('browse a different month',lambda ns:next((n for n in ns if n['name']=='agenda-calendar' and n['pid']==agenda['pid'] and n['mapped'] and (n['props']['year'],n['props']['month'])!=(before['year'],before['month'])),None))
        s.input.click(dict(x=calendar['x']+(index+.5)*calendar['width']/7-1,y=calendar['y']+calendar['height']*.65-1,width=2,height=2))
        time.sleep(.3);chosen=named('agenda-calendar',agenda['pid'])['props'];date=dt.date(chosen['year'],chosen['month']+1,chosen['day']).isoformat()
        s.shot('launch-date-popup-'+str(index)+'.png');s.input.click(named('agenda-open-calendar',agenda['pid']));s.no_agenda();opened=s.app_window()
        if main:assert opened['pid']==main['pid'] and opened['id']==main['id']
        main=opened;s.wait('one main window',lambda ns:sum(n['type']=='CwcWindow' and n['mapped'] for n in ns)==1)
        s.wait('calendar takes focus',lambda ns:hex(main['xid']) in run('xprop','-root','_NET_ACTIVE_WINDOW'))
        def selected_visible(ns):
            target=next((n for n in ns if n['name']=='calendar-selected-date' and n['pid']==main['pid'] and n['mapped'] and n['props'].get('selected-date')==date),None)
            container=next((n for n in ns if n['name']==('calendar-month-scroll' if view in (-1,3) else 'calendar-day-header-scroll') and n['pid']==main['pid'] and n['mapped']),None)
            if not target or not container:return None
            visible=target
            if view in (-1,3):
                while visible and visible['type']!='GtkFrame':visible=next((n for n in ns if n['pid']==main['pid'] and n['id']==visible['parent']),None)
                if not visible:return None
            return target if visible['x']>=container['x'] and visible['y']>=container['y'] and visible['x']+visible['width']<=container['x']+container['width'] and visible['y']+min(visible['height'],container['height'])<=container['y']+container['height'] else None
        s.wait('main view reveals and highlights selected date',selected_visible)
        title=dt.date.fromisoformat(date).strftime('%B %Y')
        s.wait('main window applies selected month',lambda ns:any(n['name']=='date-picker-button' and n['pid']==main['pid'] and n['mapped'] and n['text']==title for n in ns))
        s.input.click(named('date-picker-button',main['pid']))
        entry=s.wait('main picker applies selected date',lambda ns:next((n for n in ns if n['name']=='date-picker-entry' and n['pid']==main['pid'] and n['mapped'] and n['text']==date),None))
        s.shot('launch-date-main-'+str(index)+'.png');s.input.escape()
        active=3 if view<0 else view
        assert named('calendar-view-'+str(active),main['pid'])['props']['active']==1
        history.append(dict(instance=uid,view=active,date=date,main_pid=main['pid'],body_scrolled=overflow and height<=480))
        s.ok('selected date reaches '+('new main window' if view<0 else 'existing view '+str(view))+' and releases popup focus')
    assert len({x['main_pid'] for x in history})==1 and len({x['date'] for x in history})==5
    (s.args.output/'launch-date.json').write_text(json.dumps(dict(scale=scale,height=height,history=history),indent=2))
    s.close_app_windows();print('1..'+str(s.number),flush=True)

def exercise_calendar_nav(s):
    import locale
    language=os.environ['CWC_PANEL_LOCALE'];locale.setlocale(locale.LC_TIME,language)
    first_day={'en_US.UTF-8':0,'en_GB.UTF-8':1,'ar_EG.UTF-8':6,'zh_CN.UTF-8':1}[language]
    profile();assert 'CWC_PANEL_FIXTURE=' in run(s.args.fixture);s.start()
    s.prop('timezone','UTC','string');s.prop('show-week-numbers','false')
    s.input.click(s.button());agenda=s.agenda()
    def calendar():return s.wait('popup calendar',lambda ns:next((n for n in ns if n['name']=='agenda-calendar' and n['mapped'] and n['pid']==agenda['pid']),None))
    def selected():
        p=calendar()['props'];return dt.date(p['year'],p['month']+1,p['day'])
    def month(year,number):return s.wait('calendar month '+str((year,number)),lambda ns:any(n['name']=='agenda-calendar' and n['pid']==agenda['pid'] and n['mapped'] and (n['props']['year'],n['props']['month']+1)==(year,number) for n in ns))
    def heading(date):s.text(date.strftime('%A, %x'),agenda['pid'],'GtkLabel')
    today=dt.datetime.now(ZoneInfo('UTC')).date();assert selected()==today;heading(today)
    if language=='zh_CN.UTF-8':
        for value,name in [('今天','agenda-today'),('新建日程','agenda-new-event'),('打开日历','agenda-open-calendar')]:
            s.wait('translated '+name,lambda ns,value=value,name=name:any(n['pid']==agenda['pid'] and n['mapped'] and n['name']==name and n['text']==value for n in ns))
    s.ok('popup initially selects today and displays its localized date heading')
    for button,step in [(4,-1),(5,1)]:
        for i in range(13):
            before=selected();index=before.year*12+before.month-1+step
            s.input.click(calendar(),button);month(index//12,index%12+1)
        s.shot('calendar-nav-'+('previous' if step<0 else 'next')+'.png')
    assert (selected().year,selected().month)==(today.year,today.month)
    s.ok('previous and next month controls cross year boundaries and return to the current month')
    assert calendar()['props']['show-week-numbers']==0
    columns=[]
    for column in (0,6):
        cal=calendar();physical=6-column if cal['direction']==2 else column
        target=dict(x=cal['x']+(physical+.5)*cal['width']/7-1,y=cal['y']+cal['height']*.65-1,width=2,height=2)
        s.input.click(target);s.wait('selected weekday column',lambda ns:any(n['name']=='agenda-calendar' and n['pid']==agenda['pid'] and n['mapped'] and (dt.date(n['props']['year'],n['props']['month']+1,n['props']['day']).weekday()+1)%7==(first_day+column)%7 for n in ns));chosen=selected();heading(chosen)
        assert (chosen.weekday()+1)%7==(first_day+column)%7,(language,cal['direction'],column,chosen)
        columns.append(dict(column=column,date=chosen.isoformat(),x=target['x']+1,y=target['y']+1))
    s.shot('calendar-nav-selected.png')
    s.ok('mouse selection and date heading follow the localized first and last weekday columns')
    for enabled in (True,False,True):
        s.prop('show-week-numbers',str(enabled).lower())
        s.wait('calendar week number option',lambda ns:any(n['name']=='agenda-calendar' and n['mapped'] and n['pid']==agenda['pid'] and n['props']['show-week-numbers']==int(enabled) for n in ns))
    assert s.plugin(72)['props']['show-week-numbers']==1
    s.input.escape();s.no_agenda();s.input.click(s.button());s.agenda();assert calendar()['props']['show-week-numbers']==1
    s.input.click(calendar(),4);s.input.click(s.wait('current Today button',lambda ns:next((n for n in ns if n['name']=='agenda-today' and n['pid']==agenda['pid'] and n['mapped']),None)));s.wait('Today restores selection',lambda ns:any(n['name']=='agenda-calendar' and n['pid']==agenda['pid'] and n['mapped'] and (n['props']['year'],n['props']['month']+1,n['props']['day'])==(today.year,today.month,today.day) for n in ns));heading(today)
    s.shot('calendar-nav-today-weeks.png')
    s.ok('week numbers update and survive reopening independently, and Today restores the current date')
    (s.args.output/'calendar-nav.json').write_text(json.dumps(dict(locale=language,first_weekday=first_day,direction=calendar()['direction'],columns=columns,today=today.isoformat()),indent=2))
    print('1..'+str(s.number),flush=True)

def exercise_system_time(s):
    profile()
    runtime=Path(os.environ['XDG_RUNTIME_DIR']);mode=runtime/'time-auth-mode';mode.write_text('cancel')
    env=dict(os.environ,DBUS_SYSTEM_BUS_ADDRESS=os.environ['DBUS_SESSION_BUS_ADDRESS'])
    log=(s.args.output/'system-time-service.txt').open('w');s.logs.append(log)
    service=subprocess.Popen(['/usr/bin/python3',str(Path(__file__).with_name('system-time-service.py'))],env=env,stdout=log,stderr=subprocess.STDOUT,start_new_session=True);s.processes.append(service)
    s.wait('private system time service',lambda ns:(runtime/'time-service-ready').exists() and service.poll() is None)
    s.start();assert s.plugin(71)['props']['time-config-tool']=='time-admin'
    s.input.click(s.button(),3);s.input.click(s.text('Properties',s.plugin(71)['pid']))
    settings=s.wait('system time button',lambda ns:next((n for n in ns if n['pid']==s.plugin(71)['pid'] and n['buildable']=='run-time-config-tool' and n['mapped']),None))
    s.input.click(settings)
    tool=s.text('Time and Date Settings',kind='GstDialog');s.shot('system-time-settings.png')
    def records():return [json.loads(x) for x in (runtime/'time-service.jsonl').read_text().splitlines()]
    s.wait('tool reads private time backend',lambda ns:{x['path'].rsplit('/',1)[-1] for x in records() if x['method'].endswith('.get')}=={'TimeConfig','NTPConfig','ServicesConfig'})
    def widget(ns,name):return next((n for n in ns if n['pid']==tool['pid'] and n['buildable']==name and n['mapped']),None)
    def locked(ns):return widget(ns,'hours') and not widget(ns,'hours')['sensitive'] and any(n['pid']==tool['pid'] and n['text']=='Unlock' and n['mapped'] for n in ns)
    s.wait('time controls require authorization',locked)
    s.ok('Properties launches the installed time-admin with locked controls and its private system-time backend')
    def unlock():s.input.click(s.wait('system permission button',lambda ns:next((n for n in ns if n['pid']==tool['pid'] and n['type'].endswith('LockButton') and n['mapped'] and n['sensitive']),None)))
    unlock()
    s.wait('interactive PolicyKit request',lambda ns:any(x['method'].endswith('.CheckAuthorization') and x['values'][3]&1 for x in records()))
    s.wait('cancelled authentication keeps controls locked',locked)
    s.ok('authentication cancellation keeps the system tool locked')
    mode.write_text('allow');unlock()
    s.wait('authorization enables time controls',lambda ns:widget(ns,'hours') and widget(ns,'hours')['sensitive'] and widget(ns,'calendar') and widget(ns,'calendar')['sensitive'])
    checks=[x for x in records() if x['method'].endswith('.CheckAuthorization') and x['values'][3]&1]
    assert len(checks)==2 and all(x['values'][0][0]=='unix-process' and x['values'][0][1]['pid']==tool['pid'] for x in checks)
    s.shot('system-time-authorized.png')
    s.ok('time-admin requests interactive authorization for its own process and enables controls on success')
    s.input.close(tool['xid']);s.wait('system tool closes',lambda ns:not any(n['pid']==tool['pid'] and n['mapped'] for n in ns))
    assert not any(x['method'].endswith('.set') for x in records())
    s.wait('Properties remains available',lambda ns:any(n['pid']==s.plugin(71)['pid'] and n['buildable']=='run-time-config-tool' and n['mapped'] for n in ns))
    (s.args.output/'system-time-state.json').write_text(json.dumps(s.nodes(),indent=2))
    (s.args.output/'system-time-calls.json').write_text(json.dumps(records(),indent=2))
    s.ok('closing the unmodified system tool performs no backend writes and leaves Properties available')
    print('1..'+str(s.number),flush=True)

def exercise_actions(s):
    import re
    profile();assert 'CWC_PANEL_FIXTURE=' in run(s.args.fixture)
    first=s.start();s.set('/plugins/plugin-72/digital-date-format','TWO ACTIVE','string');s.text('TWO ACTIVE')
    def menu(label):
        s.input.click(s.button(),3);s.input.click(s.text(label,s.plugin(71)['pid']))
    def window(name):return s.wait(name,lambda ns:next((n for n in ns if n['name']==name and n['mapped']),None))
    def control(parent,buildable):return s.wait(buildable,lambda ns:next((n for n in s.subtree(ns,parent) if n['buildable']==buildable and n['mapped']),None))
    menu('Properties');props=s.wait('properties dialog',lambda ns:next((n for n in ns if n['pid']==s.plugin(71)['pid'] and n['mapped'] and n['type']=='XfceTitledDialog'),None))
    s.input.click(control(props,'show-week-numbers'));s.wait('week numbers changed in Properties',lambda ns:s.plugin(71)['props']['show-week-numbers']==0)
    s.input.click(control(props,'mode'));s.input.key(0xff50)
    for i in range(3):s.input.key(0xff54)
    s.input.key(0xff0d);s.clock('CwcClockFuzzy');assert s.plugin(71)['props']['mode']==3
    s.ok('Properties controls update the instance clock and saved settings')
    help_button=control(props,'help-button');s.input.click(help_button);help_window=window('clock-help-window')
    body=s.wait('native help text',lambda ns:next((n for n in s.subtree(ns,help_window) if n['name']=='clock-help-text' and n['mapped']),None))
    assert 'Calendar popup' in body['text'] and 'Ctrl+N' in body['text'] and 'CalDAV' in body['text']
    assert body['props']['editable']==0 and body['props']['wrap-mode']==3
    width=int(os.environ['CWC_PANEL_WIDTH']);height=int(os.environ['CWC_PANEL_HEIGHT'])
    assert 0<=help_window['x'] and 0<=help_window['y'] and help_window['x']+help_window['width']<=width and help_window['y']+help_window['height']<=height
    assert help_window['scale']==int(os.environ['CWC_PANEL_SCALE'])
    s.input.click(help_button);s.wait('one help window',lambda ns:sum(n['name']=='clock-help-window' and n['mapped'] for n in ns)==1)
    s.shot('panel-native-help.png');s.input.click(control(props,'close-button'))
    s.wait('help closes with Properties',lambda ns:not any(n['mapped'] and (n['name']=='clock-help-window' or n['type']=='XfceTitledDialog') for n in ns))
    s.ok('native Help is readable, bounded, reused and closed with Properties')
    menu('About');about=window('clock-about-window')
    expected=re.search(r"version:\s*'([^']+)'",(Path(__file__).resolve().parents[1]/'meson.build').read_text())[1]
    assert about['props']['program-name']=='Clock with CalDAV' and about['props']['version']==expected and about['props']['license-type']==3
    s.shot('panel-about.png');s.input.escape();s.wait('about closes on Escape',lambda ns:not any(n['name']=='clock-about-window' and n['mapped'] for n in ns))
    s.ok('About shows the project name, package version and GPL 3 or later license')
    before=s.plugin(71)['pid'];run('xfce4-panel','--save');run('xfce4-panel','--quit');first.wait(timeout=10);first=s.start()
    s.wait('restarted wrapper',lambda ns:s.plugin(71)['pid']!=before);assert s.plugin(71)['props']['mode']==3 and s.plugin(71)['props']['show-week-numbers']==0
    assert s.plugin(72)['props']['mode']==2 and s.plugin(72)['props']['show-week-numbers']==1;s.text('TWO ACTIVE')
    s.ok('Properties changes survive restart and remain independent of the other instance')
    menu('About');window('clock-about-window');pid=s.plugin(71)['pid']
    menu('Remove');s.text('Are you sure that you want to remove "Clock with CalDAV"?',pid);s.input.click(s.text('Cancel',pid,'GtkButton'))
    assert s.plugin(71)['props']['mode']==3;window('clock-about-window');s.text('TWO ACTIVE')
    s.ok('Remove cancellation preserves the instance and its windows')
    menu('Remove');s.text('Are you sure that you want to remove "Clock with CalDAV"?',pid);s.input.click(s.text('Remove',pid,'GtkButton'))
    s.wait('only the selected instance is removed',lambda ns:not any(n['props'].get('unique-id')==71 for n in ns) and any(n['props'].get('unique-id')==72 for n in ns))
    s.wait('removed instance windows close',lambda ns:not any(n['pid']==pid and n['mapped'] for n in ns));s.text('TWO ACTIVE')
    s.wait('removed instance configuration is cleared',lambda ns:subprocess.run(['xfconf-query','-c','xfce4-panel','-p','/plugins/plugin-71'],capture_output=True).returncode!=0)
    s.ok('confirmed Remove closes owned windows and clears only the selected configuration')
    run('xfce4-panel','--save');run('xfce4-panel','--quit');first.wait(timeout=10);s.start(plugin_ids=(17,72));s.text('TWO ACTIVE')
    assert not any(n['props'].get('unique-id')==71 for n in s.nodes());assert s.plugin(72)['props']['show-week-numbers']==1
    s.ok('removal and the remaining instance settings survive another restart')
    print('1..'+str(s.number),flush=True)

def exercise_geometry(s):
    profile();assert 'CWC_PANEL_FIXTURE=' in run(s.args.fixture)
    first=s.start();scale=int(os.environ.get('CWC_PANEL_SCALE','1'))
    width=int(os.environ.get('CWC_PANEL_WIDTH','1440'));height=int(os.environ.get('CWC_PANEL_HEIGHT','1000'))
    kinds=['CwcClockAnalog','CwcClockBinary','CwcClockDigital','CwcClockFuzzy','CwcClockLcd']
    for uid,text in [(71,'ONE'),(72,'TWO')]:
        for key,value,kind in [('digital-layout',2,None),('digital-date-format',text,'string'),('fuzziness',2,None)]:s.set(f'/plugins/plugin-{uid}/'+key,value,kind)
    def contains(outer,inner):return inner['x']>=outer['x'] and inner['y']>=outer['y'] and inner['x']+inner['width']<=outer['x']+outer['width'] and inner['y']+inner['height']<=outer['y']+outer['height']
    screen={'x':0,'y':0,'width':width,'height':height}
    records=[]
    def allocation(ns,mode,rows,size,renderers):
        host=next((n for n in ns if n['type']=='XfcePanelWindow' and n['mapped'] and n['props'].get('mode')==mode and n['props'].get('nrows')==rows and n['props'].get('size')==size),None)
        if not host or not contains(screen,host):return None
        extent=host['height' if mode==0 else 'width']
        if not size*rows<=extent<=size*rows+2:return None
        plugins=[]
        for uid,renderer in zip((71,72),renderers):
            plugin=next((n for n in ns if n['props'].get('unique-id')==uid and n['type']=='XfceCwcClockPlugin' and n['mapped'] and n['props'].get('mode')==renderer),None)
            if not plugin:return None
            children=s.subtree(ns,plugin)
            button=next((n for n in children if n['type']=='GtkToggleButton' and n['mapped']),None)
            face=next((n for n in children if n['type']==kinds[renderer] and n['mapped']),None)
            if not button or not face:return None
            if any(n['width']<=1 or n['height']<=1 or n['scale']!=scale for n in (plugin,button,face)):return None
            if not(contains(host,plugin) and contains(plugin,button) and contains(button,face)):return None
            if renderer in (0,1,4):
                dimension='width' if mode==0 else 'height';request='preferred-width-for-height' if mode==0 else 'preferred-height-for-width'
                # Theme minima may exceed the request; prevent compression.
                if face[dimension]<face['props'].get(request,100000)-1:return None
            if renderer==2 and not any(n['type']=='GtkLabel' and n['mapped'] and n['text']==('ONE' if uid==71 else 'TWO') for n in children):return None
            plugins.append(dict(uid=uid,plugin={k:plugin[k] for k in ('x','y','width','height','scale')},face={k:face[k] for k in ('x','y','width','height','scale')}))
        a,b=[n['plugin'] for n in plugins]
        if a['x']<b['x']+b['width'] and b['x']<a['x']+a['width'] and a['y']<b['y']+b['height'] and b['y']<a['y']+a['height']:return None
        return dict(mode=mode,rows=rows,size=size,renderers=list(renderers),panel={k:host[k] for k in ('x','y','width','height','scale')},plugins=plugins)
    for renderer in range(5):
        other=(renderer+1)%5;s.prop('mode',renderer);s.set('/plugins/plugin-72/mode',other)
        for mode in (0,1,2):
            s.set('/panels/panel-1/mode',mode)
            for rows in (1,2):
                s.set('/panels/panel-1/nrows',rows);previous=None
                for size in (32,64):
                    s.set('/panels/panel-1/size',size)
                    result=s.wait('two clock allocations '+str((renderer,mode,rows,size)),lambda ns:allocation(ns,mode,rows,size,(renderer,other)))
                    extent=result['panel']['height' if mode==0 else 'width']
                    if previous is not None:assert extent>previous,(previous,result)
                    previous=extent;records.append(result)
                if rows==2:
                    for uid in (71,72):
                        s.input.click(s.button(uid));agenda=s.agenda();assert agenda['scale']==scale and contains(screen,agenda),agenda
                        launch=s.text('Open Calendar',agenda['pid'],'GtkButton');assert contains(agenda,launch)
                        s.input.escape();s.no_agenda()
                    s.shot(f'geometry-{renderer}-{mode}-{rows}-{size}.png')
            s.ok(f'five-mode geometry renderer {renderer}, panel direction {mode}, scale {scale}')
    # Recreate wrapper processes and verify each instance restores its renderer.
    before=s.plugin(71)['pid'];run('xfce4-panel','--save');run('xfce4-panel','--quit');first.wait(timeout=10);s.start()
    s.wait('new geometry wrapper',lambda ns:s.plugin(71)['pid']!=before)
    records.append(s.wait('restored final geometry',lambda ns:allocation(ns,2,2,64,(4,0))))
    assert s.plugin(71)['props']['mode']==4 and s.plugin(72)['props']['mode']==0
    s.ok('two independent renderers and final panel geometry survive restart')
    (s.args.output/'geometry-matrix.json').write_text(json.dumps(dict(scale=scale,combinations=60,popup_checks=30,allocations=records),indent=2))
    print('1..'+str(s.number),flush=True)

def exercise_clock_changes(s):
    assert (Path("/etc")/".cwc-clock-environment").read_text()==os.environ["CWC_TEST_ETC_TOKEN"]
    from gi.repository import Gio, GLib
    profile()
    clock=Path(os.environ['XDG_RUNTIME_DIR'])/'clock-instant'
    current=None
    def at(iso):
        nonlocal current
        current=dt.datetime.fromisoformat(iso.replace('Z','+00:00'))
        temporary=clock.with_suffix('.next');temporary.write_text(str(int(current.timestamp()*1000000)));temporary.replace(clock)
    def zone(name):
        etc=Path(os.environ['CWC_TEST_ETC']);assert str(etc)=='/etc'
        temporary=etc/'localtime.next';temporary.symlink_to('/usr/share/zoneinfo/'+name);temporary.replace(etc/'localtime');(etc/'timezone').write_text(name+'\n')
    def expected(prefix,name,seconds=True):return prefix+current.astimezone(ZoneInfo(name)).strftime('%Y-%m-%d %H:%M:%S %Z' if seconds else '%Y-%m-%d %H:%M')
    def label(prefix,name,seconds=True,timeout=3):
        text=expected(prefix,name,seconds)
        return s.wait(text,lambda ns: next((n for n in ns if n['pid']==s.plugin(71)['pid'] and n['mapped'] and n['type']=='GtkLabel' and n['text']==text),None),timeout=timeout)
    at('2026-12-31T23:59:58.250000Z')
    bus=Gio.bus_get_sync(Gio.BusType.SESSION,None)
    bus.call_sync('org.freedesktop.DBus','/org/freedesktop/DBus','org.freedesktop.DBus','RequestName',GLib.Variant('(su)',('org.freedesktop.login1',0)),GLib.VariantType.new('(u)'),Gio.DBusCallFlags.NONE,-1,None)
    def sleep_signal(entering):
        bus.emit_signal(None,'/org/freedesktop/login1','org.freedesktop.login1.Manager','PrepareForSleep',GLib.Variant('(b)',(entering,)));bus.flush_sync(None)
    s.start();s.prop('timezone','','string');s.prop('digital-date-format','CWC1 %Y-%m-%d %H:%M:%S %Z','string')
    s.set('/plugins/plugin-72/digital-date-format','CWC2 %Y-%m-%d %H:%M:%S %Z','string')
    label('CWC1 ','Etc/UTC');s.text(expected('CWC2 ','Asia/Singapore'));s.ok('installed clock reads controlled realtime with real GLib timers')
    at('2027-01-03T03:04:05Z');label('CWC1 ','Etc/UTC')
    at('2026-02-28T23:59:59Z');label('CWC1 ','Etc/UTC');s.ok('forward and backward clock changes refresh within the selected second precision')
    zone('Pacific/Kiritimati');label('CWC1 ','Pacific/Kiritimati');s.text(expected('CWC2 ','Asia/Singapore'))
    s.prop('timezone','Asia/Singapore','string');label('CWC1 ','Asia/Singapore')
    zone('America/New_York');label('CWC1 ','Asia/Singapore')
    s.prop('timezone','','string');label('CWC1 ','America/New_York');s.ok('private system timezone file changes are followed and configured zones remain independent')
    at('2026-03-08T06:59:59Z');label('CWC1 ','America/New_York');at('2026-03-08T07:00:00Z');label('CWC1 ','America/New_York');s.ok('local daylight-saving transition uses the current system zone')
    # Allow the first alignment callback to finish, then exercise a complete
    # minute period without changing the clock configuration or sending wake.
    at('2026-03-08T07:00:59.500000Z');s.prop('digital-date-format','CWC1 %Y-%m-%d %H:%M','string');label('CWC1 ','America/New_York',False);time.sleep(1.2)
    at('2027-01-03T08:04:30Z');print('Waiting for the actual minute-precision timer',flush=True);label('CWC1 ','America/New_York',False,timeout=63);s.ok('minute precision refreshes a clock change on the actual GLib minute timer')
    s.prop('tooltip-format','TIP %Y-%m-%d %H:%M','string');button=s.button();s.input.move(button['x']+10,button['y']+10);s.text(expected('TIP ','America/New_York',False))
    old=expected('CWC1 ','America/New_York',False);sleep_signal(True);at('2027-06-01T11:12:25Z');time.sleep(.4)
    s.text(old);sleep_signal(False);label('CWC1 ','America/New_York',False);s.text(expected('TIP ','America/New_York',False));s.ok('private login1 resume refreshes the clock and active tooltip immediately')
    s.shot('clock-changes-resumed.png');print('1..'+str(s.number),flush=True)

def main():
    p=argparse.ArgumentParser(description=__doc__); p.add_argument('--prefix',type=Path,required=True); p.add_argument('--probe',type=Path,required=True); p.add_argument('--output',type=Path,required=True); p.add_argument('--fixture',type=Path,required=True); p.add_argument("--edges",action="store_true"); p.add_argument("--monitors",action="store_true"); args=p.parse_args()
    assert os.environ.get('CWC_TEST_ISOLATED')=='1', 'Run through tests/run-isolated.sh'
    args.output.mkdir(parents=True,exist_ok=True); session=Session(args)
    try: exercise_launch_date(session) if os.environ.get("CWC_PANEL_LAUNCH_DATE")=="1" else exercise_calendar_nav(session) if os.environ.get("CWC_PANEL_CALENDAR_NAV")=="1" else exercise_system_time(session) if os.environ.get("CWC_PANEL_SYSTEM_TIME")=="1" else exercise_actions(session) if os.environ.get("CWC_PANEL_ACTIONS")=="1" else exercise_geometry(session) if os.environ.get("CWC_PANEL_GEOMETRY")=="1" else exercise_clock_changes(session) if os.environ.get("CWC_PANEL_CLOCK_CHANGES")=="1" else exercise_hotplug(session) if os.environ.get("CWC_PANEL_HOTPLUG")=="1" else exercise_monitors(session) if args.monitors else exercise_edges(session) if args.edges else exercise(session)
    finally: session.cleanup()
if __name__=='__main__': main()
