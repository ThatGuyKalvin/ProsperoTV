#!/usr/bin/env python3
# ProsperoTV - Reproducible NV12 scaling shader.
# Copyright (C) 2026 ThatGuyKalvin
# SPDX-License-Identifier: GPL-3.0-or-later
"""Assemble bilinear NV12 sampling for the native playback pixel shader.

Regenerate with LLVM 18. At ENTRY the normalized coordinates are in v2/v3,
and s60..62 hold the visible width/height (floats) and byte pitch (integer).
The filter lives between the end of the original point fetch and the SDR
export. Both paths rejoin color conversion at 0x98 with Y, U, V in v4, v0, v1.
The fourth matrix constant (s55) enables filtering for a scaled video draw.
"""
import hashlib
from pathlib import Path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ENTRY = 0x1C0
FILTER = 0x240
EXPORT = 0x720
SOURCE_HASH = '2ab90cd91412acf6102b6f158ff1d430c02849454d6c86a89a7cf464e143b91c'
HEADER_HASH = '1384eb79521959aaaa2799ac1e0caba1bb3489e508a963b13d5c4fb8e9f24b52'


def plane(chroma):
    """Compute four visible addresses and load their scalar or packed samples."""
    code = [
        'v_mul_f32_e32 v5, s60, v2',
        'v_mul_f32_e32 v6, s61, v3',
        'v_mov_b32_e32 v7, s60',
        'v_mov_b32_e32 v8, s61',
    ]
    if chroma:
        for reg in (5, 6, 7, 8):
            code.append(f'v_mul_f32_e32 v{reg}, 0.5, v{reg}')
        code.extend(['v_ceil_f32_e32 v7, v7', 'v_ceil_f32_e32 v8, v8'])
    code.extend([
        'v_add_f32_e32 v7, -1.0, v7',
        'v_add_f32_e32 v8, -1.0, v8',
        'v_add_f32_e32 v5, -0.5, v5',
        'v_add_f32_e32 v6, -0.5, v6',
        'v_min_f32_e32 v5, v7, v5',
        'v_min_f32_e32 v6, v8, v6',
        'v_max_f32_e32 v5, 0, v5',
        'v_max_f32_e32 v6, 0, v6',
        'v_cvt_u32_f32_e32 v9, v5',
        'v_cvt_u32_f32_e32 v10, v6',
        'v_fract_f32_e32 v5, v5',
        'v_fract_f32_e32 v6, v6',
        # If a clamped coordinate is exactly on a texel, reuse that texel
        # for its neighbor. The load never reaches the padded row or column.
        'v_cmp_neq_f32_e32 vcc_lo, 0, v5',
        f'v_mov_b32_e32 v7, {2 if chroma else 1}',
        'v_cndmask_b32_e32 v7, 0, v7, vcc_lo',
        'v_cmp_neq_f32_e32 vcc_lo, 0, v6',
        'v_mov_b32_e32 v8, s62',
        'v_cndmask_b32_e32 v8, 0, v8, vcc_lo',
        'v_mul_lo_u32 v11, s62, v10',
    ])
    if chroma:
        code.append('v_lshlrev_b32_e32 v9, 1, v9')
    code.extend([
        'v_add_nc_u32_e32 v11, v9, v11',
        'v_add_nc_u32_e32 v9, v11, v7',
        'v_add_nc_u32_e32 v10, v11, v8',
        'v_add_nc_u32_e32 v8, v10, v7',
    ])
    load, resource = ('ushort', '8:11') if chroma else ('ubyte', '0:3')
    for dst, offset in ((7, 11), (8, 8), (9, 9), (10, 10)):
        code.append(f'buffer_load_{load} v{dst}, v{offset}, s[{resource}], 0 offen')
    code.append('s_waitcnt vmcnt(0)')
    return code


