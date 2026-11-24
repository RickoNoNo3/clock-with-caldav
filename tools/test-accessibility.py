#!/usr/bin/python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the built Clock through native keys and a private AT-SPI bus."""
import argparse
import ctypes as C
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import time


def fixture(args):
    import gi
    for name, version in [('Gtk', '3.0'), ('Gdk', '3.0')]:
        gi.require_version(name, version)
    from gi.repository import Gtk, Gdk, GObject, GLib
    Gtk.init(None)
    lib = C.CDLL(str(args.build / 'libclock-with-caldav.so'))
    xfconf = C.CDLL('libxfconf-0.so.3')
    xfconf.xfconf_init.argtypes = [C.c_void_p]
    xfconf.xfconf_init.restype = C.c_int
    assert xfconf.xfconf_init(None)
    pointer = C.pythonapi.PyCapsule_GetPointer
    pointer.argtypes = [C.py_object, C.c_char_p]
    pointer.restype = C.c_void_p
    lib.xfce_panel_module_init.argtypes = [C.c_void_p, C.POINTER(C.c_int)]
    lib.xfce_panel_module_init.restype = C.c_size_t
    objects = C.CDLL('libgobject-2.0.so.0')
    objects.g_type_name.argtypes = [C.c_size_t]
    objects.g_type_name.restype = C.c_char_p

    class Module(GObject.TypeModule):
        def do_load(self):
            resident = C.c_int()
            self.registered = lib.xfce_panel_module_init(pointer(self.__gpointer__, None), C.byref(resident))
            assert resident.value
            return True

        def do_unload(self):
            pass

    module = Module()
    assert module.use()
    name = objects.g_type_name(module.registered).decode()
    plugin = GObject.new(GObject.type_from_name(name), **{
        'name': 'clock-with-caldav', 'unique-id': 71, 'display-name': 'Clock with CalDAV'})
    if os.environ.get('CWC_TEST_LOCALEDIR'):
        libc = C.CDLL(None)
        libc.bindtextdomain.argtypes = [C.c_char_p, C.c_char_p]
        libc.bindtextdomain(b'clock-with-caldav', os.environ['CWC_TEST_LOCALEDIR'].encode())
    window = Gtk.Window(title='CWC accessibility fixture')
    window.add(plugin)
    window.set_default_size(600, 60)
    window.show_all()
    button = plugin.get_child()
    button.grab_focus()
    window.get_window().focus(0)

    def walk(widget):
        yield widget
        if isinstance(widget, Gtk.Container):
            for child in widget.get_children():
                yield from walk(child)

    def popup():
        return next((w for w in Gtk.Window.list_toplevels() if w.get_child() is not None
                     and w.get_child().__gtype__.name == 'CwcAgenda'), None)

    def node(name):
        return next(w for w in walk(popup()) if w.get_name() == name)

    def status():
        p = popup()
        result = {'open': bool(p and p.get_visible()), 'active': button.get_active(),
                  'clock_description': button.get_accessible().get_description()}
        if p and p.get_visible():
            y, m, d = node('agenda-calendar').get_date()
            focus = p.get_focus()
            footer = node('agenda-open-calendar')
            screen = p.get_screen()
            result.update(date=[y, m + 1, d], focus=focus.get_name() if focus else None,
                          focus_description=focus.get_accessible().get_description() if focus else None,
                          screen_size=[screen.get_width(), screen.get_height()],
                          calendar_name=node('agenda-calendar').get_accessible().get_name(),
                          calendar_description=node('agenda-calendar').get_accessible().get_description(),
                          size=list(p.get_size()), position=list(p.get_position()), footer_y=footer.translate_coordinates(p, 0, 0)[1],
                          footer_height=footer.get_allocated_height())
        return result

    def write_response(request, data):
        path = args.output / ('response-' + str(request['id']) + '.json')
        temporary = path.with_suffix('.tmp')
        temporary.write_text(json.dumps(data))
        temporary.replace(path)

    def receive():
        command_file = args.output / 'command.json'
        if not command_file.exists():
            return True
        request = json.loads(command_file.read_text())
        command_file.unlink()
        try:
            op = request['op']
            if op == 'focus-clock':
                window.get_window().focus(0)
                button.grab_focus()
            elif op == 'action':
                assert button.get_accessible().do_action(0)
            elif op == 'date':
                cal = node('agenda-calendar')
                y, m, d = request['value']
                lib.cwc_agenda_select_date.argtypes = [C.c_void_p, C.c_uint, C.c_uint, C.c_uint]
                lib.cwc_agenda_select_date(pointer(popup().get_child().__gpointer__, None), y, m - 1, d)
                cal.grab_focus()
            elif op == 'focus-event':
                row = next(w for w in walk(popup()) if isinstance(w, Gtk.Button)
                           and 'Panel integration fixture' in (w.get_label() or ''))
                row.grab_focus()
            elif op == 'rerender':
                cal = node('agenda-calendar')
                cal.select_day(cal.get_date()[2])
            elif op == 'capture':
                p = popup()
                width, height = p.get_size()
                # Render into a dedicated surface, as in tests/screenshot.h.
                cairo = C.CDLL('libcairo.so.2')
                cairo.cairo_image_surface_create.argtypes = [C.c_int, C.c_int, C.c_int]
                cairo.cairo_image_surface_create.restype = C.c_void_p
                cairo.cairo_create.argtypes = [C.c_void_p]
                cairo.cairo_create.restype = C.c_void_p
                cairo.cairo_destroy.argtypes = [C.c_void_p]
                cairo.cairo_surface_destroy.argtypes = [C.c_void_p]
                cairo.cairo_surface_write_to_png.argtypes = [C.c_void_p, C.c_char_p]
                gtk = C.CDLL('libgtk-3.so.0')
                gtk.gtk_widget_draw.argtypes = [C.c_void_p, C.c_void_p]
                surface = cairo.cairo_image_surface_create(0, width, height)
                context = cairo.cairo_create(surface)
                try:
                    gtk.gtk_widget_draw(pointer(p.__gpointer__, None), context)
                    assert cairo.cairo_surface_write_to_png(surface, str(args.output / 'popup.png').encode()) == 0
                finally:
                    cairo.cairo_destroy(context)
                    cairo.cairo_surface_destroy(surface)
            elif op == 'font':
                Gtk.Settings.get_default().set_property('gtk-font-name', 'Sans ' + str(request['value']))
            elif op == 'rtl':
                Gtk.Widget.set_default_direction(Gtk.TextDirection.RTL if request['value'] else Gtk.TextDirection.LTR)
            elif op == 'hide':
                popup().hide()
            elif op == 'quit':
                Gtk.main_quit()
            elif op != 'status':
                raise ValueError(op)
            def respond():
                write_response(request, status())
                return False
            GLib.timeout_add(350, respond)
        except Exception as error:
            write_response(request, {'error': repr(error)})
        return True

    GLib.timeout_add(25, receive)
    GLib.timeout_add_seconds(100, lambda: os._exit(2))
    Gtk.main()


