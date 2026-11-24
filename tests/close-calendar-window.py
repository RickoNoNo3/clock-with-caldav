#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Close the calendar's real X11 window in an isolated test display."""
import ctypes as C
import os
import sys
import time

assert os.environ.get('CWC_TEST_ISOLATED') == '1'
pid = int(sys.argv[1])
x = C.CDLL('libX11.so.6')
x.XOpenDisplay.argtypes = [C.c_char_p]
x.XOpenDisplay.restype = C.c_void_p
display = x.XOpenDisplay(None)
assert display
x.XFlush.argtypes = [C.c_void_p]

def close(window):
    class Data(C.Union):
        _fields_ = [('bytes', C.c_char*20), ('shorts', C.c_short*10), ('longs', C.c_long*5)]
    class Event(C.Structure):
        _fields_ = [('type', C.c_int), ('serial', C.c_ulong), ('send_event', C.c_int), ('display', C.c_void_p), ('window', C.c_ulong), ('message_type', C.c_ulong), ('format', C.c_int), ('data', Data)]
    class Buffer(C.Union):
        _fields_ = [('event', Event), ('padding', C.c_long*24)]
    x.XSendEvent.argtypes = [C.c_void_p, C.c_ulong, C.c_int, C.c_long, C.POINTER(Buffer)]
    event = Buffer()
    event.event.type = 33
    event.event.send_event = 1
    event.event.display = display
    event.event.window = window
    event.event.message_type = x.XInternAtom(display, b'WM_PROTOCOLS', 0)
    event.event.format = 32
    event.event.data.longs[0] = x.XInternAtom(display, b'WM_DELETE_WINDOW', 0)
    assert x.XSendEvent(display, window, 0, 0, C.byref(event))
    x.XFlush(display)

x.XDefaultRootWindow.argtypes = [C.c_void_p]
x.XDefaultRootWindow.restype = C.c_ulong
x.XQueryTree.argtypes = [C.c_void_p, C.c_ulong, C.POINTER(C.c_ulong), C.POINTER(C.c_ulong), C.POINTER(C.POINTER(C.c_ulong)), C.POINTER(C.c_uint)]
x.XFetchName.argtypes = [C.c_void_p, C.c_ulong, C.POINTER(C.c_char_p)]
x.XGetWindowProperty.argtypes = [C.c_void_p, C.c_ulong, C.c_ulong, C.c_long, C.c_long, C.c_int, C.c_ulong, C.POINTER(C.c_ulong), C.POINTER(C.c_int), C.POINTER(C.c_ulong), C.POINTER(C.c_ulong), C.POINTER(C.POINTER(C.c_ubyte))]
x.XInternAtom.argtypes = [C.c_void_p, C.c_char_p, C.c_int]
x.XInternAtom.restype = C.c_ulong
x.XFree.argtypes = [C.c_void_p]
class XError(C.Structure):
    _fields_ = [('type', C.c_int), ('display', C.c_void_p), ('resource', C.c_ulong), ('serial', C.c_ulong), ('code', C.c_ubyte), ('request', C.c_ubyte), ('minor', C.c_ubyte)]
errors = []
handler_type = C.CFUNCTYPE(C.c_int, C.c_void_p, C.POINTER(XError))
@handler_type
def error_handler(display, event):
    if event.contents.code != 3:  # A window may disappear between the two queries.
        errors.append(event.contents.code)
    return 0
x.XSetErrorHandler.argtypes = [handler_type]
x.XSetErrorHandler(error_handler)
atom = x.XInternAtom(display, b'_NET_WM_PID', 0)

def matches(window):
    title = C.c_char_p()
    if not x.XFetchName(display, window, C.byref(title)):
        return False
    value = title.value
    x.XFree(title)
    if value != b'Clock with CalDAV':
        return False
    kind, form, count, left = C.c_ulong(), C.c_int(), C.c_ulong(), C.c_ulong()
    data = C.POINTER(C.c_ubyte)()
    status = x.XGetWindowProperty(display, window, atom, 0, 1, 0, 6, C.byref(kind), C.byref(form), C.byref(count), C.byref(left), C.byref(data))
    found = status == 0 and form.value == 32 and count.value == 1 and C.cast(data, C.POINTER(C.c_ulong))[0] == pid
    if data:
        x.XFree(data)
    return found

def find(window):
    if matches(window):
        return window
    root, parent, count = C.c_ulong(), C.c_ulong(), C.c_uint()
    children = C.POINTER(C.c_ulong)()
    if not x.XQueryTree(display, window, C.byref(root), C.byref(parent), C.byref(children), C.byref(count)):
        return None
    values = [children[i] for i in range(count.value)]
    if children:
        x.XFree(children)
    for child in values:
        found = find(child)
        if found:
            return found
    return None

root = x.XDefaultRootWindow(display)
end = time.monotonic() + 15
window = None
while time.monotonic() < end:
    window = find(root)
    if window:
        break
    time.sleep(.05)
assert window, 'Calendar window was not shown'
close(window)
end = time.monotonic() + 10
while time.monotonic() < end and find(root):
    time.sleep(.05)
assert not find(root), 'Calendar window remained open'
assert not errors, f'Unexpected X11 errors: {errors}'
os.kill(pid, 0)
print('Calendar window closed; background process remains alive', flush=True)
