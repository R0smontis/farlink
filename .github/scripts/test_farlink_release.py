#!/usr/bin/env python3
"""Unit tests for .github/scripts/farlink-release.py."""

from __future__ import annotations

import contextlib
import hashlib
import io
import importlib.util
import json
from pathlib import Path
import subprocess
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


def _write_packages(directory: Path, platform: str, names: list[str]) -> None:
    checksums = []
    for name in names:
        data = f"payload:{name}".encode()
        (directory / name).write_bytes(data)
        checksums.append(f"{hashlib.sha256(data).hexdigest()}  {name}\n")
    (directory / f"SHA256SUMS.{platform}.txt").write_text("".join(checksums), encoding="utf-8")


class FarlinkReleaseTests(unittest.TestCase):
    def test_dispatch_modes_from_environment(self) -> None:
        for mode in (None, "artifacts", "draft", "publish", "invalid"):
            env = {"BUILD_LINUX": "false", "GITHUB_RUN_NUMBER": "7", "GITHUB_RUN_ATTEMPT": "2"}
            if mode:
                env["RELEASE_MODE"] = mode
            with self.subTest(mode=mode), mock.patch.dict(FR.os.environ, env, clear=True), \
                    mock.patch.object(FR, "verify_existing_tag") as check, \
                    contextlib.redirect_stdout(io.StringIO()) as output:
                args = ["plan", "--commit", "a" * 40, "--minirtc-commit", "b" * 40]
                if mode == "invalid":
                    with self.assertRaisesRegex(ValueError, "Unsupported release_mode"):
                        FR.main(args)
                    continue
                FR.main(args)
                plan = json.loads(output.getvalue())
                self.assertEqual(plan["release_mode"], mode or "publish")
                self.assertEqual(plan["platforms"], "macos,windows,android,ios")
                self.assertEqual(plan["prerelease"], "true")
                if mode == "artifacts":
                    self.assertFalse(plan["tag"])
                    check.assert_not_called()
                else:
                    self.assertTrue(plan["tag"].endswith("pre.7.2"))
                    check.assert_called_once_with(plan["tag"], "a" * 40, FR.ROOT)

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
            selected=_all_false(),
            run_number="1",
            run_attempt="1",
            timestamp="2026-12-12T00:00:00Z",
        )
        self.assertEqual(plan["client_stack"], "flutter")
        self.assertEqual(plan["prerelease"], "true")
        self.assertEqual(plan["release_mode"], "publish")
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
            selected=_all_false(),
            run_number="1",
            run_attempt="1",
            timestamp="2026-12-12T00:00:00Z",
        )
        self.assertEqual(plan["prerelease"], "false")
        self.assertEqual(plan["release_mode"], "publish")
        self.assertEqual(plan["tag"], "v1.8.0")

    def test_branch_push_main_publishes_prerelease(self) -> None:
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
            selected=_all_false(),
            run_number="45",
            run_attempt="1",
            timestamp="2026-12-19T00:00:00Z",
        )
        self.assertEqual(plan["prerelease"], "true")
        self.assertEqual(plan["release_mode"], "publish")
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
            selected=selected,
            run_number="12",
            run_attempt="1",
            timestamp="2026-12-12T00:00:00Z",
        )
        self.assertEqual(plan["tag"], "v1.8.0-beta.8.pre.12.1")
        self.assertEqual(plan["release_mode"], "publish")
        self.assertEqual(plan["platforms"], "macos")

    def test_dispatch_artifacts_linux(self) -> None:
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
            release_mode="artifacts",
            selected=selected,
            run_number="1",
            run_attempt="1",
        )
        self.assertEqual(plan["release_mode"], "artifacts")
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
                version="1.8.0",
                base_version="1.8.0",
                android_build="8",
                ios_build="8",
                client_stack="flutter",
                channel="prerelease",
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
                release_mode="artifacts",
                selected=_all_selected(),
                run_number="1",
                run_attempt="1",
            )

    def test_dispatch_stable_requires_all_five_platforms(self) -> None:
        selected = _all_selected()
        selected["linux"] = False
        for mode in ("draft", "publish"):
            with self.subTest(mode=mode), self.assertRaisesRegex(ValueError, "missing: linux"):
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
                    release_mode=mode,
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
                _write_packages(pdir, platform, names)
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


