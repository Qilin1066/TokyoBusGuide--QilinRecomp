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
                                     (use --overwrite-local to replace local edits or unrecorded destination files)
  sync.py --from <repo> --to <repo>  the same from another master (a group mastered elsewhere)
  sync.py --list [--group <name>]    the shared files of this repository

UTF-8 text is compared and copied with LF line ends whatever the checkout
has (a Windows checkout may have CRLF). Binary bytes are kept whole. The list of
a folder's files comes from git: tracked files and new ones not ignored.
Groups whose status is "planned" are skipped unless --include-planned.
Exit status: 0 all identical, 1 a difference, 2 a usage or setup error.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import stat
import subprocess
import sys
import tempfile
from pathlib import Path, PureWindowsPath

TOOL_DIR = Path(__file__).resolve().parent
MANIFEST = "tools/shared/manifest.json"


class Error(Exception):
    pass


def relative_path(value: object, directory: bool = False) -> bool:
    if not isinstance(value, str) or not value or any(ch in value for ch in ":\\\r\n\0"):
        return False
    if directory:
        value = value.removesuffix("/")
    parts = value.split("/")
    return (not PureWindowsPath(value).drive and not any(part in ("", ".", "..") for part in parts) and
            parts[0].lower() != ".git")


def read_manifest(root: Path) -> dict:
    path = root / MANIFEST
    try:
        if not shared_regular(root, MANIFEST):
            raise FileNotFoundError(path)
        manifest = json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError:
        raise Error(f"{root}: no {MANIFEST}: not a repository that shares the Qilin ports' files")
    except json.JSONDecodeError as e:
        raise Error(f"{path}: {e}")
    if not isinstance(manifest, dict) or any(not isinstance(manifest.get(key), dict) for key in ("repos", "groups")):
        raise Error(f"{path}: expected repository and group tables")
    repos = manifest["repos"]
    for name, repo in repos.items():
        if not isinstance(repo, dict) or not isinstance(repo.get("name"), str) or not relative_path(repo.get("marker")):
            raise Error(f"{path}: invalid repository entry {name!r}")
    declared = {}
    for name, group in manifest["groups"].items():
        if not relative_path(name) or "/" in name or not isinstance(group, dict):
            raise Error(f"{path}: invalid group {name!r}")
        members, paths, master = group.get("members"), group.get("paths"), group.get("master")
        if (not isinstance(members, list) or any(not isinstance(repo, str) or repo not in repos for repo in members) or
                master not in members or group.get("status", "active") not in ("active", "planned") or not isinstance(paths, list)):
            raise Error(f"{path}: invalid membership or status for group {name!r}")
        for entry in paths:
            if not relative_path(entry, directory=True):
                raise Error(f"{path}: invalid shared path {entry!r}")
            if entry in declared and declared[entry] != name:
                raise Error(f"{path}: {entry!r} belongs to both {declared[entry]!r} and {name!r}")
            declared[entry] = name
    return manifest


def identify(root: Path, manifest: dict) -> str:
    found = [name for name, repo in manifest["repos"].items() if (root / repo["marker"]).exists()]
    if len(found) != 1:
        raise Error(f"{root}: can't tell which repository this is (markers found: {found or 'none'})")
    return found[0]


def normalised(data: bytes) -> bytes:
    """Compare the UTF-8 text identically in LF and CRLF checkouts."""
    if b"\r\n" not in data or b"\0" in data:
        return data
    try:
        data.decode("utf-8")
    except UnicodeDecodeError:
        return data
    return data.replace(b"\r\n", b"\n")


def digest(path: Path) -> str:
    return hashlib.sha256(normalised(path.read_bytes())).hexdigest()


def record_path(group: str) -> str:
    return f"tools/shared/{group}.sha256"


def is_record(rel: str) -> bool:
    return rel.startswith("tools/shared/") and rel.endswith(".sha256") and "/" not in rel[len("tools/shared/"):]


def git_output(root: Path, *args: str) -> bytes:
    try:
        return subprocess.run(["git", "--literal-pathspecs", "-C", str(root), *args],
                              check=True, capture_output=True).stdout
    except subprocess.CalledProcessError as e:
        raise Error(f"{root}: git {args[0]}: {e.stderr.decode('utf-8', 'replace').strip()}") from e


