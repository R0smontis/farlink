#!/usr/bin/env python3
"""Inspect and update Farlink's Flutter client and native desktop versions."""

import argparse
import difflib
import json
import os
from pathlib import Path
import re
import stat
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
SEMVER = re.compile(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?")
COMPONENTS = ("desktop", "flutter")
COMPONENT_CHOICES = ("client", "mobile", *COMPONENTS, "android", "ios")
PUBSPEC = "apps/flutter/pubspec.yaml"
DESKTOP_OPTIONS = "apps/desktop/xmake/options.lua"


def validate_version(value, prerelease=False):
    match = SEMVER.fullmatch(value)
    if not match or (match[4] and not prerelease):
        raise ValueError(f"Invalid version: {value!r}; use X.Y.Z" + (" or X.Y.Z-rc.N" if prerelease else ""))
    if match[4] and any(part.isdigit() and len(part) > 1 and part[0] == "0" for part in match[4].split(".")):
        raise ValueError(f"Invalid prerelease version: {value!r}; numeric identifiers cannot have leading zeros")
    if any(int(part) > 65535 for part in match.groups()[:3]):
        raise ValueError("Client version components must fit Windows version resources (0–65535)")
    return match


def validate_build(value):
    # One Flutter build number is shipped to both mobile stores.
    if not re.fullmatch(r"[1-9][0-9]*", value) or int(value) > 9999:
        raise ValueError("Flutter build must be an integer from 1 to 9999")


class Field:
    def __init__(self, file, pattern):
        self.file, self.pattern = file, pattern

    def span(self, text):
        matches = list(re.finditer(self.pattern, text, re.MULTILINE))
        if len(matches) != 1:
            raise ValueError(f"{self.file}: expected one version field, found {len(matches)}")
        return matches[0]

    def value(self, snapshot):
        return self.span(snapshot.read(self.file))["value"]

    def update(self, snapshot, value):
        text = snapshot.read(self.file)
        match = self.span(text)
        snapshot.set(self.file, text[:match.start("value")] + value + text[match.end("value"):])


DESKTOP_VERSION = Field(DESKTOP_OPTIONS, r'option\("CROSSDESK_VERSION"\)\s*set_default\("(?P<value>[^"\n]+)"\)')
FLUTTER_VERSION = Field(PUBSPEC, r'^version:[ \t]*(?P<value>[^+\s]+)\+[0-9]+[ \t]*(?:#.*)?\r?$')
FLUTTER_BUILD = Field(PUBSPEC, r'^version:[ \t]*[^+\s]+\+(?P<value>[0-9]+)[ \t]*(?:#.*)?\r?$')


class Snapshot:
    def __init__(self, root=ROOT):
        self.root = Path(root)
        self.original = {}
        self.current = {}

    def read(self, file):
        if file not in self.original:
            text = (self.root / file).read_bytes().decode("utf-8")
            self.original[file] = self.current[file] = text
        return self.current[file]

    def set(self, file, value):
        self.read(file)
        self.current[file] = value

    def state(self, component, check=True):
        if component == "desktop":
            version = DESKTOP_VERSION.value(self)
            validate_version(version, prerelease=True)
            return {"version": version}
        if component in ("flutter", "android", "ios"):
            version, build = FLUTTER_VERSION.value(self), FLUTTER_BUILD.value(self)
            validate_version(version)
            validate_build(build)
            return {"version": version, "build": build}
        if component in ("client", "mobile"):
            desktop, flutter = self.state("desktop"), self.state("flutter")
            if check and desktop["version"].partition("-")[0] != flutter["version"]:
                raise ValueError(f"Client versions differ: desktop={desktop['version']}, "
                                 f"flutter={flutter['version']}; use set client X.Y.Z to synchronize them")
            return {"version": flutter["version"], "android_build": flutter["build"],
                    "ios_build": flutter["build"], "flutter_build": flutter["build"]}
        raise ValueError(f"Unknown component: {component}")

    def changes(self):
        return {file: text for file, text in self.current.items() if text != self.original[file]}

    def save(self, dry_run=False):
        changes = self.changes()
        for file, text in changes.items():
            if dry_run:
                print("".join(difflib.unified_diff(self.original[file].splitlines(keepends=True),
                      text.splitlines(keepends=True), fromfile=file, tofile=file)), end="")
        if dry_run or not changes:
            return
        for file in changes:
            if (self.root / file).read_bytes().decode("utf-8") != self.original[file]:
                raise ValueError(f"{file} changed while preparing the update; retry")
        written = []
        try:
            for file, text in changes.items():
                atomic_write(self.root / file, text)
                written.append(file)
        except OSError:
            for file in reversed(written):
                if (self.root / file).read_bytes().decode("utf-8") == changes[file]:
                    atomic_write(self.root / file, self.original[file])
            raise
        for file in changes:
            print(f"Updated {file}")


def atomic_write(file, text):
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=file.parent, prefix=f".{file.name}.", delete=False) as stream:
            temporary = Path(stream.name)
            stream.write(text.encode("utf-8"))
        os.chmod(temporary, stat.S_IMODE(file.stat().st_mode))
        os.replace(temporary, file)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def update(snapshot, component, version, build=None,
           android_build=None, ios_build=None, flutter_build=None):
    validate_version(version, prerelease=component == "desktop")
    if component == "desktop":
        if any(value is not None for value in (build, android_build, ios_build, flutter_build)):
            raise ValueError("Use client or flutter to update the shared mobile build number")
        DESKTOP_VERSION.update(snapshot, version)
        snapshot.state("desktop")
        return
    requested_builds = {value for value in (build, android_build, ios_build, flutter_build) if value is not None}
    if len(requested_builds) > 1:
        raise ValueError("Flutter, Android and iOS share one build number; explicit build numbers must agree")
    if component == "desktop" and requested_builds:
        raise ValueError("Use client or flutter to update the shared mobile build number")
    previous = snapshot.state("flutter")
    base = version.partition("-")[0]
    next_build = next(iter(requested_builds), str(int(previous["build"]) + (base != previous["version"])))
    validate_build(next_build)
    if int(next_build) < int(previous["build"]) or (base != previous["version"] and next_build == previous["build"]):
        raise ValueError("A changed app version requires a higher build number; build numbers cannot decrease")
    desktop = version
    if component != "desktop":
        previous_desktop = snapshot.state("desktop")["version"]
        if previous_desktop.partition("-")[0] == base:
            desktop = previous_desktop
    DESKTOP_VERSION.update(snapshot, desktop)
    FLUTTER_VERSION.update(snapshot, base)
    FLUTTER_BUILD.update(snapshot, next_build)
    snapshot.state("client")


