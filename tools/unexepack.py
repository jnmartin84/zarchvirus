#!/usr/bin/env python3
"""Unpack a Microsoft EXEPACK'd DOS EXE (the format VIRUSEGA.EXE uses).

usage: unexepack.py IN.EXE OUT.BIN [OUT.RELOCS]

Writes the decompressed load image (relocated to segment 0, i.e. exactly as the
image looks when loaded at segment 0 before the relocations are applied) and,
optionally, a text list of relocation sites "SEG:OFF" (paragraph-relative).
Prints the real entry point and stack.
"""
import struct, sys

def unpack(path, verbose=False):
    """Return (image bytearray, [(seg, off)] relocations, header dict)."""
    d = open(path, 'rb').read()
    (sig, cblp, cp, crlc, cparhdr, minalloc, maxalloc, ss, sp, csum, ip, cs,
     lfarlc, ovno) = struct.unpack_from('<2s13H', d, 0)
    assert sig == b'MZ'
    hdr = cparhdr * 16
    size = (cp - 1) * 512 + (cblp or 512)
    img = bytearray(d[hdr:size])
    xh = cs * 16                      # EXEPACK header at CS:0
    fields = struct.unpack_from('<8H', img, xh)
    if fields[7] == 0x4252:           # 'RB' at +0E: 16-byte header, no skip_len
        real_ip, real_cs, mem_start, xsize, real_sp, real_ss, dest_len, _ = fields
        skip_len = 1
        hlen = 16
    else:
        real_ip, real_cs, mem_start, xsize, real_sp, real_ss, dest_len, skip_len = fields
        assert struct.unpack_from('<H', img, xh + 16)[0] == 0x4252
        hlen = 18
    if verbose: print(f'real CS:IP {real_cs:04x}:{real_ip:04x}  SS:SP {real_ss:04x}:{real_sp:04x}  '
          f'dest_len {dest_len:#x} paras ({dest_len*16:#x} bytes)  exepack size {xsize:#x}')

    # Relocation table: after the stub; find it from the "Packed file is corrupt" string.
    blk = img[xh:xh + xsize]
    msg = blk.find(b'Packed file is corrupt')
    assert msg >= 0
    rel = msg + len(b'Packed file is corrupt')
    relocs = []
    for sec in range(16):
        n = struct.unpack_from('<H', blk, rel)[0]; rel += 2
        for k in range(n):
            off = struct.unpack_from('<H', blk, rel)[0]; rel += 2
            relocs.append((sec * 0x1000, off))

    # Decompress in place, backwards.
    src_end = xh - (skip_len - 1) * 16
    buf = bytearray(dest_len * 16)
    buf[:src_end] = img[:src_end]
    s = src_end - 1
    for _ in range(16):              # skip 0xFF padding
        if buf[s] != 0xFF:
            break
        s -= 1
    dst = len(buf)
    while True:
        cmd = buf[s]
        length = buf[s - 2] | (buf[s - 1] << 8)
        s -= 3
        op = cmd & 0xFE
        if op == 0xB0:
            val = buf[s]; s -= 1
            buf[dst - length:dst] = bytes([val]) * length
            dst -= length
        elif op == 0xB2:
            chunk = bytes(buf[s - length + 1:s + 1])
            buf[dst - length:dst] = chunk
            dst -= length
            s -= length
        else:
            raise ValueError(f'bad command {cmd:#x} at {s+3:#x}')
        if cmd & 1:
            break
    return buf, relocs, dict(ip=real_ip, cs=real_cs, sp=real_sp, ss=real_ss, src=s + 1, dst=dst)


if __name__ == '__main__':
    buf, relocs, h = unpack(sys.argv[1], verbose=True)
    print(f"final: src {h['src']:#x} dst {h['dst']:#x} (equal = clean in-place unpack: {h['src'] == h['dst']})")
    open(sys.argv[2], 'wb').write(buf)
    print(f'{len(relocs)} relocations; wrote {len(buf):#x} bytes')
    if len(sys.argv) > 3:
        with open(sys.argv[3], 'w') as f:
            for seg, off in relocs:
                lin = seg * 16 + off
                val = struct.unpack_from('<H', buf, lin)[0]
                f.write(f'{seg:04x}:{off:04x} {lin:05x} -> {val:04x}\n')