def git_files(root: Path, entries: list[str]) -> list[str]:
    """Every file git knows under the entries (tracked, or new and not ignored) that exists."""
    if not entries:
        return []
    out = git_output(root, "ls-files", "-z", "--cached", "--others", "--exclude-standard", "--", *entries)
    names = sorted({n.decode("utf-8") for n in out.split(b"\0") if n})
    return [n for n in names if shared_regular(root, n)]


def shared_regular(root: Path, rel: str) -> bool:
    if not relative_path(rel):
        raise Error(f"{root}: invalid shared filename {rel!r}")
    path = Path(rel)
    components = [p for p in reversed(path.parents) if p != Path(".")]
    components.append(path)
    for component in components:
        try:
            info = (root / component).lstat()
        except FileNotFoundError:
            return False
        directory = component != path
        expected = stat.S_ISDIR(info.st_mode) if directory else stat.S_ISREG(info.st_mode)
        junction = getattr(info, "st_reparse_tag", 0) == getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", -1)
        if not expected or junction:
            raise Error(f"{root}: {component.as_posix()}: expected a regular {'directory' if directory else 'file'}")
    return True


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


def group_files(root: Path, manifest: dict, name: str, compare_index: bool = False) -> dict[str, str]:
    """The group's files in this checkout, path -> hash."""
    files = git_files(root, manifest["groups"][name]["paths"])
    hashes = {rel: digest(root / rel) for rel in files if not is_record(rel) and owner(rel, manifest) == name}
    if compare_index:
        for path, oid in sparse_files(root, manifest, name).items():
            contents = git_output(root, "cat-file", "blob", oid)
            hashes[path] = hashlib.sha256(normalised(contents)).hexdigest()
    return hashes


def sparse_files(root: Path, manifest: dict, name: str) -> dict[str, str]:
    entries = manifest["groups"][name]["paths"]
    if not entries:
        return {}
    skipped = git_output(root, "ls-files", "-t", "-s", "-z", "--", *entries)
    files = {}
    for item in skipped.split(b"\0"):
        if item.startswith(b"S "):
            metadata, _, name_bytes = item.partition(b"\t")
            mode, oid, stage = metadata[2:].split()
            path = name_bytes.decode("utf-8")
            if stage == b"0" and not is_record(path) and owner(path, manifest) == name and not (root / path).exists():
                if mode not in (b"100644", b"100755"):
                    raise Error(f"{root}: {path}: a shared file must be a regular file in the index")
                files[path] = oid.decode("ascii")
    return files


def require_checkout(root: Path, manifest: dict, name: str) -> None:
    skipped = sparse_files(root, manifest, name)
    if skipped:
        path = next(iter(skipped))
        raise Error(f"{root}: {name}: add {path} and the rest of the group to the sparse checkout before writing")


def read_record(root: Path, name: str) -> dict[str, str] | None:
    path = root / record_path(name)
    if not shared_regular(root, record_path(name)):
        return None
    record = {}
    for number, line in enumerate(normalised(path.read_bytes()).decode("utf-8").split("\n"), 1):
        if not line.strip() or line.startswith("#"):
            continue
        hash_, sep, rel = line.partition("  ")
        if (not sep or len(hash_) != 64 or any(ch not in "0123456789abcdef" for ch in hash_) or
                not relative_path(rel) or rel in record):
            raise Error(f"{path}:{number}: invalid or duplicate checksum entry")
        record[rel] = hash_
    return record


def executable(path: Path) -> bool:
    """Whether the owner may run the file (POSIX; git keeps this one bit of a file's mode)."""
    return os.name != "nt" and bool(path.stat().st_mode & stat.S_IXUSR)


