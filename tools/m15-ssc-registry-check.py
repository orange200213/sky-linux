#!/usr/bin/env python3
"""
M15-T1-R1 offline SSC registry & FastRPC readiness checker.

Strictly read-only offline analyzer:
- Inspects local T1 dumps / ADSP firmware segments (out/tmp/m15-t1/)
- Inspects local Android offline configs / ELFs (out/tmp/m15-android/)
- Optionally inspects Linux DTS (dts/sm4450-xiaomi-sky.dts) and stock live DTS
  (out/tmp/android-live.dts)
- Evaluates JSON "config" filter conditions honestly:
  * Never fabricates board_id, soc_id, hw_platform, or calibration values.
  * Unknown inputs remain UNKNOWN and yield UNKNOWN config evaluation.
  * Never reads or writes Android persist partitions or modifies input files.

Run self-tests (normal, missing-file, condition-mismatch, unknown-condition,
read-only guarantee):
    python3 tools/m15-ssc-registry-check.py --self-test
"""

import argparse
import json
import os
import re
import sys
import tempfile
import unittest
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple


# Qualcomm SMEM hardware platform IDs (subset from Qualcomm socinfo / DT spec)
QCOM_HW_PLATFORM_MAP = {
    0x00: "Unknown",
    0x01: "Surf",
    0x08: "MTP",
    0x0B: "QRD",
    0x0A: "Dragon",
    0x15: "RCM",
    0x1F: "HDK",
    0x22: "IDP",
}

FIRMWARE_MARKERS = [
    ("registry_daemon_reg_err", "adsp.b22", b"sns_registry_sensor.c:Error registering for daemon status rc=%d"),
    ("registry_init_err", "adsp.b22", b"sns_registry_sensor.c:Error initializing registry rc=%d"),
    ("registry_sscrpcd_up", "adsp.b20", b"Received : SSCRPCD UP Signal"),
    ("registry_sscrpcd_dn", "adsp.b20", b"Received : SSCRPCD DN Signal"),
    ("registry_init_success", "adsp.b20", b"Successfully initialized registry"),
    ("registry_path_system_cfg", "adsp.b20", b"/system/etc/sensors/sns_reg_config"),
    ("registry_path_system_dir", "adsp.b20", b"/system/etc/sensors/config"),
    ("registry_path_vendor_cfg_data", "adsp.b21", b"/vendor/etc/sensors/sns_reg_config"),
    ("registry_path_vendor_dir_data", "adsp.b21", b"/vendor/etc/sensors/config"),
    ("registry_path_vendor_cfg_pdr", "adsp.b28", b"/vendor/etc/sensors/sns_reg_config"),
    ("fastrpc_apps_std_sensor_pd", "adsp.b20", b"apps_std"),
    ("fastrpc_default_listener", "adsp.b20", b"adsp_default_listener_register"),
    ("fastrpc_glink_channel", "adsp.b08", b"fastrpcglink-apps-dsp"),
    ("sensor_pd_domain", "adsp.b20", b"msm/adsp/sensor_pd"),
    ("bma4_platform_cfg", "adsp.b20", b"bma4_0_platform.config"),
    ("bu27030_platform_cfg", "adsp.b20", b"bu27030_0_platform.config"),
    ("lis2hh12_platform_cfg", "adsp.b21", b"lis2hh12_0_platform.config"),
    ("qmc630x_driver", "adsp.b22", b"sns_qmc630x_sensor.c"),
    ("interrupt_registry_dep", "adsp.b22", b"sns_interrupt_sensor.c:Error decoding registry event"),
]


def parse_sns_reg_config(path: Path) -> Dict[str, Any]:
    result: Dict[str, Any] = {
        "exists": path.is_file(),
        "path": str(path),
        "version": None,
        "files": {},
        "properties": {},
        "output": None,
        "unparsed_lines": [],
    }
    if not path.is_file():
        return result

    text = path.read_text(encoding="utf-8", errors="replace")
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("version="):
            result["version"] = line.split("=", 1)[1].strip()
        elif line.startswith("file="):
            rest = line[len("file="):]
            if "=" in rest:
                key, fpath = rest.split("=", 1)
                key, fpath = key.strip(), fpath.strip()
                if key == "output":
                    result["output"] = fpath
                else:
                    result["files"][key] = fpath
            else:
                result["unparsed_lines"].append(line)
        elif line.startswith("property="):
            rest = line[len("property="):]
            if "=" in rest:
                key, fpath = rest.split("=", 1)
                result["properties"][key.strip()] = fpath.strip()
            else:
                result["unparsed_lines"].append(line)
        else:
            result["unparsed_lines"].append(line)
    return result


