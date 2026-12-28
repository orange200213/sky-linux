#!/usr/bin/env python3
"""Offline frame-by-frame NV12 comparison tool for M14 Venus V4L2 diagnostics.

Classifies every output frame against a compact NV12 software reference to
identify blank (all-zero / constant-fill) frames, stale/duplicate frames,
index shifts, interior dropped frames, unknown pixel mismatches, and early
tail truncation.
"""

import argparse
import hashlib
import pathlib
import sys


def parse_framehash(path: pathlib.Path) -> list[dict]:
    entries = []
    for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = [p.strip() for p in line.split(",")]
        if len(parts) >= 6:
            entries.append(
                {
                    "stream": parts[0],
                    "dts": parts[1],
                    "pts": parts[2],
                    "duration": parts[3],
                    "size": parts[4],
                    "hash": parts[5],
                }
            )
    return entries


def read_frames(path: pathlib.Path, frame_bytes: int) -> tuple[list[bytes], int]:
    data = path.read_bytes()
    n = len(data) // frame_bytes
    rem = len(data) % frame_bytes
    frames = [data[i * frame_bytes : (i + 1) * frame_bytes] for i in range(n)]
    return frames, rem


def first_diff(a: bytes, b: bytes) -> int:
    limit = min(len(a), len(b))
    for i in range(limit):
        if a[i] != b[i]:
            return i
    return limit if len(a) != len(b) else -1


def is_blank_zero(buf: bytes) -> bool:
    return not any(buf)


def is_const_nv12(buf: bytes, y_bytes: int) -> tuple[bool, int, int]:
    y0 = buf[0]
    uv0 = buf[y_bytes]
    if buf[:y_bytes] == bytes([y0]) * y_bytes and buf[y_bytes:] == bytes([uv0]) * (len(buf) - y_bytes):
        return True, y0, uv0
    return False, y0, uv0