def write_atomic(path: Path, data: bytes, mode_from: Path | None = None) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    # The master's file's mode where it is given (a script made executable there is executable in
    # the copy too; the copy's own mode won before, so the change never reached a sister), else the
    # file's own.
    mode_from = mode_from if mode_from is not None and mode_from.is_file() else path if path.is_file() else None
    temporary = tempfile.NamedTemporaryFile(dir=path.parent, prefix=path.name + ".", delete=False)
    pending = Path(temporary.name)
    try:
        with temporary:
            temporary.write(data)
        if mode_from is not None:
            pending.chmod(stat.S_IMODE(mode_from.stat().st_mode))
        elif os.name != "nt":
            # A new file as any other the user makes (NamedTemporaryFile's are 0600: a first
            # --record was unreadable to a CI container or another user of the checkout).
            umask = os.umask(0)
            os.umask(umask)
            pending.chmod(0o666 & ~umask)
        os.replace(pending, path)
    finally:
        pending.unlink(missing_ok=True)


def write_record(root: Path, name: str, files: dict[str, str]) -> None:
    lines = [f"# {name}: the shared files' SHA-256 (LF line ends). Written by tools/shared/sync.py --record in the group's master.\n"]
    lines += [f"{files[rel]}  {rel}\n" for rel in sorted(files)]
    shared_regular(root, record_path(name))
    write_atomic(root / record_path(name), "".join(lines).encode("utf-8"))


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
    setup_error = False  # a checkout with no manifest or marker: exit 2, as the docstring says, not 1
    manifests = {}
    for root in roots:
        try:
            manifests[root] = read_manifest(root)
            identify(root, manifests[root])
        except Error as e:
            print(f"{e} (not adopted yet?)")
            manifests.pop(root, None)
            setup_error = True
    by_repo = {}
    for root, manifest in manifests.items():
        identity = identify(root, manifest)
        if identity in by_repo and by_repo[identity] != root:
            raise Error(f"multiple checkouts for {manifest['repos'][identity]['name']}: {by_repo[identity]} and {root}")
        by_repo[identity] = root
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
            problems = compare(group_files(root, manifest, name, compare_index=True), record)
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
    return 2 if setup_error else 1 if failed else 0


def record(root: Path, include_planned: bool) -> int:
    manifest = read_manifest(root)
    me = identify(root, manifest)
    groups = [name for name, group in manifest["groups"].items()
              if group["master"] == me and active(group, include_planned)]
    for name in groups:
        require_checkout(root, manifest, name)
    for name in groups:
        files = group_files(root, manifest, name)
        write_record(root, name, files)
        print(f"{record_path(name)}: {len(files)} files")
    if not groups:
        print(f"{manifest['repos'][me]['name']} is the master of no active group: nothing recorded here")
    return 0