def scan_firmware(t1_dir: Path) -> Dict[str, Any]:
    adsp_dir = t1_dir / "adsp"
    res: Dict[str, Any] = {
        "adsp_dir_exists": adsp_dir.is_dir(),
        "segments_found": [],
        "markers_found": {},
        "markers_missing": [],
        "missing_files": [],
        "t1_runtime_clues": {},
    }

    if not adsp_dir.is_dir():
        res["missing_files"].append(str(adsp_dir))
    else:
        segs = sorted(p.name for p in adsp_dir.iterdir() if p.is_file())
        res["segments_found"] = segs
        cache: Dict[str, Optional[bytes]] = {}
        for name, seg, needle in FIRMWARE_MARKERS:
            if seg not in cache:
                sp = adsp_dir / seg
                cache[seg] = sp.read_bytes() if sp.is_file() else None
                if cache[seg] is None:
                    res["missing_files"].append(str(sp))
            data = cache[seg]
            if data is None:
                res["markers_missing"].append({"marker": name, "segment": seg, "reason": "segment_missing"})
                continue
            off = data.find(needle)
            if off >= 0:
                res["markers_found"][name] = {"segment": seg, "offset": f"0x{off:06x}"}
            else:
                res["markers_missing"].append({"marker": name, "segment": seg, "reason": "not_found"})

    # Inspect T1 runtime txt files if present
    late_p = t1_dir / "late.txt"
    if late_p.is_file():
        ltxt = late_p.read_text(encoding="utf-8", errors="replace")
        res["t1_runtime_clues"]["late_txt_present"] = True
        res["t1_runtime_clues"]["fastrpc_modalias_seen"] = "MODALIAS=rpmsg:fastrpcglink-apps-dsp" in ltxt
        res["t1_runtime_clues"]["fastrpc_driver_missing"] = (
            "fastrpc*/driver': No such file or directory" in ltxt
        )
        res["t1_runtime_clues"]["fastrpc_of_node_missing"] = (
            "fastrpc*/of_node': No such file or directory" in ltxt
        )
    else:
        res["t1_runtime_clues"]["late_txt_present"] = False
        res["missing_files"].append(str(late_p))

    matrix_p = t1_dir / "matrix.txt"
    if matrix_p.is_file():
        mtxt = matrix_p.read_text(encoding="utf-8", errors="replace")
        passed = sorted(set(re.findall(r"PASS datatype=([a-zA-Z0-9_]+)", mtxt)))
        empty = sorted(set(re.findall(r"EMPTY datatype=([a-zA-Z0-9_]+)", mtxt)))
        res["t1_runtime_clues"]["matrix_txt_present"] = True
        res["t1_runtime_clues"]["suid_present"] = passed
        res["t1_runtime_clues"]["suid_empty"] = empty
    else:
        res["t1_runtime_clues"]["matrix_txt_present"] = False
        res["missing_files"].append(str(matrix_p))

    return res


def scan_android_aux(android_dir: Path) -> Dict[str, Any]:
    res: Dict[str, Any] = {
        "sscrpcd_rc": None,
        "registry_skel_has_get_property": None,
        "hal_detected_sensors": [],
        "platform_configs_present": [],
        "missing_files": [],
    }
    rc_p = android_dir / "sscrpcd.rc"
    if rc_p.is_file():
        txt = rc_p.read_text(encoding="utf-8", errors="replace")
        m = re.search(r"^\s*service\s+(.+)$", txt, re.M)
        res["sscrpcd_rc"] = m.group(1).strip() if m else "present"
    else:
        res["missing_files"].append(str(rc_p))

    skel_p = android_dir / "libsns_registry_skel.so"
    if skel_p.is_file():
        data = skel_p.read_bytes()
        res["registry_skel_has_get_property"] = (
            b"sns_registry_get_property" in data and b"property_get" in data
        )
    else:
        res["missing_files"].append(str(skel_p))

    hal_p = android_dir / "hal.txt"
    if hal_p.is_file():
        htxt = hal_p.read_text(encoding="utf-8", errors="replace")
        for kw in ("bma4xy", "qmc630x", "bu27030", "lis2hh12", "mmc56x3x"):
            if re.search(kw, htxt, re.I):
                res["hal_detected_sensors"].append(kw)
    else:
        res["missing_files"].append(str(hal_p))

    for cfg_name in ("bma4.config", "bu27030.config", "qmc630x.config", "sx933x.config"):
        if (android_dir / cfg_name).is_file():
            res["platform_configs_present"].append(cfg_name)

    return res


