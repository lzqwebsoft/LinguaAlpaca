#!/usr/bin/env python3
"""
Validate LinguaAlpaca i18n JSON language packs and source key references:
1. All resources/i18n/*.json files parse cleanly and share the exact same key set.
2. Placeholders ({0}, {1}, ...) match across all language packs for every key.
3. Every key referenced in src/ via TR/TR_STD/TR_FMT/TR_FMT_STD/BindLabel/BindTooltip/BindHint exists in the base pack.
"""

import json
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
I18N_DIR = ROOT / "resources" / "i18n"
SRC_DIR = ROOT / "src"


def flatten(obj, prefix="", out=None):
    if out is None:
        out = {}
    for k, v in obj.items():
        if prefix == "" and k == "_meta":
            continue
        full = f"{prefix}.{k}" if prefix else k
        if isinstance(v, dict):
            flatten(v, full, out)
        elif isinstance(v, str):
            out[full] = v
    return out


def extract_placeholders(text):
    return set(re.findall(r"\{(\d+)\}", text))


def extract_source_keys():
    keys = set()
    pat = re.compile(
        r'\b(?:TR|TR_STD|TR_FMT|TR_FMT_STD)\(\s*"([^"]+)"'
        r'|\bBind(?:Label|Tooltip|Hint)\([^,]+,\s*"([^"]+)"'
        r'|\{\s*\d+\s*,\s*"(nav\.[^"]+)"'
    )
    ternary_pat = re.compile(r'\bTR(?:_FMT)?\(\s*[^?]+\?\s*"([^"]+)"\s*:\s*"([^"]+)"')
    for root, _, files in os.walk(SRC_DIR):
        for fn in files:
            if not fn.endswith((".cpp", ".hpp")):
                continue
            text = (Path(root) / fn).read_text(encoding="utf-8", errors="ignore")
            for m in pat.finditer(text):
                k = next(g for g in m.groups() if g)
                keys.add(k)
            for m in ternary_pat.finditer(text):
                keys.add(m.group(1))
                keys.add(m.group(2))
    return keys


def main():
    pack_files = sorted(I18N_DIR.glob("*.json"))
    if not pack_files:
        print(f"ERROR: No JSON language packs found in {I18N_DIR}", file=sys.stderr)
        return 1

    packs = {}
    errors = 0

    for pf in pack_files:
        try:
            data = json.loads(pf.read_text(encoding="utf-8"))
        except Exception as exc:
            print(f"ERROR: Failed to parse {pf.name}: {exc}", file=sys.stderr)
            errors += 1
            continue
        packs[pf.name] = flatten(data)

    base_name = "zh_CN.json" if "zh_CN.json" in packs else pack_files[0].name
    base_map = packs[base_name]
    base_keys = set(base_map.keys())

    # 1. Key & placeholder parity across language packs
    for name, kmap in packs.items():
        if name == base_name:
            continue
        cur_keys = set(kmap.keys())
        missing = sorted(base_keys - cur_keys)
        extra = sorted(cur_keys - base_keys)
        if missing:
            print(f"ERROR: {name} is missing {len(missing)} keys: {missing[:10]}", file=sys.stderr)
            errors += len(missing)
        if extra:
            print(f"ERROR: {name} has {len(extra)} extra keys not in {base_name}: {extra[:10]}", file=sys.stderr)
            errors += len(extra)
        for k in sorted(base_keys & cur_keys):
            p_base = extract_placeholders(base_map[k])
            p_cur = extract_placeholders(kmap[k])
            if p_base != p_cur:
                print(
                    f"ERROR: Placeholder mismatch for '{k}': {base_name}={sorted(p_base)} vs {name}={sorted(p_cur)}",
                    file=sys.stderr,
                )
                errors += 1

    # 2. Source code key verification
    src_keys = extract_source_keys()
    missing_in_base = sorted(src_keys - base_keys)
    if missing_in_base:
        print(
            f"ERROR: {len(missing_in_base)} keys referenced in src/ are missing from {base_name}: {missing_in_base}",
            file=sys.stderr,
        )
        errors += len(missing_in_base)

    if errors == 0:
        print(
            f"OK: {len(packs)} language packs validated ({len(base_keys)} keys each, "
            f"{len(src_keys)} source references verified)."
        )
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
