#!/usr/bin/env python3
"""Replay changed before/after workload frames and collect visual evidence.

Passing means the captures reproduce recorded pixels, not that their visual
differences are acceptable. Review the images before accepting a release.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import csv
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
from PIL import Image, ImageChops, ImageDraw
from measure_cpu_workloads import CASES, ROOT


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def rows(path):
    with path.open() as stream:
        return list(csv.DictReader(stream))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('before', 'after', 'out'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--jobs', type=int, default=2)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    sources = dict(before=args.before.resolve(), after=args.after.resolve())
    tasks, comparisons, evidence = [], [], []
    for case in CASES:
        paths = {k: p / 'hardware' / case for k, p in sources.items()}
        if not all((p / 'window.json').is_file() for p in paths.values()):
            continue
        frames = {k: rows(p / 'full/frames.csv') for k, p in paths.items()}
        assert len(frames['before']) == len(frames['after'])
        changed = [i for i, (a, b) in enumerate(zip(frames['before'], frames['after']))
                   if any(a[k] != b[k] for k in ('hash_px', 'hash_z', 'gpu_pixels'))]
        if changed:
            comparisons.append((case, changed, frames))
            tasks.extend((case, mode, paths[mode], max(changed) + 1) for mode in sources)

    def replay(task):
        case, mode, source, count = task
        folder = out / mode / case
        folder.mkdir(parents=True)
        nv = folder / 'nv'
        if CASES[case].get('nv'):
            shutil.copytree(ROOT / CASES[case]['nv'], nv)
        else:
            nv.mkdir()
        command = json.loads((source / 'window.json').read_text())['commands'][0]
        for option, value in (('--out', str(folder)), ('--nv-dir', str(nv)),
                              ('--frames', str(count)), ('--ppm-every', '1')):
            command[command.index(option) + 1] = value
        with (folder / 'runner.log').open('w') as log:
            subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=600)
        actual = rows(folder / 'frames.csv')
        expected = rows(source / 'full/frames.csv')[:count]
        assert len(actual) == len(expected)
        assert all(all(a[k] == b[k] for k in ('hash_px', 'hash_z', 'gpu_pixels', 'gpu_cmd_words'))
                   for a, b in zip(actual, expected)), (case, mode)

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        list(pool.map(replay, tasks))
    contacts = {}
    for case, changed, frames in comparisons:
        strips = []
        for frame in changed:
            images = {mode: Image.open(out / mode / case / 'ppm' / f'frame_{frame:05d}.ppm').convert('RGB')
                      for mode in sources}
            a, b = images['before'], images['after']
            delta = ImageChops.difference(a, b)
            count = sum(x != y for x, y in zip(a.getdata(), b.getdata()))
            box = delta.getbbox()
            captures = {}
            for mode, im in images.items():
                path = out / f'{case}-{frame}-{mode}.png'
                im.save(path)
                captures[str(path)] = sha(path)
            evidence.append(dict(case=case, frame=frame, changed_pixels=count, bounding_box=box,
                depth_hash_changed=frames['before'][frame]['hash_z'] != frames['after'][frame]['hash_z'],
                gpu_pixels_changed=frames['before'][frame]['gpu_pixels'] != frames['after'][frame]['gpu_pixels'],
                captures=captures))
            if box:
                box = (max(0, box[0]-8), max(0, box[1]-8), min(a.width, box[2]+8), min(a.height, box[3]+8))
                width, height = box[2]-box[0], box[3]-box[1]
                strip = Image.new('RGB', (max(400, width * 2 + 8), height + 20), '#222222')
                ImageDraw.Draw(strip).text((4, 3), f'{case} frame {frame}: {count} pixels; before | after', fill='white')
                strip.paste(a.crop(box), (0, 20)); strip.paste(b.crop(box), (width+8, 20))
                strips.append(strip)
        if strips:
            sheet = Image.new('RGB', (max(s.width for s in strips), sum(s.height for s in strips)), '#222222')
            y = 0
            for strip in strips:
                sheet.paste(strip, (0, y)); y += strip.height
            path = out / (case + '-comparison.png')
            sheet.save(path); contacts[str(path)] = sha(path)
    result = dict(passed=True, meaning='Exact replay verified; visual differences require inspection',
        elf_sha256=sha(sources['after'] / 'halflife.elf'),
        baseline_elf_sha256=sha(sources['before'] / 'halflife.elf'),
        measurements_sha256={str(p / 'verification.json'): sha(p / 'verification.json') for p in sources.values()},
        tool_sha256=sha(Path(__file__)), frames=evidence, contact_sheets=contacts)
    (out / 'verification.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({k: v for k, v in result.items() if k != 'frames'}, indent=2))
    print(f'{len(evidence)} changed frames; maximum {max((r["changed_pixels"] for r in evidence), default=0)} RGB pixels')


if __name__ == '__main__':
    main()