def interpolate(byte, result, scratch):
    """Interpolate TL, TR, BL and BR. Retain the packed UV for the second component."""
    a, b, c, d = (f'v{r}' for r in scratch)
    return [
        f'v_cvt_f32_ubyte{byte}_e32 {a}, v7',
        f'v_cvt_f32_ubyte{byte}_e32 {b}, v9',
        f'v_cvt_f32_ubyte{byte}_e32 {c}, v10',
        f'v_cvt_f32_ubyte{byte}_e32 {d}, v8',
        f'v_sub_f32_e32 {b}, {b}, {a}',
        f'v_sub_f32_e32 {d}, {d}, {c}',
        f'v_fma_f32 {a}, v5, {b}, {a}',
        f'v_fma_f32 {c}, v5, {d}, {c}',
        f'v_sub_f32_e32 {c}, {c}, {a}',
        f'v_fma_f32 {result}, v6, {c}, {a}',
        f'v_mul_f32_e32 {result}, 0x3b808081, {result}',
    ]


def assembly():
    return '\n'.join([
        '.text', '.org 0x98', 'convert_color:', f'.org {ENTRY}',
        's_branch filtering', 'point_tail:', f'.org {FILTER}', 'filtering:',
        's_cmp_eq_u32 s55, 0', 's_cbranch_scc1 point',
        *plane(False), *interpolate(0, 'v4', (0, 1, 4, 11)),
        *plane(True), *interpolate(0, 'v0', (0, 1, 2, 3)),
        *interpolate(1, 'v1', (1, 2, 3, 11)),
        's_mov_b32 vcc_lo, 1.0',  # The existing SDR color conversion reads 1.0 here.
        's_branch convert_color', 'point:',
        'v_mul_f32_e32 v4, s60, v2', 's_branch point_tail', '',
    ])


def assemble():
    assets = ROOT / 'assets/private'
    original = (assets / 'pixel.text.linear-buffer.bin').read_bytes()
    header = (assets / 'pixel.header.bin').read_bytes()
    assert hashlib.sha256(original).hexdigest() == SOURCE_HASH
    assert hashlib.sha256(header).hexdigest() == HEADER_HASH
    # SPI_SHADER_PGM_RSRC1_PS in the pinned header reserves at least 12 VGPRs.
    assert struct.unpack_from('<II', header, 0xb8) == (0x0a, 0x022c01c2)
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        (directory / 'filter.s').write_text(assembly())
        subprocess.run(['llvm-mc-18', '--triple=amdgcn', '--mcpu=gfx1013',
                        '--filetype=obj', 'filter.s', '-o', 'filter.o'], cwd=directory, check=True)
        subprocess.run(['llvm-objcopy-18', '-O', 'binary', '--only-section=.text',
                        'filter.o', 'filter.bin'], cwd=directory, check=True)
        patch = (directory / 'filter.bin').read_bytes()
    assert FILTER < len(patch) <= EXPORT and len(patch) % 4 == 0
    words = struct.unpack('<' + 'I' * ((len(patch) - FILTER) // 4), patch[FILTER:])
    entry, = struct.unpack_from('<I', patch, ENTRY)
    return entry, words


def main():
    entry, words = assemble()
    target = ROOT / 'src/iptv_scaling_shader.h'
    lines = [
        '/* ProsperoTV - Generated by tools/generate-scaling-shader.py.',
        ' * Copyright (C) 2026 ThatGuyKalvin',
        ' * SPDX-License-Identifier: GPL-3.0-or-later */',
        '#pragma once', '#include <stdint.h>',
        f'#define IPTV_SCALE_ENTRY {ENTRY}u',
        f'#define IPTV_SCALE_BRANCH 0x{entry:08x}u',
        f'#define IPTV_SCALE_OFFSET {FILTER}u',
        f'#define IPTV_SCALE_END {EXPORT}u',
        'static const uint32_t iptv_scaling_shader[] = {',
    ]
    for i in range(0, len(words), 6):
        lines.append('    ' + ', '.join(f'0x{x:08x}u' for x in words[i:i+6]) + ',')
    target.write_text('\n'.join(lines + ['};', '']))
    subprocess.run(['clang-format-18', '-i', str(target)], check=True)


if __name__ == '__main__':
    main()
