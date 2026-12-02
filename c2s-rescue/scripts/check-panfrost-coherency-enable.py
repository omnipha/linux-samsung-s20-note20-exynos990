#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Disassembly and symbol-level gate for Panfrost GPU_COHERENCY_ENABLE (diag29g, issue #10).

Verifies that the built ARM64 kernel Image (not just source code or vmlinux
alone) contains the GPU_COHERENCY_ENABLE (0x304) write in panfrost_gpu_init_quirks
(either standalone or inlined into panfrost_gpu_power_on), guarded by the
HW_FEATURE_COHERENCY_REG (bit 6) feature check and ordered before L2_PWRON_LO
(0x1a0).

Exit codes:
  0  gate passed (or --expect-fail matched a missing/unguarded write)
  1  gate failed (or --expect-fail unexpectedly passed)
  2  usage / tooling error
"""

import argparse
import os
import re
import subprocess
import sys

INSN_RE = re.compile(r"^\s*([0-9a-f]+):\s+([0-9a-f]{8})\s+(\S+)\s*(.*)$")
# Strip optional "// ..." objdump annotations
COMMENT_RE = re.compile(r"\s*//.*$")
# Match branch target address in objdump operands
TARGET_RE = re.compile(r"(?:0x)?([0-9a-f]+)\s*(?:<[^>]+>)?\s*$")


def run_tool(cmd):
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(
            f"{' '.join(cmd)} failed (rc={proc.returncode}): {proc.stderr.strip()}"
        )
    return proc.stdout


def resolve_symbols(vmlinux, nm_bin):
    out = run_tool([nm_bin, "-S", vmlinux])
    syms = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3:
            addr, kind, name = parts
            syms[name] = (int(addr, 16), 0, kind)
        elif len(parts) == 4:
            addr, size, kind, name = parts
            syms[name] = (int(addr, 16), int(size, 16), kind)
    return syms


def parse_disasm(text):
    insns = []
    for line in text.splitlines():
        m = INSN_RE.match(line)
        if not m:
            continue
        addr = int(m.group(1), 16)
        opcode = int(m.group(2), 16)
        mnemonic = m.group(3).lower()
        operands = COMMENT_RE.sub("", m.group(4)).strip()
        insns.append((addr, opcode, mnemonic, operands))
    return insns


def find_0x304_writes(insns):
    """Return list of (store_idx, val_reg, addr_setup_idx) for GPU_COHERENCY_ENABLE writes."""
    hits = []
    for i, (addr, _op, mnem, ops) in enumerate(insns):
        # Case A: add xD, xBase, #0x304 followed shortly by str wVal, [xD]
        m_add = re.match(r"^(x\d+|sp),\s*(x\d+|sp),\s*#0x304$", ops) if mnem == "add" else None
        if m_add:
            dst_reg = m_add.group(1)
            for j in range(i + 1, min(i + 8, len(insns))):
                _ja, _jop, jmnem, jops = insns[j]
                if jmnem in ("b", "bl", "blr", "br", "ret", "cbz", "cbnz", "tbz", "tbnz") or jmnem.startswith("b."):
                    break
                m_str = re.match(
                    rf"^(w\d+),\s*\[{re.escape(dst_reg)}(?:,\s*#(?:0|0x0))?\]$",
                    jops,
                )
                if jmnem == "str" and m_str:
                    hits.append((j, m_str.group(1), i))
                    break
        # Case B: direct str wVal, [xBase, #0x304] or #772
        if mnem == "str":
            m_dstr = re.match(r"^(w\d+),\s*\[x\d+,\s*#(?:0x304|772)\]$", ops)
            if m_dstr:
                hits.append((i, m_dstr.group(1), i))
    return hits


def find_0x1a0_addrs(insns):
    """Return instruction addresses writing or referencing L2_PWRON_LO (0x1a0)."""
    addrs = []
    for addr, _op, mnem, ops in insns:
        if mnem == "add" and re.match(r"^x\d+,\s*x\d+,\s*#0x1a0$", ops):
            addrs.append(addr)
        elif mnem == "str" and re.match(r"^w\d+,\s*\[x\d+,\s*#(?:0x1a0|416)\]$", ops):
            addrs.append(addr)
    return addrs


def has_val_load(insns, store_idx, val_reg):
    """Confirm val_reg is loaded from struct (selected_coherency) rather than hardcoded zero."""
    if val_reg == "wzr":
        return False
    for k in range(max(0, store_idx - 12), store_idx):
        _ka, _kop, kmnem, kops = insns[k]
        if kmnem in ("ldr", "ldrh", "ldrb") and re.match(
            rf"^{re.escape(val_reg)},\s*\[x\d+", kops
        ):
            return True
    return False


def find_bit6_guard(insns, setup_idx, store_addr):
    """Verify HW_FEATURE_COHERENCY_REG (bit 6) guards the 0x304 write."""
    for k in range(max(0, setup_idx - 12), setup_idx + 1):
        gaddr, _gop, gmnem, gops = insns[k]
        # Pattern 1: tbz wN, #6, <after_store>
        if gmnem == "tbz":
            m = re.match(r"^[wx]\d+,\s*#6,\s*(.+)$", gops)
            if m:
                tm = TARGET_RE.search(m.group(1))
                if tm and int(tm.group(1), 16) > store_addr:
                    return gaddr, f"{gmnem} {gops}"
        # Pattern 2: tbnz wN, #6, <into_block>
        if gmnem == "tbnz":
            m = re.match(r"^[wx]\d+,\s*#6,\s*(.+)$", gops)
            if m:
                tm = TARGET_RE.search(m.group(1))
                if tm and gaddr < int(tm.group(1), 16) <= store_addr:
                    return gaddr, f"{gmnem} {gops}"
        # Pattern 3: tst wN, #0x40 followed by b.eq <after_store> or b.ne <into_block>
        if gmnem == "tst" and re.match(r"^[wx]\d+,\s*#(?:0x40|64)$", gops):
            for m_idx in range(k + 1, min(k + 4, setup_idx + 1)):
                ba, _bo, bm, bops = insns[m_idx]
                tm = TARGET_RE.search(bops)
                if not tm:
                    continue
                tgt = int(tm.group(1), 16)
                if bm == "b.eq" and tgt > store_addr:
                    return gaddr, f"tst {gops} -> {bm} {bops}"
                if bm == "b.ne" and ba < tgt <= store_addr:
                    return gaddr, f"tst {gops} -> {bm} {bops}"
    return None


def verify_disasm(insns, fn_name, source_label):
    if not insns:
        return False, f"{source_label}: no instructions disassembled for {fn_name}"

    hits = find_0x304_writes(insns)
    if not hits:
        return False, f"{source_label}: {fn_name} has no GPU_COHERENCY_ENABLE (0x304) store"

    l2_addrs = find_0x1a0_addrs(insns)
    if fn_name == "panfrost_gpu_power_on" and not l2_addrs:
        return False, f"{source_label}: {fn_name} missing L2_PWRON_LO (0x1a0) reference"

    for store_idx, val_reg, setup_idx in hits:
        store_addr = insns[store_idx][0]
        if not has_val_load(insns, store_idx, val_reg):
            continue
        guard = find_bit6_guard(insns, setup_idx, store_addr)
        if not guard:
            continue
        if l2_addrs and store_addr >= min(l2_addrs):
            return (
                False,
                f"{source_label}: GPU_COHERENCY_ENABLE write at 0x{store_addr:x} is not before L2_PWRON_LO (0x{min(l2_addrs):x})",
            )
        guard_addr, guard_desc = guard
        return (
            True,
            f"{source_label}: {fn_name} writes GPU_COHERENCY_ENABLE (0x304) at 0x{store_addr:x} ({val_reg} loaded from pfdev), guarded by HW_FEATURE_COHERENCY_REG bit 6 at 0x{guard_addr:x} ({guard_desc})"
            + (f", before L2_PWRON_LO at 0x{min(l2_addrs):x}" if l2_addrs else ""),
        )

    return (
        False,
        f"{source_label}: {fn_name} has 0x304 store(s) but lacks pfdev->selected_coherency load and/or HW_FEATURE_COHERENCY_REG (bit 6) guard",
    )


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--image", help="Built ARM64 Image path")
    ap.add_argument("--vmlinux", help="Matching vmlinux ELF path (for symbol table)")
    ap.add_argument("--disasm-file", help="Saved objdump listing (for negative-control fixtures)")
    ap.add_argument("--function", default="panfrost_gpu_power_on", help="Function name for --disasm-file")
    ap.add_argument("--objdump", default="aarch64-linux-gnu-objdump")
    ap.add_argument("--nm", default="aarch64-linux-gnu-nm")
    ap.add_argument("--expect-fail", action="store_true", help="Negative control mode: succeed only when gate rejects input")
    args = ap.parse_args()

    if args.disasm_file:
        text = open(args.disasm_file, "r", encoding="utf-8", errors="replace").read()
        insns = parse_disasm(text)
        ok, msg = verify_disasm(insns, args.function, os.path.basename(args.disasm_file))
    elif args.image and args.vmlinux:
        syms = resolve_symbols(args.vmlinux, args.nm)
        if "_text" not in syms:
            print("ERROR: _text symbol missing from vmlinux", file=sys.stderr)
            return 2
        text_addr = syms["_text"][0]
        fn_name = "panfrost_gpu_init_quirks" if "panfrost_gpu_init_quirks" in syms else "panfrost_gpu_power_on"
        if fn_name not in syms:
            print("ERROR: neither panfrost_gpu_init_quirks nor panfrost_gpu_power_on found in vmlinux", file=sys.stderr)
            return 2
        fn_addr, fn_size, _ = syms[fn_name]
        if fn_size <= 0 or fn_addr < text_addr:
            print(f"ERROR: implausible symbol {fn_name}: addr=0x{fn_addr:x} size=0x{fn_size:x}", file=sys.stderr)
            return 2
        img_off = fn_addr - text_addr
        img_size = os.path.getsize(args.image)
        if img_off + fn_size > img_size:
            print(f"ERROR: symbol offset 0x{img_off:x}+0x{fn_size:x} exceeds Image size 0x{img_size:x}", file=sys.stderr)
            return 2

        vmlinux_disasm = run_tool([args.objdump, "-d", f"--disassemble={fn_name}", args.vmlinux])
        vmlinux_insns = parse_disasm(vmlinux_disasm)

        image_disasm = run_tool([
            args.objdump,
            "-D",
            "-b",
            "binary",
            "-m",
            "aarch64",
            f"--start-address=0x{img_off:x}",
            f"--stop-address=0x{img_off + fn_size:x}",
            args.image,
        ])
        image_insns = parse_disasm(image_disasm)

        vml_ops = [op for _, op, _, _ in vmlinux_insns]
        img_ops = [op for _, op, _, _ in image_insns]
        if not vml_ops or vml_ops != img_ops:
            ok = False
            msg = (
                f"Image slice [0x{img_off:x}..0x{img_off + fn_size:x}] opcodes ({len(img_ops)}) "
                f"do not match vmlinux {fn_name} opcodes ({len(vml_ops)})"
            )
        else:
            ok, msg = verify_disasm(image_insns, fn_name, f"Image@{fn_name}+0x{img_off:x}")
    else:
        ap.error("specify either (--image and --vmlinux) or --disasm-file")
        return 2

    if args.expect_fail:
        if ok:
            print(f"FAIL: negative control unexpectedly passed: {msg}")
            return 1
        print(f"PASS: gate correctly rejects input ({msg})")
        return 0

    if ok:
        print(f"PASS: {msg}")
        return 0
    print(f"FAIL: {msg}")
    return 1


if __name__ == "__main__":
    sys.exit(main())
