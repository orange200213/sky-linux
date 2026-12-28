#!/usr/bin/env python3
"""
Pack consecutive (single visible frame + immediate 1-byte show_existing_frame)
records in a VP9 Profile 0 IVF into valid VP9 Annex-B 2-visible-subframe
superframes.

Purpose:
  Standard WebM/IVF encoders (including libvpx-vp9 with -auto-alt-ref 6) place
  at most one visible frame per superframe (0..7 hidden alt-ref subframes + 1
  visible subframe). This tool deterministically creates a valid Annex-B VP9
  IVF whose superframes carry TWO visible subframes (1 shown + 1 SEF) so
  userspace/kernel/firmware multi-FBD (1 ETB -> 2 visible FBDs) and
  superframe-embedded SEF handling can be exercised directly against the exact
  same NV12 software reference.

Usage:
  python3 tools/m14-vp9-pack-superframe.py <in_sef.ivf> <out_multi_shown.ivf>
"""
import struct
import sys


def is_superframe(buf: bytes) -> bool:
    sz = len(buf)
    if sz < 4:
        return False
    m = buf[-1]
    if (m & 0xE0) != 0xC0:
        return False
    bps = ((m >> 3) & 3) + 1
    nf = (m & 7) + 1
    idx_sz = 2 + nf * bps
    if idx_sz > sz or buf[sz - idx_sz] != m:
        return False
    p = sz - idx_sz + 1
    sizes = []
    for _ in range(nf):
        fsz = int.from_bytes(buf[p : p + bps], "little")
        if fsz == 0:
            return False
        sizes.append(fsz)
        p += bps
    if sum(sizes) != sz - idx_sz:
        return False
    off = 0
    for fsz in sizes:
        if (buf[off] >> 6) != 2:
            return False
        off += fsz
    return True


def classify_single(buf: bytes):
    """Return (is_valid, is_sef, is_shown) for a non-superframe VP9 record."""
    if not buf or (buf[0] >> 6) != 2:
        return (False, False, False)
    b0 = buf[0]
    prof = ((b0 >> 5) & 1) | (((b0 >> 4) & 1) << 1)
    shift = 1 if prof == 3 else 0
    sef = bool((b0 >> (3 - shift)) & 1)
    if sef:
        return (True, True, True)
    show = bool((b0 >> (1 - shift)) & 1)
    return (True, False, show)


def pack_superframe(subframes: list[bytes]) -> bytes:
    assert 1 <= len(subframes) <= 8
    max_sz = max(len(s) for s in subframes)
    if max_sz <= 0xFF:
        bps = 1
    elif max_sz <= 0xFFFF:
        bps = 2
    elif max_sz <= 0xFFFFFF:
        bps = 3
    else:
        bps = 4
    marker = 0xC0 | ((bps - 1) << 3) | (len(subframes) - 1)
    out = bytearray()
    for s in subframes:
        out.extend(s)
    out.append(marker)
    for s in subframes:
        out.extend(len(s).to_bytes(bps, "little"))
    out.append(marker)
    return bytes(out)


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write(f"Usage: {sys.argv[0]} <in_sef.ivf> <out_multi_shown.ivf>\n")
        return 2

    in_path, out_path = sys.argv[1], sys.argv[2]
    with open(in_path, "rb") as f:
        data = f.read()

    if len(data) < 32 or data[:4] != b"DKIF" or data[8:12] != b"VP90":
        sys.stderr.write("ERROR: input is not a valid VP90 IVF file\n")
        return 1

    hdr_sz = struct.unpack_from("<H", data, 6)[0]
    hdr = bytearray(data[:hdr_sz])
    recs = []
    off = hdr_sz
    while off < len(data):
        if off + 12 > len(data):
            sys.stderr.write("ERROR: truncated IVF frame header\n")
            return 1
        sz, pts = struct.unpack_from("<IQ", data, off)
        off += 12
        if off + sz > len(data):
            sys.stderr.write("ERROR: truncated IVF frame payload\n")
            return 1
        recs.append((pts, data[off : off + sz]))
        off += sz

    out_recs = []
    packed_pairs = 0
    i = 0
    while i < len(recs):
        pts_a, buf_a = recs[i]
        if i + 1 < len(recs) and not is_superframe(buf_a):
            pts_b, buf_b = recs[i + 1]
            if not is_superframe(buf_b):
                ok_a, _, shown_a = classify_single(buf_a)
                ok_b, sef_b, _ = classify_single(buf_b)
                if ok_a and shown_a and ok_b and sef_b:
                    out_recs.append((pts_a, pack_superframe([buf_a, buf_b])))
                    packed_pairs += 1
                    i += 2
                    continue
        out_recs.append((pts_a, buf_a))
        i += 1

    if packed_pairs == 0:
        sys.stderr.write(
            "ERROR: no packable (visible frame + immediate SEF frame) pairs found; "
            "ensure input was encoded with 2-pass libvpx-vp9 -auto-alt-ref 6\n"
        )
        return 1

    struct.pack_into("<I", hdr, 24, len(out_recs))
    with open(out_path, "wb") as f:
        f.write(hdr)
        for pts, payload in out_recs:
            f.write(struct.pack("<IQ", len(payload), pts))
            f.write(payload)

    print(
        f"OK in_records={len(recs)} out_records={len(out_recs)} "
        f"packed_2shown_sf={packed_pairs} out={out_path}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
