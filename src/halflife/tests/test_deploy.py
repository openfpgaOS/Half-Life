import os
import hashlib
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
import zipfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from deploy_pocket import install, package_payloads
from bootstrap import PINS, runtime_receipt
from stage_pocket import stage

GAME_ELF = ROOT / "build/halflife-gpu.elf"

@unittest.skipUnless(GAME_ELF.is_file(), "run make build first")
class DeploymentTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        self.source, self.card = root / "source", root / "card"
        shutil.copytree(ROOT / "dist/halflife", self.source)
        common = self.source / "Assets/halflife/common"
        for name in PINS:
            shutil.copy2(ROOT / "runtime/pocket" / name,
                         (common if name == "os.bin" else self.source / "Cores/thinkelastic.halflife") / name)
        shutil.copy2(GAME_ELF, common / "halflife.elf")
        for name in ("hlvalve.pak", "extras.pak"):
            (common / name).write_bytes(b"fixture game data")
        (self.card / "Cores/another-core").mkdir(parents=True)
        (self.card / "Assets/halflife/common").mkdir(parents=True)
        self.save = self.card / "Assets/halflife/common/halflife_0.sav"
        self.save.write_bytes(b"existing save must survive")
        self.other = self.card / "Cores/another-core/core.json"
        self.other.write_bytes(b"another core must survive")
        self.sync = patch("deploy_pocket.os.sync")
        self.sync_mock = self.sync.start()
        self.addCleanup(self.sync.stop)

    def test_install_readback_idempotent_and_preserves_saves(self):
        result = install(self.source, self.card)
        self.assertTrue(result["deployed"])
        self.assertGreater(len(result["changed_files"]), 10)
        before = {p.relative_to(self.card): (p.stat().st_ino, p.stat().st_mtime_ns)
                  for p in self.card.rglob("*") if p.is_file()}
        # Reassembly can touch every source timestamp without changing bytes.
        for p in self.source.rglob("*"):
            if p.is_file(): os.utime(p, (1_700_000_000, 1_700_000_000))
        self.sync_mock.reset_mock()
        with patch("deploy_pocket.shutil.copyfileobj", side_effect=AssertionError("unchanged file copied")):
            repeat = install(self.source, self.card)
        self.assertEqual(repeat["changed_files"], [])
        self.assertEqual(repeat["copied_bytes"], 0)
        self.sync_mock.assert_not_called()
        self.assertEqual(before, {p.relative_to(self.card): (p.stat().st_ino, p.stat().st_mtime_ns)
                                  for p in self.card.rglob("*") if p.is_file()})
        self.assertEqual(self.save.read_bytes(), b"existing save must survive")
        self.assertEqual(self.other.read_bytes(), b"another core must survive")

    def test_only_missing_or_changed_contents_are_copied(self):
        install(self.source, self.card)
        changed = "Assets/halflife/common/extras.pak"
        missing = "Cores/thinkelastic.halflife/input.json"
        truncated = "Assets/halflife/common/hlvalve.pak"
        dest = self.card / changed
        original = dest.stat()
        data = dest.read_bytes()
        dest.write_bytes(bytes([data[0] ^ 1]) + data[1:])
        os.utime(dest, ns=(original.st_atime_ns, original.st_mtime_ns))
        (self.card / missing).unlink()
        (self.card / truncated).write_bytes(b"truncated")
        with patch("deploy_pocket.shutil.copyfileobj", wraps=shutil.copyfileobj) as copy:
            result = install(self.source, self.card)
        self.assertEqual(set(result["changed_files"]), {changed, missing, truncated})
        self.assertEqual(copy.call_count, 3)
        self.assertEqual(result["unverified_files"], [])
        self.assertEqual(dest.read_bytes(), (self.source / changed).read_bytes())
        self.assertEqual((self.card / truncated).read_bytes(), (self.source / truncated).read_bytes())

    def test_existing_game_archive_is_not_read(self):
        install(self.source, self.card)
        name = "Assets/halflife/common/hlvalve.pak"
        archive = self.card / name
        # Deliberately different contents of equal size: routine deployment
        # trusts the existing archive, including when a package is supplied.
        archive.write_bytes(b"x" * archive.stat().st_size)
        package = self.make_package()
        original_open = Path.open
        def open_without_archive(path, *args, **kwargs):
            if path == archive:
                raise AssertionError("existing game archive was opened")
            return original_open(path, *args, **kwargs)
        with patch.object(Path, "open", open_without_archive):
            for dry_run in (True, False):
                result = install(self.source, self.card, package=package, dry_run=dry_run)
                self.assertEqual(result["changed_files"], [])
                self.assertEqual(result["unverified_files"], [name])

    def test_explicit_game_archive_check_repairs_equal_size_corruption(self):
        install(self.source, self.card)
        name = "Assets/halflife/common/hlvalve.pak"
        archive = self.card / name
        archive.write_bytes(b"x" * archive.stat().st_size)
        result = install(self.source, self.card, verify_game_data=True)
        self.assertEqual(result["changed_files"], [name])
        self.assertEqual(result["unverified_files"], [])
        self.assertEqual(archive.read_bytes(), (self.source / name).read_bytes())

    def test_dry_run_on_readonly_card_writes_nothing(self):
        fs = list(os.statvfs(self.card))
        fs[8] |= os.ST_RDONLY
        with patch("deploy_pocket.os.statvfs", return_value=os.statvfs_result(fs)), \
             patch("deploy_pocket.shutil.copyfileobj", side_effect=AssertionError("dry run copied")):
            result = install(self.source, self.card, dry_run=True)
        self.assertFalse(result["deployed"])
        self.assertEqual(result["copied_bytes"], 0)
        self.assertGreater(result["pending_bytes"], 0)
        self.assertFalse((self.card / "Cores/thinkelastic.halflife").exists())

    def make_package(self):
        sha = lambda data: hashlib.sha256(data).hexdigest()
        files = {p.relative_to(self.source).as_posix(): p.read_bytes()
                 for p in self.source.rglob("*") if p.is_file() and p.name != "hlvalve.pak"}
        common = "Assets/halflife/common/"
        files["README.txt"] = b"Test package; no real game data.\n"
        if runtime_receipt() is not None:
            files["Verification/sdk-runtime.json"] = runtime_receipt().read_bytes()
        files["Verification/gameplay.json"] = json.dumps({
            "passed": True, "elf_sha256": sha(files[common + "halflife.elf"]),
            "assets": {"hlvalve.pak": sha((self.source / common / "hlvalve.pak").read_bytes())}
        }).encode()
        files["manifest.json"] = json.dumps({
            "files": {name: sha(data) for name, data in files.items()}}).encode()
        package = self.source.parent / "package.zip"
        with zipfile.ZipFile(package, "w") as archive:
            for name, data in files.items(): archive.writestr(name, data)
        return package

    def test_package_deploy_and_mixed_build_rejection(self):
        package = self.make_package()
        staged = self.source.parent / "staged"
        stage(package, self.source / "Assets/halflife/common", staged)
        result = install(staged, self.card, package=package)
        self.assertNotIn("README.txt", result["files"])
        self.assertEqual(install(staged, self.card, package=package)["changed_files"], [])
        (staged / "Assets/halflife/common/extras.pak").write_bytes(b"wrong build")
        with patch("deploy_pocket.shutil.copyfileobj", side_effect=AssertionError("mixed build installed")), \
             self.assertRaisesRegex(ValueError, "Staged files differ"):
            install(staged, self.card, package=package)

    def test_staging_also_skips_unchanged_payloads_and_game_data(self):
        package = self.make_package()
        staged = self.source.parent / "staged"
        data_dir = self.source / "Assets/halflife/common"
        stage(package, data_dir, staged)
        with patch("stage_pocket.shutil.copyfile", side_effect=AssertionError("game data recopied")), \
             patch("stage_pocket.Path.write_bytes", side_effect=AssertionError("unchanged stage rewritten")):
            self.assertEqual(stage(package, data_dir, staged)["changed_files"], [])
        (data_dir / "extras.pak").write_bytes(b"updated test UI")
        package = self.make_package()
        result = stage(package, data_dir, staged)
        self.assertEqual(result["changed_files"], ["Assets/halflife/common/extras.pak"])

    def test_readonly_reports_failure_without_writing(self):
        fs = os.statvfs(self.card)
        fields = list(fs)
        fields[8] |= os.ST_RDONLY
        with patch("deploy_pocket.os.statvfs", return_value=os.statvfs_result(fields)):
            with self.assertRaisesRegex(PermissionError, "read-only"):
                install(self.source, self.card)
        self.assertFalse((self.card / "Cores/thinkelastic.halflife").exists())

    def test_missing_asset_or_bad_runtime_cannot_install(self):
        (self.source / "Assets/halflife/common/hlvalve.pak").unlink()
        with self.assertRaisesRegex(ValueError, "Incomplete"):
            install(self.source, self.card)
        self.assertFalse((self.card / "Cores/thinkelastic.halflife").exists())

    def test_save_payload_is_rejected_before_any_write(self):
        (self.source / "Assets/halflife/common/halflife_0.sav").write_bytes(b"wrong save")
        with self.assertRaisesRegex(ValueError, "Unexpected deployment payload"):
            install(self.source, self.card)
        self.assertEqual(self.save.read_bytes(), b"existing save must survive")

    def test_platform_image_is_installed(self):
        image = "Platforms/_images/halflife.bin"
        self.assertIn(image, install(self.source, self.card)["changed_files"])
        self.assertEqual((self.card / image).read_bytes(), (self.source / image).read_bytes())

    def test_unexpected_platform_prefix_is_rejected(self):
        (self.source / "Platforms/halflife.json.unrelated").write_text("unrelated")
        with self.assertRaisesRegex(ValueError, "Unexpected deployment payload"):
            install(self.source, self.card)