def inspect_stock_dts(stock_dts: Optional[Path]) -> Dict[str, Any]:
    res: Dict[str, Any] = {
        "exists": bool(stock_dts and stock_dts.is_file()),
        "path": str(stock_dts) if stock_dts else None,
        "observed_conditions": {},
        "soc_id_candidates": [],
        "fastrpc_evidence": {},
    }
    if not stock_dts or not stock_dts.is_file():
        return res

    txt = stock_dts.read_text(encoding="utf-8", errors="replace")

    # project-info / boardid
    m_pi = re.search(r"project-info\s*\{[^}]*boardid\s*=\s*\"([^\"]+)\"", txt, re.S)
    if m_pi:
        res["observed_conditions"]["board_id"] = {
            "value": m_pi.group(1),
            "source": f"{stock_dts.name}:project-info/boardid",
        }

    # qcom,board-id = <0x1000b 0x600>; -> low 8 bits of cell 0 is hw_platform enum
    m_bid = re.search(r"qcom,board-id\s*=\s*<([^>]+)>", txt)
    if m_bid:
        cells = [int(tok, 0) for tok in m_bid.group(1).split()]
        if cells:
            plat_id = cells[0] & 0xFF
            plat_name = QCOM_HW_PLATFORM_MAP.get(plat_id)
            if plat_name:
                res["observed_conditions"]["hw_platform"] = {
                    "value": plat_name,
                    "source": f"{stock_dts.name}:qcom,board-id=0x{cells[0]:x}(plat_id={plat_id})",
                }

    # qcom,msm-id pairs (soc_id, rev) -> candidates only, never guess which single ID is fused
    m_mid = re.search(r"qcom,msm-id\s*=\s*<([^>]+)>", txt)
    if m_mid:
        cells = [int(tok, 0) for tok in m_mid.group(1).split()]
        cands = [str(cells[i]) for i in range(0, len(cells), 2)]
        res["soc_id_candidates"] = cands

    # FastRPC stock resources
    sids = re.findall(r"qcom,msm_fastrpc_compute_cb\d+\s*\{[^}]*iommus\s*=\s*<[^>]*\s(0x[0-9a-fA-F]+)\s+0x0+>", txt, re.S)
    m_vmid = re.search(r"qcom,adsp-remoteheap-vmid\s*=\s*<([^>]+)>", txt)
    m_heap = re.search(r"adsp_heap_region\s*\{[^}]*size\s*=\s*<([^>]+)>", txt, re.S)
    m_ch = re.search(r"qcom,glink-channels\s*=\s*\"(fastrpcglink-apps-dsp)\"", txt)
    res["fastrpc_evidence"] = {
        "glink_channel": m_ch.group(1) if m_ch else None,
        "compute_cb_sids": sids,
        "remoteheap_vmids": m_vmid.group(1).strip() if m_vmid else None,
        "adsp_heap_size": m_heap.group(1).strip() if m_heap else None,
    }
    return res


def inspect_linux_dts(linux_dts: Optional[Path]) -> Dict[str, Any]:
    res: Dict[str, Any] = {
        "exists": bool(linux_dts and linux_dts.is_file()),
        "path": str(linux_dts) if linux_dts else None,
        "has_fastrpc_node": False,
        "has_adsp_heap_mem": False,
        "has_project_info_boardid": False,
    }
    if not linux_dts or not linux_dts.is_file():
        return res
    txt = linux_dts.read_text(encoding="utf-8", errors="replace")
    res["has_fastrpc_node"] = '"qcom,fastrpc"' in txt
    res["has_adsp_heap_mem"] = bool(re.search(r"adsp[-_]heap", txt))
    res["has_project_info_boardid"] = "project-info" in txt and "boardid" in txt
    return res


