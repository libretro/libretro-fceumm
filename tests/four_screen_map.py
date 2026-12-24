#!/usr/bin/env python3
"""Test that the memory map holds all four name tables of a four-screen cartridge,
with generated NES images (no external ROMs).

Usage: python3 tests/four_screen_map.py /path/to/fceumm_libretro.so
The same command accepts a .dylib or .dll on its native platform.
"""

import ctypes as C
from pathlib import Path
import struct
import sys
import tempfile

SET_MEMORY_MAPS = 36 | 0x10000
PPU_BIT = 1 << 31
MARKERS = (0x11, 0x22, 0x33, 0x44)  # written to name tables 0 to 3


class Variable(C.Structure):
    _fields_ = [('key', C.c_char_p), ('value', C.c_char_p)]


class GameInfo(C.Structure):
    _fields_ = [('path', C.c_char_p), ('data', C.c_void_p),
                ('size', C.c_size_t), ('meta', C.c_char_p)]


class MemoryDescriptor(C.Structure):
    _fields_ = [('flags', C.c_uint64), ('ptr', C.c_void_p), ('offset', C.c_size_t),
                ('start', C.c_size_t), ('select', C.c_size_t), ('disconnect', C.c_size_t),
                ('len', C.c_size_t), ('addrspace', C.c_char_p)]


class MemoryMap(C.Structure):
    _fields_ = [('descriptors', C.POINTER(MemoryDescriptor)),
                ('num_descriptors', C.c_uint)]


def make_prg():
    prg = bytearray(32768)
    code = bytearray.fromhex('78 d8 a2 ff 9a')  # SEI; CLD; LDX #$ff; TXS

    def write(address, value):
        code.extend([0xa9, value, 0x8d, address & 255, address >> 8])

    write(0x2000, 0)
    write(0x2001, 0)
    # Wait for two vblanks before writing PPU registers.
    code.extend(bytes.fromhex('2c 02 20 2c 02 20 10 fb 2c 02 20 10 fb'))
    for table, marker in enumerate(MARKERS):
        address = 0x2000 + 0x400 * table
        code.extend(bytes.fromhex('2c 02 20'))  # reset address latch
        write(0x2006, address >> 8)
        write(0x2006, address & 255)
        for _ in range(4):
            write(0x2007, marker)
    write(0x0600, 0xa5)  # completion marker
    loop = 0x8000 + len(code)
    code.extend([0x4c, loop & 255, loop >> 8])
    prg[:len(code)] = code
    prg[-6:] = bytes.fromhex('00 80 00 80 00 80')
    return bytes(prg)


def make_ines(mapper, flags, chr_banks=1):
    header = bytearray(b'NES\x1a' + bytes(12))
    header[4:8] = bytes([2, chr_banks, (mapper & 15) << 4 | flags, mapper & 0xf0])
    return bytes(header) + make_prg() + bytes(8192 * chr_banks)


def make_unif(mirroring):
    def chunk(name, data):
        return name + struct.pack('<I', len(data)) + data

    return (b'UNIF' + struct.pack('<I', 7) + bytes(24) + chunk(b'MAPR', b'NES-NROM-256\0')
            + chunk(b'MIRR', bytes([mirroring])) + chunk(b'PRG0', make_prg())
            + chunk(b'CHR0', bytes(8192)))


# Label, image, and whether it is four-screen; None: the core must refuse it.
# Each runs in the same process, so what one load leaves behind shows in the next.
CASES = (
    ('four-screen', make_ines(0, 0x08), True),
    ('vertical mirroring', make_ines(0, 0x01), False),
    ('four-screen again', make_ines(0, 0x08), True),
    ('unsupported four-screen board', make_ines(102, 0x08), None),
    ('vertical mirroring after a refused image', make_ines(0, 0x01), False),
    ('four-screen in CHR RAM', make_ines(30, 0x09, 0), True),
    ('one-screen with the four-screen bit', make_ines(30, 0x08, 0), False),
    ('UNIF four-screen', make_unif(4), True),
    ('UNIF vertical mirroring', make_unif(1), False),
)


