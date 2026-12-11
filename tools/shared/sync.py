#!/usr/bin/env python3
"""Keeps the files the Qilin ports share identical (docs/shared-code.md).

The shared files are listed in tools/shared/manifest.json, in groups: each
group has a master repository (where its files are changed) and the
repositories that carry a copy (a repository carries only its groups: the
PlayStation 2 port has the host layer and not the Dreamcast ones). Each
group's files are recorded with their SHA-256 in tools/shared/<group>.sha256,
which every member carries too.

  sync.py --check                    this repository's shared files against their record (CI)
  sync.py --check <repo> ...         those repositories', and their records against each
                                     group master's
  sync.py --record                   in a group's master: write its record again, after a change
  sync.py --to <repo> [--dry-run]    copy this repository's groups (those it is the master of)
                                     to a sister repository, deleting what the master no longer has
  sync.py --from <repo> --to <repo>  the same from another master (a group mastered elsewhere)
  sync.py --list [--group <name>]    the shared files of this repository

Text files are compared and copied with LF line ends whatever the checkout
has (a Windows checkout may have CRLF): the hash is of that text. The list of
a folder's files comes from git: tracked files and new ones not ignored.
Groups whose status is "planned" are skipped unless --include-planned.
Exit status: 0 all identical, 1 a difference, 2 a usage or setup error.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

TOOL_DIR = Path(__file__).resolve().parent
MANIFEST = "tools/shared/manifest.json"


class Error(Exception):
    pass


def read_manifest(root: Path) -> dict:
    path = root / MANIFEST
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError:
        raise Error(f"{root}: no {MANIFEST}: not a repository that shares the Qilin ports' files")
    except json.JSONDecodeError as e:
        raise Error(f"{path}: {e}")


def identify(root: Path, manifest: dict) -> str:
    found = [name for name, repo in manifest["repos"].items() if (root / repo["marker"]).exists()]
    if len(found) != 1:
        raise Error(f"{root}: can't tell which repository this is (markers found: {found or 'none'})")
    return found[0]


def normalised(data: bytes) -> bytes:
    """LF line ends for text (no NUL byte), so a CRLF checkout hashes as the repository has it."""
    return data if b"\0" in data else data.replace(b"\r\n", b"\n")


def digest(path: Path) -> str:
    return hashlib.sha256(normalised(path.read_bytes())).hexdigest()


def record_path(group: str) -> str:
    return f"tools/shared/{group}.sha256"


def is_record(rel: str) -> bool:
    return rel.startswith("tools/shared/") and rel.endswith(".sha256") and "/" not in rel[len("tools/shared/"):]


def git_files(root: Path, entries: list[str]) -> list[str]:
    """Every file git knows under the entries (tracked, or new and not ignored) that exists."""
    if not entries:
        return []
    try:
        out = subprocess.run(["git", "-C", str(root), "ls-files", "-z", "--cached", "--others", "--exclude-standard", "--", *entries],
                             check=True, capture_output=True).stdout
    except (OSError, subprocess.CalledProcessError) as e:
        raise Error(f"{root}: git ls-files failed: {e}")
    names = sorted({n.decode("utf-8") for n in out.split(b"\0") if n})
    return [n for n in names if (root / n).is_file()]


def owner(rel: str, manifest: dict) -> str | None:
    """The group whose most specific entry names this path (a file entry beats any folder)."""
    best, best_len = None, -1
    for name, group in manifest["groups"].items():
        for entry in group["paths"]:
            matches = rel.startswith(entry) if entry.endswith("/") else rel == entry
            length = len(entry) + (0 if entry.endswith("/") else 10000)
            if matches and length > best_len:
                best, best_len = name, length
    return best


def active(group: dict, include_planned: bool) -> bool:
    return group.get("status", "active") == "active" or include_planned


def group_files(root: Path, manifest: dict, name: str) -> dict[str, str]:
    """The group's files in this checkout, path -> hash."""
    files = git_files(root, manifest["groups"][name]["paths"])
    return {rel: digest(root / rel) for rel in files if not is_record(rel) and owner(rel, manifest) == name}


def read_record(root: Path, name: str) -> dict[str, str] | None:
    path = root / record_path(name)
    if not path.is_file():
        return None
    record = {}
    for line in normalised(path.read_bytes()).decode("utf-8").splitlines():
        if line.strip() and not line.startswith("#"):
            hash_, rel = line.split(None, 1)
            record[rel.strip()] = hash_
    return record


def write_record(root: Path, name: str, files: dict[str, str]) -> None:
    lines = [f"# {name}: the shared files' SHA-256 (LF line ends). Written by tools/shared/sync.py --record in the group's master.\n"]
    lines += [f"{files[rel]}  {rel}\n" for rel in sorted(files)]
    (root / record_path(name)).write_bytes("".join(lines).encode("utf-8"))


def compare(found: dict[str, str], record: dict[str, str]) -> list[str]:
    problems = []
    for rel in sorted(record.keys() - found.keys()):
        problems.append(f"missing: {rel}")
    for rel in sorted(found.keys() - record.keys()):
        problems.append(f"not in the record: {rel}")
    for rel in sorted(found.keys() & record.keys()):
        if found[rel] != record[rel]:
            problems.append(f"differs from the record: {rel}")
    return problems


