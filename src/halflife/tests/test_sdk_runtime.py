import hashlib
import json
import shutil
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'tools'))
from bootstrap import BASE_PINS, FPGA_PUBLISH, SDK_RUNTIME, runtime_pins, runtime_receipt, verify_runtime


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


class SDKRuntimeReceiptTests(unittest.TestCase):
    """The release runtime is the unmodified SDK set (src/halflife/vendor/sdk-runtime.json)."""
    ROOT = Path(__file__).resolve().parents[3]

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        shutil.copytree(self.ROOT / 'runtime', self.root / 'runtime')
        (self.root / 'src/halflife/vendor').mkdir(parents=True)
        self.receipt = json.loads((self.ROOT / SDK_RUNTIME).read_text())
        self.write()

    def write(self):
        (self.root / SDK_RUNTIME).write_text(json.dumps(self.receipt))

    def test_repository_runtime_matches_its_receipt(self):
        verify_runtime(self.ROOT)
        self.assertEqual(runtime_pins(self.ROOT), self.receipt['runtime'])
        self.assertEqual(runtime_receipt(self.ROOT), self.ROOT / SDK_RUNTIME)

    def test_fpga_publish_takes_precedence(self):
        publish = {'runtime': dict(self.receipt['runtime'], **{'os30.rbf_r': '1' * 64}),
                   'fpga_qualification': {'passed': True, 'timing_met': True, 'assembly_met': True,
                                          'memory_init_met': True, 'bitstream_sha256': '1' * 64}}
        (self.root / FPGA_PUBLISH).write_text(json.dumps(publish))
        self.assertEqual(runtime_pins(self.root)['os30.rbf_r'], '1' * 64)
        with self.assertRaisesRegex(ValueError, 'runtime hash mismatch: os30.rbf_r'):
            verify_runtime(self.root)

    def test_other_sdk_image_rejected(self):
        (self.root / 'runtime/pocket/os30.rbf_r').write_bytes(b'an image from another SDK')
        with self.assertRaisesRegex(ValueError, 'runtime hash mismatch: os30.rbf_r'):
            verify_runtime(self.root)

    def test_receipt_without_clean_timing_or_pins_rejected(self):
        self.receipt['core']['timing']['all_checks_pass'] = False
        self.write()
        with self.assertRaisesRegex(ValueError, 'timing-clean'):
            runtime_pins(self.root)
        self.receipt['core']['timing']['all_checks_pass'] = True
        del self.receipt['runtime']['loader.bin']
        self.write()
        with self.assertRaisesRegex(ValueError, 'Invalid SDK runtime receipt'):
            runtime_pins(self.root)
