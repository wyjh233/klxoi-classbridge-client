import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
import shutil


SEMVER_RE = re.compile(
    r"^[vV]?(?P<ver>(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)(?:-[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?)$"
)

INSTALLERS = {
    "teacher": ("考拉熊电子教室-老师端-安装.exe", "koala-teaching-teacher-{version}-setup.exe"),
    "student": ("考拉熊电子教室-学生端-安装.exe", "koala-teaching-student-{version}-setup.exe"),
}


def sha256_file(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest().lower()


def main():
    parser = argparse.ArgumentParser(description="生成考拉熊电子教室在线更新清单（latest.json）并整理安装包")
    parser.add_argument("--dist-dir", type=Path, required=True, help="包含中文本地安装包的目录")
    parser.add_argument("--version", required=True, help="发布版本号（SemVer，如 1.0.0）")
    parser.add_argument("--base-url", required=True, help="在线更新根目录 URL（如 https://classroom.klxoi.com/updates）")
    parser.add_argument("--output-dir", type=Path, required=True, help="输出 updates 目录（将生成 latest.json 与 releases/<version>/）")
    parser.add_argument("--notes", default="支持旧版 OJ 与 KLXOI 统一登录双模式，新增在线自动更新", help="更新说明文本")
    args = parser.parse_args()

    match = SEMVER_RE.fullmatch(args.version.strip())
    if not match:
        raise ValueError(f"版本号必须符合 SemVer 格式：{args.version}")
    version = match.group("ver")

    base_url = args.base_url.strip().rstrip("/")
    if not base_url.startswith(("https://", "http://")):
        raise ValueError(f"base-url 无效：{args.base_url}")

    dist_dir = args.dist_dir.resolve()
    output_dir = args.output_dir.resolve()
    release_dir = output_dir / "releases" / version
    release_dir.mkdir(parents=True, exist_ok=True)

    manifest = {
        "version": version,
        "published_at": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "notes": args.notes.strip(),
    }

    for role, (src_name, dst_template) in INSTALLERS.items():
        src = dist_dir / src_name
        if not src.is_file() or src.stat().st_size == 0:
            raise FileNotFoundError(f"缺少或为空的安装包：{src}")
        filename = dst_template.format(version=version)
        dst = release_dir / filename
        shutil.copy2(src, dst)
        manifest[role] = {
            "filename": filename,
            "url": f"{base_url}/releases/{version}/{filename}",
            "sha256": sha256_file(dst),
            "size": dst.stat().st_size,
        }

    manifest_path = output_dir / "latest.json"
    manifest_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(manifest_path)


if __name__ == "__main__":
    main()
