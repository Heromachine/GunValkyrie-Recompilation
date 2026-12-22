"""Shared XBE section helpers for the GV discovery scanners."""
import struct

CODE_NAMES = ('.text', 'D3DX', 'DSOUND', 'MMATRIX', 'D3D', 'XGRPH', 'XPP')


def load_sections(xbe_path):
    d = open(xbe_path, 'rb').read()
    base = struct.unpack_from('<I', d, 0x104)[0]
    count = struct.unpack_from('<I', d, 0x11c)[0]
    head = struct.unpack_from('<I', d, 0x120)[0] - base
    secs = []
    for i in range(count):
        flags, va, vsize, raw, rsize = struct.unpack_from('<IIIII', d, head + i * 56)
        name_va = struct.unpack_from('<I', d, head + i * 56 + 20)[0] - base
        name = d[name_va:name_va + 16].split(b'\0')[0].decode()
        secs.append(dict(name=name, va=va, vsize=vsize, raw=raw, rsize=rsize))
    return d, secs


def code_sections(secs):
    return [s for s in secs if s['name'] in CODE_NAMES]


def va_to_raw(secs, va):
    for s in secs:
        if s['va'] <= va < s['va'] + min(s['vsize'], s['rsize']):
            return s['raw'] + va - s['va']
    return None