def controller(args):
    import gi
    gi.require_version('Atspi', '2.0')
    from gi.repository import Atspi, GLib
    assert os.environ.get('CWC_TEST_ISOLATED') == '1'
    subprocess.run(['gdbus', 'call', '--session', '--dest', 'org.a11y.Bus', '--object-path',
                    '/org/a11y/bus', '--method', 'org.freedesktop.DBus.Properties.Set',
                    'org.a11y.Status', 'IsEnabled', '<true>'], check=True)
    root = Path(__file__).resolve().parents[1]
    spec = importlib.util.spec_from_file_location('panel_input', root / 'tests/test-panel.py')
    input_module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(input_module)
    keys = input_module.Input()
    checks = []
    number = 0
    for stale in [args.output / 'command.json', *args.output.glob('response-*.json')]:
        stale.unlink(missing_ok=True)
    subprocess.run([str(args.build / 'panel-fixture')], check=True, timeout=90)
    log = (args.output / 'fixture.txt').open('w')
    process = subprocess.Popen(['/usr/bin/python3', __file__, '--fixture', '--build', str(args.build),
                                '--output', str(args.output)], stdout=log, stderr=subprocess.STDOUT)

    def command(op='status', **kwargs):
        nonlocal number
        number += 1
        path = args.output / 'command.json'
        temporary = path.with_suffix('.tmp')
        temporary.write_text(json.dumps(dict(id=number, op=op, **kwargs)))
        temporary.replace(path)
        response = args.output / ('response-' + str(number) + '.json')
        deadline = time.monotonic() + 12
        while not response.exists():
            assert process.poll() is None, 'Clock fixture exited: ' + (args.output / 'fixture.txt').read_text()[-2000:]
            assert time.monotonic() < deadline, 'Fixture response timeout'
            time.sleep(.025)
        result = json.loads(response.read_text())
        assert 'error' not in result, result
        return result

    def ok(text):
        checks.append(text)
        print('ok', len(checks), text, flush=True)
        (args.output / 'checks.json').write_text(json.dumps(checks, ensure_ascii=False, indent=2) + '\n')

    def descendants(node, depth=0):
        if depth > 12:
            return
        yield node
        for i in range(node.get_child_count()):
            yield from descendants(node.get_child_at_index(i), depth + 1)

    try:
        initial = command('focus-clock')
        assert initial['clock_description'], initial
        keys.key(0xff0d)
        assert command()['open'], 'Return must open the Clock popup'
        keys.escape()
        assert not command()['open']
        command('focus-clock')
        keys.key(0x20)
        assert command()['open'], 'Space must open the Clock popup'
        ok('Space opens the actual Clock popup')
        command('date', value=[2028, 2, 28])
        for key, expected in [(0xff53, [2028, 2, 29]), (0xff53, [2028, 3, 1]),
                              (0xff52, [2028, 2, 23]), (0xff56, [2028, 3, 23]),
                              (0xff50, [2028, 3, 1]), (0xff57, [2028, 3, 31])]:
            keys.key(key)
            state = command()
            assert state['date'] == expected, state
        ok('Native arrows, Page Down, Home and End preserve civil dates across leap day')
        keys.key(0xff55)
        assert command()['date'] == [2028, 2, 29]
        ok('Page Up clamps month-end to the leap-day date')
        control = keys.x.XKeysymToKeycode(keys.display, 0xffe3)
        keys.t.XTestFakeKeyEvent(keys.display, control, 1, 0)
        keys.x.XFlush(keys.display)
        keys.key(0xff56)
        keys.t.XTestFakeKeyEvent(keys.display, control, 0, 0)
        keys.x.XFlush(keys.display)
        assert command()['date'] == [2029, 2, 28]
        ok('Control-Page Down clamps a leap-day selection in the following year')
        command('rtl', value=True)
        command('date', value=[2028, 3, 10])
        keys.key(0xff53)
        assert command()['date'] == [2028, 3, 9]
        command('rtl', value=False)
        ok('RTL reverses horizontal date navigation')
        import datetime
        today = datetime.datetime.now(datetime.timezone.utc).date()
        command('date', value=[today.year, today.month, today.day])
        Atspi.init()
        deadline = time.monotonic() + 12
        observed = []
        while time.monotonic() < deadline:
            observed = [(n.get_role_name(), n.get_name(), n.get_description())
                        for n in descendants(Atspi.get_desktop(0))]
            if any('Panel integration fixture' in (description or '') for role, name, description in observed):
                break
            while GLib.MainContext.default().iteration(False):
                pass
            time.sleep(.1)
        assert any(role == 'calendar' and name and description for role, name, description in observed), observed
        assert any('Panel integration fixture' in (description or '') for role, name, description in observed), observed
        assert any(role == 'toggle button' and str(today.year) in (description or '')
                   for role, name, description in observed), observed
        (args.output / 'atspi.json').write_text(json.dumps(observed, ensure_ascii=False, indent=2))
        ok('External AT-SPI reads date, event count, navigation help and full event details')
        command('focus-event')
        before = command()['focus_description']
        after = command('rerender')
        assert before and after['focus_description'] == before, after
        ok('Agenda refresh preserves the focused event and its accessible description')
        names = set()
        for _ in range(15):
            keys.key(0xff09)
            names.add(command()['focus'])
        assert {'agenda-today', 'agenda-new-event', 'agenda-open-calendar'} <= names, names
        ok('Tab reaches Today, New event and the persistent main-calendar button')
        for size in [18, 28, 32, 10]:
            state = command('font', value=size)
            assert state['position'][0] >= 0 and state['position'][1] >= 0, state
            assert all(state['position'][i] + state['size'][i] <= state['screen_size'][i] for i in (0, 1)), state
            assert state['size'][0] <= state['screen_size'][0], state
            assert state['size'][1] <= state['screen_size'][1], state
            assert state['footer_height'] >= 42, state
            assert state['footer_y'] + state['footer_height'] <= state['size'][1], state
            if size == 32:
                command('capture')
        ok('18/28/32-point fonts keep the main-calendar button inside the popup')
        keys.escape()
        state = command()
        assert not state['open'] and not state['active'], state
        command('focus-clock')
        command('action')
        assert command()['open']
        command('hide')
        state = command()
        assert not state['open'] and not state['active'], state
        ok('Escape and ATK activation release and reset popup state')
    finally:
        process.terminate()
        process.wait(timeout=5)
        log.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--fixture', action='store_true')
    args = parser.parse_args()
    args.build = args.build.resolve()
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    (fixture if args.fixture else controller)(args)


if __name__ == '__main__':
    main()
