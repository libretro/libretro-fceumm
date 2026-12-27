#!/usr/bin/env python3
"""Test the work RAM at $5000-$5FFF of the FS005 board (mapper 176, submapper 2),
with generated NES 2.0 images (no external ROMs).

Usage: python3 tests/fk23c_wram.py /path/to/fceumm_libretro.so
The same command accepts a .dylib or .dll on its native platform.
"""

import ctypes as C
from pathlib import Path
import sys
import tempfile


class Variable(C.Structure):
    _fields_ = [('key', C.c_char_p), ('value', C.c_char_p)]


class GameInfo(C.Structure):
    _fields_ = [('path', C.c_char_p), ('data', C.c_void_p),
                ('size', C.c_size_t), ('meta', C.c_char_p)]


# $A001: bit 7 enables WRAM, bit 5 the RAM configuration, bit 6 the registers at
# $5xxx, bits 0 and 1 select the 8 KiB WRAM bank at $6000. With bit 6 clear,
# $5000-$5FFF is the second half of WRAM bank 2.
WRAM_BANK1 = 0xa1
WRAM_BANK2 = 0xa2
REGISTERS = 0xe1
# What the program reads, in order, and what it should see. An LDA absolute
# that nothing answers reads its own last byte, the high half of the address.
CHECKS = [
    ('$5000 as WRAM', 0x11),
    ('$5FFF as WRAM', 0x22),
    ('$7000 in WRAM bank 1', 0x33),
    ('$7000 in WRAM bank 2', 0x11),
    ('$7FFF in WRAM bank 2', 0x22),
    ('$5000 with the registers on', 0x50),
    ('$5FFF with the registers on', 0x5f),
    ('$5000 as WRAM again', 0x11),
    ('$5FEF after a write with the registers on', 0x44),
    ('completion marker', 0xa5),
]


def make_rom():
    prg = bytearray(128 * 1024)
    code = bytearray.fromhex('78 d8 a2 ff 9a')  # SEI; CLD; LDX #$ff; TXS
    results = 0

    def write(address, value):
        code.extend([0xa9, value, 0x8d, address & 255, address >> 8])

    def read(address):
        nonlocal results
        code.extend([0xad, address & 255, address >> 8, 0x8d, results, 0x06])
        results += 1

    write(0xa001, WRAM_BANK1)
    write(0x5000, 0x11)
    write(0x5fff, 0x22)
    write(0x5fef, 0x44)
    write(0x7000, 0x33)
    read(0x5000)
    read(0x5fff)
    read(0x7000)
    write(0xa001, WRAM_BANK2)
    read(0x7000)
    read(0x7fff)
    write(0xa001, REGISTERS)
    read(0x5000)
    read(0x5fff)
    write(0x5fef, 0x55)  # bit 4 clear: neither a register nor WRAM
    write(0xa001, WRAM_BANK1)
    read(0x5000)
    read(0x5fef)
    write(0x0600 + results, 0xa5)
    loop = 0xe000 + len(code)
    code.extend([0x4c, loop & 255, loop >> 8])
    prg[-8192:-8192 + len(code)] = code
    prg[-6:] = bytes.fromhex('00 e0 00 e0 00 e0')
    # 128 KiB PRG ROM, 8 KiB CHR ROM, 32 KiB work RAM, mapper 176.2
    header = bytes([0x4e, 0x45, 0x53, 0x1a, 8, 1, (176 & 15) << 4,
                    (176 & 0xf0) | 8, 2 << 4, 0, 9, 0, 0, 0, 0, 0])
    return header + bytes(prg) + bytes(8192)


def run(core_path):
    lib = C.CDLL(str(Path(core_path).resolve()))
    variables = {b'fceumm_ramstate': b'fill $00'}
    failures = []
    with tempfile.TemporaryDirectory(prefix='fk23c-wram-') as directory:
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
            return command in (10, 11, 18, 32, 35, 36, 37, 44)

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
        lib.retro_init()
        try:
            rom = make_rom()
            path = Path(directory) / 'test.nes'
            path.write_bytes(rom)
            buf = C.create_string_buffer(rom, len(rom))
            info = GameInfo(str(path).encode(), C.cast(buf, C.c_void_p), len(rom), None)
            if not lib.retro_load_game(C.byref(info)):
                raise SystemExit('load failed')
            try:
                for phase in ('power', 'reset'):
                    if phase == 'reset':
                        C.memset(lib.retro_get_memory_data(2) + 0x600, 0, len(CHECKS))
                        lib.retro_reset()
                    for _ in range(10):
                        lib.retro_run()
                    ram = lib.retro_get_memory_data(2)  # RETRO_MEMORY_SYSTEM_RAM
                    actual = C.string_at(ram + 0x600, len(CHECKS))
                    for (label, expected), value in zip(CHECKS, actual):
                        if value != expected:
                            failures.append(f'{phase}: {label}: ${value:02x}, '
                                            f'expected ${expected:02x}')
            finally:
                lib.retro_unload_game()
        finally:
            lib.retro_deinit()
    if failures:
        raise SystemExit('\n'.join(failures))
    print('All FS005 work RAM checks passed.')


if __name__ == '__main__':
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    run(sys.argv[1])
