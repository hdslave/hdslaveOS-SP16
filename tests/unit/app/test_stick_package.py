#!/usr/bin/env python3
"""Check reproducibility, contents, and input validation of the stick package."""
import hashlib
import io
import os
import pathlib
import re
import stat
import struct
import subprocess
import tempfile
import unittest
import zipfile

ROOT = pathlib.Path(os.environ.get("APP_SOURCE_DIR", pathlib.Path(__file__).resolve().parents[3]))
CMAKE = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
NAME, VERSION = re.search(r"^project\((\S+) VERSION (\S+)", CMAKE, re.M).groups()
DISPLAY = re.search(r'^set\(APP_DISPLAY_NAME "([^"]+)"\)$', CMAKE, re.M)[1]
APP_ID = re.search(r'^set\(APP_INFO_ID "([^"]+)"\)$', CMAKE, re.M)[1]
ZIP_NAME = f"{NAME}-{VERSION}-stick.zip"
SUM_NAME = f"{NAME}-{VERSION}.sha256"
DOCS = f"{NAME}-data/{NAME}-docs"
BOOT_IMAGE = "autoexec.bin"
BOOT_ZIP = "test-bootmenu.zip"
BOOT_SOURCE = "test-bootmenu-source.tar.gz"


def app_elf(version=VERSION, app_id=APP_ID, machine=40, flags=0x05000200, elf_type=2, capability=b"FRM1"):
    """Create a minimal ARM ELF with the app-info note the package checks. The four capability bytes after the
    128-byte header are the first-frame flag the VHS boot menu looks for."""
    desc = (b"AINF" + struct.pack("<HH", 1, 128 + len(capability)) + DISPLAY.encode().ljust(48, b"\0")
            + version.encode().ljust(24, b"\0") + app_id.encode().ljust(40, b"\0")
            + struct.pack("<HHI", 16, 16, 1) + capability + bytes(16 * 16 * 4))
    note = struct.pack("<III", 8, len(desc), 1) + b"APPINFO\0" + desc
    elf = b"\x7fELF" + bytes([1, 1, 1, 0]) + bytes(8)
    elf += struct.pack("<HHIIIIIHHHHHH", elf_type, machine, 1, 0, 52, 0, flags, 52, 32, 1, 0, 0, 0)
    header = struct.pack("<8I", 4, 84, 0, 0, len(note), len(note), 4, 4)
    return elf + header + note


class PackageTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = pathlib.Path(temp.name)
        self.app = self.root / "app"
        self.output = self.root / "package"
        self.pins = self.root / "pins.tsv"
        self.asset = self.root / "test-release.zip"
        self.clap = app_elf(elf_type=3)
        self.license_path = "Plugins/Test-docs/licenses/LICENSE-hdslave-plugin.txt"
        self.license_text = (ROOT / "LICENSE-hdslave-plugins.txt").read_bytes()
        self.boot_pin = self.root / "bootmenu.tsv"
        self.boot_image = bytes(range(256)) * 4
        self.boot_source = b"boot menu source archive"
        self.env = {**os.environ, "PACKAGE_DIR": str(self.output), "SOURCE_DATE_EPOCH": "1767225600",
                    "PLUGINS_FROM": str(self.root), "PINS": str(self.pins), "OFFLINE": "1",
                    "BOOTMENU_FROM": str(self.root), "BOOTMENU_PIN": str(self.boot_pin), "SP16_RELEASE_SUFFIX": ""}
        self.env.pop("GITHUB_REPOSITORY", None)
        self.env.pop("GITHUB_REF", None)
        self.env.pop("GITHUB_SHA", None)
        self.set_release()
        self.set_bootmenu()

    def set_bootmenu(self, files=None, app_name=DISPLAY, app_id=APP_ID, pinned_image=None, asset=BOOT_ZIP):
        """Write a boot-menu release ZIP, its source archive and the pin naming both."""
        files = [(BOOT_IMAGE, self.boot_image), ("VHS-BOOTMENU.txt", b"notes")] if files is None else files
        with io.BytesIO() as stream:
            with zipfile.ZipFile(stream, "w") as archive:
                for name, data in files:
                    archive.writestr(name, data)
            body = stream.getvalue()
        (self.root / asset).write_bytes(body)
        (self.root / BOOT_SOURCE).write_bytes(self.boot_source)
        image = self.boot_image if pinned_image is None else pinned_image
        self.boot_pin.write_text("\t".join([
            "9.9.9-test", "owner/menu", "v9", asset, hashlib.sha256(body).hexdigest(),
            hashlib.sha256(image).hexdigest(), BOOT_SOURCE, hashlib.sha256(self.boot_source).hexdigest(),
            app_name, app_id]) + "\n")

    def set_release(self, extra=(), license=True, clap_path="Plugins/Test.clap", docs_folder="", docs_root="Plugins",
                    licenses_sha256=None):
        contents = [(clap_path, self.clap), (f"{docs_root}/Test-docs/README.md", b"Plug-in instructions")]
        if license:
            contents.append((docs_root + self.license_path[len("Plugins"):], self.license_text))
        with io.BytesIO() as stream:
            with zipfile.ZipFile(stream, "w") as archive:
                for name, data in [*contents, *extra]:
                    archive.writestr(name, data)
            body = stream.getvalue()
        self.asset.write_bytes(body)
        fields = ["Test", "1.0", "owner/test", "v1.0", self.asset.name,
                  hashlib.sha256(body).hexdigest(), hashlib.sha256(self.clap).hexdigest()]
        if docs_folder or licenses_sha256 is not None:
            fields.append(docs_folder)
        if licenses_sha256 is not None:
            fields.append(licenses_sha256)
        self.pins.write_text("\t".join(fields) + "\n")

    def package(self, app):
        self.app.write_bytes(app)
        return subprocess.run(["bash", str(ROOT / "scripts/stick-package.sh"), str(self.app)],
                              env=self.env, capture_output=True, text=True)

    def test_contents_and_reproducibility(self):
        app = app_elf()
        result = self.package(app)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual({p.name for p in self.output.iterdir()}, {NAME, ZIP_NAME, SUM_NAME, BOOT_ZIP, BOOT_SOURCE})
        expected = {
            "LICENSE": "LICENSE",
            "LICENSING.md": "LICENSING.md",
            "THIRD_PARTY.md": "THIRD_PARTY.md",
            "LICENSE-hdslave-plugins.txt": "LICENSE-hdslave-plugins.txt",
            "licenses/CLAP-LICENSE.txt": "third_party/clap/LICENSE",
            "licenses/ZLIB-LICENSE.txt": "third_party/zlib/LICENSE",
            "licenses/DR-LIBS-LICENSE.txt": "third_party/dr_libs/LICENSE",
            "licenses/ABLETON-LINK-LICENSE.txt": "third_party/ableton-link/LICENSE.md",
            "licenses/ABLETON-LINK-GPL-2.0.txt": "third_party/ableton-link/GNU-GPL-v2.0.md",
            "licenses/ASIO-LICENSE.txt": "third_party/ableton-link/modules/asio-standalone/LICENSE_1_0.txt",
            "licenses/MIDI-GUIDE-LICENSE.txt": "resources/midi-guide/LICENSE.txt",
            "MIDI-GUIDE.txt": "resources/midi-guide/NOTICE.txt",
            "licenses/FDLIBM-LICENSE.txt": "licenses/FDLIBM-LICENSE.txt",
            "licenses/BOOTMENU-LICENSE.txt": "licenses/BOOTMENU-LICENSE.txt",
            "licenses/DEJAVU-LICENSE.txt": "resources/fonts/DEJAVU-LICENSE.txt",
            "licenses/INTER-LICENSE.txt": "resources/fonts/INTER-LICENSE.txt",
            "licenses/JETBRAINSMONO-LICENSE.txt": "resources/fonts/JETBRAINSMONO-LICENSE.txt",
        }
        with zipfile.ZipFile(self.output / ZIP_NAME) as z:
            presets = f"{NAME}-data/{NAME}/MIDI/presets.tsv"
            self.assertEqual(z.read(presets), (ROOT / "resources/midi-guide/presets.tsv").read_bytes())
            checks = f"{DOCS}/audio-check"
            profiles = ["A-one-core.conf", "B-core-3-helper.conf", "C-main-64x3.conf", "D-main-128x3.conf",
                        "E-filter-return.conf"]
            comparison = {f"{checks}/core3-ab/{name}": ROOT / "docs/core3-ab" / name for name in profiles}
            comparison[f"{checks}/core3-ab.md"] = ROOT / "docs/core3-ab.md"
            comparison[f"{checks}/bench_sp16_codec.py"] = ROOT / "tests/bench/bench_sp16_codec.py"
            for path, source in comparison.items():
                self.assertEqual(z.read(path), source.read_bytes())
            names = [NAME, BOOT_IMAGE, presets, *comparison, f"{DOCS}/INSTALL.txt", f"{DOCS}/PLUGINS.txt", f"{DOCS}/BOOTMENU.txt",
                     *(f"{DOCS}/{p}" for p in expected)]
            self.assertCountEqual(z.namelist(),
                                  [*names, "Plugins/Test.clap", "Plugins/Test-docs/README.md", self.license_path])
            self.assertEqual(z.read("Plugins/Test.clap"), self.clap)
            self.assertEqual(z.read(self.license_path), self.license_text)
            self.assertIn("https://github.com/owner/test/releases/tag/v1.0", z.read(f"{DOCS}/PLUGINS.txt").decode())
            self.assertEqual(z.read(NAME), app)
            self.assertEqual((z.getinfo(NAME).external_attr >> 16) & 0o777, 0o755)
            self.assertEqual(z.read(BOOT_IMAGE), self.boot_image)
            note = z.read(f"{DOCS}/BOOTMENU.txt").decode()
            self.assertIn("Boot menu 9.9.9-test", note)
            self.assertIn(f"{BOOT_IMAGE}  SHA-256 {hashlib.sha256(self.boot_image).hexdigest()}", note)
            self.assertIn(f"{BOOT_SOURCE}  SHA-256 {hashlib.sha256(self.boot_source).hexdigest()}", note)
            self.assertIn(f"https://github.com/owner/menu/releases/download/v9/{BOOT_SOURCE}", note)
            install = z.read(f"{DOCS}/INSTALL.txt").decode()
            self.assertIn(f"{DISPLAY} {VERSION}", install)
            self.assertIn(BOOT_IMAGE, install)
            self.assertIn("DriftOS Setup", install)
            self.assertIn("Recover update", install)
            self.assertIn("Never", install)
            self.assertIn("Find the source code at\nhttps://github.com/hdslave/DriftOS\n", install)
            for relative, source in expected.items():
                self.assertEqual(z.read(f"{DOCS}/{relative}"), (ROOT / source).read_bytes())
        self.assertEqual((self.output / NAME).read_bytes(), app)
        self.assertEqual((self.output / BOOT_SOURCE).read_bytes(), self.boot_source)
        with zipfile.ZipFile(self.output / BOOT_ZIP) as standalone:
            self.assertEqual(standalone.read(BOOT_IMAGE), self.boot_image)
        sums = (self.output / SUM_NAME).read_text().splitlines()
        self.assertEqual(sums, [
            f"{hashlib.sha256((self.output / item).read_bytes()).hexdigest()}  {item}"
            for item in (NAME, ZIP_NAME, BOOT_ZIP, BOOT_SOURCE)
        ])
        first = (self.output / ZIP_NAME).read_bytes()
        self.assertEqual(self.package(app).returncode, 0)
        self.assertEqual((self.output / ZIP_NAME).read_bytes(), first)

    def test_ci_package_links_to_its_source_commit(self):
        revision = "0123456789abcdef" * 2 + "01234567"
        self.env.update(GITHUB_REPOSITORY="owner/DriftOS", GITHUB_REF="refs/heads/main", GITHUB_SHA=revision)
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
            install = archive.read(f"{DOCS}/INSTALL.txt").decode()
            self.assertIn(f"Find the source code at\nhttps://github.com/owner/DriftOS/tree/{revision}\n", install)
            self.assertNotIn("/releases/tag/", install)

    def test_experimental_package_matches_its_executable_and_release_tag(self):
        self.check_prerelease_package("-experimental")

    def test_alpha_package_matches_its_executable_and_release_tag(self):
        self.check_prerelease_package("-alpha")

    def check_prerelease_package(self, suffix):
        self.env["SP16_RELEASE_SUFFIX"] = suffix
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("app-info says", result.stderr)
        self.assertFalse(self.output.exists())

        version = VERSION + suffix
        self.env["GITHUB_REF"] = f"refs/tags/v{version}"
        app = app_elf(version=version)
        result = self.package(app)
        self.assertEqual(result.returncode, 0, result.stderr)
        stem = f"{NAME}-{version}"
        self.assertEqual({p.name for p in self.output.iterdir()},
                         {NAME, f"{stem}-stick.zip", f"{stem}.sha256", BOOT_ZIP, BOOT_SOURCE})
        with zipfile.ZipFile(self.output / f"{stem}-stick.zip") as archive:
            self.assertEqual(archive.read(NAME), app)
            install = archive.read(f"{DOCS}/INSTALL.txt").decode()
            self.assertIn(f"{DISPLAY} {version}", install)
            self.assertIn(f"/releases/tag/v{version}", install)

    def test_rejects_wrong_executable(self):
        for label, app, message in [
            ("malformed", b"not ELF", "not an ELF file"),
            ("desktop", app_elf(machine=62), "not 32-bit little-endian ARM"),
            ("hard-float", app_elf(flags=0x05000400), "soft-float"),
            ("wrong version", app_elf(version="0.0.0"), "app-info says"),
            ("wrong identity", app_elf(app_id="org.freesp16.app"), "app-info says"),
            ("no first-frame flag", app_elf(capability=b""), "no first-frame receipt"),
            ("another capability", app_elf(capability=b"NONE"), "no first-frame receipt"),
        ]:
            with self.subTest(label=label):
                result = self.package(app)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertFalse(self.output.exists())


    def test_refuses_boot_menu_that_would_not_play_the_transition(self):
        other_image = bytes(512)
        for label, change, message in [
            ("menu built for another app name", dict(app_name="hdslaveOS-16"), "plays the VHS transition for"),
            ("menu built for another app ID", dict(app_id="org.freesp16.app"), "plays the VHS transition for"),
            ("no image", dict(files=[("VHS-BOOTMENU.txt", b"notes")]), f"expected one {BOOT_IMAGE}"),
            ("image in a folder", dict(files=[(f"menu/{BOOT_IMAGE}", self.boot_image)]), f"expected one {BOOT_IMAGE}"),
            ("image under another case", dict(files=[("AUTOEXEC.BIN", self.boot_image)]), f"expected one {BOOT_IMAGE}"),
            ("another image", dict(files=[(BOOT_IMAGE, other_image)]), f"{BOOT_IMAGE} does not match its SHA-256 pin"),
            ("partial sector", dict(files=[(BOOT_IMAGE, self.boot_image[:-1])], pinned_image=self.boot_image[:-1]),
             f"{BOOT_IMAGE} does not match its SHA-256 pin"),
            ("release file named as the stick ZIP", dict(asset=ZIP_NAME.upper()), "would replace a file of the package"),
        ]:
            with self.subTest(label=label):
                self.set_bootmenu(**change)
                result = self.package(app_elf())
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertFalse(self.output.exists())
        for asset, message in [(BOOT_ZIP, "boot menu: release ZIP does not match its SHA-256 pin"),
                               (BOOT_SOURCE, "boot menu: source archive does not match its SHA-256 pin")]:
            with self.subTest(asset=asset):
                self.set_bootmenu()
                (self.root / asset).write_bytes((self.root / asset).read_bytes() + b"modified")
                result = self.package(app_elf())
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertFalse(self.output.exists())
        self.set_bootmenu()
        (self.root / BOOT_SOURCE).unlink()
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn(f"{BOOT_SOURCE} is missing from BOOTMENU_FROM and the cache", result.stderr)

    def test_repository_pin_names_this_app(self):
        """The pinned menu enables the transition by app name and ID, so the pin has to follow the project."""
        lines = [line for line in (ROOT / "tools/bundled-bootmenu.tsv").read_text().splitlines()
                 if line and not line.startswith("#")]
        self.assertEqual(len(lines), 1)
        fields = lines[0].split("\t")
        self.assertEqual(len(fields), 10)
        self.assertEqual(fields[8:], [DISPLAY, APP_ID])
        self.assertNotEqual(fields[3], fields[6])

    def test_accepts_plugin_with_its_files_in_its_own_folder(self):
        self.set_release(extra=[("Plugins/", b""), ("Plugins/Test-docs/", b"")],
                         clap_path="Plugins/Test-docs/Test.clap")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
            self.assertEqual(archive.read("Plugins/Test-docs/Test.clap"), self.clap)
            self.assertIn(self.license_path, archive.namelist())
            self.assertFalse(any(name.startswith("Presets/") for name in archive.namelist()))

    def test_moves_documentation_out_of_the_search_root(self):
        self.set_release(extra=[("PluginDocs/Test-docs/", b"")], docs_folder="Test-docs")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
            paths = [path for path in archive.namelist() if path.startswith("Plugins/")]
            self.assertEqual(paths, ["Plugins/Test.clap"])
            self.assertEqual(archive.read(paths[0]), self.clap)
            self.assertEqual(archive.read("PluginDocs/Test-docs/README.md"), b"Plug-in instructions")
            self.assertFalse(any(path.startswith(f"{DOCS}/Test-docs/") for path in archive.namelist()))
            license_path = f"PluginDocs/{self.license_path.split('/', 1)[1]}"
            self.assertEqual(archive.read(license_path), self.license_text)
            self.assertIn(license_path, archive.read(f"{DOCS}/PLUGINS.txt").decode().splitlines())

    def test_only_moves_separate_documentation(self):
        data = "Plugins/Test-docs/factory.preset"
        self.set_release(extra=[(data, b"factory data")])
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
            self.assertEqual(archive.read(data), b"factory data")

        self.set_release(extra=[(data, b"factory data")], docs_folder="Test-docs")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("unexpected file in the declared docs folder", result.stderr)

        self.set_release(clap_path="Plugins/Test-docs/Test.clap", docs_folder="Test-docs")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("expected a separate Plugins/Test-docs/", result.stderr)

    def test_accepts_shared_documentation_and_keeps_runtime_files(self):
        data = "Plugins/Test-docs/factory.preset"
        self.set_release(extra=[(data, b"factory data"), ("PluginDocs/", b"")],
                         docs_folder="Test-docs", docs_root="PluginDocs")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
            self.assertEqual(archive.read(data), b"factory data")
            self.assertEqual(archive.read("PluginDocs/Test-docs/README.md"), b"Plug-in instructions")
            shared_license = "PluginDocs" + self.license_path[len("Plugins"):]
            self.assertEqual(archive.read(shared_license), self.license_text)
            self.assertIn(shared_license, archive.read(f"{DOCS}/PLUGINS.txt").decode().splitlines())

    def test_pinned_release_notices(self):
        path = "PluginDocs/Test-docs/LICENSES.txt"
        notices = b"MIT and font notices"
        digest = hashlib.sha256(notices).hexdigest()
        self.set_release(extra=[(path, notices)], license=False, docs_folder="Test-docs",
                         docs_root="PluginDocs", licenses_sha256=digest)
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output / ZIP_NAME) as archive:
            self.assertEqual(archive.read(path), notices)
            self.assertIn(path, archive.read(f"{DOCS}/PLUGINS.txt").decode().splitlines())
            self.assertIn("installs Test in Plugins/", archive.read(f"{DOCS}/INSTALL.txt").decode())

    def test_release_notices_require_matching_pin_and_path(self):
        path = "PluginDocs/Test-docs/LICENSES.txt"
        notices = b"MIT and font notices"
        digest = hashlib.sha256(notices).hexdigest()
        for label, extra, folder, pin, hdslave, message in [
            ("unlisted", [(path, notices)], "Test-docs", None, False, "hdslave Plug-in License"),
            ("absent", [], "Test-docs", digest, True, path),
            ("changed", [(path, b"changed")], "Test-docs", digest, True, "does not match its SHA-256 pin"),
            ("wrong folder", [(path, notices)], "Other-docs", digest, False, "Other-docs/LICENSES.txt"),
            ("missing folder", [(path, notices)], "", digest, False, "requires a docs folder"),
            ("bad hash", [(path, notices)], "Test-docs", digest[:-1], False, "requires a docs folder"),
        ]:
            with self.subTest(label=label):
                self.set_release(extra=extra, license=hdslave, docs_folder=folder,
                                 docs_root="PluginDocs", licenses_sha256=pin)
                result = self.package(app_elf())
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertFalse(self.output.exists())

    def test_refuses_invalid_plugin_release(self):
        symlink = zipfile.ZipInfo("Plugins/Test-docs/link")
        symlink.create_system = 3
        symlink.external_attr = (stat.S_IFLNK | 0o777) << 16
        for label, files, has_license, message in [
            ("path traversal", [("Plugins/../bad", b"x")], True, "invalid release path"),
            ("folder traversal", [("Plugins/../bad/", b"")], True, "invalid release path"),
            ("reserved runtime filename", [("Plugins/Test-docs/wave:rev.bin", b"x")], True, "invalid release path"),
            ("control character", [("Plugins/Test-docs/wave\n2.bin", b"x")], True, "invalid release path"),
            ("trailing space in docs folder", [("PluginDocs/Test-docs/notes /README", b"x")],
             True, "invalid release path"),
            ("trailing period in a directory entry", [("Plugins/Test-docs/data./", b"")], True, "invalid release path"),
            ("presets folder", [("Presets/", b"")], True, "invalid release path"),
            ("symbolic link", [(symlink, b"README.md")], True, "invalid release path"),
            ("FAT32 path collision", [("Plugins/test.CLAP", b"x")], True, "duplicate package path"),
            ("FAT32 folder collision", [("Plugins/test-DOCS/info", b"x")], True, "duplicate package path"),
            ("file as folder", [("Plugins/Test-docs/README.md/child", b"x")], True, "duplicate package path"),
            ("loose data", [("Plugins/readme.txt", b"x")], True, "must be under one Plugins/"),
            ("second data folder", [("Plugins/other/data", b"x")], True, "must be under one Plugins/"),
            ("loose documentation", [("PluginDocs/README.md", b"x")], True, "one PluginDocs/<Name>-docs/"),
            ("extra docs folder", [("PluginDocs/Other-docs/", b""), ("PluginDocs/Test-docs/README", b"x")],
             True, "one PluginDocs/<Name>-docs/"),
            ("binary in shared docs", [("PluginDocs/Test-docs/Second.CLAP", self.clap)],
             True, "one PluginDocs/<Name>-docs/"),
            ("missing license", [], False, "the hdslave Plug-in License"),
        ]:
            with self.subTest(label=label):
                self.set_release(extra=files, license=has_license)
                result = self.package(app_elf())
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertFalse(self.output.exists())
        self.set_release(clap_path="Plugins/a/b/Test.clap")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("expected one .clap", result.stderr)
        self.set_release()
        self.asset.write_bytes(self.asset.read_bytes() + b"modified")
        result = self.package(app_elf())
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("release ZIP does not match its SHA-256 pin", result.stderr)
        self.assertFalse(self.output.exists())


if __name__ == "__main__":
    unittest.main()
