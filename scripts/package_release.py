#!/usr/bin/env python3
"""Stage, verify, and package Ink toolchain releases across Windows, Linux, and macOS.

Requires Python 3.10 or newer.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import zipfile


REPO_ROOT = Path(__file__).resolve().parent.parent
CONFIG_DEF_PATH = REPO_ROOT / "src" / "include" / "ink" / "core" / "config" / "config.def"
DEFAULT_GITHUB_REPO = "ink-programming-language/ink"


class PackagingError(RuntimeError):
    """Expected build, staging, verification, or packaging error."""


def detect_default_version() -> str:
    if CONFIG_DEF_PATH.is_file():
        content = CONFIG_DEF_PATH.read_text(encoding="utf-8-sig")
        match = re.search(r'INK_CONFIG\(\s*InkVersion\s*,\s*"INK_VERSION"\s*,\s*"([^"]+)"\s*\)', content)
        if match:
            return match.group(1)
    return "0.0.2"


def sha256_file(path: Path) -> str:
    hasher = hashlib.sha256()
    with path.open("rb") as handle:
        while chunk := handle.read(1024 * 1024):
            hasher.update(chunk)
    return hasher.hexdigest()


def run_command(command: list[str], cwd: Path | None = None, env: dict[str, str] | None = None, capture: bool = False) -> subprocess.CompletedProcess:
    display = " ".join(command)
    print(f"+ {display}", flush=True)
    result = subprocess.run(command, cwd=cwd, env=env, stdout=subprocess.PIPE if capture else None, stderr=subprocess.PIPE if capture else None, text=True if capture else False, check=False)
    if result.returncode != 0:
        detail = ""
        if capture:
            detail = "\n" + ((result.stderr or "") + (result.stdout or "")).strip()
        raise PackagingError(f"command failed with exit code {result.returncode}: {display}{detail}")
    return result


def write_lf_text(path: Path, text: str, executable: bool = False) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    normalized = text.replace("\r\n", "\n").replace("\r", "\n")
    path.write_bytes(normalized.encode("utf-8"))
    if executable and os.name != "nt":
        path.chmod(0o755)


def copy_text_with_lf(src: Path, dst: Path, executable: bool = False) -> None:
    write_lf_text(dst, src.read_text(encoding="utf-8"), executable=executable)


def find_runtime_library(stage_dir: Path) -> Path:
    for lib_dir_name in ("lib", "lib64"):
        for candidate_name in ("ink_runtime.lib", "libink_runtime.a"):
            candidate = stage_dir / lib_dir_name / candidate_name
            if candidate.is_file():
                return candidate
    raise PackagingError(f"ink_runtime static library not found under {stage_dir / 'lib'}")


def find_executable(bin_dir: Path, name: str) -> Path:
    suffix = ".exe" if os.name == "nt" else ""
    candidate = bin_dir / f"{name}{suffix}"
    if candidate.is_file():
        return candidate
    fallback = bin_dir / name
    if fallback.is_file():
        return fallback
    raise PackagingError(f"expected executable '{name}' not found in {bin_dir}")


def detect_sysroot_triple(stage_dir: Path) -> tuple[str, list[str]]:
    sysroot_root = stage_dir / "lib" / "ink" / "sysroot"
    if not sysroot_root.is_dir():
        raise PackagingError(f"sysroot directory missing after ink-std-build: {sysroot_root}")
    manifests = sorted(sysroot_root.glob("*/delivery_manifest.json"))
    if len(manifests) != 1:
        raise PackagingError(f"expected exactly 1 delivery_manifest.json under {sysroot_root}, found {len(manifests)}")
    data = json.loads(manifests[0].read_text(encoding="utf-8"))
    target = data.get("target")
    if not isinstance(target, str) or not target:
        raise PackagingError(f"invalid target in {manifests[0]}")
    packages = [pkg["name"] for pkg in data.get("packages", []) if isinstance(pkg, dict) and isinstance(pkg.get("name"), str)]
    return target, packages


def detect_target_os(triple: str) -> str:
    lower = triple.lower()
    if "windows" in lower:
        return "windows"
    if "darwin" in lower or "apple" in lower or "macos" in lower:
        return "macos"
    return "linux"


def detect_target_arch(triple: str) -> str:
    head = triple.split("-", 1)[0].lower()
    if head in {"aarch64", "arm64"}:
        return "aarch64"
    if head in {"x86_64", "amd64"}:
        return "x86_64"
    return head


def verify_installed_toolchain(install_dir: Path, test_lld: bool = False) -> None:
    bin_dir = install_dir / "bin"
    ink_exe = find_executable(bin_dir, "ink")
    clean_env = dict(os.environ)
    clean_env.pop("INK_SYSROOT", None)
    clean_env.pop("INK_TOOLCHAIN", None)

    for tool_name in ("ink", "inkc", "ink-lsp", "ink-fmt", "ink-lint", "ink-test", "ink-doc", "ink-meta", "ink-demangle", "inkup"):
        tool_exe = find_executable(bin_dir, tool_name)
        run_command([str(tool_exe), "--version"], env=clean_env)

    with tempfile.TemporaryDirectory(prefix="ink-verify-") as tmp_root_str:
        tmp_root = Path(tmp_root_str)
        app_dir = tmp_root / "smoke_app"
        run_command([str(ink_exe), "new", "--bin", "--vcs", "none", str(app_dir)], env=clean_env)
        main_file = app_dir / "src" / "mod.ink"
        main_file.write_text("func add(a: i32, b: i32) -> i32 {\n    return a + b;\n}\n\nfunc main() -> i32 {\n    const total = add(20, 22);\n    if (total == 42) {\n        return 0;\n    }\n    return 1;\n}\n", encoding="utf-8")
        run_command([str(ink_exe), "check"], cwd=app_dir, env=clean_env)
        run_command([str(ink_exe), "run", "--linker", "system"], cwd=app_dir, env=clean_env)

        suffix = ".exe" if os.name == "nt" else ""
        lld_worker = bin_dir / f"ink-lld-worker{suffix}"
        if test_lld and lld_worker.is_file():
            if os.name == "nt":
                run_command([str(ink_exe), "clean"], cwd=app_dir, env=clean_env)
                run_command([str(ink_exe), "run", "--linker", "lld"], cwd=app_dir, env=clean_env)
            else:
                flavor = "darwin" if platform.system() == "Darwin" else "elf"
                run_command([str(lld_worker), "--flavor", flavor, "--result-file", str(tmp_root / "probe.bin"), "--", "--version"], env=clean_env)

    print(f"OK: verified Ink toolchain at {install_dir}")


def cmd_stage(args: argparse.Namespace) -> int:
    build_dir = Path(args.build_dir).resolve()
    stage_dir = Path(args.stage_dir).resolve()
    version = args.version or detect_default_version()

    if not build_dir.is_dir():
        raise PackagingError(f"build directory does not exist: {build_dir}")
    if stage_dir.exists():
        shutil.rmtree(stage_dir)
    stage_dir.mkdir(parents=True, exist_ok=True)

    install_cmd = ["cmake", "--install", str(build_dir), "--component", "ink", "--prefix", str(stage_dir)]
    if args.config:
        install_cmd.extend(["--config", args.config])
    run_command(install_cmd)

    bin_dir = stage_dir / "bin"
    std_builder = find_executable(bin_dir, "ink-std-build")
    runtime_lib = find_runtime_library(stage_dir)
    std_manifest = stage_dir / "share" / "ink" / "std" / "std_build_manifest.json"
    if not std_manifest.is_file():
        raise PackagingError(f"standard library manifest missing: {std_manifest}")

    sysroot_out = stage_dir / "lib" / "ink" / "sysroot"
    build_env = dict(os.environ)
    build_env.pop("INK_SYSROOT", None)
    std_cmd = [str(std_builder), "--manifest", str(std_manifest), "--sysroot-out", str(sysroot_out), "--runtime-lib", str(runtime_lib)]
    if args.target:
        std_cmd.extend(["--target", args.target])
    run_command(std_cmd, env=build_env)

    triple, std_packages = detect_sysroot_triple(stage_dir)
    target_os = detect_target_os(triple)
    toolchain_name = f"{version}-{triple}"

    tools = sorted(entry.name for entry in bin_dir.iterdir() if entry.is_file())
    suffix = ".exe" if target_os == "windows" else ""
    has_lld_worker = (bin_dir / f"ink-lld-worker{suffix}").is_file()
    has_libclang = any(name.lower().startswith("libclang") for name in tools)

    manifest_toml = (
        f'version = "{version}"\n'
        f'target = "{triple}"\n'
        f'toolchain = "{toolchain_name}"\n'
    )
    write_lf_text(stage_dir / "toolchain-manifest.toml", manifest_toml)

    metadata = {
        "schema_version": 1,
        "version": version,
        "target_triple": triple,
        "toolchain_name": toolchain_name,
        "target_os": target_os,
        "target_arch": detect_target_arch(triple),
        "tools": tools,
        "has_lld_worker": has_lld_worker,
        "has_libclang": has_libclang,
        "sysroot_packages": std_packages,
    }
    metadata_path = stage_dir / "share" / "ink" / "release_metadata.json"
    write_lf_text(metadata_path, json.dumps(metadata, indent=2) + "\n")

    if target_os == "windows":
        win_pkg_dir = REPO_ROOT / "packaging" / "windows"
        for helper in ("install.ps1", "install.cmd", "uninstall.ps1"):
            shutil.copy2(win_pkg_dir / helper, stage_dir / helper)
    else:
        unix_pkg_dir = REPO_ROOT / "packaging" / "unix"
        for helper in ("install.sh", "uninstall.sh"):
            copy_text_with_lf(unix_pkg_dir / helper, stage_dir / helper, executable=True)

    if not args.skip_verify:
        verify_installed_toolchain(stage_dir, test_lld=has_lld_worker)

    print(f"OK: staged Ink {version} ({triple}) at {stage_dir}")
    return 0


def build_zip_archive(stage_dir: Path, archive_path: Path, root_name: str) -> None:
    archive_path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(archive_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for file_path in sorted(stage_dir.rglob("*")):
            if not file_path.is_file():
                continue
            rel = file_path.relative_to(stage_dir).as_posix()
            zf.write(file_path, arcname=f"{root_name}/{rel}")


def build_tar_gz_archive(stage_dir: Path, archive_path: Path, root_name: str) -> None:
    archive_path.parent.mkdir(parents=True, exist_ok=True)
    with tarfile.open(archive_path, "w:gz") as tf:
        for entry in sorted(stage_dir.rglob("*")):
            rel = entry.relative_to(stage_dir).as_posix()
            arcname = f"{root_name}/{rel}"
            info = tf.gettarinfo(str(entry), arcname=arcname)
            info.uid = 0
            info.gid = 0
            info.uname = "root"
            info.gname = "root"
            if entry.is_file():
                is_exec = rel.startswith("bin/") or rel in {"install.sh", "uninstall.sh"} or bool(entry.stat().st_mode & stat.S_IXUSR)
                info.mode = 0o755 if is_exec else 0o644
                with entry.open("rb") as handle:
                    tf.addfile(info, handle)
            elif entry.is_dir():
                info.mode = 0o755
                tf.addfile(info)


def build_self_extracting_run(tarball_path: Path, run_path: Path, version: str, triple: str) -> None:
    header_template = (REPO_ROOT / "packaging" / "unix" / "self_extract_header.sh").read_text(encoding="utf-8")
    payload_digest = sha256_file(tarball_path)
    header = (
        header_template.replace("@@INK_VERSION@@", version)
        .replace("@@INK_TRIPLE@@", triple)
        .replace("@@PAYLOAD_SHA256@@", payload_digest)
        .replace("\r\n", "\n")
        .replace("\r", "\n")
    )
    if not header.endswith("\n"):
        header += "\n"
    run_path.parent.mkdir(parents=True, exist_ok=True)
    with run_path.open("wb") as out_handle:
        out_handle.write(header.encode("utf-8"))
        with tarball_path.open("rb") as tar_handle:
            shutil.copyfileobj(tar_handle, out_handle)
    if os.name != "nt":
        run_path.chmod(0o755)


def locate_iscc(explicit_path: str | None) -> Path | None:
    if explicit_path:
        path = Path(explicit_path)
        return path if path.is_file() else None
    found = shutil.which("ISCC") or shutil.which("iscc")
    if found:
        return Path(found)
    for candidate in (
        Path(r"C:\Program Files (x86)\Inno Setup 6\ISCC.exe"),
        Path(r"C:\Program Files\Inno Setup 6\ISCC.exe"),
    ):
        if candidate.is_file():
            return candidate
    return None


def build_windows_setup_exe(stage_dir: Path, output_dir: Path, version: str, triple: str, iscc_path: Path) -> Path:
    iss_path = REPO_ROOT / "packaging" / "windows" / "ink_setup.iss"
    base_name = f"ink-{version}-{triple}-setup"
    output_dir.mkdir(parents=True, exist_ok=True)
    cmd = [
        str(iscc_path),
        f"/DInkVersion={version}",
        f"/DInkTriple={triple}",
        f"/DSourceDir={stage_dir}",
        f"/DOutputDir={output_dir}",
        f"/DOutputBaseFilename={base_name}",
        str(iss_path),
    ]
    run_command(cmd)
    exe_path = output_dir / f"{base_name}.exe"
    if not exe_path.is_file():
        raise PackagingError(f"Inno Setup did not produce expected installer: {exe_path}")
    return exe_path


def build_macos_pkg(stage_dir: Path, output_dir: Path, version: str, triple: str) -> Path:
    pkgbuild = shutil.which("pkgbuild")
    productbuild = shutil.which("productbuild")
    if not pkgbuild or not productbuild:
        raise PackagingError("macOS pkgbuild/productbuild tools were not found on PATH")

    output_dir.mkdir(parents=True, exist_ok=True)
    pkg_out = output_dir / f"ink-{version}-{triple}.pkg"
    host_arch = "arm64" if detect_target_arch(triple) == "aarch64" else "x86_64"

    with tempfile.TemporaryDirectory(prefix="ink-macos-pkg-") as tmp_str:
        tmp_dir = Path(tmp_str)
        payload_root = tmp_dir / "payload"
        shutil.copytree(stage_dir, payload_root)
        for skipped in ("install.sh", "uninstall.sh"):
            skipped_path = payload_root / skipped
            if skipped_path.exists():
                skipped_path.unlink()

        scripts_dir = tmp_dir / "scripts"
        scripts_dir.mkdir()
        postinstall_src = (REPO_ROOT / "packaging" / "macos" / "postinstall.sh.in").read_text(encoding="utf-8")
        postinstall = postinstall_src.replace("@@INK_VERSION@@", version).replace("@@INK_TRIPLE@@", triple)
        write_lf_text(scripts_dir / "postinstall", postinstall, executable=True)

        component_pkg = tmp_dir / "ink-toolchain-component.pkg"
        run_command(
            [
                pkgbuild,
                "--root",
                str(payload_root),
                "--scripts",
                str(scripts_dir),
                "--identifier",
                "org.ink-lang.toolchain",
                "--version",
                version,
                "--install-location",
                f"/Library/Ink/toolchains/{version}-{triple}",
                str(component_pkg),
            ]
        )

        resources_dir = tmp_dir / "resources"
        resources_dir.mkdir()
        shutil.copy2(REPO_ROOT / "LICENSE", resources_dir / "LICENSE")

        dist_template = (REPO_ROOT / "packaging" / "macos" / "distribution.xml.in").read_text(encoding="utf-8")
        dist_xml = (
            dist_template.replace("@@INK_VERSION@@", version)
            .replace("@@INK_TRIPLE@@", triple)
            .replace("@@MACOS_HOST_ARCH@@", host_arch)
        )
        dist_path = tmp_dir / "distribution.xml"
        write_lf_text(dist_path, dist_xml)

        run_command(
            [
                productbuild,
                "--distribution",
                str(dist_path),
                "--resources",
                str(resources_dir),
                "--package-path",
                str(tmp_dir),
                str(pkg_out),
            ]
        )

    if not pkg_out.is_file():
        raise PackagingError(f"productbuild did not produce expected package: {pkg_out}")
    return pkg_out


def cmd_package(args: argparse.Namespace) -> int:
    stage_dir = Path(args.stage_dir).resolve()
    output_dir = Path(args.output_dir).resolve()
    metadata_path = stage_dir / "share" / "ink" / "release_metadata.json"
    if not metadata_path.is_file():
        raise PackagingError(f"staged release_metadata.json missing: {metadata_path}")
    metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
    version = args.version or metadata["version"]
    triple = args.triple or metadata["target_triple"]
    target_os = detect_target_os(triple)
    root_name = f"ink-{version}-{triple}"

    output_dir.mkdir(parents=True, exist_ok=True)
    produced: list[Path] = []

    if target_os == "windows":
        zip_path = output_dir / f"{root_name}.zip"
        build_zip_archive(stage_dir, zip_path, root_name)
        produced.append(zip_path)

        iscc = locate_iscc(args.iscc)
        if iscc is not None:
            produced.append(build_windows_setup_exe(stage_dir, output_dir, version, triple, iscc))
        elif args.require_native_installer:
            raise PackagingError("Inno Setup compiler (ISCC.exe) was not found; install Inno Setup 6 or pass --iscc")
        else:
            print("Warning: ISCC.exe not found; skipped Windows .exe setup generation (portable .zip created).")
    else:
        tar_path = output_dir / f"{root_name}.tar.gz"
        build_tar_gz_archive(stage_dir, tar_path, root_name)
        produced.append(tar_path)

        run_path = output_dir / f"{root_name}-installer.run"
        build_self_extracting_run(tar_path, run_path, version, triple)
        produced.append(run_path)

        if target_os == "macos":
            if platform.system() == "Darwin":
                produced.append(build_macos_pkg(stage_dir, output_dir, version, triple))
            elif args.require_native_installer:
                raise PackagingError("macOS .pkg packaging requires running on macOS")

    for item in produced:
        print(f"OK: created {item} ({item.stat().st_size} bytes, sha256={sha256_file(item)})")
    return 0


def classify_release_asset(filename: str, version: str) -> tuple[str, str] | None:
    prefix = f"ink-{version}-"
    if not filename.startswith(prefix):
        return None
    rest = filename[len(prefix):]
    for suffix, kind in (
        ("-setup.exe", "windows-installer-exe"),
        ("-installer.run", "unix-installer-run"),
        (".pkg", "macos-installer-pkg"),
        (".tar.gz", "portable-tar-gz"),
        (".zip", "portable-zip"),
    ):
        if rest.endswith(suffix):
            return rest[:-len(suffix)], kind
    return None


def cmd_manifest(args: argparse.Namespace) -> int:
    input_dir = Path(args.input_dir).resolve()
    output_dir = Path(args.output_dir).resolve()
    version = args.version or detect_default_version()
    tag = args.tag or f"v{version}"
    repo = args.repo or DEFAULT_GITHUB_REPO

    output_dir.mkdir(parents=True, exist_ok=True)
    files = sorted(path for path in input_dir.rglob("*") if path.is_file() and classify_release_asset(path.name, version) is not None)
    if not files:
        raise PackagingError(f"no release assets matching 'ink-{version}-*' found under {input_dir}")

    checksum_lines: list[str] = []
    assets: list[dict[str, object]] = []
    seen_names: set[str] = set()
    for asset_path in files:
        if asset_path.name in seen_names:
            raise PackagingError(f"duplicate release asset filename: {asset_path.name}")
        seen_names.add(asset_path.name)
        classified = classify_release_asset(asset_path.name, version)
        assert classified is not None
        triple, kind = classified
        digest = sha256_file(asset_path)
        size = asset_path.stat().st_size
        checksum_lines.append(f"{digest}  {asset_path.name}")
        assets.append(
            {
                "filename": asset_path.name,
                "target_triple": triple,
                "os": detect_target_os(triple),
                "arch": detect_target_arch(triple),
                "kind": kind,
                "size_bytes": size,
                "sha256": digest,
                "url": f"https://github.com/{repo}/releases/download/{tag}/{asset_path.name}",
            }
        )

    sums_path = output_dir / "SHA256SUMS.txt"
    write_lf_text(sums_path, "\n".join(checksum_lines) + "\n")

    manifest = {
        "schema_version": 1,
        "version": version,
        "tag": tag,
        "repository": repo,
        "assets": assets,
    }
    manifest_path = output_dir / "release-manifest.json"
    write_lf_text(manifest_path, json.dumps(manifest, indent=2) + "\n")

    print(f"OK: wrote {sums_path} and {manifest_path} ({len(assets)} assets)")
    return 0


def cmd_verify(args: argparse.Namespace) -> int:
    verify_installed_toolchain(Path(args.install_dir).resolve(), test_lld=args.test_lld)
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)

    stage_parser = subparsers.add_parser("stage", help="Install Ink components, build stdlib sysroot, and verify.")
    stage_parser.add_argument("--build-dir", required=True, help="CMake build directory.")
    stage_parser.add_argument("--stage-dir", required=True, help="Output staging directory.")
    stage_parser.add_argument("--version", default="", help="Release version string (default: config.def).")
    stage_parser.add_argument("--config", default="", help="CMake build config for multi-config generators.")
    stage_parser.add_argument("--target", default="", help="Optional explicit target triple for ink-std-build.")
    stage_parser.add_argument("--skip-verify", action="store_true", help="Skip compile-and-run smoke test.")
    stage_parser.set_defaults(func=cmd_stage)

    pkg_parser = subparsers.add_parser("package", help="Build platform installers and portable archives from a staged toolchain.")
    pkg_parser.add_argument("--stage-dir", required=True, help="Staged toolchain directory from 'stage'.")
    pkg_parser.add_argument("--output-dir", required=True, help="Directory for generated installers and archives.")
    pkg_parser.add_argument("--version", default="", help="Override version string.")
    pkg_parser.add_argument("--triple", default="", help="Override target triple.")
    pkg_parser.add_argument("--iscc", default="", help="Explicit path to Inno Setup ISCC.exe.")
    pkg_parser.add_argument("--require-native-installer", action="store_true", help="Fail if native platform installer tool is unavailable.")
    pkg_parser.set_defaults(func=cmd_package)

    man_parser = subparsers.add_parser("manifest", help="Generate SHA256SUMS.txt and release-manifest.json.")
    man_parser.add_argument("--input-dir", required=True, help="Directory containing collected platform release assets.")
    man_parser.add_argument("--output-dir", required=True, help="Directory to write checksums and manifest.")
    man_parser.add_argument("--version", default="", help="Release version string (default: config.def).")
    man_parser.add_argument("--tag", default="", help="Release tag name (default: v<version>).")
    man_parser.add_argument("--repo", default=DEFAULT_GITHUB_REPO, help="GitHub owner/repo slug.")
    man_parser.set_defaults(func=cmd_manifest)

    ver_parser = subparsers.add_parser("verify", help="Run isolated compile-and-run smoke verification on an installed toolchain.")
    ver_parser.add_argument("--install-dir", required=True, help="Installed toolchain root directory.")
    ver_parser.add_argument("--test-lld", action="store_true", help="Also verify linking with --linker lld.")
    ver_parser.set_defaults(func=cmd_verify)

    return parser


def main() -> int:
    parser = build_parser()
    args = parser.parse_args()
    try:
        return args.func(args)
    except PackagingError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
