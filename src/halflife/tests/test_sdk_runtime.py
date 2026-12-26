import hashlib
import json
import shutil
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'tools'))
from bootstrap import BASE_PINS, SDK_RUNTIME, runtime_pins, runtime_receipt, verify_runtime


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
        receipt = {'kind': 'openfpgaSDK runtime', 'runtime': self.pins, 'sdk': {'commit': 'sdk'},
                   'core': {'commit': 'core', 'timing': {'all_checks_pass': True}}}
        (self.root / SDK_RUNTIME).write_text(json.dumps(receipt))

    def test_matched_runtime_is_accepted(self):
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

    def test_other_sdk_image_rejected(self):
        (self.root / 'runtime/pocket/os30.rbf_r').write_bytes(b'an image from another SDK')
        with self.assertRaisesRegex(ValueError, 'runtime hash mismatch: os30.rbf_r'):
            verify_runtime(self.root)

    def test_receipt_without_clean_timing_or_pins_rejected(self):
        unsigned = {'all_checks_pass': False, 'internal_checks_pass': True, 'unsigned_paths': 'SDRAM pins: device test'}
        for timing in ({'all_checks_pass': False}, dict(unsigned, unsigned_paths=''), dict(unsigned, internal_checks_pass=False)):
            self.receipt['core']['timing'] = timing
            self.write()
            with self.assertRaisesRegex(ValueError, 'timing-clean'):
                runtime_pins(self.root)
        self.receipt['core']['timing'] = unsigned
        self.write()
        runtime_pins(self.root)
        del self.receipt['runtime']['loader.bin']
        self.write()
        with self.assertRaisesRegex(ValueError, 'Invalid SDK runtime receipt'):
            runtime_pins(self.root)
