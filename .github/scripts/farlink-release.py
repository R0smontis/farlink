#!/usr/bin/env python3
"""Plan, assemble, and publish unified multi-platform Farlink releases."""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from typing import Iterable


ALL_PLATFORMS = ("macos", "windows", "linux", "android", "ios")
CORE_PLATFORMS = ("macos", "windows", "linux", "android", "ios")
STACKS = ("flutter",)
CHANNELS = ("prerelease", "stable")
RELEASE_MODES = ("artifacts", "draft", "publish")
SEMVER = re.compile(
    r"^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)"
    r"(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?$"
)
ROOT = Path(__file__).resolve().parents[2]


def _validate_semver(value: str, label: str = "version") -> re.Match[str]:
    match = SEMVER.fullmatch(value)
    if not match:
        raise ValueError(f"Invalid {label} {value!r}; expected SemVer X.Y.Z or X.Y.Z-pre")
    prerelease = match.group(4)
    if prerelease and any(part.isdigit() and len(part) > 1 and part[0] == "0" for part in prerelease.split(".")):
        raise ValueError(f"Invalid {label} {value!r}; numeric prerelease identifiers cannot have leading zeros")
    return match


def parse_bool(value: str | bool) -> bool:
    """Parse boolean strings from GitHub Actions inputs and environment variables."""
    if isinstance(value, bool):
        return value
    normalized = str(value).strip().lower()
    if normalized in ("true", "1", "yes"):
        return True
    if normalized in ("false", "0", "no"):
        return False
    raise ValueError(f"Invalid boolean value: {value!r}")


