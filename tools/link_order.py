#!/usr/bin/env python3
"""Profile-ordered text layout for the Pocket link (placement only, no code change).

  script   build step: copy the SDK linker script and list the hot input
           sections of src/halflife/hot_order.txt first inside .text, so code
           that runs together shares instruction-cache lines and sets. Entries
           that match nothing are ignored by the linker, so a renamed or
           removed function only loses its place.
  profile  maintenance step: rebuild hot_order.txt from qsim --profile runs
           of one ELF and that ELF's link map (call-chain clustering).
"""
import argparse
import csv
from pathlib import Path
import re
import sys

MAP_LINE = re.compile(r"^ (\.text\S*)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S.*)$")


def pattern(entry):
    """hot_order entry 'file section [offset]' -> linker input-section description."""
    name, section = entry.split()[:2]
    if not re.fullmatch(r"[\w.:+-]+", name) or not re.fullmatch(r"[\w.$-]+", section):
        raise ValueError(f"unsupported entry: {entry}")
    # LTO partitioning decides whether a static function is promoted to a
    # global .lto_priv.N symbol, so an unrelated edit can rename a hot
    # section. Either spelling names the same function: keep its place.
    base = re.sub(r"\.lto_priv\.\d+$", "", section)
    return f"*{name}({base} {base}.lto_priv.*)"


def entries(path):
    if not path or not path.is_file():
        return []
    return [line for line in (raw.split("#", 1)[0].strip() for raw in path.read_text().splitlines()) if line]


# .bss is already 16 KiB-aligned (_gpu_palookup_storage). Anchoring the data
# on that boundary costs no memory; a 32 KiB anchor (the D-cache way) would
# make every image-size step 32 KiB and the level pool has ~26 KB to spare.
PIN_WAY = 0x4000
PIN_SLACK = 0x100  # absorbs the small alignment gaps between the data sections
DATA_SECTIONS = (".rodata", ".eh_frame", ".init_array", ".fini_array", ".init", ".fini",
                 ".data", ".dynamic", ".rela.dyn")


def pin_data(text):
    """Keep read-only and initialized data at fixed D-cache positions.

    The SDK script puts .rodata at the tail of .text and .data right after
    it, so every code-size change moved all data objects relative to the
    D-cache sets (+-1% on scenes whose code did not change). Here .rodata
    gets its own output section whose address places the run .rodata ..
    .rela.dyn so that it ends about PIN_SLACK bytes below a PIN_WAY
    boundary, where .bss starts (aligned to PIN_WAY, as it already was). The gap that used
    to sit between .data and .bss moves in front of .rodata, so the image
    ends where it did and no memory is spent; the data's cache positions
    depend only on the data's own size, never on the code's.

    The expression is the section's address, not a padding section: ld
    re-evaluates section addresses on every RISC-V relaxation pass, whereas
    a '. +=' inside a section kept its pre-relaxation value. The ASSERT
    fails the link if the run ever stops ending flush against .bss.
    """
    rodata = "        *(.rodata*)\n        *(.srodata*)\n"
    eh = "    .eh_frame : {\n"
    bss = "    .bss : {\n"
    if text.count(rodata) != 1 or text.count(eh) != 1 or text.count(bss) != 1:
        raise ValueError("SDK linker script changed; review tools/link_order.py pin_data")
    text = text.replace(rodata, "")
    sizes = " + ".join(f"SIZEOF({name})" for name in DATA_SECTIONS)
    target, mask = PIN_WAY - PIN_SLACK, PIN_WAY - 1
    section = (f"    /* tools/link_order.py pin_data: the data run ends {PIN_SLACK:#x} bytes\n"
               f"     * (less alignment) below the {PIN_WAY:#x}-aligned .bss, whatever the code size. */\n"
               f"    .rodata ALIGN(64) + (({target:#x} - ((ALIGN(64) + {sizes}) & {mask:#x})) & {mask & ~63:#x}) : {{\n"
               f"        *(.rodata*)\n        PROVIDE(__small_data_start = .);  /* main() keeps the stack off its cache sets */\n"
               f"        *(.srodata*)\n        . = ALIGN(64);\n    }} > SDRAM\n\n")
    text = text.replace(eh, section + eh)
    text = text.replace(bss, f"    .bss ALIGN({PIN_WAY:#x}) : {{\n")
    end_marker = "    __bss_end = .;\n"
    check = (f"    ASSERT(ADDR(.bss) - (ADDR(.data) + SIZEOF(.data)) <= {2 * PIN_SLACK:#x},\n"
             f"           \"tools/link_order.py pin_data: data no longer ends flush against .bss\")\n")
    if text.count("    } > SDRAM\n\n    /* BRAM hot code") == 1:
        text = text.replace("    } > SDRAM\n\n    /* BRAM hot code", "    } > SDRAM\n" + check + "\n    /* BRAM hot code", 1)
    else:
        raise ValueError("SDK linker script changed; review tools/link_order.py pin_data ASSERT")
    return text