def copy(source: Path, target: Path, dry_run: bool, include_planned: bool, overwrite_local: bool = False) -> int:
    manifest = read_manifest(source)
    src, dst = identify(source, manifest), identify(target, manifest)
    if src == dst:
        raise Error("--from and --to are the same repository")
    groups = [n for n, g in manifest["groups"].items() if g["master"] == src and dst in g["members"] and active(g, include_planned)]
    if not groups:
        print(f"{manifest['repos'][src]['name']} masters no active group {manifest['repos'][dst]['name']} carries")
        return 0
    changes: dict[str, tuple[str, bytes | None]] = {}
    for name in groups:
        require_checkout(source, manifest, name)
        require_checkout(target, manifest, name)
        record_ = read_record(source, name)
        files = group_files(source, manifest, name)
        if record_ is None or compare(files, record_):
            raise Error(f"{name}: the master's files differ from its record: run sync.py --record there first (and commit it)")
        # The group's files in the target, under the same manifest (the master's).
        theirs = {rel: digest(target / rel) for rel in git_files(target, manifest["groups"][name]["paths"])
                  if not is_record(rel) and owner(rel, manifest) == name}
        modified_targets = {rel for rel, digest_ in theirs.items() if files.get(rel) != digest_}
        if modified_targets and not overwrite_local:
            target_record = read_record(target, name) or {}
            unrecorded = sorted(modified_targets - target_record.keys())
            if unrecorded:
                names = "\n  ".join(unrecorded)
                raise Error(f"{name}: destination files are not in its shared record:\n  {names}"
                            "\nKeep them outside the shared paths, or use --overwrite-local")
        for rel in sorted(theirs.keys() - files.keys()):
            changes[rel] = ("delete", None)
        for rel in sorted(files):
            dest = target / rel
            existing = shared_regular(target, rel)
            if existing and digest(dest) == files[rel] and executable(dest) == executable(source / rel):
                continue
            data = normalised((source / rel).read_bytes())
            if hashlib.sha256(data).hexdigest() != files[rel]:
                raise Error(f"{rel}: the master's file changed while preparing the copy")
            changes[rel] = ("update" if existing else "add", data)
        for extra in (record_path(name), MANIFEST):
            if extra in files or extra in changes:
                continue  # (copied above, as one of the group's files)
            a, b = normalised((source / extra).read_bytes()), (target / extra)
            existing = shared_regular(target, extra)
            if not existing or normalised(b.read_bytes()) != a:
                changes[extra] = ("update" if existing else "add", a)
    for rel, (action, _) in changes.items():
        print(f"{action} {rel}")
    if changes and not overwrite_local:
        status = git_output(target, "status", "--porcelain=v1", "-z", "--no-renames", "--untracked-files=all", "--ignored=matching")
        dirty = {entry[3:].decode("utf-8") for entry in status.split(b"\0") if entry}
        conflicts = [rel for rel in changes if rel in dirty or any(
            (parent.as_posix() + "/") in dirty for parent in Path(rel).parents if parent != Path("."))]
        if conflicts:
            names = "\n  ".join(conflicts)
            raise Error(f"destination has local changes in:\n  {names}\nKeep or commit them first, or use --overwrite-local")
    if not dry_run:
        # Update the records only after the shared files have been copied.
        for rel, (_, data) in changes.items():
            if data is not None and not is_record(rel):
                write_atomic(target / rel, data, source / rel)
        for rel, (_, data) in changes.items():
            if data is None:
                (target / rel).unlink()
        for rel, (_, data) in changes.items():
            if is_record(rel) and data is not None:
                write_atomic(target / rel, data, source / rel)
    changed = len(changes)
    print(f"{changed} change{'s' if changed != 1 else ''}{' (dry run: none made)' if dry_run and changed else ''}")
    return 0


def list_files(root: Path, only: str | None, include_planned: bool) -> int:
    manifest = read_manifest(root)
    me = identify(root, manifest)
    if only is not None and only not in manifest["groups"]:
        raise Error(f"unknown shared group: {only}")
    for name, group in manifest["groups"].items():
        if (only and name != only) or me not in group["members"] or not active(group, include_planned):
            continue
        for rel in sorted(group_files(root, manifest, name)):
            print(f"{name}\t{rel}")
    return 0


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    command = p.add_mutually_exclusive_group(required=True)
    command.add_argument("--check", nargs="*", metavar="REPO", help="check this repository, or the ones named")
    command.add_argument("--record", action="store_true", help="write the records of the groups this repository masters")
    p.add_argument("--from", dest="source", metavar="REPO", help="the master to copy from (default: this repository)")
    command.add_argument("--to", metavar="REPO", help="the repository to copy the shared files into")
    p.add_argument("--dry-run", action="store_true", help="with --to: say what would change, change nothing")
    p.add_argument("--overwrite-local", action="store_true", help="with --to: replace local changes to shared files")
    command.add_argument("--list", action="store_true", help="list this repository's shared files")
    p.add_argument("--group", help="with --list: only this group")
    p.add_argument("--include-planned", action="store_true", help="also the groups whose status is planned")
    a = p.parse_args()
    if (a.source is not None or a.dry_run or a.overwrite_local) and a.to is None:
        p.error("--from, --dry-run, and --overwrite-local require --to")
    if a.group is not None and not a.list:
        p.error("--group requires --list")
    here = TOOL_DIR.parent.parent
    try:
        if a.check is not None:
            return check([Path(r).resolve() for r in a.check] or [here], a.include_planned)
        if a.record:
            return record(here, a.include_planned)
        if a.to:
            return copy(Path(a.source).resolve() if a.source else here, Path(a.to).resolve(),
                        a.dry_run, a.include_planned, a.overwrite_local)
        if a.list:
            return list_files(here, a.group, a.include_planned)
        p.print_help()
        return 2
    except (Error, OSError, UnicodeError) as e:
        print(f"sync.py: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
