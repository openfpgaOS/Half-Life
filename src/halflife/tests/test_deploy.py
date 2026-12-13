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

    def make_package(self, fragment=False, qualified=True):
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
        if fragment:
            files["Cores/thinkelastic.halflife/os30.rbf_r"] = b"TEST ONLY: qualified FPGA fixture"
            files["Verification/fpga-sources.json"] = b'{"test_fixture": true}\n'
            files["Verification/fpga-qualification.json"] = json.dumps({
                "passed": qualified, "timing_met": qualified, "assembly_met": qualified,
                "worst_slack_ns": 0.028,
                "source_receipt_sha256": sha(files["Verification/fpga-sources.json"]),
                "bitstream_sha256": sha(files["Cores/thinkelastic.halflife/os30.rbf_r"])
            }).encode()
            # A fragment core ships with its own Make publish receipt (the
            # fragment flow's tools/record_sdk_publish.py), not the SDK's.
            bitstream = sha(files["Cores/thinkelastic.halflife/os30.rbf_r"])
            files["Verification/sdk-runtime.json"] = json.dumps({
                "runtime": dict(PINS, **{"os30.rbf_r": bitstream}),
                "core_source_receipt_sha256": sha(files["Verification/fpga-sources.json"]),
                "fpga_qualification": {"passed": True, "timing_met": True, "assembly_met": True,
                                       "memory_init_met": True, "bitstream_sha256": bitstream}}).encode()
        files["manifest.json"] = json.dumps({"fpga_fragment_extension": fragment,
            "files": {name: sha(data) for name, data in files.items()}}).encode()
        package = self.source.parent / "package.zip"
        with zipfile.ZipFile(package, "w") as archive:
            for name, data in files.items(): archive.writestr(name, data)
        return package

    def test_fragment_package_deploy_and_mixed_build_rejection(self):
        package = self.make_package(fragment=True)
        staged = self.source.parent / "staged"
        stage(package, self.source / "Assets/halflife/common", staged)
        with self.assertRaisesRegex(ValueError, "Runtime hash mismatch"):
            install(staged, self.card)
        result = install(staged, self.card, package=package)
        self.assertNotIn("README.txt", result["files"])
        self.assertEqual(install(staged, self.card, package=package)["changed_files"], [])
        (staged / "Assets/halflife/common/extras.pak").write_bytes(b"wrong build")
        with patch("deploy_pocket.shutil.copyfileobj", side_effect=AssertionError("mixed build installed")), \
             self.assertRaisesRegex(ValueError, "Staged files differ"):
            install(staged, self.card, package=package)

    def test_unqualified_fragment_package_cannot_install(self):
        package = self.make_package(fragment=True, qualified=False)
        staged = self.source.parent / "staged"
        stage(package, self.source / "Assets/halflife/common", staged)
        with self.assertRaisesRegex(ValueError, "has not passed"):
            install(staged, self.card, package=package)
        self.assertFalse((self.card / "Cores/thinkelastic.halflife").exists())

    def make_experimental_package(self, corrupt=None, offset=False, fetch=False, indexed=False):
        package = self.make_package()
        sha = lambda data: hashlib.sha256(data).hexdigest()
        encode = lambda value: json.dumps(value).encode()
        with zipfile.ZipFile(package) as archive:
            files = {name: archive.read(name) for name in archive.namelist() if name != "manifest.json"}
        files["Cores/thinkelastic.halflife/os30.rbf_r"] = b"TEST ONLY: experimental FPGA"
        files["Verification/fpga-sources.json"] = encode({"test_fixture": True, "polygon_offset": offset,
                                                        "geometry_fetch": fetch})
        if offset or fetch:
            files["Verification/qsim-source.json"] = encode({"polygon_offset": offset and corrupt != "offset-model",
                                                            "geometry_fetch": fetch and corrupt != "fetch-model",
                                                            "indexed_fetch": indexed and corrupt != "indexed-model"})
            files["Verification/fragment-offload.json"] = encode({
                "passed": True,
                "geometry_fetch_verified": fetch and corrupt != "fetch-probe",
                "indexed_fetch_verified": indexed and corrupt != "indexed-probe",
                "elf_sha256": sha(files["Assets/halflife/common/halflife.elf"]),
                "gameplay_receipt_sha256": "0" * 64 if corrupt == "offset-gameplay" else sha(files["Verification/gameplay.json"])
            })
        qualification = {"passed": False, "timing_met": False, "assembly_met": True,
                         "memory_init_met": True, "cpu_gpu_clock_mhz": 100,
                         "fit_summary": "Fitter Status : Successful", "worst_slack_ns": -1.103,
                         "source_receipt_sha256": sha(files["Verification/fpga-sources.json"])}
        files["Verification/fpga-qualification.json"] = encode(qualification)
        experiment = dict(qualification, experimental=True,
                          qualification_sha256=sha(files["Verification/fpga-qualification.json"]),
                          bitstream_sha256=sha(files["Cores/thinkelastic.halflife/os30.rbf_r"]))
        files["Verification/fpga-experiment.json"] = encode(experiment)
        files["Verification/rtl-test.json"] = b'{"passed": true}\n'
        build = {"build_completed": True, "cpu_gpu_clock_mhz": 100, "timing_closed_at_100mhz": False,
                 "indexed_fetch": indexed,
                 "experiment_receipt_sha256": sha(files["Verification/fpga-experiment.json"]),
                 "qualification_sha256": experiment["qualification_sha256"],
                 "source_receipt_sha256": experiment["source_receipt_sha256"],
                 "bitstream_sha256": experiment["bitstream_sha256"],
                 "os_sha256": PINS["os.bin"], "loader_sha256": PINS["loader.bin"],
                 "rtl_tests": {"rtl-test": {"passed": True, "sha256": sha(files["Verification/rtl-test.json"])}}}
        if fetch:
            for name in ('gpu-fetch-rtl', 'geometry-fetch-rtl'):
                files['Verification/' + name + '.json'] = b'{"passed": true}\n'
                build['rtl_tests'][name] = dict(passed=True, sha256=sha(files['Verification/' + name + '.json']))
            if corrupt == 'fetch-rtl':
                del build['rtl_tests']['geometry-fetch-rtl']
        if corrupt == "firmware":
            build["os_sha256"] = "0" * 64
        elif corrupt == "bitstream":
            files["Cores/thinkelastic.halflife/os30.rbf_r"] = b"another FPGA build"
        elif corrupt == "rtl":
            files["Verification/rtl-test.json"] = b'{"passed": false}\n'
        elif corrupt == "qualification":
            qualification["assembly_met"] = False
            files["Verification/fpga-qualification.json"] = encode(qualification)
        files["Verification/fpga-build.json"] = encode(build)
        manifest = {"fpga_fragment_extension": True, "fpga_experimental": True,
                    "fpga_polygon_offset": offset and corrupt != "offset-feature",
                    "fpga_geometry_fetch": fetch and corrupt != "fetch-feature",
                    "fpga_indexed_fetch": indexed and corrupt != "indexed-feature",
                    "cpu_gpu_clock_mhz": 100, "files": {name: sha(data) for name, data in files.items()}}
        with zipfile.ZipFile(package, "w") as archive:
            for name, data in files.items(): archive.writestr(name, data)
            archive.writestr("manifest.json", encode(manifest))
        return package

    def test_experimental_deploy_requires_explicit_selection_and_keeps_timing_failure(self):
        package = self.make_experimental_package()
        staged = self.source.parent / "staged"
        stage(package, self.source / "Assets/halflife/common", staged)
        with self.assertRaisesRegex(ValueError, "requires --experimental"):
            install(staged, self.card, package=package)
        result = install(staged, self.card, package=package, experimental=True)
        self.assertTrue(result["experimental"])
        self.assertEqual(install(staged, self.card, package=package, experimental=True)["changed_files"], [])
        self.assertEqual(self.save.read_bytes(), b"existing save must survive")
        with zipfile.ZipFile(package) as archive:
            self.assertFalse(json.loads(archive.read("Verification/fpga-qualification.json"))["timing_met"])

    def test_experimental_deploy_rejects_mixed_builds_and_stale_test_evidence(self):
        for corrupt in ("firmware", "bitstream", "rtl", "qualification"):
            with self.subTest(corrupt=corrupt), self.assertRaises(ValueError):
                package_payloads(self.make_experimental_package(corrupt), experimental=True)

    def test_experimental_flag_does_not_override_normal_failed_qualification(self):
        with self.assertRaisesRegex(ValueError, "has not passed"):
            package_payloads(self.make_package(fragment=True, qualified=False), experimental=True)

    def test_polygon_offset_requires_matching_gpu_model_and_gameplay(self):
        package_payloads(self.make_experimental_package(offset=True), experimental=True)
        for corrupt in ("offset-feature", "offset-model", "offset-gameplay"):
            with self.subTest(corrupt=corrupt), self.assertRaises(ValueError):
                package_payloads(self.make_experimental_package(corrupt, offset=True), experimental=True)

    def test_geometry_fetch_requires_matching_model_probes_and_rtl(self):
        package_payloads(self.make_experimental_package(offset=True, fetch=True), experimental=True)
        for corrupt in ('fetch-feature', 'fetch-model', 'fetch-probe', 'fetch-rtl'):
            with self.subTest(corrupt=corrupt), self.assertRaises(ValueError):
                package_payloads(self.make_experimental_package(corrupt, offset=True, fetch=True), experimental=True)

    def test_indexed_fetch_requires_engine_matching_model_and_probe(self):
        package_payloads(self.make_experimental_package(offset=True, fetch=True, indexed=True), experimental=True)
        for corrupt in ('indexed-feature', 'indexed-model', 'indexed-probe'):
            with self.subTest(corrupt=corrupt), self.assertRaises(ValueError):
                package_payloads(self.make_experimental_package(corrupt, offset=True, fetch=True, indexed=True), experimental=True)
        with self.assertRaisesRegex(ValueError, 'requires the geometry-fetch engine'):
            package_payloads(self.make_experimental_package(offset=True, indexed=True), experimental=True)

    def test_fragment_cannot_be_paired_with_another_firmware_publish(self):
        package = self.make_package(fragment=True)
        with zipfile.ZipFile(package) as archive:
            files = {name: archive.read(name) for name in archive.namelist() if name != 'manifest.json'}
        fpga = json.loads(files['Verification/fpga-qualification.json'])
        pins = dict(PINS, **{'os30.rbf_r': fpga['bitstream_sha256']})
        files['Verification/sdk-runtime.json'] = json.dumps({
            'runtime': pins, 'core_source_receipt_sha256': '0' * 64,
            'fpga_qualification': dict(fpga, memory_init_met=True)
        }).encode()
        files['manifest.json'] = json.dumps({'fpga_fragment_extension': True,
            'files': {name: hashlib.sha256(data).hexdigest() for name, data in files.items()}}).encode()
        with zipfile.ZipFile(package, 'w') as archive:
            for name, data in files.items():
                archive.writestr(name, data)
        staged = self.source.parent / 'staged'
        stage(package, self.source / 'Assets/halflife/common', staged)
        with self.assertRaisesRegex(ValueError, 'from different builds'):
            install(staged, self.card, package=package)
        self.assertFalse((self.card / 'Cores/thinkelastic.halflife').exists())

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

    def test_unexpected_platform_prefix_is_rejected(self):
        (self.source / "Platforms/halflife.json.unrelated").write_text("unrelated")
        with self.assertRaisesRegex(ValueError, "Unexpected deployment payload"):
            install(self.source, self.card)
