import argparse
import hashlib
from pathlib import Path
import re
import shutil
import subprocess
import sys
import sysconfig


PROJECT = Path(__file__).resolve().parents[2]
CLIENT = PROJECT / "client"
VEYON_SHA256 = "bb428d1779a4e54055c8439c069e824904377ddc2e76b5e273cabd9d867f43ed"
VEYON_VERSION = "4.11.4"
VEYON_COMMIT = "1cebf45f6c1af8bab2c96278a58db1cf2f56685d"
QT_VERSION = "6.4.2"


def run(*args, **kwargs):
    subprocess.run([str(arg) for arg in args], check=True, **kwargs)


def verify_installer(path):
    with path.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    if digest != VEYON_SHA256:
        raise ValueError(f"Veyon 安装包 SHA-256 不匹配：{digest}")


def prepare_veyon_header(directory):
    source = CLIENT / "veyon/core/src/veyonconfig.h.in"
    if not source.is_file():
        raise FileNotFoundError("缺少 Veyon 源码子模块")
    if subprocess.check_output(["git", "-C", str(CLIENT / "veyon"), "rev-parse", "HEAD"], text=True).strip() != VEYON_COMMIT:
        raise ValueError("Veyon 源码版本与官方安装包不一致")
    template = source.read_text()
    values = {
        "VERSION_STRING": VEYON_VERSION,
        "VERSION_MAJOR": "4",
        "VERSION_MINOR": "11",
        "VEYON_PLUGIN_DIR": "plugins",
        "VEYON_TRANSLATIONS_DIR": "translations",
        "CMAKE_EXECUTABLE_SUFFIX": ".exe",
        "CMAKE_SHARED_LIBRARY_SUFFIX": ".dll",
        "CMAKE_BINARY_DIR": "C:/KoalaTeaching",
        "CMAKE_INSTALL_PREFIX": "C:/Program Files/KoalaTeaching",
    }
    for name, value in values.items():
        template = template.replace("@" + name + "@", value)
    template = template.replace('#cmakedefine VEYON_WITH_TESTS "@WITH_TESTS@"', "/* #undef VEYON_WITH_TESTS */")
    if "@" in template or "#cmakedefine" in template:
        raise ValueError("Veyon 头文件模板包含未处理的变量")
    destination = directory / "core/src/veyonconfig.h"
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_text(template)


def import_library(dll, output):
    definition = output.with_suffix(".def")
    with definition.open("wb") as stream:
        run("gendef", "-", dll, stdout=stream)
    run("x86_64-w64-mingw32-dlltool", "-d", definition.name, "-l", output.name,
        "-D", dll.name, cwd=output.parent)