def evaluate_config_block(
    cfg_block: Dict[str, Any],
    conditions: Dict[str, str],
) -> Tuple[str, List[str]]:
    """
    Evaluate a Qualcomm sensor JSON "config" block against known conditions.
    Returns (status, details) where status is one of:
      - "MATCHED": all constraints satisfied (or empty config block)
      - "MISMATCH": at least one known condition violates the constraint
      - "UNKNOWN": no mismatch, but at least one required key is unknown
    """
    if not cfg_block:
        return "MATCHED", ["unconditional (empty config block)"]

    unknowns: List[str] = []
    mismatches: List[str] = []
    matched_notes: List[str] = []

    for key, allowed in sorted(cfg_block.items()):
        allowed_list = [str(x) for x in allowed] if isinstance(allowed, list) else [str(allowed)]
        if key not in conditions or conditions[key] is None or conditions[key] == "":
            unknowns.append(f"{key}=UNKNOWN (requires one of {allowed_list[:5]}{'...' if len(allowed_list) > 5 else ''})")
            continue
        actual = str(conditions[key])
        if actual in allowed_list:
            matched_notes.append(f"{key}={actual}")
        else:
            mismatches.append(f"{key}={actual} not in {allowed_list[:5]}{'...' if len(allowed_list) > 5 else ''}")

    if mismatches:
        return "MISMATCH", mismatches + unknowns
    if unknowns:
        return "UNKNOWN", unknowns + matched_notes
    return "MATCHED", matched_notes


def evaluate_json_configs(
    config_dir: Path,
    conditions: Dict[str, str],
) -> Dict[str, Any]:
    res: Dict[str, Any] = {
        "exists": config_dir.is_dir(),
        "path": str(config_dir),
        "total_files": 0,
        "all_condition_keys": [],
        "matched": [],
        "mismatched": [],
        "unknown": [],
        "parse_errors": [],
    }
    if not config_dir.is_dir():
        return res

    keys_seen = set()
    for p in sorted(config_dir.glob("*.json")):
        res["total_files"] += 1
        try:
            obj = json.loads(p.read_text(encoding="utf-8", errors="replace"))
        except Exception as exc:
            res["parse_errors"].append({"file": p.name, "error": str(exc)})
            continue

        cfg = obj.get("config", {})
        if not isinstance(cfg, dict):
            res["parse_errors"].append({"file": p.name, "error": "'config' is not an object"})
            continue

        for k in cfg.keys():
            keys_seen.add(k)

        top_groups = [k for k in obj.keys() if k != "config"]
        status, details = evaluate_config_block(cfg, conditions)
        entry = {
            "file": p.name,
            "groups": top_groups,
            "status": status,
            "details": details,
        }
        if status == "MATCHED":
            res["matched"].append(entry)
        elif status == "MISMATCH":
            res["mismatched"].append(entry)
        else:
            res["unknown"].append(entry)

    res["all_condition_keys"] = sorted(keys_seen)
    return res