def gcov_info(text):
    """Layout of a PGO training build (src/halflife/port.mk PGO=generate).

    GCC puts one pointer per instrumented unit in .gcov_info and nothing
    references them, so they are kept here and bounded for
    src/halflife/platform/pgo_dump.c, inside .text ahead of the pinned data
    run. Instrumented OF_FASTTEXT code no longer fits the BRAM, so it joins
    .text as well: placement only, which the counters do not see.
    """
    every = "        *(.text*)\n"
    if text.count(every) != 1:
        raise ValueError("SDK linker script changed; review tools/link_order.py gcov_info")
    return text.replace(every, "        *(.app_fasttext*)\n        *(.app_fastrodata*)\n" + every +
                        "        . = ALIGN(4);\n        __gcov_info_start = .;\n"
                        "        KEEP(*(.gcov_info))\n        __gcov_info_end = .;\n")


def script(args):
    text = args.sdk_script.read_text()
    # An entry with an offset gets this place in .text. The offsets leave a few
    # spare bytes behind each function, so a function that grows a little (an
    # edit, or a call the linker could not shorten) does not move the others to
    # other cache sets. MAX: an entry never moves back into the one before it.
    hot = ""
    for e in entries(args.order):
        at = e.split()[2:]
        place = f"MAX(., {int(at[0], 16):#x})" if at else "."
        hot += f"        . = ALIGN({place}, 16); {pattern(e)}\n"
    anchor = "        *(.text.start)\n"
    if text.count(anchor) != 1:
        raise ValueError("SDK linker script changed; review tools/link_order.py")
    text = text.replace(anchor, anchor + hot)
    if "MAX(" in hot:
        # ld shortens calls before the places take effect, while the functions
        # still lie closer together. It keeps the alignment of the output
        # section in reserve: with 4 KB it never picks the jumps that reach
        # only 2 KB, which could not reach their target any more later.
        head = "    .text : {\n"
        if text.count(head) != 1:
            raise ValueError("SDK linker script changed; review tools/link_order.py")
        text = text.replace(head, "    .text : ALIGN(0x1000) {\n")
    if args.gcov_info:
        text = gcov_info(text)
    text = pin_data(text)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(text)


def read_map(path):
    lines = path.read_text(errors="replace").splitlines()
    start = next(i for i, line in enumerate(lines) if line.startswith("Linker script and memory map"))
    joined, i = [], start
    while i < len(lines):
        line = lines[i]
        if re.fullmatch(r" \.text\S*", line) and i + 1 < len(lines) and lines[i + 1].startswith("  "):
            line = line + " " + lines[i + 1].strip()
            i += 1
        joined.append(line)
        i += 1
    sections = []
    for line in joined:
        match = MAP_LINE.match(line)
        if not match:
            continue
        addr, size = int(match[2], 16), int(match[3], 16)
        if addr < 0x10000000 or not size:
            continue
        origin = match[4].strip()
        member = re.fullmatch(r".*?([^/]+\.a)\(([^)]+)\)", origin)
        name = f"{member[1]}:{member[2]}" if member else origin.rsplit("/", 1)[-1]
        sections.append((addr, size, name, match[1]))
    sections.sort()
    return sections


