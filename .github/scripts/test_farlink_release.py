#!/usr/bin/env python3
"""Unit tests for .github/scripts/farlink-release.py."""

from __future__ import annotations

import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock


SCRIPT_DIR = Path(__file__).resolve().parent
SCRIPT_PATH = SCRIPT_DIR / "farlink-release.py"


def _load_module():
    spec = importlib.util.spec_from_file_location("farlink_release", SCRIPT_PATH)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load {SCRIPT_PATH}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


FR = _load_module()


def _all_false() -> dict[str, bool]:
    return {platform: False for platform in FR.ALL_PLATFORMS}


def _core_selected() -> dict[str, bool]:
    return {platform: (platform in FR.CORE_PLATFORMS) for platform in FR.ALL_PLATFORMS}


class FarlinkReleaseTests(unittest.TestCase):
    def test_read_client_versions_matches_workspace(self) -> None:
        versions = FR.read_client_versions(FR.ROOT)
        self.assertEqual(versions["version"], "1.8.0-beta.8")
        self.assertEqual(versions["base_version"], "1.8.0")
        self.assertEqual(versions["android_build"], "7")
        self.assertEqual(versions["ios_build"], "9")

    def test_tag_push_prerelease_defaults(self) -> None:
        plan = FR.release_plan(
            event_name="push",
            ref_name="v1.8.0-beta.8",
            commit="a" * 40,
            minirtc_commit="b" * 40,
            version="1.8.0-beta.8",
            base_version="1.8.0",
            android_build="7",
            ios_build="9",
            client_stack="legacy",
            channel="stable",
            build_only=True,
            selected=_all_false(),
            run_number="4",
            run_attempt="2",
            timestamp="2026-12-10T12:00:00Z",
        )
        self.assertEqual(plan["client_stack"], "flutter")
        self.assertEqual(plan["prerelease"], "true")
        self.assertEqual(plan["publish"], "true")
        self.assertEqual(plan["asset_version"], "1.8.0-beta.8")
        self.assertEqual(plan["tag"], "v1.8.0-beta.8")
        self.assertEqual(plan["platforms"], "macos,windows,android,ios")
        self.assertEqual(plan["linux"], "false")

    def test_tag_push_stable_version(self) -> None:
        plan = FR.release_plan(
            event_name="push",
            ref_name="v1.8.0",
            commit="a" * 40,
            minirtc_commit="b" * 40,
            version="1.8.0",
            base_version="1.8.0",
            android_build="7",
            ios_build="9",
            client_stack="flutter",
            channel="prerelease",
            build_only=False,
            selected=_all_false(),
            run_number="1",
            run_attempt="1",
            timestamp="2026-12-10T12:00:00Z",
        )
        self.assertEqual(plan["prerelease"], "false")
        self.assertEqual(plan["publish"], "true")
        self.assertEqual(plan["asset_version"], "1.8.0")
        self.assertEqual(plan["tag"], "v1.8.0")

    def test_tag_push_mismatch_rejected(self) -> None:
        with self.assertRaisesRegex(ValueError, "does not match"):
            FR.release_plan(
                event_name="push",
                ref_name="v1.8.1",
                commit="a" * 40,
                minirtc_commit="b" * 40,
                version="1.8.0-beta.8",
                base_version="1.8.0",
                android_build="7",
                ios_build="9",
                client_stack="flutter",
                channel="prerelease",
                build_only=False,
                selected=_core_selected(),
                run_number="1",
                run_attempt="1",
            )

    def test_dispatch_prerelease_single_platform_from_prerelease_version(self) -> None:
        selected = _all_false()
        selected["macos"] = True
        plan = FR.release_plan(
            event_name="workflow_dispatch",
            ref_name="main",
            commit="a" * 40,
            minirtc_commit="b" * 40,
            version="1.8.0-beta.8",
            base_version="1.8.0",
            android_build="7",
            ios_build="9",
            client_stack="flutter",
            channel="prerelease",
            build_only=False,
            selected=selected,
            run_number="12",
            run_attempt="1",
            timestamp="2026-12-10T12:00:00Z",
        )
        self.assertEqual(plan["asset_version"], "1.8.0-beta.8.pre.12.1")
        self.assertEqual(plan["tag"], "v1.8.0-beta.8.pre.12.1")
        self.assertEqual(plan["prerelease"], "true")
        self.assertEqual(plan["publish"], "true")
        self.assertEqual(plan["platforms"], "macos")

    def test_dispatch_prerelease_from_clean_semver(self) -> None:
        selected = _all_false()
        selected["android"] = True
        plan = FR.release_plan(
            event_name="workflow_dispatch",
            ref_name="main",
            commit="a" * 40,
            minirtc_commit="b" * 40,
            version="1.8.0",
            base_version="1.8.0",
            android_build="7",
            ios_build="9",
            client_stack="flutter",
            channel="prerelease",
            build_only=False,
            selected=selected,
            run_number="12",
            run_attempt="1",
            timestamp="2026-12-10T12:00:00Z",
        )
        self.assertEqual(plan["asset_version"], "1.8.0-pre.12.1")
        self.assertEqual(plan["tag"], "v1.8.0-pre.12.1")

    def test_dispatch_build_only_linux(self) -> None:
        selected = _all_false()
        selected["linux"] = True
        plan = FR.release_plan(
            event_name="workflow_dispatch",
            ref_name="main",
            commit="a" * 40,
            minirtc_commit="b" * 40,
            version="1.8.0-beta.8",
            base_version="1.8.0",
            android_build="7",
            ios_build="9",
            client_stack="legacy",
            channel="prerelease",
            build_only=True,
            selected=selected,
            run_number="12",
            run_attempt="1",
            timestamp="2026-12-10T12:00:00Z",
        )
        self.assertEqual(plan["publish"], "false")
        self.assertEqual(plan["tag"], "")
        self.assertEqual(plan["asset_version"], "1.8.0-beta.8")
        self.assertEqual(plan["platforms"], "linux")

    def test_dispatch_zero_platforms_rejected(self) -> None:
        with self.assertRaisesRegex(ValueError, "at least one"):
            FR.release_plan(
                event_name="workflow_dispatch",
                ref_name="main",
                commit="a" * 40,
                minirtc_commit="b" * 40,
                version="1.8.0-beta.8",
                base_version="1.8.0",
                android_build="7",
                ios_build="9",
                client_stack="flutter",
                channel="prerelease",
                build_only=False,
                selected=_all_false(),
                run_number="1",
                run_attempt="1",
            )

    def test_dispatch_stable_guard_rules(self) -> None:
        # Rejects prerelease version on stable channel.
        with self.assertRaisesRegex(ValueError, "prerelease version"):
            FR.release_plan(
                event_name="workflow_dispatch",
                ref_name="main",
                commit="a" * 40,
                minirtc_commit="b" * 40,
                version="1.8.0-beta.8",
                base_version="1.8.0",
                android_build="7",
                ios_build="9",
                client_stack="flutter",
                channel="stable",
                build_only=False,
                selected=_core_selected(),
                run_number="1",
                run_attempt="1",
            )

        # Rejects missing core platform (ios omitted).
        partial = _core_selected()
        partial["ios"] = False
        with self.assertRaisesRegex(ValueError, "missing: ios"):
            FR.release_plan(
                event_name="workflow_dispatch",
                ref_name="main",
                commit="a" * 40,
                minirtc_commit="b" * 40,
                version="1.8.0",
                base_version="1.8.0",
                android_build="7",
                ios_build="9",
                client_stack="flutter",
                channel="stable",
                build_only=False,
                selected=partial,
                run_number="1",
                run_attempt="1",
            )

        # Succeeds when clean SemVer and all core platforms selected.
        plan = FR.release_plan(
            event_name="workflow_dispatch",
            ref_name="main",
            commit="a" * 40,
            minirtc_commit="b" * 40,
            version="1.8.0",
            base_version="1.8.0",
            android_build="7",
            ios_build="9",
            client_stack="flutter",
            channel="stable",
            build_only=False,
            selected=_core_selected(),
            run_number="1",
            run_attempt="1",
            timestamp="2026-12-10T12:00:00Z",
        )
        self.assertEqual(plan["prerelease"], "false")
        self.assertEqual(plan["publish"], "true")
        self.assertEqual(plan["tag"], "v1.8.0")
        self.assertEqual(plan["asset_version"], "1.8.0")

    def test_expected_assets_flutter_vs_legacy(self) -> None:
        ver = "1.8.0-beta.8"
        flutter_assets = FR.expected_assets(FR.ALL_PLATFORMS, "flutter", ver)
        self.assertEqual(flutter_assets["macos"], [f"farlink-macos-arm64-{ver}.dmg"])
        self.assertEqual(flutter_assets["windows"], [f"farlink-windows-x64-{ver}-portable.zip"])
        self.assertEqual(
            flutter_assets["linux"],
            [f"farlink-linux-amd64-{ver}.deb", f"farlink-virtual-desktop-xfce-linux-amd64-{ver}.deb"],
        )
        self.assertEqual(flutter_assets["android"], [f"farlink-android-arm64-{ver}.apk"])
        self.assertEqual(flutter_assets["ios"], [f"farlink-ios-arm64-unsigned-{ver}.ipa"])

        legacy_assets = FR.expected_assets(["windows"], "legacy", ver)
        self.assertEqual(
            legacy_assets["windows"],
            [f"farlink-windows-x64-{ver}-setup.exe", f"farlink-windows-x64-{ver}-portable.zip"],
        )

    def test_assemble_all_platforms_flutter_and_legacy(self) -> None:
        ver = "1.8.0-beta.8.pre.3.1"
        for stack in ("flutter", "legacy"):
            with self.subTest(stack=stack), tempfile.TemporaryDirectory() as tmp:
                tmp_path = Path(tmp)
                artifacts_dir = tmp_path / "artifacts"
                output_dir = tmp_path / "release-files"
                expected = FR.expected_assets(FR.ALL_PLATFORMS, stack, ver)
                digests: dict[str, str] = {}
                for platform, names in expected.items():
                    plat_dir = artifacts_dir / f"job-{platform}"
                    plat_dir.mkdir(parents=True, exist_ok=True)
                    # Add auxiliary file that must be ignored cleanly.
                    (plat_dir / f"{platform}-verification.txt").write_text("ok\n", encoding="utf-8")
                    for name in names:
                        payload = f"binary-payload-{stack}-{name}".encode("utf-8")
                        (plat_dir / name).write_bytes(payload)
                        digests[name] = hashlib.sha256(payload).hexdigest()

                manifest = FR.assemble(
                    artifacts_dir=artifacts_dir,
                    output_dir=output_dir,
                    platforms=list(FR.ALL_PLATFORMS),
                    client_stack=stack,
                    version="1.8.0-beta.8",
                    asset_version=ver,
                    tag=f"v{ver}",
                    commit="a" * 40,
                    minirtc_commit="b" * 40,
                    prerelease=True,
                    timestamp="2026-12-10T12:00:00Z",
                )
                self.assertEqual(manifest["client_stack"], stack)
                self.assertEqual(len(manifest["assets"]), len(digests))
                for name, digest in digests.items():
                    self.assertTrue((output_dir / name).is_file())
                    self.assertIn(f"{digest}  {name}\n", (output_dir / "SHA256SUMS").read_text(encoding="utf-8"))

                macos_sums = (output_dir / "SHA256SUMS.macos.txt").read_text(encoding="utf-8")
                self.assertIn(f"farlink-macos-arm64-{ver}.dmg", macos_sums)
                win_sums = (output_dir / "SHA256SUMS.windows.txt").read_text(encoding="utf-8")
                self.assertIn(f"farlink-windows-x64-{ver}-portable.zip", win_sums)
                if stack == "legacy":
                    self.assertIn(f"farlink-windows-x64-{ver}-setup.exe", win_sums)
                else:
                    self.assertNotIn("-setup.exe", win_sums)

                loaded_manifest = json.loads((output_dir / "release-manifest.json").read_text(encoding="utf-8"))
                self.assertEqual(loaded_manifest, manifest)

    def test_assemble_android_only_omits_desktop_checksums(self) -> None:
        ver = "1.8.0-beta.8.pre.5.1"
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            artifacts_dir = tmp_path / "artifacts"
            output_dir = tmp_path / "out"
            (artifacts_dir / "android").mkdir(parents=True)
            apk = f"farlink-android-arm64-{ver}.apk"
            (artifacts_dir / "android" / apk).write_bytes(b"apk-bytes")

            FR.assemble(
                artifacts_dir=artifacts_dir,
                output_dir=output_dir,
                platforms=["android"],
                client_stack="flutter",
                version="1.8.0-beta.8",
                asset_version=ver,
                tag=f"v{ver}",
                commit="a" * 40,
                minirtc_commit="b" * 40,
                prerelease=True,
                timestamp="2026-12-10T12:00:00Z",
            )
            self.assertTrue((output_dir / "SHA256SUMS").is_file())
            self.assertFalse((output_dir / "SHA256SUMS.macos.txt").exists())
            self.assertFalse((output_dir / "SHA256SUMS.windows.txt").exists())
            self.assertTrue((output_dir / "release-manifest.json").is_file())

    def test_assemble_error_cases(self) -> None:
        ver = "1.8.0-beta.8"
        # Missing file.
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            (tmp_path / "artifacts").mkdir()
            with self.assertRaisesRegex(ValueError, "Missing or empty"):
                FR.assemble(
                    artifacts_dir=tmp_path / "artifacts",
                    output_dir=tmp_path / "out",
                    platforms=["macos"],
                    client_stack="flutter",
                    version=ver,
                    asset_version=ver,
                    tag=f"v{ver}",
                    commit="a" * 40,
                    minirtc_commit="b" * 40,
                    prerelease=True,
                    timestamp="2026-12-10T12:00:00Z",
                )

        # Empty (0-byte) file.
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            art = tmp_path / "artifacts" / "macos"
            art.mkdir(parents=True)
            (art / f"farlink-macos-arm64-{ver}.dmg").write_bytes(b"")
            with self.assertRaisesRegex(ValueError, "Missing or empty"):
                FR.assemble(
                    artifacts_dir=tmp_path / "artifacts",
                    output_dir=tmp_path / "out",
                    platforms=["macos"],
                    client_stack="flutter",
                    version=ver,
                    asset_version=ver,
                    tag=f"v{ver}",
                    commit="a" * 40,
                    minirtc_commit="b" * 40,
                    prerelease=True,
                    timestamp="2026-12-10T12:00:00Z",
                )

        # Duplicate artifact across two subdirectories.
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            for sub in ("a", "b"):
                d = tmp_path / "artifacts" / sub
                d.mkdir(parents=True)
                (d / f"farlink-macos-arm64-{ver}.dmg").write_bytes(b"dmg-data")
            with self.assertRaisesRegex(ValueError, "Duplicate expected"):
                FR.assemble(
                    artifacts_dir=tmp_path / "artifacts",
                    output_dir=tmp_path / "out",
                    platforms=["macos"],
                    client_stack="flutter",
                    version=ver,
                    asset_version=ver,
                    tag=f"v{ver}",
                    commit="a" * 40,
                    minirtc_commit="b" * 40,
                    prerelease=True,
                    timestamp="2026-12-10T12:00:00Z",
                )

    def test_verify_existing_tag_conflict(self) -> None:
        with mock.patch.object(
            FR.subprocess,
            "check_output",
            return_value=(
                f"{'c' * 40}\trefs/tags/v1.8.0\n"
                f"{'d' * 40}\trefs/tags/v1.8.0^{{}}\n"
            ),
        ):
            with self.assertRaisesRegex(RuntimeError, "already exists on origin"):
                FR.verify_existing_tag("v1.8.0", "a" * 40)

        with mock.patch.object(
            FR.subprocess,
            "check_output",
            return_value=f"{'a' * 40}\trefs/tags/v1.8.0\n",
        ):
            FR.verify_existing_tag("v1.8.0", "a" * 40)


if __name__ == "__main__":
    unittest.main()