def verify_runtime_imports(runtime, binaries):
    # Qt 保证公开接口的兼容性；检查实际 DLL 导出，阻止私有接口变化造成启动失败。
    libraries = {path.name.lower(): path for path in runtime.glob("*.dll")}
    exports = {}
    checked = 0
    for binary in binaries:
        output = subprocess.check_output(["x86_64-w64-mingw32-objdump", "-p", str(binary)], text=True)
        imports = output.split("The Import Tables", 1)[1].split("The Function Table", 1)[0]
        dependency = None
        for line in imports.splitlines():
            match = re.search(r"DLL Name: (\S+)", line)
            if match:
                dependency = match.group(1).lower()
                if dependency not in libraries and dependency.startswith(("qt", "veyon", "classbridge", "koalateaching", "lib", "zlib", "qca")):
                    raise ValueError(f"{binary.name} 缺少运行库 {dependency}")
                continue
            match = re.match(r"\s*[0-9a-f]+\s+\d+\s+([A-Za-z_?]\S*)\s*$", line)
            if not match or dependency not in libraries:
                continue
            if dependency not in exports:
                exported = subprocess.check_output(["x86_64-w64-mingw32-objdump", "-p", str(libraries[dependency])], text=True)
                exported = exported.split("[Ordinal/Name Pointer] Table", 1)[1].split("The Function Table", 1)[0]
                exports[dependency] = set(re.findall(r"^\s*\[\s*\d+\]\s+(\S+)", exported, re.MULTILINE))
            symbol = match.group(1)
            if symbol not in exports[dependency]:
                raise ValueError(f"{binary.name} 使用了运行库 {dependency} 未提供的符号：{symbol}")
            checked += 1
    print(f"Windows 运行库检查通过：{len(binaries)} 个文件，{checked} 个导入符号。")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--veyon-installer", type=Path, required=True)
    parser.add_argument("--qt-dir", type=Path, required=True, help="Qt 6.4.2 Windows MinGW 根目录")
    parser.add_argument("--host-moc", type=Path, default=Path("/usr/lib/qt6/libexec/moc"))
    parser.add_argument("--server-host")
    parser.add_argument("--server-port", type=int, default=5303)
    parser.add_argument("--oidc-issuer", default=None, help="可选：KLXOI OIDC Issuer 地址")
    parser.add_argument("--disable-legacy-login", action="store_true", help="可选：关闭旧版 OJ 账密登录")
    parser.add_argument("--update-url", default=None, help="可选：在线更新清单 JSON 地址")
    parser.add_argument("--version", default=None, help="可选：安装包版本号（默认读取 VERSION 文件）")
    parser.add_argument("--ca-cert", type=Path)
    parser.add_argument("--webp-root", type=Path, default=Path("/opt/webp-mingw"), help="MinGW 静态 libwebp 安装目录")
    parser.add_argument("--build-only", action="store_true")
    args = parser.parse_args()
    # 只初始化 demo 编译需要的公共 RFB 头文件，不递归拉取其文档子模块。
    run("git", "-C", CLIENT / "veyon", "submodule", "update", "--init", "--depth", "1", "3rdparty/libvncserver")
    if not args.veyon_installer.is_file():
        parser.error("缺少 Veyon 安装包")
    verify_installer(args.veyon_installer)
    qt_dir = args.qt_dir.resolve()
    if not (qt_dir / "lib/cmake/Qt6/Qt6Config.cmake").is_file():
        parser.error("Qt Windows MinGW 开发包不完整")
    version_file = qt_dir / "lib/cmake/Qt6/Qt6ConfigVersionImpl.cmake"
    if not version_file.is_file() or f'set(PACKAGE_VERSION "{QT_VERSION}")' not in version_file.read_text():
        parser.error(f"Qt Windows MinGW 开发包必须为 {QT_VERSION}")
    if not args.host_moc.is_file():
        parser.error("缺少 Linux 主机 moc")
    moc_version = subprocess.check_output([str(args.host_moc), "-v"], text=True, stderr=subprocess.STDOUT).strip()
    if QT_VERSION not in moc_version:
        parser.error(f"主机 moc 版本必须与 Qt Windows {QT_VERSION} 一致，当前：{moc_version}")
    host_qt_cmake = Path("/usr/lib") / sysconfig.get_config_var("MULTIARCH") / "cmake"
    host_tool_packages = ("Qt6CoreTools", "Qt6GuiTools", "Qt6WidgetsTools")
    for name in host_tool_packages:
        if not (host_qt_cmake / name / f"{name}Config.cmake").is_file():
            parser.error(f"缺少 Linux 主机 Qt 工具包：{name}；请安装 qt6-base-dev")
    if not args.build_only and not args.server_host:
        parser.error("打包需要 --server-host")

    webp_root = args.webp_root.resolve()
    webp_library = webp_root / "lib/libwebp.a"
    if not webp_library.is_file() or not (webp_root / "include/webp/encode.h").is_file():
        parser.error("缺少 MinGW 静态 libwebp；请提供 --webp-root")

    build = PROJECT / "build"
    runtime = build / "windows-runtime"
    if runtime.exists():
        shutil.rmtree(runtime)
    runtime.mkdir(parents=True)
    run("7z", "x", "-y", f"-o{runtime}", args.veyon_installer, stdout=subprocess.DEVNULL)
    shutil.rmtree(runtime / "$PLUGINSDIR", ignore_errors=True)
    for name in ("veyon-core.dll", "libqca-qt6.dll", "veyon-master.exe", "veyon-server.exe"):
        if not (runtime / name).is_file():
            raise FileNotFoundError(f"官方 Veyon 安装包缺少 {name}")

    headers = build / "veyon-win"
    prepare_veyon_header(headers)
    libraries = build / "win-libs"
    libraries.mkdir(parents=True, exist_ok=True)
    core_library = libraries / "libveyon-core.a"
    qca_library = libraries / "libqca-qt6.a"
    import_library(runtime / "veyon-core.dll", core_library)
    import_library(runtime / "libqca-qt6.dll", qca_library)

    cmake_build = build / "windows"
    if cmake_build.exists():
        shutil.rmtree(cmake_build)
    run("cmake", "-S", CLIENT, "-B", cmake_build, "-G", "Ninja",
        f"-DCMAKE_TOOLCHAIN_FILE={CLIENT / 'cmake/windows-gnu.cmake'}",
        f"-DQt6_DIR={qt_dir / 'lib/cmake/Qt6'}",
        "-DQT_HOST_PATH=/usr",
        *(f"-D{name}_DIR={host_qt_cmake / name}" for name in host_tool_packages),
        f"-DVEYON_BUILD_DIR={headers}", f"-DVEYON_CORE_LIBRARY={core_library}",
        f"-DCLASSBRIDGE_QCA_IMPORT_LIBRARY={qca_library}",
        f"-DCLASSBRIDGE_HOST_MOC={args.host_moc.resolve()}",
        "-DCLASSBRIDGE_RUST_TARGET=x86_64-pc-windows-gnu",
        f"-DCLASSBRIDGE_WEBP_LIBRARY={webp_library}",
        f"-DCLASSBRIDGE_WEBP_INCLUDE_DIR={webp_root / 'include'}", "-DBUILD_TESTING=OFF")
    run("cmake", "--build", cmake_build, "--target", "classbridge-student", "classbridge-plugin", "--parallel", "2")
    shutil.copy2(cmake_build / "KoalaTeaching-Student.exe", runtime / "KoalaTeaching-Student.exe")
    shutil.copy2(cmake_build / "KoalaTeaching-Teacher.exe", runtime / "KoalaTeaching-Teacher.exe")
    (runtime / "veyon-master.exe").unlink()
    shutil.copy2(runtime / "veyon-configurator.exe", runtime / "KoalaTeaching-Settings.exe")
    shutil.copy2(cmake_build / "classbridge-plugin.dll", runtime / "plugins/classbridge-plugin.dll")
    shutil.copy2(cmake_build / "classbridge-transport.dll", runtime / "classbridge-transport.dll")
    feature_names = ("demo", "desktopservices", "textmessage", "filetransfer", "remoteaccess", "screenlock", "z-classbridge-platform")
    for name in feature_names:
        shutil.copy2(cmake_build / f"{name}.dll", runtime / "plugins" / f"{name}.dll")
    verify_runtime_imports(runtime, [
        runtime / "KoalaTeaching-Teacher.exe", runtime / "KoalaTeaching-Student.exe", runtime / "classbridge-transport.dll",
        runtime / "plugins/classbridge-plugin.dll", *(runtime / "plugins" / f"{name}.dll" for name in feature_names),
    ])
    if not args.build_only:
        pkg_args = [
            "--runtime", runtime,
            "--server-host", args.server_host,
            "--server-port", args.server_port,
        ]
        if args.oidc_issuer:
            pkg_args.extend(["--oidc-issuer", args.oidc_issuer])
        if args.disable_legacy_login:
            pkg_args.append("--disable-legacy-login")
        if args.update_url:
            pkg_args.extend(["--update-url", args.update_url])
        if args.version:
            pkg_args.extend(["--version", args.version])
        if args.ca_cert is not None:
            pkg_args.extend(["--ca-cert", args.ca_cert])
        run(sys.executable, CLIENT / "tools/package_windows.py", *pkg_args)


if __name__ == "__main__":
    main()
