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


def _all_selected() -> dict[str, bool]:
    return {platform: True for platform in FR.ALL_PLATFORMS}


class FarlinkReleaseTests(unittest.TestCase):
    def test_read_client_versions_matches_workspace(self) -> None:
        versions = FR.read_client_versions(FR.ROOT)
        self.assertEqual(versions["version"].partition("-")[0], versions["base_version"])
        self.assertRegex(versions["android_build"], r"^[1-9][0-9]*$")
        self.assertRegex(versions["ios_build"], r"^[1-9][0-9]*$")

    def test_tag_push_prerelease_defaults(self) -> None:
        plan = FR.release_plan(
            event_name="push",
            ref_name="v1.8.0-beta.8",
            commit="a" * 40,
            minirtc_commit="b" * 40,
            version="1.8.0-beta.8",
            base_version="1.8.0",
            android_build="8",
            ios_build="8",
            client_stack="flutter",
            channel="stable",
            build_only=False,
            selected=_all_false(),
            run_number="1",
            run_attempt="1",
            timestamp="2026-12-12T00:00:00Z",
        )
        self.assertEqual(plan["client_stack"], "flutter")
        self.assertEqual(plan["prerelease"], "true")
        self.assertEqual(plan["publish"], "true")
        self.assertEqual(plan["tag"], "v1.8.0-beta.8")
        self.assertEqual(plan["asset_version"], "1.8.0-beta.8")
        for platform in FR.ALL_PLATFORMS:
            self.assertEqual(plan[platform], "true")

    def test_tag_push_stable_version(self) -> None:
        plan = FR.release_plan(
            event_name="push",
            ref_name="v1.8.0",
            commit="a" * 40,
            minirtc_commit="b" * 40,
            version="1.8.0",
            base_version="1.8.0",
            android_build="8",
            ios_build="8",
            client_stack="flutter",
            channel="prerelease",
            build_only=False,
            selected=_all_false(),
            run_number="1",
            run_attempt="1",
            timestamp="2026-12-12T00:00:00Z",
        )
        self.assertEqual(plan["prerelease"], "false")
        self.assertEqual(plan["publish"], "true")
        self.assertEqual(plan["tag"], "v1.8.0")

    def test_branch_push_main_builds_prerelease_draft(self) -> None:
        plan = FR.release_plan(
            event_name="push",
            ref_name="main",
            commit="a" * 40,
            minirtc_commit="b" * 40,
            version="1.8.1",
            base_version="1.8.1",
            android_build="9",
            ios_build="9",
            client_stack="flutter",
            channel="prerelease",
            build_only=False,
            selected=_all_false(),
            run_number="45",
            run_attempt="1",
            timestamp="2026-12-19T00:00:00Z",
        )
        self.assertEqual(plan["prerelease"], "true")
        self.assertEqual(plan["publish"], "true")
        self.assertEqual(plan["asset_version"], "1.8.1-pre.45.1")
        self.assertEqual(plan["tag"], "v1.8.1-pre.45.1")
        for platform in FR.ALL_PLATFORMS:
            self.assertEqual(plan[platform], "true")

    def test_tag_push_mismatch_rejected(self) -> None:
        with self.assertRaisesRegex(ValueError, "does not match"):
            FR.release_plan(
                event_name="push",
                ref_name="v1.9.0",
                commit="a" * 40,
                minirtc_commit="b" * 40,
                version="1.8.0",
                base_version="1.8.0",
                android_build="8",
                ios_build="8",
                client_stack="flutter",
                channel="stable",
                build_only=False,
                selected=_all_selected(),
                run_number="1",
                run_attempt="1",
            )

    def test_dispatch_prerelease_single_platform(self) -> None:
        selected = _all_false()
        selected["macos"] = True
        plan = FR.release_plan(
            event_name="workflow_dispatch",
            ref_name="main",
            commit="a" * 40,
            minirtc_commit="b" * 40,
            version="1.8.0-beta.8",
            base_version="1.8.0",
            android_build="8",
            ios_build="8",
            client_stack="flutter",
            channel="prerelease",
            build_only=False,
            selected=selected,
            run_number="12",
            run_attempt="1",
            timestamp="2026-12-12T00:00:00Z",
        )
        self.assertEqual(plan["tag"], "v1.8.0-beta.8.pre.12.1")
        self.assertEqual(plan["platforms"], "macos")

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
            android_build="8",
            ios_build="8",
            client_stack="flutter",
            channel="prerelease",
            build_only=True,
            selected=selected,
            run_number="1",
            run_attempt="1",
        )
        self.assertEqual(plan["publish"], "false")
        self.assertEqual(plan["platforms"], "linux")

    def test_dispatch_zero_platforms_rejected(self) -> None:
        with self.assertRaisesRegex(ValueError, "at least one"):
            FR.release_plan(
                event_name="workflow_dispatch",
                ref_name="main",
                commit="a" * 40,
                minirtc_commit="b" * 40,
                version="1.8.0",
                base_version="1.8.0",
                android_build="8",
                ios_build="8",
                client_stack="flutter",
                channel="prerelease",
                build_only=False,
                selected=_all_false(),
                run_number="1",
                run_attempt="1",
            )

    def test_legacy_stack_rejected(self) -> None:
        with self.assertRaisesRegex(ValueError, "Unsupported client_stack"):
            FR.release_plan(
                event_name="workflow_dispatch",
                ref_name="main",
                commit="a" * 40,
                minirtc_commit="b" * 40,
                version="1.8.0",
                base_version="1.8.0",
                android_build="8",
                ios_build="8",
                client_stack="legacy",
                channel="prerelease",
                build_only=True,
                selected=_all_selected(),
                run_number="1",
                run_attempt="1",
            )

    def test_dispatch_stable_requires_all_five_platforms(self) -> None:
        selected = _all_selected()
        selected["linux"] = False
        with self.assertRaisesRegex(ValueError, "missing: linux"):
            FR.release_plan(
                event_name="workflow_dispatch",
                ref_name="main",
                commit="a" * 40,
                minirtc_commit="b" * 40,
                version="1.8.0",
                base_version="1.8.0",
                android_build="8",
                ios_build="8",
                client_stack="flutter",
                channel="stable",
                build_only=False,
                selected=selected,
                run_number="1",
                run_attempt="1",
            )

    def test_assemble_all_five_platforms(self) -> None:
        ver = "1.8.0-beta.8.pre.3.1"
        expected = FR.expected_assets(FR.ALL_PLATFORMS, "flutter", ver)
        self.assertEqual(expected["linux"], [f"farlink-linux-amd64-{ver}.tar.gz"])
        with tempfile.TemporaryDirectory() as tmp:
            artifacts = Path(tmp) / "artifacts"
            output = Path(tmp) / "out"
            artifacts.mkdir()
            for platform, names in expected.items():
                pdir = artifacts / platform
                pdir.mkdir()
                for name in names:
                    (pdir / name).write_bytes(f"payload:{name}".encode("utf-8"))
            manifest = FR.assemble(
                artifacts_dir=artifacts,
                output_dir=output,
                platforms=list(FR.ALL_PLATFORMS),
                client_stack="flutter",
                version="1.8.0-beta.8",
                asset_version=ver,
                tag=f"v{ver}",
                commit="a" * 40,
                minirtc_commit="b" * 40,
                prerelease=True,
                timestamp="2026-12-12T00:00:00Z",
            )
            loaded = json.loads((output / "release-manifest.json").read_text("utf-8"))
            self.assertEqual(loaded, manifest)
            self.assertEqual(len(manifest["assets"]), 6)
            for item in manifest["assets"]:
                actual = hashlib.sha256((output / item["name"]).read_bytes()).hexdigest()
                self.assertEqual(item["sha256"], actual)
            notes = FR.format_release_draft_notes(
                manifest,
                repository="R0smontis/farlink",
                extra_notes="## What's Changed\n- Sample change",
            )
            self.assertIn("| 操作系统 | GitHub Releases |", notes)
            self.assertIn(f"| Android | [![APK ARM64](https://img.shields.io/badge/APK-ARM64-168039?logo=android&logoColor=3DDC84)](https://github.com/R0smontis/farlink/releases/download/v{ver}/farlink-android-arm64-{ver}.apk) |", notes)
            self.assertIn(f"farlink-windows-x64-{ver}-setup.exe)<br>[![Portable x64]", notes)
            self.assertIn(f"farlink-macos-arm64-{ver}.dmg)", notes)
            self.assertIn(f"farlink-linux-amd64-{ver}.tar.gz)", notes)
            self.assertIn(f"farlink-ios-arm64-unsigned-{ver}.ipa)", notes)
            self.assertIn("## What's Changed", notes)

    def test_verify_existing_tag_conflict(self) -> None:
        with mock.patch.object(
            FR.subprocess,
            "check_output",
            return_value="1" * 40 + "\trefs/tags/v1.8.0\n",
        ):
            with self.assertRaisesRegex(RuntimeError, "already exists"):
                FR.verify_existing_tag("v1.8.0", "a" * 40)


if __name__ == "__main__":
    unittest.main()