def main() -> int:
    ap = argparse.ArgumentParser(description="Offline NV12 frame-by-frame analyzer")
    ap.add_argument("--ref", required=True, type=pathlib.Path, help="Reference compact NV12 file")
    ap.add_argument("--got", required=True, type=pathlib.Path, help="Actual output compact NV12 file")
    ap.add_argument("--width", required=True, type=int, help="Visible width (even)")
    ap.add_argument("--height", required=True, type=int, help="Visible height (even)")
    ap.add_argument(
        "--framehash",
        type=pathlib.Path,
        default=None,
        help="Optional FFmpeg -f framehash file for got stream (adds PTS/DTS per frame)",
    )
    ap.add_argument(
        "--max-detail",
        type=int,
        default=80,
        help="Maximum anomaly rows to print (default: 80)",
    )
    args = ap.parse_args()

    if args.width <= 0 or args.height <= 0 or (args.width % 2) or (args.height % 2):
        print(f"ERROR invalid dimensions {args.width}x{args.height}", file=sys.stderr)
        return 2

    y_bytes = args.width * args.height
    frame_bytes = y_bytes * 3 // 2

    ref_frames, ref_rem = read_frames(args.ref, frame_bytes)
    if not ref_frames:
        print("ERROR reference contains no complete frames", file=sys.stderr)
        return 2
    got_frames, got_rem = read_frames(args.got, frame_bytes)
    fh_entries = parse_framehash(args.framehash) if args.framehash else []

    ref_hashes = [hashlib.sha256(f).hexdigest() for f in ref_frames]
    got_hashes = [hashlib.sha256(f).hexdigest() for f in got_frames]

    hash_to_refs: dict[str, list[int]] = {}
    for idx, h in enumerate(ref_hashes):
        hash_to_refs.setdefault(h, []).append(idx)

    seen_ref_count: dict[int, int] = {}
    seen_got_hashes: dict[str, int] = {}

    exact = 0
    blank_zero = 0
    blank_const = 0
    dup_ref = 0
    dup_prev = 0
    shifted = 0
    unknown = 0
    details: list[str] = []

    for i, (buf, h) in enumerate(zip(got_frames, got_hashes)):
        pts_info = ""
        if i < len(fh_entries):
            pts_info = f" pts={fh_entries[i]['pts']}"

        if i < len(ref_hashes) and h == ref_hashes[i]:
            exact += 1
            seen_ref_count[i] = seen_ref_count.get(i, 0) + 1
            seen_got_hashes.setdefault(h, i)
            continue

        if is_blank_zero(buf):
            blank_zero += 1
            details.append(f"  got[{i:03d}] BLANK_ZERO{pts_info} first8={buf[:8].hex()}")
            seen_got_hashes.setdefault(h, i)
            continue

        const_ok, y0, uv0 = is_const_nv12(buf, y_bytes)
        if const_ok:
            blank_const += 1
            details.append(f"  got[{i:03d}] BLANK_CONST(Y={y0:#04x},UV={uv0:#04x}){pts_info}")
            seen_got_hashes.setdefault(h, i)
            continue

        matches = hash_to_refs.get(h, [])
        if matches:
            # Prefer an unseen reference index closest to i; otherwise closest index.
            unseen = [k for k in matches if k not in seen_ref_count]
            k = min(unseen, key=lambda x: abs(x - i)) if unseen else min(matches, key=lambda x: abs(x - i))
            prev_seen = seen_ref_count.get(k, 0)
            seen_ref_count[k] = prev_seen + 1
            if prev_seen > 0:
                dup_ref += 1
                tag = f"DUPLICATE_REF(ref[{k:03d}], prev_got={seen_got_hashes.get(h, -1)})"
            else:
                shifted += 1
                tag = f"SHIFTED(ref[{k:03d}], delta={i - k:+d})"
            details.append(f"  got[{i:03d}] {tag}{pts_info}")
            seen_got_hashes.setdefault(h, i)
            continue

        unknown += 1
        extra = ""
        if i > 0 and h == got_hashes[i - 1]:
            dup_prev += 1
            extra = " (same_as_prev_got)"
        elif h in seen_got_hashes:
            dup_prev += 1
            extra = f" (same_as_got[{seen_got_hashes[h]}])"
        if i < len(ref_frames):
            off = first_diff(buf, ref_frames[i])
            extra += f" first_diff_vs_ref[{i}]={off} got8={buf[:8].hex()} ref8={ref_frames[i][:8].hex()}"
        details.append(f"  got[{i:03d}] UNKNOWN_MISMATCH{pts_info}{extra}")
        seen_got_hashes.setdefault(h, i)

    matched_refs = sorted(seen_ref_count.keys())
    max_matched_ref = matched_refs[-1] if matched_refs else -1
    missing_all = [k for k in range(len(ref_frames)) if k not in seen_ref_count]
    missing_interior = [k for k in missing_all if k < max_matched_ref]
    truncated_tail = [k for k in missing_all if k > max_matched_ref]

    ok = (
        ref_rem == 0
        and got_rem == 0
        and len(ref_frames) == len(got_frames)
        and exact == len(ref_frames)
        and not missing_all
        and not details
    )

    print(
        f"NV12 {args.width}x{args.height} frame_bytes={frame_bytes} "
        f"ref_frames={len(ref_frames)}(rem={ref_rem}) got_frames={len(got_frames)}(rem={got_rem})"
    )
    print(
        f"SUMMARY exact={exact}/{len(ref_frames)} blank_zero={blank_zero} blank_const={blank_const} "
        f"dup_ref={dup_ref} dup_unknown={dup_prev} shifted={shifted} unknown={unknown} "
        f"missing_interior={len(missing_interior)} truncated_tail={len(truncated_tail)} "
        f"last_matched_ref={max_matched_ref}"
    )
    if missing_interior:
        print(f"MISSING_INTERIOR refs={missing_interior}")
    if truncated_tail:
        print(f"TRUNCATED_TAIL refs={truncated_tail[0]}..{truncated_tail[-1]} (count={len(truncated_tail)})")
    if details:
        print(f"ANOMALIES (showing {min(len(details), args.max_detail)}/{len(details)}):")
        for line in details[: args.max_detail]:
            print(line)
    print(f"VERDICT={'PASS' if ok else 'FAIL'}")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
