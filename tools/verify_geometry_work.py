#!/usr/bin/env python3
"""Qualify exact clipping, trace initialization and audio bookkeeping changes."""
import verify_render_work as checks


def main():
    checks.RUN = checks.ROOT / 'build/geometry-20261020'
    checks.BASE = checks.ROOT / 'build/render-20261020/final-measurements'
    checks.VERSION = '0.4.21-dev'
    checks.OUTPUT = checks.ROOT / 'build/perf-geometry-work'
    checks.PERFORMANCE_ACCEPTANCE = dict(
        target_reduction_percent=0.5, targets=['lobby', 'reception'],
        maximum_regression_percent=0.5)
    checks.NATIVE_TOKENS += ('Clipped projection: 100000 polygons exact',
                             'Trace setup: 200000 exact initializers',
                             'Xash audio: native stream, ring wraps, partial writes')
    checks.main()


if __name__ == '__main__':
    main()