def run_check(
    t1_dir: Path,
    android_dir: Path,
    linux_dts: Optional[Path],
    stock_dts: Optional[Path],
    explicit_conds: Dict[str, str],
) -> Dict[str, Any]:
    missing_items: List[str] = []

    fw = scan_firmware(t1_dir)
    missing_items.extend(fw["missing_files"])

    reg_cfg_path = android_dir / "sensors" / "sns_reg_config"
    reg_cfg = parse_sns_reg_config(reg_cfg_path)
    if not reg_cfg["exists"]:
        missing_items.append(str(reg_cfg_path))

    aux = scan_android_aux(android_dir)
    missing_items.extend(aux["missing_files"])

    stock = inspect_stock_dts(stock_dts)
    linux = inspect_linux_dts(linux_dts)

    # Assemble condition table strictly from observed sources or explicit CLI overrides.
    # NEVER fabricate values!
    cond_sources: Dict[str, Dict[str, Any]] = {}
    resolved_conds: Dict[str, str] = {}

    for k, info in stock["observed_conditions"].items():
        cond_sources[k] = {"value": info["value"], "source": info["source"]}
        resolved_conds[k] = info["value"]

    for k, v in explicit_conds.items():
        cond_sources[k] = {"value": v, "source": "cli:--cond"}
        resolved_conds[k] = v

    config_dir = android_dir / "sensors" / "config"
    if not config_dir.is_dir():
        missing_items.append(str(config_dir))

    cfg_eval = evaluate_json_configs(config_dir, resolved_conds)

    # Record any condition keys referenced by sns_reg_config or JSONs that are still UNKNOWN
    referenced_keys = sorted(set(reg_cfg["files"].keys()) | set(cfg_eval["all_condition_keys"]))
    unknown_keys = [k for k in referenced_keys if k not in resolved_conds]

    # Gaps summary
    gaps: List[str] = []
    if fw["t1_runtime_clues"].get("fastrpc_modalias_seen") and fw["t1_runtime_clues"].get("fastrpc_driver_missing"):
        gaps.append("Stage-1: fastrpcglink-apps-dsp present on Linux but no DT of_node / fastrpc.ko driver bound")
    if linux["exists"] and not linux["has_fastrpc_node"]:
        gaps.append("DT: Linux DTS missing qcom,fastrpc node under remoteproc_adsp/glink-edge")
    if linux["exists"] and not linux["has_project_info_boardid"]:
        gaps.append("DT: Linux DTS missing /project-info/boardid (needed for WITH-NFC vs NO-NFC mag configs)")
    if "hw_platform" in reg_cfg["files"] and reg_cfg["files"]["hw_platform"] == "/sys/devices/soc0/hw_platform":
        gaps.append("Linux socinfo: mainline drivers/soc/qcom/socinfo.c does not create /sys/devices/soc0/hw_platform (exposes u32 in debugfs only)")
    if reg_cfg["output"] and "/persist/" in reg_cfg["output"]:
        gaps.append(f"Safety: sns_reg_config output={reg_cfg['output']} must be redirected to volatile Linux tmp/run dir; never write Android persist")

    return {
        "inputs": {
            "t1_dir": str(t1_dir),
            "android_dir": str(android_dir),
            "linux_dts": str(linux_dts) if linux_dts else None,
            "stock_dts": str(stock_dts) if stock_dts else None,
        },
        "firmware": fw,
        "sns_reg_config": reg_cfg,
        "android_aux": aux,
        "stock_dts": stock,
        "linux_dts": linux,
        "conditions": {
            "known": cond_sources,
            "unknown_keys": unknown_keys,
            "stock_soc_id_candidates": stock["soc_id_candidates"],
        },
        "config_evaluation": cfg_eval,
        "gaps": gaps,
        "missing_items": sorted(set(missing_items)),
    }


def format_report(report: Dict[str, Any]) -> str:
    lines: List[str] = []
    lines.append("=== M15-T1-R1 Offline SSC Registry & FastRPC Check ===")

    fw = report["firmware"]
    lines.append(
        f"[Firmware] adsp_dir={fw['adsp_dir_exists']} segments={len(fw['segments_found'])} "
        f"markers_found={len(fw['markers_found'])}/{len(FIRMWARE_MARKERS)}"
    )
    if fw["markers_found"]:
        for key in (
            "registry_daemon_reg_err",
            "registry_sscrpcd_up",
            "registry_path_vendor_cfg_data",
            "registry_path_system_cfg",
            "fastrpc_apps_std_sensor_pd",
            "fastrpc_default_listener",
            "bma4_platform_cfg",
        ):
            if key in fw["markers_found"]:
                m = fw["markers_found"][key]
                lines.append(f"  + {key}: {m['segment']} @ {m['offset']}")
    if fw["markers_missing"]:
        for m in fw["markers_missing"]:
            lines.append(f"  ! missing marker {m['marker']} ({m['segment']}: {m['reason']})")

    rt = fw["t1_runtime_clues"]
    if rt.get("matrix_txt_present"):
        lines.append(f"  #93 T1 SUID present: {rt['suid_present']}")
        lines.append(f"  #93 T1 SUID empty:   {rt['suid_empty']}")

    rc = report["sns_reg_config"]
    lines.append(
        f"[sns_reg_config] exists={rc['exists']} version={rc['version']} "
        f"file_keys={sorted(rc['files'].keys())} prop_keys={sorted(rc['properties'].keys())} "
        f"output={rc['output']}"
    )

    aux = report["android_aux"]
    lines.append(
        f"[Android offline] sscrpcd={aux['sscrpcd_rc']} "
        f"skel_get_property={aux['registry_skel_has_get_property']} "
        f"hal_sensors={aux['hal_detected_sensors']}"
    )

    cond = report["conditions"]
    lines.append("[Conditions] (strictly observed or --cond; never fabricated)")
    for k, info in sorted(cond["known"].items()):
        lines.append(f"  KNOWN   {k} = {info['value']}  (source: {info['source']})")
    for k in cond["unknown_keys"]:
        extra = ""
        if k == "soc_id" and cond["stock_soc_id_candidates"]:
            extra = f" (stock DT qcom,msm-id candidates: {cond['stock_soc_id_candidates']})"
        lines.append(f"  UNKNOWN {k}{extra}")

    ce = report["config_evaluation"]
    lines.append(
        f"[JSON configs] total={ce['total_files']} matched={len(ce['matched'])} "
        f"mismatched={len(ce['mismatched'])} unknown={len(ce['unknown'])} "
        f"parse_errors={len(ce['parse_errors'])} keys_used={ce['all_condition_keys']}"
    )

    def summarize_subset(entries: List[Dict[str, Any]], label: str) -> None:
        interesting = [
            e for e in entries
            if e["file"].startswith(("sky_", "ravelin_", "sensor_devinfo", "sns_dae"))
        ]
        if interesting:
            lines.append(f"  Key {label} ({len(interesting)} shown / {len(entries)} total):")
            for e in interesting:
                lines.append(f"    - {e['file']} [{', '.join(e['groups'][:3])}]: {'; '.join(e['details'])}")

    summarize_subset(ce["matched"], "MATCHED")
    summarize_subset(ce["unknown"], "UNKNOWN")
    summarize_subset(ce["mismatched"], "MISMATCH")

    stock = report["stock_dts"]
    if stock["exists"]:
        fe = stock["fastrpc_evidence"]
        lines.append(
            f"[Stock DT] channel={fe.get('glink_channel')} cb_sids={fe.get('compute_cb_sids')} "
            f"vmids=<{fe.get('remoteheap_vmids')}> adsp_heap_size=<{fe.get('adsp_heap_size')}>"
        )
    ldts = report["linux_dts"]
    if ldts["exists"]:
        lines.append(
            f"[Linux DT] fastrpc={ldts['has_fastrpc_node']} adsp_heap={ldts['has_adsp_heap_mem']} "
            f"project_info_boardid={ldts['has_project_info_boardid']}"
        )

    lines.append(f"[Gaps] ({len(report['gaps'])})")
    for g in report["gaps"]:
        lines.append(f"  * {g}")

    lines.append(f"[Missing items] ({len(report['missing_items'])})")
    for mi in report["missing_items"]:
        lines.append(f"  - {mi}")

    return "\n".join(lines)