def run(core_path):
    lib = C.CDLL(str(Path(core_path).resolve()))
    variables = {b'fceumm_ramstate': b'fill $00'}
    maps = []
    failures = []
    with tempfile.TemporaryDirectory(prefix='four-screen-map-') as directory:
        encoded_directory = directory.encode()

        @C.CFUNCTYPE(C.c_bool, C.c_uint, C.c_void_p)
        def environment(command, data):
            if command in (9, 30, 31):  # system, assets, save directories
                C.cast(data, C.POINTER(C.c_char_p))[0] = encoded_directory
                return True
            if command == 3:  # GET_CAN_DUPE
                C.cast(data, C.POINTER(C.c_bool))[0] = True
                return True
            if command == 15:  # GET_VARIABLE
                var = C.cast(data, C.POINTER(Variable)).contents
                var.value = variables.get(var.key)
                return var.value is not None
            if command == 16:  # SET_VARIABLES (legacy options)
                entries = C.cast(data, C.POINTER(Variable))
                i = 0
                while entries[i].key:
                    default = entries[i].value.split(b'; ', 1)[-1].split(b'|')[0]
                    variables.setdefault(entries[i].key, default)
                    i += 1
                return True
            if command == 17:  # GET_VARIABLE_UPDATE
                C.cast(data, C.POINTER(C.c_bool))[0] = False
                return True
            if command == 52:  # GET_CORE_OPTIONS_VERSION
                C.cast(data, C.POINTER(C.c_uint))[0] = 0
                return True
            if command == SET_MEMORY_MAPS:
                # The map is only lent for the call: copy it now.
                mmap = C.cast(data, C.POINTER(MemoryMap)).contents
                maps.append([(d.ptr, d.offset, d.start, d.len)
                             for d in mmap.descriptors[:mmap.num_descriptors]])
                return True
            return command in (10, 11, 18, 32, 35, 37, 44)

        callbacks = {
            'environment': environment,
            'video_refresh': C.CFUNCTYPE(None, C.c_void_p, C.c_uint, C.c_uint,
                                        C.c_size_t)(lambda *_: None),
            'audio_sample': C.CFUNCTYPE(None, C.c_int16, C.c_int16)(lambda *_: None),
            'audio_sample_batch': C.CFUNCTYPE(C.c_size_t, C.c_void_p,
                                            C.c_size_t)(lambda _, count: count),
            'input_poll': C.CFUNCTYPE(None)(lambda: None),
            'input_state': C.CFUNCTYPE(C.c_int16, C.c_uint, C.c_uint, C.c_uint,
                                      C.c_uint)(lambda *_: 0),
        }
        for name, callback in callbacks.items():
            setter = getattr(lib, 'retro_set_' + name)
            setter.argtypes = [type(callback)]
            setter(callback)
        lib.retro_load_game.argtypes = [C.POINTER(GameInfo)]
        lib.retro_load_game.restype = C.c_bool
        lib.retro_get_memory_data.argtypes = [C.c_uint]
        lib.retro_get_memory_data.restype = C.c_void_p

        def read(descriptors, address, length):
            # Reads across adjacent descriptors, as a frontend does.
            out = b''
            while len(out) < length:
                at = address + len(out)
                for ptr, offset, start, size in descriptors:
                    if ptr and start <= at < start + size:
                        n = min(length - len(out), start + size - at)
                        out += C.string_at(ptr + offset + at - start, n)
                        break
                else:
                    return None
            return out

        lib.retro_init()
        try:
            for label, rom, four_screen in CASES:
                (Path(directory) / 'test.nes').write_bytes(rom)
                buf = C.create_string_buffer(rom)
                info = GameInfo(str(Path(directory) / 'test.nes').encode(),
                                C.cast(buf, C.c_void_p), len(rom), None)
                maps.clear()
                if not lib.retro_load_game(C.byref(info)):
                    if four_screen is not None:
                        failures.append(label + ': load failed')
                    continue
                if four_screen is None:
                    failures.append(label + ': loaded')
                    lib.retro_unload_game()
                    continue
                try:
                    for _ in range(10):
                        lib.retro_run()
                    ram = lib.retro_get_memory_data(2)  # RETRO_MEMORY_SYSTEM_RAM
                    if C.string_at(ram + 0x600, 1) != b'\xa5':
                        failures.append(label + ': the program did not finish')
                        continue
                    descriptors = maps[-1]
                    tables = read(descriptors, PPU_BIT | 0x2000, 0x1000)
                    if four_screen:
                        if tables is None:
                            failures.append(label + ': name tables 0-3 not mapped')
                            continue
                        for table, marker in enumerate(MARKERS):
                            actual = tables[0x400 * table:0x400 * table + 4]
                            if actual != bytes([marker]) * 4:
                                failures.append(f'{label}: name table {table} reads {actual.hex()}')
                    else:
                        if tables is not None or read(descriptors, PPU_BIT | 0x2800, 1) is not None:
                            failures.append(label + ': maps name tables 2-3')
                        if read(descriptors, PPU_BIT | 0x2000, 0x800) is None:
                            failures.append(label + ': name tables 0-1 not mapped')
                    print(label + ': checked the memory map')
                finally:
                    lib.retro_unload_game()
        finally:
            lib.retro_deinit()
    if failures:
        raise SystemExit('\n'.join(failures))
    print('All four-screen memory map checks passed.')


if __name__ == '__main__':
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    run(sys.argv[1])
