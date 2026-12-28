# ProsperoTV - NV12 scaling regression tests.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check both the generated shader words and the reads at visible frame edges."""
import importlib.util
import math
from pathlib import Path
import re
import shutil
import struct
import unittest

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location('scaler', ROOT / 'tools/generate-scaling-shader.py')
GEN = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GEN)


def sample(u, v, width, height, pitch, planes):
    """Evaluate the filter instructions against the actual padded byte layout."""
    regs = {'v2': u, 'v3': v, 's60': width, 's61': height, 's62': pitch}

    def value(token):
        if token in regs:
            return regs[token]
        if token.startswith('0x'):
            return struct.unpack('<f', struct.pack('<I', int(token, 16)))[0]
        return float(token)

    for line in GEN.assembly().split('s_cbranch_scc1 point\n')[1].splitlines():
        op, operands = line.split(' ', 1)
        dst, *args = operands.split(', ')
        if op == 's_branch':
            break
        if op == 's_waitcnt':
            continue
        if op.startswith('buffer_load_'):
            address, resource, _ = args
            plane = planes[resource]
            offset = int(regs[address])
            size = 1 if op == 'buffer_load_ubyte' else 2
            # Reading padding is a failure even when the interpolation weight is zero.
            regs[dst] = int.from_bytes(bytes(plane[offset+i] for i in range(size)), 'little')
            continue
        a, *rest = map(value, args)
        if op.startswith('v_cvt_f32_ubyte'):
            index = int(op.removesuffix('_e32')[-1])
            result = (int(a) >> (8 * index)) & 255
        elif op in ('v_mov_b32_e32', 's_mov_b32'):
            result = a
        elif op == 'v_fract_f32_e32':
            result = a - math.floor(a)
        elif op == 'v_ceil_f32_e32':
            result = math.ceil(a)
        elif op == 'v_cvt_u32_f32_e32':
            result = int(a)
        elif op == 'v_cmp_neq_f32_e32':
            result = a != rest[0]
        elif op == 'v_cndmask_b32_e32':
            result = rest[0] if rest[1] else a
        elif op == 'v_lshlrev_b32_e32':
            result = int(rest[0]) << int(a)
        elif op in ('v_mul_f32_e32', 'v_mul_lo_u32'):
            result = a * rest[0]
        elif op in ('v_add_f32_e32', 'v_add_nc_u32_e32'):
            result = a + rest[0]
        elif op == 'v_sub_f32_e32':
            result = a - rest[0]
        elif op == 'v_min_f32_e32':
            result = min(a, rest[0])
        elif op == 'v_max_f32_e32':
            result = max(a, rest[0])
        elif op == 'v_fma_f32':
            result = a * rest[0] + rest[1]
        else:
            raise AssertionError(op)
        regs[dst] = result
    return tuple(round(regs[r] * 255, 4) for r in ('v4', 'v0', 'v1'))


class ScalingShaderTest(unittest.TestCase):
    def test_padded_nv12_plane_centers_and_edges(self):
        # Four visible columns in eight-byte rows. U varies horizontally and V vertically.
        planes = {'s[0:3]': {8*y+x: 40*y + 20*x for y in range(4) for x in range(4)},
                  's[8:11]': {0: 20, 1: 40, 2: 120, 3: 40, 8: 20, 9: 200, 10: 120, 11: 200}}
        for u, v, expected in [
                (0, 0, (0, 20, 40)), (1, 1, (180, 120, 200)),
                (0.5, 0.5, (90, 70, 120)), (0.375, 0.625, (100, 45, 160)),
                (0.25, 0.75, (110, 20, 200)), (1, 0, (60, 120, 40))]:
            with self.subTest(u=u, v=v):
                self.assertEqual(sample(u, v, 4, 4, 8, planes), expected)

    @unittest.skipUnless(shutil.which('llvm-mc-18') and shutil.which('llvm-objcopy-18'),
                         'LLVM 18 required to regenerate the native shader')
    def test_checked_in_filter_matches_assembly(self):
        entry, words = GEN.assemble()
        header = (ROOT / 'src/iptv_scaling_shader.h').read_text()
        values = [int(v, 16) for v in re.findall(r'0x([0-9a-f]{8})u', header)]
        self.assertEqual(values, [entry, *words])
        self.assertEqual(GEN.ENTRY + 4 + (entry & 0xffff) * 4, GEN.FILTER)
        for name in ('ENTRY', 'OFFSET', 'END'):
            value = {'ENTRY': GEN.ENTRY, 'OFFSET': GEN.FILTER, 'END': GEN.EXPORT}[name]
            self.assertIn(f'#define IPTV_SCALE_{name} {value}u', header)