def check(roots: list[Path], include_planned: bool) -> int:
    failed = False
    manifests = {}
    for root in roots:
        try:
            manifests[root] = read_manifest(root)
            identify(root, manifests[root])
        except Error as e:
            print(f"{e} (not adopted yet?)")
            manifests.pop(root, None)
            failed = True
    by_repo = {identify(root, m): root for root, m in manifests.items()}
    for root, manifest in manifests.items():
        me = identify(root, manifest)
        for name, group in manifest["groups"].items():
            if me not in group["members"] or not active(group, include_planned):
                continue
            record = read_record(root, name)
            if record is None:
                print(f"{manifest['repos'][me]['name']}: {name}: no {record_path(name)} (sync.py --record in the master, then --to)")
                failed = True
                continue
            problems = compare(group_files(root, manifest, name), record)
            master_root = by_repo.get(group["master"])
            if master_root is not None and master_root != root:
                master_record = read_record(master_root, name)
                if master_record != record:
                    problems.append(f"the record differs from the master's ({manifest['repos'][group['master']]['name']}): copy it again (sync.py --to)")
            for p in problems:
                print(f"{manifest['repos'][me]['name']}: {name}: {p}")
            failed |= bool(problems)
            if not problems:
                print(f"{manifest['repos'][me]['name']}: {name}: {len(record)} files as recorded")
    if len(manifests) > 1:
        texts = {normalised((root / MANIFEST).read_bytes()) for root in manifests}
        if len(texts) > 1:
            print("the repositories' manifests differ: copy the master's (sync.py --to)")
            failed = True
    return 1 if failed else 0


def record(root: Path, include_planned: bool) -> int:
    manifest = read_manifest(root)
    me = identify(root, manifest)
    done = 0
    for name, group in manifest["groups"].items():
        if group["master"] != me or not active(group, include_planned):
            continue
        files = group_files(root, manifest, name)
        write_record(root, name, files)
        print(f"{record_path(name)}: {len(files)} files")
        done += 1
    if not done:
        print(f"{manifest['repos'][me]['name']} is the master of no active group: nothing recorded here")
    return 0


def copy(source: Path, target: Path, dry_run: bool, include_planned: bool) -> int:
    manifest = read_manifest(source)
    src, dst = identify(source, manifest), identify(target, manifest)
    if src == dst:
        raise Error("--from and --to are the same repository")
    groups = [n for n, g in manifest["groups"].items() if g["master"] == src and dst in g["members"] and active(g, include_planned)]
    if not groups:
        print(f"{manifest['repos'][src]['name']} masters no active group {manifest['repos'][dst]['name']} carries")
        return 0
    changed = 0
    done: set[str] = set()  # (the manifest is one group's file and every group's extra: said once)
    for name in groups:
        record_ = read_record(source, name)
        files = group_files(source, manifest, name)
        if record_ is None or compare(files, record_):
            raise Error(f"{name}: the master's files differ from its record: run sync.py --record there first (and commit it)")
        # The group's files in the target, under the same manifest (the master's).
        theirs = {rel: digest(target / rel) for rel in git_files(target, manifest["groups"][name]["paths"])
                  if not is_record(rel) and owner(rel, manifest) == name}
        for rel in sorted(theirs.keys() - files.keys()):
            print(f"delete {rel}")
            if not dry_run:
                (target / rel).unlink()
            changed += 1
        for rel in sorted(files):
            if theirs.get(rel) == files[rel]:
                continue
            print(f"{'update' if rel in theirs else 'add'} {rel}")
            done.add(rel)
            if not dry_run:
                (target / rel).parent.mkdir(parents=True, exist_ok=True)
                (target / rel).write_bytes(normalised((source / rel).read_bytes()))
            changed += 1
        for extra in (record_path(name), MANIFEST):
            if extra in files or extra in done:
                continue  # (copied above, as one of the group's files)
            a, b = normalised((source / extra).read_bytes()), (target / extra)
            if not b.is_file() or normalised(b.read_bytes()) != a:
                print(f"{'update' if b.is_file() else 'add'} {extra}")
                done.add(extra)
                if not dry_run:
                    b.parent.mkdir(parents=True, exist_ok=True)
                    b.write_bytes(a)
                changed += 1
    print(f"{changed} change{'s' if changed != 1 else ''}{' (dry run: none made)' if dry_run and changed else ''}")
    return 0


def list_files(root: Path, only: str | None, include_planned: bool) -> int:
    manifest = read_manifest(root)
    me = identify(root, manifest)
    for name, group in manifest["groups"].items():
        if (only and name != only) or me not in group["members"] or not active(group, include_planned):
            continue
        for rel in sorted(group_files(root, manifest, name)):
            print(f"{name}\t{rel}")
    return 0


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--check", nargs="*", metavar="REPO", help="check this repository, or the ones named")
    p.add_argument("--record", action="store_true", help="write the records of the groups this repository masters")
    p.add_argument("--from", dest="source", metavar="REPO", help="the master to copy from (default: this repository)")
    p.add_argument("--to", metavar="REPO", help="the repository to copy the shared files into")
    p.add_argument("--dry-run", action="store_true", help="with --to: say what would change, change nothing")
    p.add_argument("--list", action="store_true", help="list this repository's shared files")
    p.add_argument("--group", help="with --list: only this group")
    p.add_argument("--include-planned", action="store_true", help="also the groups whose status is planned")
    a = p.parse_args()
    here = TOOL_DIR.parent.parent
    try:
        if a.check is not None:
            return check([Path(r).resolve() for r in a.check] or [here], a.include_planned)
        if a.record:
            return record(here, a.include_planned)
        if a.to:
            return copy(Path(a.source).resolve() if a.source else here, Path(a.to).resolve(), a.dry_run, a.include_planned)
        if a.list:
            return list_files(here, a.group, a.include_planned)
        p.print_help()
        return 2
    except Error as e:
        print(f"sync.py: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