def _load_version_module(repo_root: Path):
    script_path = repo_root / "scripts" / "version.py"
    if not script_path.is_file():
        raise FileNotFoundError(f"Missing version helper: {script_path}")
    spec = importlib.util.spec_from_file_location("farlink_repo_version", script_path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load version helper from {script_path}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def read_client_versions(repo_root: Path = ROOT) -> dict[str, str]:
    """Read and validate synchronized client versions via scripts/version.py."""
    version_mod = _load_version_module(repo_root)
    snapshot = version_mod.Snapshot(repo_root)
    client_state = snapshot.state("client")
    desktop_state = snapshot.state("desktop")
    desktop_version = desktop_state["version"]
    base_version = client_state["version"]
    _validate_semver(desktop_version, "desktop version")
    _validate_semver(base_version, "base client version")
    if "-" in base_version:
        raise ValueError(f"Base client version must not contain prerelease suffix: {base_version!r}")
    if desktop_version.partition("-")[0] != base_version:
        raise ValueError(
            f"Desktop version {desktop_version!r} does not match base client version {base_version!r}"
        )
    return {
        "version": desktop_version,
        "base_version": base_version,
        "android_build": str(client_state["android_build"]),
        "ios_build": str(client_state["ios_build"]),
    }


def verify_existing_tag(tag: str, commit: str, repo_root: Path = ROOT) -> bool:
    """Return whether the tag exists on origin, rejecting a conflicting commit."""
    if not tag:
        return False
    ref = f"refs/tags/{tag}"
    output = subprocess.check_output(
        ["git", "ls-remote", "--tags", "origin", ref, f"{ref}^{{}}"],
        cwd=repo_root,
        text=True,
    )
    rows = [line.split() for line in output.splitlines() if line.strip()]
    if not rows:
        return False
    references = {name: sha for sha, name in rows}
    existing = references.get(f"{ref}^{{}}", references.get(ref))
    if existing != commit:
        raise RuntimeError(
            f"Release tag {tag!r} already exists on origin pointing to {existing}, expected {commit}"
        )
    return True


def _format_utc_timestamp(timestamp: str | None) -> str:
    if timestamp is not None:
        return timestamp
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def release_plan(
    *,
    event_name: str,
    ref_name: str,
    commit: str,
    minirtc_commit: str,
    version: str,
    base_version: str,
    android_build: str,
    ios_build: str,
    client_stack: str,
    channel: str,
    release_mode: str = "publish",
    selected: dict[str, bool],
    run_number: str,
    run_attempt: str,
    timestamp: str | None = None,
) -> dict[str, str]:
    """Compute the validated release plan outputs for GitHub Actions."""
    _validate_semver(version, "version")
    _validate_semver(base_version, "base_version")
    if "-" in base_version:
        raise ValueError(f"base_version must be numeric X.Y.Z without prerelease suffix: {base_version!r}")
    if version.partition("-")[0] != base_version:
        raise ValueError(f"version {version!r} does not share base_version {base_version!r}")
    if not commit.strip():
        raise ValueError("commit must not be empty")
    if not minirtc_commit.strip():
        raise ValueError("minirtc_commit must not be empty")
    if client_stack not in STACKS:
        raise ValueError(f"Unsupported client_stack {client_stack!r}; expected one of {STACKS}")
    if channel not in CHANNELS:
        raise ValueError(f"Unsupported channel {channel!r}; expected one of {CHANNELS}")

    if release_mode not in RELEASE_MODES:
        raise ValueError(f"Unsupported release_mode {release_mode!r}; expected one of {RELEASE_MODES}")

    unknown_platforms = sorted(set(selected) - set(ALL_PLATFORMS))
    if unknown_platforms:
        raise ValueError(f"Unsupported platforms: {', '.join(unknown_platforms)}")

    if event_name == "push" and ref_name.startswith("v"):
        expected_tag = f"v{version}"
        if ref_name != expected_tag:
            raise ValueError(f"Release tag {ref_name!r} does not match client version {expected_tag!r}")
        selections = {platform: (platform in CORE_PLATFORMS) for platform in ALL_PLATFORMS}
        effective_stack = "flutter"
        release_mode = "publish"
        prerelease = "-" in version
        asset_version = version
        tag = ref_name
    elif event_name == "push":
        if not run_number.isdigit() or int(run_number) <= 0:
            raise ValueError(f"Invalid positive run_number for prerelease tag: {run_number!r}")
        if not run_attempt.isdigit() or int(run_attempt) <= 0:
            raise ValueError(f"Invalid positive run_attempt for prerelease tag: {run_attempt!r}")
        selections = {platform: (platform in CORE_PLATFORMS) for platform in ALL_PLATFORMS}
        effective_stack = "flutter"
        release_mode = "publish"
        prerelease = True
        separator = "." if "-" in version else "-"
        asset_version = f"{version}{separator}pre.{int(run_number)}.{int(run_attempt)}"
        tag = f"v{asset_version}"
    else:
        selections = {platform: bool(selected.get(platform, False)) for platform in ALL_PLATFORMS}
        if not any(selections.values()):
            raise ValueError("Select at least one target platform")
        effective_stack = client_stack
        create_release = release_mode != "artifacts"
        prerelease = channel == "prerelease"
        if create_release and not prerelease:
            if "-" in version:
                raise ValueError(
                    f"Cannot publish a stable release from prerelease version {version!r}; "
                    "choose prerelease channel or bump client version first"
                )
            missing_core = [p for p in CORE_PLATFORMS if not selections[p]]
            if missing_core:
                raise ValueError(
                    f"Stable releases require all core platforms ({', '.join(CORE_PLATFORMS)}); "
                    f"missing: {', '.join(missing_core)}"
                )
        if create_release and prerelease:
            if not run_number.isdigit() or int(run_number) <= 0:
                raise ValueError(f"Invalid positive run_number for prerelease tag: {run_number!r}")
            if not run_attempt.isdigit() or int(run_attempt) <= 0:
                raise ValueError(f"Invalid positive run_attempt for prerelease tag: {run_attempt!r}")
            separator = "." if "-" in version else "-"
            asset_version = f"{version}{separator}pre.{int(run_number)}.{int(run_attempt)}"
            tag = f"v{asset_version}"
        else:
            asset_version = version
            tag = f"v{version}" if create_release else ""

    platforms_csv = ",".join(platform for platform in ALL_PLATFORMS if selections[platform])
    plan = {
        "timestamp": _format_utc_timestamp(timestamp),
        "version": version,
        "base_version": base_version,
        "asset_version": asset_version,
        "android_build": str(android_build),
        "ios_build": str(ios_build),
        "tag": tag,
        "commit": commit,
        "minirtc_commit": minirtc_commit,
        "client_stack": effective_stack,
        "prerelease": "true" if prerelease else "false",
        "release_mode": release_mode,
        "platforms": platforms_csv,
    }
    for platform in ALL_PLATFORMS:
        plan[platform] = "true" if selections[platform] else "false"
    return plan


def expected_assets(platforms: Iterable[str], client_stack: str, asset_version: str) -> dict[str, list[str]]:
    """Return expected release asset filenames keyed by platform."""
    if client_stack not in STACKS:
        raise ValueError(f"Unsupported client_stack {client_stack!r}; expected one of {STACKS}")
    if not asset_version.strip():
        raise ValueError("asset_version must not be empty")
    result: dict[str, list[str]] = {}
    for platform in platforms:
        if platform == "macos":
            result[platform] = [f"farlink-macos-arm64-{asset_version}.dmg"]
        elif platform == "windows":
            result[platform] = [
                f"farlink-windows-x64-{asset_version}-setup.exe",
                f"farlink-windows-x64-{asset_version}-portable.zip",
            ]
        elif platform == "linux":
            result[platform] = [f"farlink-linux-amd64-{asset_version}.tar.gz"]
        elif platform == "android":
            result[platform] = [f"farlink-android-arm64-{asset_version}.apk"]
        elif platform == "ios":
            result[platform] = [f"farlink-ios-arm64-unsigned-{asset_version}.ipa"]
        else:
            raise ValueError(f"Unsupported platform: {platform!r}")
    return result


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _write_checksums(path: Path, entries: list[tuple[str, str]]) -> None:
    lines = [f"{digest}  {name}\n" for digest, name in sorted(entries, key=lambda item: item[1])]
    path.write_text("".join(lines), encoding="utf-8")


def _build_checksums(platform: str, names: list[str], sources: dict[str, Path]) -> dict[str, str]:
    """Read the checksums packaged with the selected platform, including both Windows files."""
    directory = sources[names[0]].parent
    path = directory / f"SHA256SUMS.{platform}.txt"
    checksums = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        digest, _, name = line.partition("  ")
        if not re.fullmatch(r"[0-9a-f]{64}", digest) or name in checksums:
            raise ValueError(f"Invalid checksum entry in {path}")
        checksums[name] = digest
    if set(checksums) != set(names) or any(sources[name].parent != directory for name in names):
        raise ValueError(f"Unexpected files for {path}")
    return checksums


def assemble(
    *,
    artifacts_dir: Path,
    output_dir: Path,
    platforms: list[str],
    client_stack: str,
    version: str,
    asset_version: str,
    tag: str,
    commit: str,
    minirtc_commit: str,
    prerelease: bool,
    timestamp: str,
) -> dict:
    """Validate built platform artifacts, stage release files, and emit checksums + manifest."""
    if not platforms:
        raise ValueError("platforms must not be empty")
    expected_by_platform = expected_assets(platforms, client_stack, asset_version)
    expected_to_platform = {
        filename: platform
        for platform, filenames in expected_by_platform.items()
        for filename in filenames
    }

    found_expected: dict[str, Path] = {}
    for entry in sorted(artifacts_dir.rglob("*")):
        if not entry.is_file():
            continue
        if entry.name not in expected_to_platform:
            continue
        if entry.name in found_expected:
            raise ValueError(f"Duplicate expected release artifact: {entry.name}")
        found_expected[entry.name] = entry

    missing = sorted(
        filename
        for filename in expected_to_platform
        if filename not in found_expected or found_expected[filename].stat().st_size == 0
    )
    if missing:
        raise ValueError(f"Missing or empty release artifacts: {', '.join(missing)}")

    build_checksums = {}
    for platform, names in expected_by_platform.items():
        build_checksums.update(_build_checksums(platform, names, found_expected))

    if output_dir.exists():
        shutil.rmtree(output_dir)
    output_dir.mkdir(parents=True, exist_ok=True)

    asset_records: list[dict[str, object]] = []
    all_checksums: list[tuple[str, str]] = []
    macos_checksums: list[tuple[str, str]] = []
    windows_checksums: list[tuple[str, str]] = []

    for filename in sorted(expected_to_platform):
        platform = expected_to_platform[filename]
        src = found_expected[filename]
        dst = output_dir / filename
        shutil.copy2(src, dst)
        size = dst.stat().st_size
        digest = _sha256_file(dst)
        if digest != build_checksums[filename]:
            raise ValueError(f"SHA-256 mismatch for {filename}")
        asset_records.append(
            {
                "name": filename,
                "platform": platform,
                "size": size,
                "sha256": digest,
            }
        )
        all_checksums.append((digest, filename))
        if platform == "macos":
            macos_checksums.append((digest, filename))
        elif platform == "windows":
            windows_checksums.append((digest, filename))

    _write_checksums(output_dir / "SHA256SUMS", all_checksums)
    if "macos" in expected_by_platform:
        _write_checksums(output_dir / "SHA256SUMS.macos.txt", macos_checksums)
    if "windows" in expected_by_platform:
        _write_checksums(output_dir / "SHA256SUMS.windows.txt", windows_checksums)

    manifest = {
        "tag": tag,
        "version": version,
        "asset_version": asset_version,
        "client_stack": client_stack,
        "prerelease": prerelease,
        "commit": commit,
        "minirtc_commit": minirtc_commit,
        "timestamp": timestamp,
        "platforms": list(platforms),
        "assets": asset_records,
    }
    (output_dir / "release-manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return manifest


def _git_rev_parse(repo_root: Path, ref: str = "HEAD") -> str:
    return subprocess.check_output(["git", "rev-parse", ref], cwd=repo_root, text=True).strip()


def _write_github_output(output_path: Path, data: dict[str, str]) -> None:
    output_path.parent.mkdir(parents=True, exist_ok=True)
    with output_path.open("a", encoding="utf-8") as stream:
        for key, value in data.items():
            stream.write(f"{key}={value}\n")


def _format_size(num_bytes: int) -> str:
    if num_bytes >= 1024 * 1024:
        return f"{num_bytes / (1024 * 1024):.1f} MB"
    if num_bytes >= 1024:
        return f"{num_bytes / 1024:.1f} KB"
    return f"{num_bytes} B"


def _badge_for_asset(platform: str, filename: str, download_url: str) -> str:
    if platform == "android":
        label = "APK ARM64"
        badge = "https://img.shields.io/badge/APK-ARM64-168039?logo=android&logoColor=3DDC84"
    elif platform == "windows":
        if filename.endswith("-setup.exe"):
            label = "Setup x64"
            badge = "https://img.shields.io/badge/Setup-x64-327995?logo=windows&logoColor=white"
        else:
            label = "Portable x64"
            badge = "https://img.shields.io/badge/Portable-x64-59A8C5?logo=windows&logoColor=white"
    elif platform == "macos":
        label = "DMG Apple Silicon"
        badge = "https://img.shields.io/badge/DMG-Apple%20Silicon-000000?logo=apple&logoColor=white"
    elif platform == "linux":
        label = "Tarball amd64"
        badge = "https://img.shields.io/badge/Tarball-amd64-E44D31?logo=linux&logoColor=F8C700"
    elif platform == "ios":
        label = "IPA ARM64 Unsigned"
        badge = "https://img.shields.io/badge/IPA-ARM64%20Unsigned-0D96F6?logo=apple&logoColor=white"
    else:
        label = filename
        badge = "https://img.shields.io/badge/Download-Asset-4B5563"
    return f"[![{label}]({badge})]({download_url})"


def format_release_draft_notes(
    manifest: dict,
    *,
    repository: str = "R0smontis/farlink",
    extra_notes: str = "",
) -> str:
    """Format the GitHub Release draft Markdown body with a visual download table."""
    tag = str(manifest["tag"])
    base_url = f"https://github.com/{repository}/releases/download/{tag}"

    by_platform: dict[str, list[dict[str, object]]] = {}
    for item in manifest["assets"]:
        by_platform.setdefault(str(item["platform"]), []).append(item)

    platform_rows = [
        ("android", "Android"),
        ("windows", "Windows"),
        ("macos", "macOS"),
        ("linux", "Linux"),
        ("ios", "iOS"),
    ]

    lines = [
        f"# Farlink {tag}",
        "",
        "## 下载",
        "",
        "| 操作系统 | GitHub Releases |",
        "|:---|:---|",
    ]
    for key, display_name in platform_rows:
        assets = by_platform.get(key)
        if not assets:
            continue
        # Ensure Windows installer appears above portable zip.
        ordered = sorted(
            assets,
            key=lambda a: (
                0 if str(a["name"]).endswith("-setup.exe") else 1,
                str(a["name"]),
            ),
        )
        badges = "<br>".join(
            _badge_for_asset(key, str(a["name"]), f"{base_url}/{a['name']}")
            for a in ordered
        )
        lines.append(f"| {display_name} | {badges} |")

    lines.extend(
        [
            "",
            "<details>",
            "<summary>安装包校验信息（SHA-256）</summary>",
            "",
            "| 文件 | 平台 | 大小 | SHA-256 |",
            "| :--- | :--- | ---: | :--- |",
        ]
    )
    for item in manifest["assets"]:
        lines.append(
            f"| `{item['name']}` | `{item['platform']}` | {_format_size(int(item['size']))} | `{item['sha256']}` |"
        )
    lines.extend(["", "</details>"])

    cleaned_extra = extra_notes.strip()
    if cleaned_extra:
        lines.extend(["", "---", "", cleaned_extra])

    lines.append("")
    return "\n".join(lines)


def _format_assemble_summary(manifest: dict) -> str:
    lines = [
        f"## Farlink Release `{manifest['tag']}`",
        "",
        f"- **Version**: `{manifest['version']}` (assets: `{manifest['asset_version']}`)",
        f"- **Client stack**: `{manifest['client_stack']}`",
        f"- **Release type**: `{'prerelease' if manifest['prerelease'] else 'stable'}`",
        f"- **Source commit**: `{manifest['commit']}`",
        f"- **MiniRTC commit**: `{manifest['minirtc_commit']}`",
        f"- **Platforms**: `{', '.join(manifest['platforms'])}`",
        "",
        "| Asset | Platform | Size (bytes) | SHA-256 |",
        "| --- | --- | ---: | --- |",
    ]
    for item in manifest["assets"]:
        lines.append(
            f"| `{item['name']}` | `{item['platform']}` | {item['size']} | `{item['sha256']}` |"
        )
    lines.append("")
    return "\n".join(lines)


def _release_ids(repository: str, tag: str) -> list[str]:
    # The by-tag endpoint can miss drafts. Check every page and fail on API errors.
    return subprocess.check_output(
        ["gh", "api", f"repos/{repository}/releases?per_page=100", "--paginate",
         "--jq", f".[] | select(.tag_name == {json.dumps(tag)}) | .id"],
        text=True,
    ).split()


def _create_release(
    manifest: dict, mode: str, repository: str, files_dir: Path, notes: Path, repo_root: Path,
) -> None:
    tag = manifest["tag"]
    commit = manifest["commit"]
    prerelease = manifest["prerelease"]
    if mode not in ("draft", "publish") or tag != f"v{manifest['asset_version']}" or not commit:
        raise ValueError("Creating a release requires a release mode, matching version tag and commit")
    if not prerelease and ("-" in tag or set(manifest["platforms"]) != set(CORE_PLATFORMS)):
        raise ValueError("Stable releases require a stable version and all core platforms")
    if _release_ids(repository, tag):
        raise RuntimeError(f"Release or draft {tag} already exists; refusing to overwrite or publish it")

    files = sorted(files_dir.iterdir())
    digests = {asset["name"]: asset["sha256"] for asset in manifest["assets"]}
    for path in files:
        if path.name not in digests:
            digests[path.name] = _sha256_file(path)
    flags = ["--draft", "--repo", repository, "--target", commit, "--title", f"Farlink {tag}",
             "--notes-file", str(notes)]
    if prerelease:
        flags.extend(["--prerelease", "--latest=false"])
    subprocess.run(["gh", "release", "create", tag, *flags, *map(str, files)], check=True)

    # Pin the final edit to the verified draft, even if another run targets the same tag.
    ids = _release_ids(repository, tag)
    if len(ids) != 1 or not ids[0].isdigit():
        raise RuntimeError(f"Expected exactly one new draft for {tag}")
    endpoint = f"repos/{repository}/releases/{ids[0]}"
    draft = json.loads(subprocess.check_output(["gh", "api", endpoint], text=True))
    if not draft["draft"] or draft["tag_name"] != tag or draft["prerelease"] != prerelease:
        raise RuntimeError(f"Unexpected draft metadata for {tag}")
    uploaded = {asset["name"]: asset for asset in draft["assets"]}
    if len(uploaded) != len(draft["assets"]) or uploaded.keys() != digests.keys():
        raise RuntimeError(f"Unexpected draft assets for {tag}")
    for name, asset in uploaded.items():
        if (asset["state"] != "uploaded" or asset["size"] != (files_dir / name).stat().st_size
                or asset.get("digest") != f"sha256:{digests[name]}"):
            raise RuntimeError(f"Draft asset verification failed for {name}")

    # GitHub ignores target_commitish when the tag already exists.
    if not verify_existing_tag(tag, commit, repo_root) and draft["target_commitish"] != commit:
        raise RuntimeError(f"Unexpected draft target for {tag}")
    if mode == "publish":
        publish = ["gh", "api", endpoint, "--method", "PATCH", "-F", "draft=false",
                   "-F", f"prerelease={str(prerelease).lower()}", "--jq", ".html_url"]
        if prerelease:
            publish.extend(["-f", "make_latest=false"])
        subprocess.run(publish, check=True)


def _cmd_plan(args: argparse.Namespace) -> int:
    repo_root = Path(args.repo_root).resolve()
    versions = read_client_versions(repo_root)
    commit = args.commit or _git_rev_parse(repo_root, "HEAD")
    minirtc_commit = args.minirtc_commit or _git_rev_parse(repo_root / "deps" / "submodules" / "minirtc", "HEAD")

    selected = {platform: parse_bool(getattr(args, platform)) for platform in ALL_PLATFORMS}
    plan = release_plan(
        event_name=args.event_name,
        ref_name=args.ref_name,
        commit=commit,
        minirtc_commit=minirtc_commit,
        version=versions["version"],
        base_version=versions["base_version"],
        android_build=versions["android_build"],
        ios_build=versions["ios_build"],
        client_stack=args.client_stack,
        channel=args.channel,
        release_mode=args.release_mode,
        selected=selected,
        run_number=str(args.run_number),
        run_attempt=str(args.run_attempt),
        timestamp=args.timestamp,
    )
    if not args.skip_tag_check and plan["release_mode"] != "artifacts":
        verify_existing_tag(plan["tag"], plan["commit"], repo_root)

    if args.github_output:
        _write_github_output(Path(args.github_output), plan)
    print(json.dumps(plan, ensure_ascii=False, indent=2))
    return 0


def _cmd_assemble(args: argparse.Namespace) -> int:
    repo_root = Path(args.repo_root).resolve()
    if args.release_mode and (args.skip_tag_check or not args.notes_file):
        raise ValueError("Creating a release requires tag verification and --notes-file")
    platforms = [item.strip() for item in args.platforms.split(",") if item.strip()]
    prerelease = parse_bool(args.prerelease)
    if not args.skip_tag_check:
        verify_existing_tag(args.tag, args.commit, repo_root)
    manifest = assemble(
        artifacts_dir=Path(args.artifacts_dir),
        output_dir=Path(args.output_dir),
        platforms=platforms,
        client_stack=args.client_stack,
        version=args.version,
        asset_version=args.asset_version,
        tag=args.tag,
        commit=args.commit,
        minirtc_commit=args.minirtc_commit,
        prerelease=prerelease,
        timestamp=args.timestamp,
    )
    if args.notes_file:
        notes_path = Path(args.notes_file)
        notes_path.parent.mkdir(parents=True, exist_ok=True)
        extra_notes = ""
        if args.append_notes_file and Path(args.append_notes_file).is_file():
            extra_notes = Path(args.append_notes_file).read_text(encoding="utf-8")
        notes_path.write_text(
            format_release_draft_notes(
                manifest,
                repository=args.repository,
                extra_notes=extra_notes,
            ),
            encoding="utf-8",
        )
        if args.release_mode:
            _create_release(
                manifest, args.release_mode, args.repository, Path(args.output_dir), notes_path, repo_root,
            )
    if args.summary_file:
        summary_path = Path(args.summary_file)
        summary_path.parent.mkdir(parents=True, exist_ok=True)
        with summary_path.open("a", encoding="utf-8") as stream:
            stream.write(_format_assemble_summary(manifest))
            if args.release_mode:
                status = "Published" if args.release_mode == "publish" else "Draft created"
                stream.write(f"\n**{status}**\n")
    print(json.dumps(manifest, ensure_ascii=False, indent=2))
    return 0


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    plan = sub.add_parser("plan", help="Validate workflow inputs and emit release plan")
    plan.add_argument("--repo-root", default=str(ROOT))
    plan.add_argument("--event-name", default=os.environ.get("GITHUB_EVENT_NAME", "workflow_dispatch"))
    plan.add_argument("--ref-name", default=os.environ.get("GITHUB_REF_NAME", ""))
    plan.add_argument("--commit", default=os.environ.get("SOURCE_COMMIT", ""))
    plan.add_argument("--minirtc-commit", default=os.environ.get("MINIRTC_COMMIT", ""))
    plan.add_argument("--client-stack", default=os.environ.get("CLIENT_STACK", "flutter"))
    plan.add_argument("--channel", default=os.environ.get("RELEASE_CHANNEL", "prerelease"))
    plan.add_argument("--release-mode", choices=RELEASE_MODES, default=os.environ.get("RELEASE_MODE", "publish"))
    for platform in ALL_PLATFORMS:
        plan.add_argument(
            f"--{platform}",
            default=os.environ.get(f"BUILD_{platform.upper()}", "true"),
        )
    plan.add_argument("--run-number", default=os.environ.get("GITHUB_RUN_NUMBER", "1"))
    plan.add_argument("--run-attempt", default=os.environ.get("GITHUB_RUN_ATTEMPT", "1"))
    plan.add_argument("--timestamp", default=None)
    plan.add_argument("--github-output", default=os.environ.get("GITHUB_OUTPUT", ""))
    plan.add_argument("--skip-tag-check", action="store_true")

    asm = sub.add_parser("assemble", help="Verify downloaded artifacts and generate checksums + manifest")
    asm.add_argument("--release-mode", choices=("draft", "publish"),
                     help="Also create a verified GitHub draft and optionally publish it")
    asm.add_argument("--repo-root", default=str(ROOT))
    asm.add_argument("--artifacts-dir", required=True)
    asm.add_argument("--output-dir", required=True)
    asm.add_argument("--platforms", default=os.environ.get("PLATFORMS", ""))
    asm.add_argument("--client-stack", default=os.environ.get("CLIENT_STACK", "flutter"))
    asm.add_argument("--version", default=os.environ.get("APP_VERSION", ""))
    asm.add_argument("--asset-version", default=os.environ.get("ASSET_VERSION", ""))
    asm.add_argument("--tag", default=os.environ.get("TAG", ""))
    asm.add_argument("--commit", default=os.environ.get("TARGET_COMMIT", ""))
    asm.add_argument("--minirtc-commit", default=os.environ.get("MINIRTC_COMMIT", ""))
    asm.add_argument("--prerelease", default=os.environ.get("PRERELEASE", "true"))
    asm.add_argument("--timestamp", default=os.environ.get("BUILD_TIMESTAMP", ""))
    asm.add_argument("--summary-file", default=os.environ.get("GITHUB_STEP_SUMMARY", ""))
    asm.add_argument("--notes-file", default="")
    asm.add_argument("--append-notes-file", default="")
    asm.add_argument("--repository", default=os.environ.get("GITHUB_REPOSITORY", "R0smontis/farlink"))
    asm.add_argument("--skip-tag-check", action="store_true")

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = _build_parser()
    args = parser.parse_args(argv)
    if args.command == "plan":
        return _cmd_plan(args)
    if args.command == "assemble":
        return _cmd_assemble(args)
    parser.error(f"Unknown command: {args.command}")
    return 2


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as exc:
        print(f"farlink-release error: {exc}", file=sys.stderr)
        raise SystemExit(1)