class SelfTests(unittest.TestCase):
    def _build_fixture(self, root: Path) -> Tuple[Path, Path, Path, Path]:
        t1 = root / "m15-t1"
        adsp = t1 / "adsp"
        adsp.mkdir(parents=True)
        # Write minimal synthetic segments containing expected markers
        by_seg: Dict[str, bytearray] = {}
        for _, seg, needle in FIRMWARE_MARKERS:
            by_seg.setdefault(seg, bytearray()).extend(b"\x00" + needle + b"\x00")
        for seg, buf in by_seg.items():
            (adsp / seg).write_bytes(bytes(buf))
        (t1 / "late.txt").write_text(
            "ls: cannot access '/sys/bus/rpmsg/devices/*fastrpc*/driver': No such file or directory\n"
            "ls: cannot access '/sys/bus/rpmsg/devices/*fastrpc*/of_node': No such file or directory\n"
            "MODALIAS=rpmsg:fastrpcglink-apps-dsp\n",
            encoding="utf-8",
        )
        (t1 / "matrix.txt").write_text(
            "PASS datatype=timer count=1\nEMPTY datatype=accel count=0\n",
            encoding="utf-8",
        )

        and_dir = root / "m15-android"
        cfg_dir = and_dir / "sensors" / "config"
        cfg_dir.mkdir(parents=True)
        (and_dir / "sensors" / "sns_reg_config").write_text(
            "version=2\n"
            "file=hw_platform=/sys/devices/soc0/hw_platform\n"
            "file=soc_id=/sys/devices/soc0/soc_id\n"
            "file=board_id=/sys/firmware/devicetree/base/project-info/boardid\n"
            "file=output=/mnt/vendor/persist/sensors/registry/registry\n"
            "property=persist.vendor.sensors.enable.property=/mnt/vendor/persist/sensors/registry/file1\n",
            encoding="utf-8",
        )
        (cfg_dir / "sky_bma4xy_first_0.json").write_text(
            json.dumps({"config": {"hw_platform": ["QRD"], "soc_id": ["568"]}, "bma4_0_platform": {"owner": "sns_bma4"}}),
            encoding="utf-8",
        )
        (cfg_dir / "sky_qmc630x_0_WITH-NFC.json").write_text(
            json.dumps({"config": {"hw_platform": ["QRD"], "soc_id": ["568"], "board_id": ["S88029JA1"]}, "qmc630x_0": {"owner": "qmc630x"}}),
            encoding="utf-8",
        )
        (cfg_dir / "sky_qmc630x_0__NO-NFC.json").write_text(
            json.dumps({"config": {"hw_platform": ["QRD"], "soc_id": ["568"], "board_id": ["S88018AA1"]}, "qmc630x_0": {"owner": "qmc630x"}}),
            encoding="utf-8",
        )
        (cfg_dir / "sns_dae.json").write_text(
            json.dumps({"config": {"hw_platform": ["QRD"], "soc_id": ["540"]}, "dae": {"owner": "sns_dae"}}),
            encoding="utf-8",
        )
        (and_dir / "sscrpcd.rc").write_text("service vendor.sensors /vendor/bin/sscrpcd sensorspd\n", encoding="utf-8")
        (and_dir / "libsns_registry_skel.so").write_bytes(b"\x7fELF\x00sns_registry_get_property\x00property_get\x00")
        (and_dir / "hal.txt").write_text("bma4xy Accelerometer\nqmc630x Magnetometer\n", encoding="utf-8")

        stock_dts = root / "android-live.dts"
        stock_dts.write_text(
            '/ {\n'
            '  qcom,msm-id = <0x25a 0x10000 0x238 0x10000>;\n'
            '  qcom,board-id = <0x1000b 0x600>;\n'
            '  project-info { boardid = "S88029JA1", ""; };\n'
            '  adsp_heap_region { size = <0x00 0xc00000>; };\n'
            '  qcom,msm_fastrpc {\n'
            '    qcom,adsp-remoteheap-vmid = <0x16 0x25>;\n'
            '    qcom,msm_fastrpc_compute_cb1 { iommus = <0x2f 0x1003 0x00>; };\n'
            '    qcom,msm_fastrpc_compute_cb2 { iommus = <0x2f 0x1004 0x00>; };\n'
            '    qcom,msm_fastrpc_compute_cb3 { iommus = <0x2f 0x1005 0x00>; };\n'
            '  };\n'
            '  qcom,msm_fastrpc_rpmsg { qcom,glink-channels = "fastrpcglink-apps-dsp"; };\n'
            '};\n',
            encoding="utf-8",
        )

        linux_dts = root / "sm4450-xiaomi-sky.dts"
        linux_dts.write_text('/ { model = "Xiaomi Redmi 12 5G (sky)"; };\n', encoding="utf-8")
        return t1, and_dir, linux_dts, stock_dts

    def test_normal_case_matches_expected_configs(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            t1, and_dir, linux_dts, stock_dts = self._build_fixture(Path(td))
            rep = run_check(t1, and_dir, linux_dts, stock_dts, {"soc_id": "568"})
            self.assertEqual(rep["missing_items"], [])
            self.assertEqual(len(rep["firmware"]["markers_found"]), len(FIRMWARE_MARKERS))
            matched = {e["file"] for e in rep["config_evaluation"]["matched"]}
            mismatched = {e["file"] for e in rep["config_evaluation"]["mismatched"]}
            self.assertEqual(matched, {"sky_bma4xy_first_0.json", "sky_qmc630x_0_WITH-NFC.json"})
            self.assertEqual(mismatched, {"sky_qmc630x_0__NO-NFC.json", "sns_dae.json"})
            self.assertEqual(rep["stock_dts"]["fastrpc_evidence"]["compute_cb_sids"], ["0x1003", "0x1004", "0x1005"])
            self.assertTrue(any("DT: Linux DTS missing qcom,fastrpc" in g for g in rep["gaps"]))

    def test_missing_files_reported_and_never_fabricated(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            t1 = root / "empty-t1"
            and_dir = root / "empty-android"
            t1.mkdir()
            and_dir.mkdir()
            rep = run_check(t1, and_dir, root / "no-linux.dts", root / "no-stock.dts", {})
            self.assertTrue(len(rep["missing_items"]) >= 4)
            self.assertEqual(rep["conditions"]["known"], {})
            self.assertFalse(rep["sns_reg_config"]["exists"])
            self.assertFalse(rep["config_evaluation"]["exists"])

    def test_condition_mismatch_detected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            t1, and_dir, linux_dts, stock_dts = self._build_fixture(Path(td))
            rep = run_check(
                t1, and_dir, linux_dts, stock_dts,
                {"soc_id": "999", "hw_platform": "MTP", "board_id": "S88018AA1"},
            )
            self.assertEqual(rep["config_evaluation"]["matched"], [])
            mismatched = {e["file"]: e["details"] for e in rep["config_evaluation"]["mismatched"]}
            self.assertIn("sky_bma4xy_first_0.json", mismatched)
            self.assertTrue(any("soc_id=999" in d for d in mismatched["sky_bma4xy_first_0.json"]))
            self.assertTrue(any("hw_platform=MTP" in d for d in mismatched["sky_bma4xy_first_0.json"]))
            # Now test matching NO-NFC board_id with valid soc_id/hw_platform
            rep2 = run_check(
                t1, and_dir, linux_dts, stock_dts,
                {"soc_id": "568", "hw_platform": "QRD", "board_id": "S88018AA1"},
            )
            matched2 = {e["file"] for e in rep2["config_evaluation"]["matched"]}
            self.assertEqual(matched2, {"sky_bma4xy_first_0.json", "sky_qmc630x_0__NO-NFC.json"})

    def test_unknown_board_id_stays_unknown(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            t1, and_dir, linux_dts, _ = self._build_fixture(Path(td))
            # Omit stock_dts so board_id is UNKNOWN; supply only hw_platform + soc_id
            rep = run_check(t1, and_dir, linux_dts, None, {"soc_id": "568", "hw_platform": "QRD"})
            self.assertIn("board_id", rep["conditions"]["unknown_keys"])
            matched = {e["file"] for e in rep["config_evaluation"]["matched"]}
            unknown = {e["file"] for e in rep["config_evaluation"]["unknown"]}
            self.assertEqual(matched, {"sky_bma4xy_first_0.json"})
            self.assertEqual(unknown, {"sky_qmc630x_0_WITH-NFC.json", "sky_qmc630x_0__NO-NFC.json"})

    def test_read_only_never_modifies_inputs(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            t1, and_dir, linux_dts, stock_dts = self._build_fixture(root)
            before = sorted(str(p.relative_to(root)) for p in root.rglob("*"))
            _ = run_check(t1, and_dir, linux_dts, stock_dts, {"soc_id": "568"})
            after = sorted(str(p.relative_to(root)) for p in root.rglob("*"))
            self.assertEqual(before, after)


def parse_cond_args(items: List[str]) -> Dict[str, str]:
    out: Dict[str, str] = {}
    for item in items:
        if "=" not in item:
            raise argparse.ArgumentTypeError(f"Invalid --cond '{item}', expected KEY=VALUE")
        k, v = item.split("=", 1)
        out[k.strip()] = v.strip()
    return out


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="M15-T1-R1 offline SSC registry & FastRPC checker")
    parser.add_argument("--t1-dir", type=Path, default=Path("out/tmp/m15-t1"),
                        help="Directory with #93 T1 dumps and adsp/ segments")
    parser.add_argument("--android-dir", type=Path, default=Path("out/tmp/m15-android"),
                        help="Directory with offline Android sensor configs/ELFs")
    parser.add_argument("--linux-dts", type=Path, default=Path("dts/sm4450-xiaomi-sky.dts"),
                        help="Linux board DTS to check read-only (optional)")
    parser.add_argument("--stock-dts", type=Path, default=Path("out/tmp/android-live.dts"),
                        help="Stock live DTS from this device to extract observed DT facts (optional)")
    parser.add_argument("--cond", action="append", default=[],
                        help="Explicit condition KEY=VALUE (repeatable, e.g. --cond soc_id=568)")
    parser.add_argument("--json", action="store_true", help="Emit JSON instead of text report")
    parser.add_argument("--self-test", action="store_true", help="Run offline unit tests and exit")
    args = parser.parse_args(argv)

    if args.self_test:
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(SelfTests)
        runner = unittest.TextTestRunner(verbosity=2)
        result = runner.run(suite)
        return 0 if result.wasSuccessful() else 1

    conds = parse_cond_args(args.cond)
    rep = run_check(args.t1_dir, args.android_dir, args.linux_dts, args.stock_dts, conds)
    if args.json:
        print(json.dumps(rep, indent=2, ensure_ascii=False))
    else:
        print(format_report(rep))

    if rep["missing_items"]:
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