def parser():
    result = argparse.ArgumentParser(description=__doc__,
        epilog="The five Flutter platforms share one base version and build number. "
               "The native desktop version may add a prerelease suffix. mobile, android and ios select the same Flutter client.")
    sub = result.add_subparsers(dest="command", required=True)
    show = sub.add_parser("show", help="Show current versions")
    show.add_argument("component", nargs="?", choices=COMPONENT_CHOICES)
    show.add_argument("--json", action="store_true", help="Print machine-readable values")
    show.add_argument("--field", choices=("version", "build", "android_build", "ios_build", "flutter_build"),
                      help="Print one field of one component")
    check = sub.add_parser("check", help="Validate version formats and synchronized fields")
    check.add_argument("component", nargs="?", choices=COMPONENT_CHOICES)
    for name, description in (("set", "Set an exact version"), ("bump", "Increment a version or the Flutter build number")):
        command = sub.add_parser(name, help=description)
        command.add_argument("component", choices=COMPONENT_CHOICES)
        if name == "set":
            command.add_argument("version")
        else:
            command.add_argument("part", choices=("major", "minor", "patch", "build"))
        command.add_argument("--build", help="Explicit unified Flutter build number; version changes otherwise increment it")
        for platform in ("android", "ios", "flutter"):
            command.add_argument(f"--{platform}-build", help="Unified Flutter build number (all supplied numbers must agree)")
        command.add_argument("--dry-run", action="store_true", help="Preview the diff without writing files")
    return result


def main(argv=None, root=ROOT):
    args = parser().parse_args(argv)
    snapshot = Snapshot(root)
    if args.command in ("show", "check"):
        selected = (args.component,) if args.component else COMPONENTS
        values = {component: snapshot.state(component) for component in selected}
        snapshot.state("client")
        if args.command == "check":
            print(f"Version checks passed: {', '.join(selected)}")
        elif args.field:
            if not args.component or args.json or args.field not in values[args.component]:
                raise ValueError("--field requires one component with that field and cannot be combined with --json")
            print(values[args.component][args.field])
        elif args.json:
            print(json.dumps(values[args.component] if args.component else values, indent=2))
        else:
            for component, data in values.items():
                print(f"{component:8} " + "  ".join(f"{key}={value}" for key, value in data.items()))
        return
    version, build = getattr(args, "version", None), args.build
    if args.command == "bump":
        snapshot.state("client")
        current = snapshot.state(args.component)
        version = current["version"]
        if args.part == "build":
            if args.component == "desktop" or any(value is not None for value in
                    (build, args.android_build, args.ios_build, args.flutter_build)):
                raise ValueError("bump build requires client or flutter and cannot be combined with explicit build numbers")
            build = str(int(snapshot.state("flutter")["build"]) + 1)
        else:
            match = validate_version(version, prerelease=True)
            if match[4]:
                raise ValueError("Use set to choose the next version explicitly when the current version is a prerelease")
            numbers = [int(match[index]) for index in range(1, 4)]
            index = ("major", "minor", "patch").index(args.part)
            numbers[index] += 1
            numbers[index + 1:] = [0] * (2 - index)
            version = ".".join(map(str, numbers))
    update(snapshot, args.component, version, build, args.android_build, args.ios_build, args.flutter_build)
    snapshot.save(args.dry_run)
    report = args.component if args.component == "desktop" else "client"
    print(f"{'Preview' if args.dry_run else 'Current'} {report}: " + json.dumps(snapshot.state(report)))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError) as error:
        print(f"version: {error}", file=sys.stderr)
        sys.exit(1)
