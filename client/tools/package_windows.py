import argparse
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess


CLIENT = Path(__file__).resolve().parents[1]
PROJECT = CLIENT.parent


def default_version():
    version_file = PROJECT / "VERSION"
    if version_file.is_file():
        value = version_file.read_text(encoding="utf-8").strip()
        if value:
            return value
    return os.environ.get("CI_COMMIT_SHORT_SHA", "0.1.0")


def require_windows_binary(path):
    if not path.is_file():
        raise ValueError(f"缺少 Windows 可执行文件：{path}")
    with path.open("rb") as source:
        if source.read(2) != b"MZ":
            raise ValueError(f"Windows 可执行文件无效：{path}")
        source.seek(0x3C)
        pe_offset = struct.unpack("<I", source.read(4))[0]
        source.seek(pe_offset)
        if source.read(4) != b"PE\0\0" or struct.unpack("<H", source.read(2))[0] != 0x8664:
            raise ValueError(f"需要 64 位 Windows 可执行文件：{path}")


def require_qt6(path):
    if b"qt6core.dll" not in path.read_bytes().lower():
        raise ValueError(f"Veyon 与考拉熊电子教室必须使用相同的 Qt 6 运行库：{path}")


def write_uninstall_file_list(stage, destination):
    # 清单编译进卸载器，不执行安装目录内可被修改的脚本或递归删除用户目录。
    def nsis_path(path):
        return str(path).replace("/", "\\").replace("$", "$$").replace('"', '$\\"')

    commands = ["!macro RemoveInstalledFiles"]
    for path in sorted(item for item in stage.rglob("*") if item.is_file()):
        target = "$INSTDIR\\" + nsis_path(path.relative_to(stage))
        commands.extend([
            f'  ${{If}} ${{FileExists}} "{target}"',
            "    ClearErrors",
            f'    Delete "{target}"',
            "    ${If} ${Errors}",
            f'      MessageBox MB_OK|MB_ICONSTOP "无法删除 {target}，请关闭占用程序后重试。"',
            "      Abort",
            "    ${EndIf}",
            "  ${EndIf}",
        ])
    for path in sorted((item for item in stage.rglob("*") if item.is_dir()), key=lambda item: len(item.parts), reverse=True):
        commands.append(f'  RMDir "$INSTDIR\\{nsis_path(path.relative_to(stage))}"')
    commands.append("!macroend")
    destination.write_text("\n".join(commands), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--runtime", type=Path, required=True, help="已构建的 Windows Veyon 运行目录，exe 位于根目录")
    parser.add_argument("--server-host", required=True, help="专用中继服务器的域名或 IP")
    parser.add_argument("--server-port", required=True, type=int, help="专用中继服务器的 TCP 端口")
    parser.add_argument("--oidc-issuer", default=None, help="可选：KLXOI OIDC Issuer 地址（不填则使用旧 OJ 账密登录，如 https://dev.klxoi.com）")
    parser.add_argument("--disable-legacy-login", action="store_true", help="可选：仅使用 KLXOI 统一登录并关闭旧版 OJ 账密登录")
    parser.add_argument("--update-url", default=None, help="可选：客户端在线更新清单 JSON 地址（如 https://classroom.klxoi.com/updates/latest.json）")
    parser.add_argument("--ca-cert", type=Path, default=None, help="可选：自定义中继服务器公开 CA 证书")
    parser.add_argument("--output", type=Path, default=PROJECT / "dist")
    parser.add_argument("--version", default=default_version(), help="安装程序中显示的版本号")
    args = parser.parse_args()
    runtime = args.runtime.resolve()
    for name in ("KoalaTeaching-Teacher.exe", "KoalaTeaching-Student.exe", "KoalaTeaching-Settings.exe", "veyon-worker.exe", "zlib1.dll"):
        require_windows_binary(runtime / name)
    plugins = list((runtime / "plugins").glob("classbridge-plugin.dll"))
    if not plugins:
        raise ValueError("Windows 运行目录缺少 plugins/classbridge-plugin.dll")
    for path in (runtime / "veyon-core.dll", plugins[0]):
        require_windows_binary(path)
        require_qt6(path)
    if not 1 <= args.server_port <= 65535 or not args.server_host.strip():
        raise ValueError("中继服务器地址或端口无效")
    oidc_issuer = args.oidc_issuer.strip().rstrip("/") if args.oidc_issuer else ""
    if oidc_issuer and not oidc_issuer.startswith(("https://", "http://")):
        raise ValueError("OIDC Issuer 地址无效")
    update_url = args.update_url.strip() if args.update_url else ""
    if update_url and not update_url.startswith(("https://", "http://")):
        raise ValueError("在线更新清单地址无效")
    if args.disable_legacy_login and not oidc_issuer:
        raise ValueError("关闭旧版 OJ 账密登录时必须配置 --oidc-issuer")
    app_version = args.version.strip()
    if not app_version:
        raise ValueError("版本号不能为空")
    if args.ca_cert is not None and not args.ca_cert.is_file():
        raise ValueError("指定的公开 CA 证书不存在")
    brand_icon = CLIENT / "resources/brand-logo.ico"
    if not brand_icon.is_file():
        raise ValueError(f"缺少品牌图标：{brand_icon}")
    gpl_license = next((path for path in (CLIENT / "veyon/COPYING", PROJECT / "LICENSE") if path.is_file()), None)
    if gpl_license is None:
        raise ValueError("缺少 GPLv2 许可证文件（client/veyon/COPYING 或 LICENSE）")
    notices_file = CLIENT / "resources/THIRD-PARTY-NOTICES.txt"
    if not notices_file.is_file():
        raise ValueError(f"缺少第三方开源声明文件：{notices_file}")
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    common_ignores = (
        "classroom.json", "teacher.json", "student.json", "session.json", "display-defaults.json", "frpc.exe", "frps.toml", "frpc.toml",
        "private", "public",
        "*.key", "*.pem", "*.pfx", "*.p12", "*.log",
    )
    for role in ("teacher", "student"):
        stage = PROJECT / "build/package" / role
        if stage.exists():
            shutil.rmtree(stage)
        role_ignores = list(common_ignores)
        if role == "student":
            # 学生端不对外分发老师端主程序与设置工具
            role_ignores.extend(("KoalaTeaching-Teacher.exe", "KoalaTeaching-Settings.exe", "veyon-configurator.exe"))
        shutil.copytree(runtime, stage, ignore=shutil.ignore_patterns(*role_ignores))
        if args.ca_cert is not None:
            shutil.copy2(args.ca_cert, stage / "relay-ca.pem")
        if role == "teacher":
            shutil.copy2(CLIENT / "config/display-defaults.json", stage / "display-defaults.json")
        shutil.copy2(gpl_license, stage / "LICENSE-GPLv2.txt")
        shutil.copy2(notices_file, stage / "THIRD-PARTY-NOTICES.txt")
        config = {
            "server_addr": args.server_host,
            "server_port": args.server_port,
            "tls_server_name": args.server_host,
            "app_version": app_version,
        }
        if oidc_issuer:
            config["oidc_issuer"] = oidc_issuer
        if args.disable_legacy_login:
            config["legacy_login_enabled"] = False
        if update_url:
            config["update_url"] = update_url
        if args.ca_cert is not None:
            config["trusted_ca_file"] = "relay-ca.pem"
        (stage / "classroom.json").write_text(json.dumps(config, ensure_ascii=False, indent=2))
        installer = output / ("考拉熊电子教室-老师端-安装.exe" if role == "teacher" else "考拉熊电子教室-学生端-安装.exe")
        file_list = stage.parent / f"{role}-files.nsh"
        write_uninstall_file_list(stage, file_list)
        subprocess.run([
            "makensis", f"-DSTAGE={stage}", f"-DROLE={role}", f"-DOUTPUT={installer}",
            f"-DFILE_LIST={file_list}", f"-DVERSION={app_version}",
            f"-DBRAND_ICON={brand_icon}",
            str(CLIENT / "tools/classbridge_windows.nsi"),
        ], check=True)
        shutil.rmtree(stage)
        file_list.unlink()
        print(installer)


if __name__ == "__main__":
    main()
