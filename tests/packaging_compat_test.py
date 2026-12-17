import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import textwrap
import unittest
import xml.etree.ElementTree as ET

PROJECT = Path(__file__).resolve().parents[1]
PACKAGE_SCRIPT = PROJECT / "client/tools/package_windows.py"
MANIFEST_SCRIPT = PROJECT / "client/tools/generate_update_manifest.py"
NSI_SCRIPT = PROJECT / "client/tools/classbridge_windows.nsi"
RESOURCES_DIR = PROJECT / "client/resources"
VERSION_FILE = PROJECT / "VERSION"


def make_fake_pe64(extra=b""):
    pe_offset = 0x80
    buf = bytearray(pe_offset + 6)
    buf[0:2] = b"MZ"
    struct.pack_into("<I", buf, 0x3C, pe_offset)
    buf[pe_offset:pe_offset + 4] = b"PE\x00\x00"
    struct.pack_into("<H", buf, pe_offset + 4, 0x8664)
    return bytes(buf) + extra


def build_fake_runtime(root: Path, include_qt6: bool = True):
    root.mkdir(parents=True, exist_ok=True)
    qt_marker = b"\x00Qt6Core.dll\x00" if include_qt6 else b"\x00Qt5Core.dll\x00"
    for name in ("KoalaTeaching-Teacher.exe", "KoalaTeaching-Student.exe", "KoalaTeaching-Settings.exe", "veyon-configurator.exe", "veyon-worker.exe", "zlib1.dll"):
        (root / name).write_bytes(make_fake_pe64())
    (root / "veyon-core.dll").write_bytes(make_fake_pe64(qt_marker))
    (root / "plugins").mkdir(exist_ok=True)
    (root / "plugins/classbridge-plugin.dll").write_bytes(make_fake_pe64(qt_marker))
    (root / "data").mkdir(exist_ok=True)
    (root / "data/ui.qm").write_bytes(b"qm-data")
    # 应当在打包阶段被排除的遗留与敏感文件
    for name in ("classroom.json", "teacher.json", "student.json", "session.json", "frpc.exe", "frps.toml", "frpc.toml", "secret.key", "extra.pem", "cert.pfx", "old.p12", "debug.log"):
        (root / name).write_text("sensitive-or-legacy")
    (root / "private").mkdir(exist_ok=True)
    (root / "private/secret.txt").write_text("secret")
    (root / "public").mkdir(exist_ok=True)
    (root / "public/info.txt").write_text("public")


def install_mock_makensis(bin_dir: Path, record_file: Path):
    bin_dir.mkdir(parents=True, exist_ok=True)
    script = bin_dir / "makensis"
    script.write_text(
        textwrap.dedent(
            f"""\
            #!/usr/bin/env python3
            import json
            from pathlib import Path
            import sys

            defs = {{}}
            for arg in sys.argv[1:]:
                if arg.startswith("-D") and "=" in arg:
                    k, v = arg[2:].split("=", 1)
                    defs[k] = v

            stage = Path(defs["STAGE"])
            output = Path(defs["OUTPUT"])
            file_list = Path(defs["FILE_LIST"])
            files = sorted(str(p.relative_to(stage)) for p in stage.rglob("*") if p.is_file())
            classroom = json.loads((stage / "classroom.json").read_text(encoding="utf-8"))
            relay_ca = (stage / "relay-ca.pem").read_text(encoding="utf-8") if (stage / "relay-ca.pem").exists() else None
            record = {{
                "defs": defs,
                "files": files,
                "classroom": classroom,
                "relay_ca": relay_ca,
                "file_list_text": file_list.read_text(encoding="utf-8"),
            }}
            records = []
            log_path = Path({json.dumps(str(record_file))})
            if log_path.exists():
                records = json.loads(log_path.read_text(encoding="utf-8"))
            records.append(record)
            log_path.write_text(json.dumps(records, ensure_ascii=False, indent=2), encoding="utf-8")
            output.write_bytes(b"MOCK-NSIS-INSTALLER")
            """
        ),
        encoding="utf-8",
    )
    script.chmod(0o755)


class PackagingAndCompatTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="koala-pkg-compat-")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.runtime = self.root / "runtime"
        build_fake_runtime(self.runtime, include_qt6=True)
        self.bin_dir = self.root / "bin"
        self.record_file = self.root / "makensis_records.json"
        install_mock_makensis(self.bin_dir, self.record_file)
        self.env = os.environ.copy()
        self.env["PATH"] = f"{self.bin_dir}:{self.env.get('PATH', '')}"

    def run_package(self, extra_args):
        return subprocess.run(
            ["python3", str(PACKAGE_SCRIPT), "--runtime", str(self.runtime), *extra_args],
            env=self.env,
            capture_output=True,
            text=True,
        )

    def test_package_dual_mode_with_update_url_and_strict_oidc_flag(self):
        out_dir = self.root / "dist-dual"
        res = self.run_package([
            "--server-host", "classroom.klxoi.com",
            "--server-port", "5304",
            "--oidc-issuer", " https://dev.klxoi.com/ ",
            "--update-url", "https://classroom.klxoi.com/updates/latest.json",
            "--output", str(out_dir),
            "--version", "1.2.3-test",
        ])
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertTrue((out_dir / "考拉熊电子教室-老师端-安装.exe").is_file())
        self.assertTrue((out_dir / "考拉熊电子教室-学生端-安装.exe").is_file())

        records = json.loads(self.record_file.read_text(encoding="utf-8"))
        self.assertEqual(len(records), 2)
        by_role = {r["defs"]["ROLE"]: r for r in records}

        for role in ("teacher", "student"):
            rec = by_role[role]
            self.assertEqual(rec["defs"]["VERSION"], "1.2.3-test")
            self.assertEqual(rec["defs"]["BRAND_ICON"], str(RESOURCES_DIR / "brand-logo.ico"))
            self.assertEqual(
                rec["classroom"],
                {
                    "server_addr": "classroom.klxoi.com",
                    "server_port": 5304,
                    "tls_server_name": "classroom.klxoi.com",
                    "app_version": "1.2.3-test",
                    "oidc_issuer": "https://dev.klxoi.com",
                    "update_url": "https://classroom.klxoi.com/updates/latest.json",
                },
            )
            self.assertIsNone(rec["relay_ca"])
            self.assertNotIn("relay-ca.pem", rec["files"])
            for excluded in ("secret.key", "extra.pem", "cert.pfx", "old.p12", "debug.log", "frpc.exe", "frps.toml", "frpc.toml", "teacher.json", "student.json", "session.json", "private/secret.txt", "public/info.txt"):
                self.assertNotIn(excluded, rec["files"])
            self.assertIn("data/ui.qm", rec["files"])
            self.assertIn("!macro RemoveInstalledFiles", rec["file_list_text"])
            self.assertIn('Delete "$INSTDIR\\data\\ui.qm"', rec["file_list_text"])

        self.assertIn("display-defaults.json", by_role["teacher"]["files"])
        self.assertNotIn("display-defaults.json", by_role["student"]["files"])
        self.assertIn("KoalaTeaching-Teacher.exe", by_role["teacher"]["files"])
        self.assertIn("KoalaTeaching-Settings.exe", by_role["teacher"]["files"])
        self.assertNotIn("KoalaTeaching-Teacher.exe", by_role["student"]["files"])
        self.assertNotIn("KoalaTeaching-Settings.exe", by_role["student"]["files"])
        self.assertNotIn("veyon-configurator.exe", by_role["student"]["files"])
        for role in ("teacher", "student"):
            self.assertIn("LICENSE-GPLv2.txt", by_role[role]["files"])
            self.assertIn("THIRD-PARTY-NOTICES.txt", by_role[role]["files"])

        # 指定 --disable-legacy-login 时应显式关闭旧版 OJ 账密登录
        self.record_file.unlink()
        res_oidc_only = self.run_package([
            "--server-host", "dev.klxoi.com",
            "--server-port", "5303",
            "--oidc-issuer", "https://dev.klxoi.com",
            "--disable-legacy-login",
            "--output", str(self.root / "dist-oidc-only"),
        ])
        self.assertEqual(res_oidc_only.returncode, 0, res_oidc_only.stderr)
        oidc_records = json.loads(self.record_file.read_text(encoding="utf-8"))
        for rec in oidc_records:
            self.assertEqual(rec["classroom"]["legacy_login_enabled"], False)
            self.assertEqual(rec["classroom"]["app_version"], VERSION_FILE.read_text(encoding="utf-8").strip())

    def test_package_legacy_oj_mode_with_ca(self):
        out_dir = self.root / "dist-legacy"
        ca_cert = self.root / "relay-ca.crt"
        ca_cert.write_text("-----BEGIN CERTIFICATE-----\nMOCK-CA\n-----END CERTIFICATE-----\n", encoding="utf-8")

        res = self.run_package([
            "--server-host", "198.51.100.10",
            "--server-port", "5303",
            "--ca-cert", str(ca_cert),
            "--output", str(out_dir),
        ])
        self.assertEqual(res.returncode, 0, res.stderr)

        records = json.loads(self.record_file.read_text(encoding="utf-8"))
        expected_version = VERSION_FILE.read_text(encoding="utf-8").strip()
        for rec in records:
            self.assertNotIn("oidc_issuer", rec["classroom"])
            self.assertNotIn("update_url", rec["classroom"])
            self.assertEqual(rec["classroom"]["app_version"], expected_version)
            self.assertEqual(rec["defs"]["VERSION"], expected_version)
            self.assertEqual(rec["classroom"]["trusted_ca_file"], "relay-ca.pem")
            self.assertEqual(rec["relay_ca"], ca_cert.read_text(encoding="utf-8"))
            self.assertIn("relay-ca.pem", rec["files"])

    def test_package_rejects_invalid_inputs(self):
        out_dir = self.root / "dist-err"
        cases = [
            ["--server-host", "127.0.0.1", "--server-port", "0", "--output", str(out_dir)],
            ["--server-host", "127.0.0.1", "--server-port", "5303", "--oidc-issuer", "ftp://bad.example", "--output", str(out_dir)],
            ["--server-host", "127.0.0.1", "--server-port", "5303", "--update-url", "ftp://bad.example/latest.json", "--output", str(out_dir)],
            ["--server-host", "127.0.0.1", "--server-port", "5303", "--disable-legacy-login", "--output", str(out_dir)],
            ["--server-host", "127.0.0.1", "--server-port", "5303", "--ca-cert", str(self.root / "missing.crt"), "--output", str(out_dir)],
        ]
        for args in cases:
            res = self.run_package(args)
            self.assertNotEqual(res.returncode, 0)

        # 非 PE64 主程序应被拒绝
        (self.runtime / "KoalaTeaching-Teacher.exe").write_bytes(b"MZ" + b"\x00" * 128)
        self.assertNotEqual(self.run_package(["--server-host", "127.0.0.1", "--server-port", "5303", "--output", str(out_dir)]).returncode, 0)

        # 恢复合法 PE64，但破坏 plugin Qt6 依赖标记，应被拒绝
        build_fake_runtime(self.runtime, include_qt6=False)
        self.assertNotEqual(self.run_package(["--server-host", "127.0.0.1", "--server-port", "5303", "--output", str(out_dir)]).returncode, 0)

    def test_nsis_preserves_upgrade_identity_and_cleans_legacy_installs(self):
        nsi = NSI_SCRIPT.read_text(encoding="utf-8")
        required_snippets = [
            r'!define REGKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\KoalaTeaching-${ROLE}"',
            r'!define LEGACY_REGKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\ClassBridge-${ROLE}"',
            r'InstallDir "$PROGRAMFILES64\KoalaTeaching\Teacher"',
            r'InstallDir "$PROGRAMFILES64\KoalaTeaching\Student"',
            r'!define MAIN_EXE "KoalaTeaching-Teacher.exe"',
            r'!define MAIN_EXE "KoalaTeaching-Student.exe"',
            r'!define URL_SCHEME "klxoi-teacher"',
            r'!define URL_SCHEME "klxoi-student"',
            r'Global\KoalaTeaching-Maintenance-${ROLE}',
            r'!macro ReadInstallDirFromReg KEY OUTVAR',
            r'SetRegView 32',
            r'SetRegView 64',
            r'ReadRegStr $0 HKLM "${KEY}" "UninstallString"',
            r'!insertmacro ReadInstallDirFromReg "${REGKEY}" $PreviousInstallDir',
            r'!insertmacro ReadInstallDirFromReg "${LEGACY_REGKEY}" $LegacyClassBridgeDir',
            r'Function StopLegacyClassBridge',
            "ExecWait '\"$LegacyClassBridgeDir\\uninstall.exe\" /S _?=$LegacyClassBridgeDir'",
            r'DeleteRegKey HKLM "${LEGACY_REGKEY}"',
            r'Delete "$INSTDIR\relay-ca.pem"',
            r'Delete "$INSTDIR\frpc.exe"',
            r'Delete "$INSTDIR\session.json"',
            r'Delete "$DESKTOP\${LEGACY_SHORTCUT}.lnk"',
            r'Delete "$DESKTOP\${LEGACY_CB_SHORTCUT}.lnk"',
            r'RMDir "$SMPROGRAMS\KoalaTeaching"',
            r'RMDir "$SMPROGRAMS\ClassBridge"',
            r'WriteRegStr HKLM "${REGKEY}" "DisplayIcon" "$INSTDIR\${MAIN_EXE},0"',
            r'shell32::SHChangeNotify',
            r'Var AutoStart',
            r'${GetOptions} $0 "/AUTOSTART" $1',
            r'SetAutoClose true',
            r'!if "${ROLE}" != "teacher"',
            r'Delete "$INSTDIR\KoalaTeaching-Teacher.exe"',
            r'Delete "$INSTDIR\KoalaTeaching-Settings.exe"',
            r'Delete "$INSTDIR\veyon-configurator.exe"',
            'Exec \'"$WINDIR\\explorer.exe" "$INSTDIR\\${MAIN_EXE}"\'',
        ]
        for snippet in required_snippets:
            self.assertIn(snippet, nsi, f"NSIS 脚本缺少兼容升级关键片段：{snippet}")

        # DirectoryPage 应在探测到先前安装目录时跳过目录选择，实现直接覆盖升级
        dir_page = nsi.split("Function DirectoryPage", 1)[1].split("FunctionEnd", 1)[0]
        self.assertIn('StrCpy $INSTDIR $PreviousInstallDir', dir_page)
        self.assertIn('Abort', dir_page)

        # /AUTOSTART 重启必须在安装段释放维护互斥锁之后执行
        install_sec = nsi.split('Section "安装"', 1)[1].split('SectionEnd', 1)[0]
        self.assertLess(
            install_sec.index("CloseHandle(p $MaintenanceMutex)"),
            install_sec.index('Exec \'"$WINDIR\\explorer.exe"'),
        )

    def test_brand_resources_ico_and_windres_rc_compilation(self):
        tree = ET.parse(RESOURCES_DIR / "brand.qrc")
        qresources = [elem.text for elem in tree.findall(".//file")]
        self.assertEqual(
            qresources,
            [
                "logo-16.png",
                "logo-24.png",
                "logo-32.png",
                "logo-48.png",
                "logo-64.png",
                "logo-128.png",
                "logo-256.png",
                "splash-teacher.png",
            ],
        )
        for rel in qresources:
            self.assertTrue((RESOURCES_DIR / rel).is_file(), f"brand.qrc 引用文件缺失：{rel}")

        ico = (RESOURCES_DIR / "brand-logo.ico").read_bytes()
        reserved, kind, count = struct.unpack_from("<HHH", ico, 0)
        self.assertEqual((reserved, kind, count), (0, 1, 7))
        widths = sorted(256 if ico[6 + i * 16] == 0 else ico[6 + i * 16] for i in range(count))
        self.assertEqual(widths, [16, 24, 32, 48, 64, 128, 256])

        windres = shutil.which("x86_64-w64-mingw32-windres")
        self.assertIsNotNone(windres)
        for rc_name, expected_title in [("teacher.rc", "考拉熊电子教室-老师端"), ("student.rc", "考拉熊电子教室-学生端")]:
            res_out = self.root / f"{rc_name}.res"
            proc = subprocess.run(
                [windres, "-c", "65001", "-I", str(RESOURCES_DIR), "-i", str(RESOURCES_DIR / rc_name), "-O", "res", "-o", str(res_out)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertIn(expected_title.encode("utf-16le"), res_out.read_bytes())

    def test_generate_update_manifest(self):
        import hashlib
        dist_dir = self.root / "manifest-dist"
        updates_dir = dist_dir / "updates"
        res = self.run_package([
            "--server-host", "classroom.klxoi.com",
            "--server-port", "5304",
            "--oidc-issuer", "https://dev.klxoi.com",
            "--update-url", "https://classroom.klxoi.com/updates/latest.json",
            "--output", str(dist_dir),
            "--version", "1.0.0",
        ])
        self.assertEqual(res.returncode, 0, res.stderr)

        mres = subprocess.run(
            [
                "python3", str(MANIFEST_SCRIPT),
                "--dist-dir", str(dist_dir),
                "--version", "v1.0.0",
                "--base-url", "https://classroom.klxoi.com/updates/",
                "--output-dir", str(updates_dir),
                "--notes", "测试发布说明",
            ],
            capture_output=True,
            text=True,
        )
        self.assertEqual(mres.returncode, 0, mres.stderr)
        manifest = json.loads((updates_dir / "latest.json").read_text(encoding="utf-8"))
        self.assertEqual(manifest["version"], "1.0.0")
        self.assertEqual(manifest["notes"], "测试发布说明")
        for role in ("teacher", "student"):
            entry = manifest[role]
            expected_name = f"koala-teaching-{role}-1.0.0-setup.exe"
            copied = updates_dir / "releases/1.0.0" / expected_name
            self.assertTrue(copied.is_file())
            self.assertEqual(entry["filename"], expected_name)
            self.assertEqual(entry["url"], f"https://classroom.klxoi.com/updates/releases/1.0.0/{expected_name}")
            self.assertEqual(entry["size"], copied.stat().st_size)
            self.assertEqual(entry["sha256"], hashlib.sha256(copied.read_bytes()).hexdigest())

        # 非法 SemVer 应被拒绝
        bad = subprocess.run(
            [
                "python3", str(MANIFEST_SCRIPT),
                "--dist-dir", str(dist_dir),
                "--version", "not-semver",
                "--base-url", "https://classroom.klxoi.com/updates",
                "--output-dir", str(updates_dir),
            ],
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(bad.returncode, 0)


if __name__ == "__main__":
    unittest.main()
