#!/usr/bin/env python3
"""Replay changed audio-comparison frames for inspection of mouth animation.

Checks exact replay against each recorded frame hash and records pixel bounds.
It does not assert that a visual difference is acceptable; inspect the PNGs.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import csv
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
from PIL import Image, ImageChops
from measure_cpu_workloads import CASES, ROOT


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def rows(path):
    with path.open() as stream:
        return list(csv.DictReader(stream))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('measurements', type=Path)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    source, out = args.measurements.resolve(), args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    report = json.loads((source / 'verification.json').read_text())
    assert report['passed']
    comparisons, tasks = [], []
    for comparison in report['comparisons']:
        if comparison['before'] != 'software':
            continue
        case = comparison['case']
        before, after = (rows(source / mode / case / 'full/frames.csv')
                         for mode in ('software', 'hardware'))
        changed = [i for i, (a, b) in enumerate(zip(before, after))
                   if any(a[k] != b[k] for k in ('hash_px', 'hash_z', 'gpu_pixels', 'gpu_cmd_words'))]
        if not changed:
            continue
        comparisons.append((case, changed, before, after))
        for mode in ('software', 'hardware'):
            tasks.append((case, mode, max(changed) + 1))

    def replay(task):
        case, mode, count = task
        folder = out / mode / case
        folder.mkdir(parents=True)
        nv = folder / 'nv'
        if CASES[case].get('nv'):
            shutil.copytree(ROOT / CASES[case]['nv'], nv)
        else:
            nv.mkdir()
        command = json.loads((source / mode / case / 'window.json').read_text())['commands'][0]
        for option, value in (('--out', str(folder)), ('--nv-dir', str(nv)),
                              ('--frames', str(count)), ('--ppm-every', '1')):
            command[command.index(option) + 1] = value
        with (folder / 'runner.log').open('w') as log:
            subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=400)
        actual = rows(folder / 'frames.csv')
        expected = rows(source / mode / case / 'full/frames.csv')[:count]
        assert len(actual) == len(expected)
        assert all(all(a[k] == b[k] for k in ('hash_px', 'hash_z', 'gpu_pixels', 'gpu_cmd_words'))
                   for a, b in zip(actual, expected))
        return folder

    with ThreadPoolExecutor(max_workers=2) as pool:
        list(pool.map(replay, tasks))
    evidence = []
    for case, changed, before, after in comparisons:
        images = {mode: sorted((out / mode / case / 'ppm').glob('*.ppm'))
                  for mode in ('software', 'hardware')}
        for frame in changed:
            a, b = (Image.open(images[mode][frame]).convert('RGB') for mode in ('software', 'hardware'))
            delta = ImageChops.difference(a, b)
            changed_pixels = sum(x != y for x, y in zip(a.getdata(), b.getdata()))
            captures = {}
            for mode, im in (('software', a), ('hardware', b)):
                path = out / f'{case}-{frame}-{mode}.png'
                im.save(path)
                captures[str(path)] = sha(path)
            evidence.append(dict(case=case, frame=frame, changed_pixels=changed_pixels,
                bounding_box=delta.getbbox(), depth_hash_changed=before[frame]['hash_z'] != after[frame]['hash_z'],
                captures=captures))
    result = dict(passed=True, meaning='Exact replay verified; visual differences require inspection',
        elf_sha256=report['elf_sha256'], measurements_sha256=sha(source / 'verification.json'),
        tool_sha256=sha(Path(__file__)), frames=evidence)
    (out / 'verification.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(evidence, indent=2))


if __name__ == '__main__':
    main()
