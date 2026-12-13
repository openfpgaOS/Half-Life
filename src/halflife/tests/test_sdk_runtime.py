import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'tools'))
from bootstrap import BASE_PINS, runtime_pins, verify_runtime


class SDKRuntimeTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        (self.root / 'runtime/pocket').mkdir(parents=True)
        (self.root / 'src/halflife/vendor').mkdir(parents=True)
        self.pins = {}
        manifest = []
        for name in BASE_PINS:
            data = ('Test runtime ' + name).encode()
            (self.root / 'runtime/pocket' / name).write_bytes(data)
            self.pins[name] = hashlib.sha256(data).hexdigest()
            manifest.append(hashlib.md5(data).hexdigest() + '  ./pocket/' + name)
        (self.root / 'runtime/MANIFEST').write_text('\n'.join(manifest) + '\n')
        self.publish = {'runtime': self.pins, 'fpga_qualification': {
            'passed': True, 'timing_met': True, 'assembly_met': True, 'memory_init_met': True,
            'bitstream_sha256': self.pins['os30.rbf_r']}}
        self.write_publish()

    def write_publish(self):
        (self.root / 'src/halflife/vendor/sdk-publish.json').write_text(json.dumps(self.publish))

    def test_matched_make_publish_is_accepted(self):
        verify_runtime(self.root)
        self.assertEqual(runtime_pins(self.root), self.pins)

    def test_mixed_os_rejected_even_if_manifest_is_rewritten(self):
        data = b'OS from a different build'
        (self.root / 'runtime/pocket/os.bin').write_bytes(data)
        path = self.root / 'runtime/MANIFEST'
        path.write_text(path.read_text().replace(
            hashlib.md5(b'Test runtime os.bin').hexdigest(), hashlib.md5(data).hexdigest()))
        with self.assertRaisesRegex(ValueError, 'runtime hash mismatch: os.bin'):
            verify_runtime(self.root)

    def test_missing_publish_manifest_entry_rejected(self):
        path = self.root / 'runtime/MANIFEST'
        path.write_text('\n'.join(v for v in path.read_text().splitlines() if not v.endswith('/loader.bin')))
        with self.assertRaisesRegex(ValueError, 'publish manifest mismatch: loader.bin'):
            verify_runtime(self.root)

    def test_unqualified_or_different_fpga_rejected(self):
        for field, value in (('memory_init_met', False), ('bitstream_sha256', '0' * 64)):
            original = self.publish['fpga_qualification'][field]
            self.publish['fpga_qualification'][field] = value
            self.write_publish()
            with self.assertRaisesRegex(ValueError, 'not qualified'):
                verify_runtime(self.root)
            self.publish['fpga_qualification'][field] = original