def profile(args):
    sections = read_map(args.map)
    starts = [s[0] for s in sections]
    import bisect

    def section_of(addr):
        i = bisect.bisect_right(starts, addr) - 1
        if i < 0 or addr >= sections[i][0] + sections[i][1]:
            return None
        return i

    weight, size, calls = {}, {}, {}
    for spec in args.runs:
        run, _, scale = spec.partition("=")
        scale = float(scale or 1)
        rows = list(csv.DictReader(open(Path(run) / "profile.tsv"), delimiter="\t"))
        total = sum(int(r["self_cycles"]) for r in rows) or 1
        by_name = {}
        for r in rows:
            by_name.setdefault(r["function"], []).append(r)
        for r in rows:
            sec = section_of(int(r["addr"], 16))
            if sec is None or not int(r["self_insns"]):
                continue
            weight[sec] = weight.get(sec, 0.0) + scale * int(r["self_cycles"]) / total
        ncalls = sum(int(r["calls"]) for r in csv.DictReader(open(Path(run) / "profile_calls.tsv"), delimiter="\t")) or 1
        for r in csv.DictReader(open(Path(run) / "profile_calls.tsv"), delimiter="\t"):
            a, b = by_name.get(r["caller"], []), by_name.get(r["callee"], [])
            if len(a) != 1 or len(b) != 1:
                continue
            sa, sb = section_of(int(a[0]["addr"], 16)), section_of(int(b[0]["addr"], 16))
            if sa is None or sb is None or sa == sb:
                continue
            calls[(sa, sb)] = calls.get((sa, sb), 0.0) + scale * int(r["calls"]) / ncalls
    hot = [s for s in weight if not re.match(r"\.text\.(unlikely|startup|exit)", sections[s][3])]
    for s in hot:
        size[s] = sections[s][1]
    # Call-chain clustering (C3): hottest first, append each function's
    # cluster to the cluster of its heaviest caller while it stays small.
    cluster = {s: [s] for s in hot}
    owner = {s: s for s in hot}
    csize = dict(size)
    best_caller = {}
    for (a, b), w in calls.items():
        if a in owner and b in owner and w > best_caller.get(b, (0, None))[0]:
            best_caller[b] = (w, a)
    for s in sorted(hot, key=lambda s: -weight[s]):
        if s not in best_caller or weight[s] < args.min_weight:
            continue
        a, b = owner[best_caller[s][1]], owner[s]
        if a == b or csize[a] + csize[b] > args.cluster_bytes:
            continue
        for member in cluster[b]:
            owner[member] = a
        cluster[a] += cluster.pop(b)
        csize[a] += csize.pop(b)
    order = sorted(cluster, key=lambda c: -sum(weight[m] for m in cluster[c]) / csize[c])
    out, seen, total_bytes = [], set(), 0
    for c in order:
        if sum(weight[m] for m in cluster[c]) / csize[c] < args.min_density:
            continue
        for m in cluster[c]:
            entry = f"{sections[m][2]} {sections[m][3]}"
            if entry in seen:
                continue
            seen.add(entry)
            out.append(entry)
            total_bytes += size[m]
    header = ("# Hot text order for the Pocket link, hottest call chains first (tools/link_order.py profile).\n"
              "# <object or archive:member> <input section>; unmatched entries are ignored.\n")
    args.out.write_text(header + "\n".join(out) + "\n")
    print(f"{len(out)} sections, {total_bytes} bytes", file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    s = sub.add_parser("script")
    s.add_argument("--sdk-script", type=Path, required=True)
    s.add_argument("--order", type=Path)
    s.add_argument("--out", type=Path, required=True)
    s.add_argument("--gcov-info", action="store_true", help="keep and bound .gcov_info (PGO training build)")
    s.set_defaults(run=script)
    p = sub.add_parser("profile")
    p.add_argument("--map", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--cluster-bytes", type=int, default=32768)
    p.add_argument("--min-weight", type=float, default=0.0)
    p.add_argument("--min-density", type=float, default=0.0)
    p.add_argument("runs", nargs="+", help="qsim profile run directory, optionally DIR=weight")
    p.set_defaults(run=profile)
    args = parser.parse_args()
    try:
        args.run(args)
    except (OSError, ValueError, StopIteration) as error:
        raise SystemExit(str(error))


if __name__ == "__main__":
    main()