class ReleaseUploadTests(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.source = Path(tmp.name) / "artifacts"
        self.source.mkdir()
        self.output = Path(tmp.name) / "release-files"
        self.version = "1.8.0-pre.2.3"
        self.commit = "a" * 40
        self.platforms = ["linux"]
        self.names = FR.expected_assets(self.platforms, "flutter", self.version)["linux"]
        _write_packages(self.source, "linux", self.names)
        self.draft_changes = {}
        self.asset_changes = {}
        self.ids = ["", "42\n"]
        self.gh = mock.Mock()
        self.gh.check_output.side_effect = self._read_github
        self.check_tag = mock.Mock(return_value=False)

    def _read_github(self, command, *, text):
        self.assertEqual(command[:2], ["gh", "api"])
        if "--paginate" in command:
            self.assertIn(f'"v{self.version}"', command[-1])
            return self.ids.pop(0)
        self.assertEqual(command[2], "repos/example/repo/releases/42")
        assets = [
            {"name": path.name, "state": "uploaded", "size": path.stat().st_size,
             "digest": "sha256:" + hashlib.sha256(path.read_bytes()).hexdigest()}
            for path in self.output.iterdir()
        ]
        assets[0].update(self.asset_changes)
        return json.dumps({
            "draft": True, "tag_name": f"v{self.version}", "target_commitish": self.commit,
            "prerelease": "-" in self.version, "assets": assets, **self.draft_changes,
        })

    def _assemble(self, mode="publish"):
        with mock.patch.dict(FR.os.environ, {}, clear=True), mock.patch.object(FR, "subprocess", self.gh), \
                mock.patch.object(FR, "verify_existing_tag", self.check_tag), contextlib.redirect_stdout(io.StringIO()):
            FR.main([
                "assemble", "--artifacts-dir", str(self.source), "--output-dir", str(self.output),
                "--notes-file", str(self.output.parent / "notes.md"), "--repository", "example/repo",
                "--platforms", ",".join(self.platforms), "--version", "1.8.0", "--asset-version", self.version,
                "--tag", f"v{self.version}", "--commit", self.commit, "--prerelease", str("-" in self.version),
                *(["--release-mode", mode] if mode else []),
            ])

    def test_local_assemble_does_not_create_release(self):
        self._assemble(None)
        self.assertTrue((self.output / "release-manifest.json").is_file())
        self.assertFalse(self.gh.mock_calls)

    def test_draft_only_uploads_verified_partial_build(self):
        self._assemble("draft")
        self.assertEqual(self.gh.run.call_count, 1)
        create = self.gh.run.call_args.args[0]
        self.assertEqual(create[:4], ["gh", "release", "create", f"v{self.version}"])
        self.assertIn("--draft", create)
        self.assertIn("--prerelease", create)
        self.assertIn("--latest=false", create)
        self.assertIn(str(self.output / self.names[0]), create)
        self.assertIn(str(self.output / "SHA256SUMS"), create)
        self.assertIn(str(self.output / "release-manifest.json"), create)

    def test_publish_verified_prerelease_by_id(self):
        self._assemble()
        create, publish = [call.args[0] for call in self.gh.run.call_args_list]
        self.assertIn("--draft", create)
        self.assertEqual(publish[:3], ["gh", "api", "repos/example/repo/releases/42"])
        self.assertIn("draft=false", publish)
        self.assertIn("prerelease=true", publish)
        self.assertIn("make_latest=false", publish)
        self.assertEqual(self.check_tag.call_count, 2)

    def test_publish_stable_all_platforms(self):
        self.version = "1.8.0"
        self.platforms = FR.ALL_PLATFORMS
        self.check_tag.return_value = True
        self.draft_changes = {"target_commitish": "main"}
        for platform, names in FR.expected_assets(self.platforms, "flutter", self.version).items():
            _write_packages(self.source, platform, names)
        self._assemble()
        create, publish = [call.args[0] for call in self.gh.run.call_args_list]
        self.assertIn("--draft", create)
        self.assertNotIn("--prerelease", create)
        self.assertIn("prerelease=false", publish)
        self.assertNotIn("make_latest=false", publish)

    def test_tag_moved_during_upload_never_published(self):
        self.check_tag.side_effect = [False, RuntimeError("tag conflict")]
        with self.assertRaisesRegex(RuntimeError, "tag conflict"):
            self._assemble()
        self.assertEqual(self.gh.run.call_count, 1)

    def test_partial_stable_upload_rejected(self):
        self.version = "1.8.0"
        _write_packages(self.source, "linux", FR.expected_assets(["linux"], "flutter", self.version)["linux"])
        with self.assertRaisesRegex(ValueError, "all core platforms"):
            self._assemble()
        self.assertFalse(self.gh.mock_calls)

    def test_missing_selected_platform_stops_before_draft(self):
        self.platforms.append("windows")
        with self.assertRaisesRegex(ValueError, "Missing or empty"):
            self._assemble()
        self.assertFalse(self.gh.mock_calls)

    def test_bad_package_stops_before_draft(self):
        (self.source / self.names[0]).write_bytes(b"corrupt")
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            self._assemble()
        self.assertFalse(self.gh.mock_calls)

    def test_missing_checksum_stops_before_draft(self):
        (self.source / "SHA256SUMS.linux.txt").unlink()
        with self.assertRaises(FileNotFoundError):
            self._assemble()
        self.assertFalse(self.gh.mock_calls)

    def test_existing_draft_or_release_never_modified(self):
        self.ids = ["12\n"]
        with self.assertRaisesRegex(RuntimeError, "already exists"):
            self._assemble()
        self.gh.run.assert_not_called()

    def test_ambiguous_draft_never_published(self):
        self.ids = ["", "42\n43\n"]
        with self.assertRaisesRegex(RuntimeError, "exactly one"):
            self._assemble()
        self.assertEqual(self.gh.run.call_count, 1)

    def test_failed_upload_never_published(self):
        self.gh.run.side_effect = subprocess.CalledProcessError(1, "gh")
        with self.assertRaises(subprocess.CalledProcessError):
            self._assemble()
        self.assertEqual(self.gh.run.call_count, 1)

    def test_wrong_commit_or_incomplete_upload_never_published(self):
        for draft, asset in [({"target_commitish": "other"}, {}), ({"assets": []}, {}),
                             ({}, {"state": "starter"}), ({}, {"digest": "sha256:bad"}), ({}, {"size": 0})]:
            with self.subTest(draft=draft, asset=asset):
                self.gh.reset_mock()
                self.ids = ["", "42\n"]
                self.draft_changes = draft
                self.asset_changes = asset
                with self.assertRaisesRegex(RuntimeError, "draft|Draft"):
                    self._assemble()
                self.assertEqual(self.gh.run.call_count, 1)


if __name__ == "__main__":
    unittest.main()
