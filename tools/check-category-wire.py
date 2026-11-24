#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the installed libical's CATEGORIES text round trips."""
import ctypes as C
import ctypes.util
import json

def main():
    name = ctypes.util.find_library('ical')
    if not name:
        raise SystemExit('libical is required')
    lib = C.CDLL(name)
    signatures = {
        'icalcomponent_new_from_string': ([C.c_char_p], C.c_void_p),
        'icalcomponent_as_ical_string': ([C.c_void_p], C.c_char_p),
        'icalcomponent_get_first_property': ([C.c_void_p, C.c_int], C.c_void_p),
        'icalcomponent_get_next_property': ([C.c_void_p, C.c_int], C.c_void_p),
        'icalproperty_get_categories': ([C.c_void_p], C.c_char_p),
        'icalproperty_string_to_kind': ([C.c_char_p], C.c_int),
        'icalcomponent_free': ([C.c_void_p], None),
    }
    for symbol, (arguments, result) in signatures.items():
        function = getattr(lib, symbol); function.argtypes = arguments; function.restype = result
    kind = lib.icalproperty_string_to_kind(b'CATEGORIES')
    def categories(component):
        result = []; prop = lib.icalcomponent_get_first_property(component, kind)
        while prop:
            result.append(lib.icalproperty_get_categories(prop).decode('utf-8'))
            prop = lib.icalcomponent_get_next_property(component, kind)
        return result
    failures = 0
    for case, value in [('ordinary', 'first,second'), ('newline', r'line\nbreak'), ('literal-comma', r'literal\,comma')]:
        text = 'BEGIN:VEVENT\r\nUID:category-wire\r\nCATEGORIES:'+value+'\r\nEND:VEVENT\r\n'
        original = lib.icalcomponent_new_from_string(text.encode('utf-8')); assert original
        wire = lib.icalcomponent_as_ical_string(original); assert wire
        restored = lib.icalcomponent_new_from_string(wire); assert restored
        before, after = categories(original), categories(restored)
        ok = before == after; failures += not ok
        print(json.dumps(dict(case=case, library=name, before=before, after=after, passed=ok),ensure_ascii=False))
        lib.icalcomponent_free(restored); lib.icalcomponent_free(original)
    return int(failures != 0)

if __name__ == '__main__':
    raise SystemExit(main())
