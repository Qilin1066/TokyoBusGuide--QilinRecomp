#!/usr/bin/env python3
"""Catches before a push what CI's GCC and Clang builds catch (docs/shared-code.md).

CI builds every port with GCC 14 and Clang 19 on Linux, Apple clang on macOS
and MSVC, all with -Werror. A build that passed only MSVC can still fail the
others (-Wshadow, -Wunused-result, a header MSVC includes on its own, macOS's
library). This script compiles the changed C and C++ files with zig's Clang
for Linux (x86_64-linux-gnu) and macOS (aarch64-macos), with each file's own
flags from a compile_commands.json and CI's warnings as errors.

  preflight.py                        the files changed against origin/main (and new ones)
  preflight.py <file> ...             those files (sources or headers)
  preflight.py --repo <dir>           another repository (the script need not be in it)
  preflight.py --compile-db <path>    an existing compile_commands.json (or its build folder)
  preflight.py --clean                delete the cached configure folders and stop

What it does:
  - finds the changed files: git diff against the merge base with origin/main
    (--base to choose), plus new files git doesn't ignore;
  - finds each source's compile flags in compile_commands.json. Without
    --compile-db, it configures a Ninja build with zig as the compiler in
    <temp>/qilin-preflight/<repo>-<hash>, with CI's options (Release,
    QILIN_WERROR=ON, and --cmake-arg). The folder is kept and reused while the
    repository's CMake files are unchanged (the first configure takes a few
    minutes); --reconfigure redoes it, --clean deletes it. MSVC flags in a
    database from a Visual Studio build are mapped (/I, /D, /std:) or dropped;
  - a changed header is checked through the translation units that include it
    (a quick #include scan of the database's files), at most --header-tus each;
  - compiles each for every --target (an object at -O0, thrown away: zig 0.17.1
    can't -fsyntax-only), adding
    -Werror -Wall -Wextra -Wpedantic -Wshadow when the file is our own code
    (its flags had warnings on), and applies KNOWN_ISSUES below;
  - runs tools/shared/sync.py --check when the repository has tools/shared/manifest.json.

Clang is not GCC: GCC-only warnings (-Wstringop-overflow, -Wmaybe-uninitialized,
-Wunused-result on some calls) can still reach CI, and Windows-only files are
left to MSVC. With no C or C++ changes it needs no configure and is quick.

Exit status: 0 all passed, 1 a failure, 2 a usage or setup error.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import dataclasses
import glob
import hashlib
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

DEFAULT_TARGETS = ("x86_64-linux-gnu", "aarch64-macos")
# CI's warnings for our own code (CMakeLists.txt's qilin_warnings with QILIN_WERROR=ON).
CI_WARNINGS = ["-Wall", "-Wextra", "-Wpedantic", "-Wshadow"]
# GCC's -Wshadow also catches a lambda parameter that hides a local of the function around
# it; Clang needs this one for that.
# Clang also says it of an init-capture ([data = std::move(data)]), which GCC takes: it is a
# warning here, and only one that isn't an init-capture counts (lambda_shadows).
CLANG_ONLY_WARNINGS = ["-Wshadow-uncaptured-local", "-Wno-error=shadow-uncaptured-local"]
LAMBDA_SHADOW = re.compile(r"^(.*?):(\d+):(\d+): warning: declaration shadows a local variable \[-Wshadow-uncaptured-local\]", re.M)


def lambda_shadows(output: str, directory: str | None) -> list[str]:
    """The -Wshadow-uncaptured-local warnings GCC's -Wshadow makes an error: all but an
    init-capture's (the name right after '[' or ',' and followed by '=')."""
    found = []
    for m in LAMBDA_SHADOW.finditer(output):
        path, line, col = m.group(1), int(m.group(2)), int(m.group(3))
        try:
            text = Path(directory or ".", path).read_text(encoding="utf-8", errors="replace").splitlines()[line - 1]
        except (OSError, IndexError):
            text = ""
        before, after = text[:col - 1].rstrip(), text[col - 1:]
        if before.endswith(("[", ",")) and re.match(r"[A-Za-z_]\w*\s*=(?!=)", after):
            continue
        found.append(m.group(0).replace("warning:", "error:", 1))
    return found
SOURCE_EXTENSIONS = {".c", ".cc", ".cpp", ".cxx", ".c++", ".m", ".mm"}
HEADER_EXTENSIONS = {".h", ".hh", ".hpp", ".hxx", ".h++", ".inc", ".inl", ".ipp", ".tpp"}
CMAKE_INPUTS = re.compile(r"(^|/)(CMakeLists\.txt|[^/]+\.cmake|CMakePresets\.json)$")
MAX_ERROR_LINES = 6
COMPILE_TIMEOUT = 600


class Error(Exception):
    pass


# ---- Known issues -----------------------------------------------------------
# Each is a problem of the checker (zig's headers), not of the code: what it
# applies to, what it does about it, and why. "extra" flags are added when the
# rule applies; "tolerate" is a pattern every error line must match for a
# failure to be reported as KNOWN instead of FAIL (then CI is the judge).

@dataclasses.dataclass(frozen=True)
class KnownIssue:
    name: str
    reason: str
    targets: tuple[str, ...]
    includes_any: tuple[str, ...] = ()      # applies when the file pulls in one of these (#include names)...
    unless_includes: tuple[str, ...] = ()   # ...and none of these
    extra: tuple[str, ...] = ()
    tolerate: str = ""

    def may_apply(self, target: str) -> bool:
        return bool(self.extra) and any(target.startswith(t) for t in self.targets)

    def applies(self, target: str, include_names: set[str] | None) -> bool:
        if not self.may_apply(target) or include_names is None:
            return False
        if self.includes_any and not include_names & set(self.includes_any):
            return False
        return not include_names & set(self.unless_includes)

    def tolerates(self, target: str, errors: list[str]) -> bool:
        if not self.tolerate or not errors or not any(target.startswith(t) for t in self.targets):
            return False
        pattern = re.compile(self.tolerate)
        return all(pattern.search(line) for line in errors)


KNOWN_ISSUES = (
    KnownIssue(
        name="zig-macos-flt-min",
        reason=("zig 0.17.1's aarch64-macos sysroot leaves FLT_MIN undefined when <cmath> comes before "
                "<cfloat> (imgui.h's ImVec2(-FLT_MIN, 0), e.g. ui/menu.cpp); Apple clang does not. "
                "Pre-including <cfloat> avoids it, except with <random>, where INFINITY then breaks"),
        targets=("aarch64-macos",),
        includes_any=("imgui.h",),
        unless_includes=("random",),
        extra=("-include", "cfloat"),
        tolerate=r"\b(FLT_MIN|FLT_MAX|INFINITY)\b",
    ),
)

# A file whose name says which platform it is for is checked only for that one
# (a Windows-only file is MSVC's; CI's Linux and macOS jobs never compile it).
PLATFORM_FILES = (
    (re.compile(r"(^|[_\-.])(win|win32|win64|windows|msvc|dxgi)([_\-.]|$)", re.I), ()),
    (re.compile(r"(^|[_\-.])(ios|mac|macos|osx|apple|darwin|cocoa|metal)([_\-.]|$)", re.I), ("aarch64-macos",)),
    (re.compile(r"(^|[_\-.])(linux|x11|wayland|alsa)([_\-.]|$)", re.I), ("x86_64-linux-gnu",)),
)

# Missing headers that mean "this file is not built for that target" rather than an error.
WINDOWS_HEADER = re.compile(r"^(windows|winsock2?|ws2tcpip|shlobj|shellapi|shlwapi|dbghelp|objbase|combaseapi|"
                            r"mmdeviceapi|audioclient|dwmapi|xinput|d3d\d*|dxgi\d*|knownfolders|io|direct|"
                            r"tlhelp32|psapi|winternl|wrl/.*|comdef|commdlg|commctrl|winrt/.*|processthreadsapi)\.h$",
                            re.I)
APPLE_HEADER = re.compile(r"^(CoreFoundation|Foundation|AppKit|UIKit|Cocoa|IOKit|CoreAudio|AudioToolbox|Metal|"
                          r"QuartzCore|mach|mach-o|libproc|os|TargetConditionals|Security)(/|\.h$)")
LINUX_HEADER = re.compile(r"^(linux/|sys/epoll\.h|sys/inotify\.h|alsa/|X11/|wayland-|sys/prctl\.h|sys/sysinfo\.h)")
MISSING_HEADER = re.compile(r"fatal error: '([^']+)' file not found|fatal error: ([^:\s]+): No such file")


def platform_targets(rel: str, targets: tuple[str, ...]) -> tuple[str, ...]:
    """The targets a file is checked for, from its name (none: left to MSVC or the iOS build)."""
    stem = Path(rel).name
    if Path(rel).suffix in (".m", ".mm"):
        return tuple(t for t in targets if "macos" in t)
    for pattern, only in PLATFORM_FILES:
        if pattern.search(Path(stem).stem):
            return tuple(t for t in targets if any(t.startswith(o) for o in only))
    return targets


def other_platform_header(target: str, output: str) -> str | None:
    """The missing header, when it shows the file is for another platform than target."""
    for match in MISSING_HEADER.finditer(output):
        name = (match.group(1) or match.group(2)).replace("\\", "/")
        if WINDOWS_HEADER.search(name):
            return name
        if APPLE_HEADER.search(name):   # another platform's, or a framework zig's macOS headers don't have
            return name
        if "linux" not in target and LINUX_HEADER.search(name):
            return name
    return None


# ---- Git ----------------------------------------------------------------------

def run_git(root: Path, *args: str) -> bytes:
    try:
        return subprocess.run(["git", "-C", str(root), *args], check=True, capture_output=True).stdout
    except FileNotFoundError:
        raise Error("git is not on PATH")
    except subprocess.CalledProcessError as e:
        raise Error(f"git {' '.join(args)}: {e.stderr.decode('utf-8', 'replace').strip()}") from e


def parse_name_list(data: bytes) -> list[str]:
    """git's -z name lists: NUL-separated, possibly with a trailing NUL."""
    return [n.decode("utf-8", "surrogateescape").replace("\\", "/") for n in data.split(b"\0") if n]


def kind(path: str) -> str | None:
    ext = Path(path).suffix.lower()
    if ext in SOURCE_EXTENSIONS:
        return "source"
    if ext in HEADER_EXTENSIONS:
        return "header"
    return None


def find_base(root: Path, base: str | None) -> tuple[str, str]:
    """The commit to diff against (the merge base with origin/main) and how to name it."""
    ref = base or "origin/main"
    try:
        commit = run_git(root, "merge-base", ref, "HEAD").decode().strip()
        return commit, ref
    except Error:
        if base:
            raise
        return "HEAD", "HEAD (no origin/main)"


def changed_files(root: Path, base_commit: str) -> list[str]:
    """C and C++ files changed since base_commit (committed or not) and new ones, existing now."""
    names = parse_name_list(run_git(root, "diff", "--name-only", "-z", "--diff-filter=ACMRT", base_commit, "--"))
    names += parse_name_list(run_git(root, "ls-files", "-z", "--others", "--exclude-standard"))
    return sorted({n for n in names if kind(n) and (root / n).is_file()})


def explicit_files(root: Path, paths: list[str]) -> list[str]:
    out = set()
    for p in paths:
        path = Path(p)
        path = (path if path.is_absolute() else Path.cwd() / path).resolve()
        try:
            rel = path.relative_to(root.resolve()).as_posix()
        except ValueError:
            raise Error(f"{p}: not in {root}")
        if path.is_dir():
            names = parse_name_list(run_git(root, "ls-files", "-z", "--cached", "--others", "--exclude-standard",
                                            "--", rel))
            out.update(n for n in names if kind(n))
        elif not path.is_file():
            raise Error(f"{p}: no such file")
        elif not kind(rel):
            raise Error(f"{p}: not a C or C++ source or header")
        else:
            out.add(rel)
    return sorted(out)


# ---- Compile commands ---------------------------------------------------------

def split_command(command: str, windows: bool = os.name == "nt") -> list[str]:
    """A compile_commands.json "command": Windows argv rules (CommandLineToArgvW) on Windows, sh otherwise."""
    if not windows:
        import shlex
        return shlex.split(command)
    args, cur, in_arg, quoted, i = [], [], False, False, 0
    while i < len(command):
        c = command[i]
        if c == "\\":
            j = i
            while j < len(command) and command[j] == "\\":
                j += 1
            n = j - i
            if j < len(command) and command[j] == '"':
                cur.append("\\" * (n // 2))
                if n % 2:
                    cur.append('"')
                    i = j + 1
                else:
                    i = j
                in_arg = True
                continue
            cur.append("\\" * n)
            i, in_arg = j, True
            continue
        if c == '"':
            if quoted and i + 1 < len(command) and command[i + 1] == '"':
                cur.append('"')
                i += 2
                continue
            quoted, in_arg = not quoted, True
        elif c in " \t" and not quoted:
            if in_arg:
                args.append("".join(cur))
                cur, in_arg = [], False
        else:
            cur.append(c)
            in_arg = True
        i += 1
    if in_arg:
        args.append("".join(cur))
    return args


def norm(path: str | Path) -> str:
    return os.path.normcase(os.path.normpath(str(path)))


@dataclasses.dataclass
class Entry:
    file: str          # absolute
    directory: str
    args: list[str]    # the whole command, compiler first


def load_compile_db(path: Path) -> dict[str, list[Entry]]:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as e:
        raise Error(f"{path}: {e}")
    # (Checked: another JSON file given as the database, or a cut-short one, ended in a traceback.)
    if not isinstance(data, list):
        raise Error(f"{path}: not a compile database (a JSON list of entries)")
    db: dict[str, list[Entry]] = {}
    for number, item in enumerate(data):
        if (not isinstance(item, dict) or not isinstance(item.get("directory", ""), str) or
                not isinstance(item.get("file", ""), str) or not isinstance(item.get("command", ""), str) or
                not isinstance(item.get("arguments") or [], list)):
            raise Error(f"{path}: entry {number} isn't a compile database entry")
        directory = item.get("directory", "")
        args = item.get("arguments") or split_command(item.get("command", ""))
        file = item.get("file", "")
        if not os.path.isabs(file):
            file = os.path.join(directory, file)
        db.setdefault(norm(file), []).append(Entry(os.path.normpath(file), directory, args))
    return db


def expand_response_files(args: list[str], directory: str) -> list[str]:
    out = []
    for a in args:
        if a.startswith("@") and len(a) > 1:
            p = Path(directory) / a[1:]
            try:
                out += split_command(p.read_text(encoding="utf-8", errors="replace"))
                continue
            except OSError:
                pass
        out.append(a)
    return out


# Flags dropped together with their value (a separate argument).
DROP_WITH_VALUE = {"-o", "-mllvm", "-MF", "-MT", "-MQ", "-target", "--target", "-arch", "-isysroot", "-Xclang",
                   "-Xlinker", "-include-pch", "--serialize-diagnostics", "-ccc-gcc-name"}
DROP_EXACT = {"-c", "-MD", "-MMD", "-M", "-MM", "-MP", "-fcolor-diagnostics", "-fdiagnostics-color",
              "-fno-color-diagnostics", "-pipe", "-fsyntax-only", "-Winvalid-pch", "-municode", "-mwindows",
              "-mconsole", "-shared", "-fPIC", "-fpic", "-fPIE", "-fpie", "-fno-plt", "-pthread"}
DROP_PREFIX = ("-m", "-fsanitize", "-fno-sanitize", "-g", "-flto", "-fuse-ld", "-Wl,", "-fprofile",
               "-fcoverage", "-ftime-trace", "-fdiagnostics-color=", "--target=", "-fmodule", "-fdebug",
               "-fstack-protector", "-fcf-protection", "-fms-", "-fdeclspec", "-fexperimental")
KEEP_WITH_VALUE = {"-I", "-isystem", "-iquote", "-idirafter", "-include", "-D", "-U", "-x", "-std"}
# MSVC (cl and clang-cl) flags that mean something to Clang; the rest are dropped.
MSVC_STD = {"c++14": "-std=c++14", "c++17": "-std=c++17", "c++20": "-std=c++20", "c++23preview": "-std=c++23",
            "c++latest": "-std=c++2c", "c11": "-std=c11", "c17": "-std=c17", "clatest": "-std=c2x"}


def map_flags(args: list[str], source: str, directory: str = ".") -> tuple[list[str], bool]:
    """A compile command's flags for zig: those that change the meaning of the code
    (include folders, definitions, language standard, -f and -W options); the
    compiler, outputs, dependency files, targets, machine and MSVC-only flags
    dropped. Also whether the command turned warnings on (our own code).
    """
    args = expand_response_files(list(args[1:]), directory)
    if args and args[0] in ("cc", "c++", "clang", "clang++"):   # "zig c++ ..."
        args = args[1:]
    src = norm(source)
    out: list[str] = []
    warnings = False
    i = 0
    while i < len(args):
        a = args[i]
        nxt = args[i + 1] if i + 1 < len(args) else None
        i += 1
        if norm(os.path.join(directory, a)) == src or norm(a) == src:
            continue
        # MSVC style ("/I dir", "/DNAME", "/std:c++20").
        if a.startswith("/") and len(a) > 1 and not os.path.exists(a):
            body = a[1:]
            if body in ("I", "D", "U", "FI") and nxt is not None:
                flag = {"I": "-I", "D": "-D", "U": "-U", "FI": "-include"}[body]
                out += [flag, nxt]
                i += 1
            elif body[:1] in ("I", "D", "U") and not body.startswith(("Fo", "Fd")):
                out.append("-" + body)
            elif body.startswith("FI"):
                out += ["-include", body[2:]]
            elif body.startswith("std:"):
                std = MSVC_STD.get(body[4:])
                if std:
                    out.append(std)
            elif body.startswith("external:I"):
                if body == "external:I" and nxt is not None:
                    out += ["-isystem", nxt]
                    i += 1
                else:
                    out += ["-isystem", body[len("external:I"):]]
            elif body in ("W3", "W4", "Wall"):
                warnings = True
            # /Fo /Fd /Fe /Fp take their value attached; other /flags are MSVC's alone.
            continue
        if a.startswith("-imsvc"):
            out += ["-isystem", a[6:] or (nxt or "")]
            if not a[6:]:
                i += 1
            continue
        if a in DROP_WITH_VALUE:
            i += 1
            continue
        if a in DROP_EXACT or a.startswith(DROP_PREFIX) or a.startswith(("-MF", "-MT", "-MQ")):
            continue
        if a.startswith("-W") and not a.startswith(("-Wl,", "-Wa,", "-Wp,")):
            if a in ("-Wall", "-Wextra", "-Weverything"):
                warnings = True
            if a in ("-Werror",) + tuple(CI_WARNINGS):
                continue   # added again, in CI's order
            out.append(a)
            continue
        if a.startswith(("-Wa,", "-Wp,")):
            continue
        if a in KEEP_WITH_VALUE and nxt is not None:
            out += [a, nxt]
            i += 1
            continue
        if a.startswith("-"):
            out.append(a)
            continue
        # A bare argument that isn't the source: another input; skip it.
    return out, warnings


# ---- Include scan -------------------------------------------------------------

INCLUDE = re.compile(rb'^[ \t]*#[ \t]*(?:include|import)[ \t]*([<"])([^>"\r\n]+)[>"]', re.M)


class IncludeScanner:
    """Which files and #include names a translation unit pulls in, following the
    files found in its own folder and its include folders (conditional includes
    count too: an overestimate). System headers are kept as names only."""

    def __init__(self, max_files: int = 4000):
        self.raw: dict[str, list[tuple[str, str]]] = {}
        self.resolved: dict[tuple, str | None] = {}
        self.max_files = max_files

    def includes(self, path: str) -> list[tuple[str, str]]:
        key = norm(path)
        if key not in self.raw:
            try:
                data = Path(path).read_bytes()
            except OSError:
                data = b""
            self.raw[key] = [(m.group(1).decode(), m.group(2).decode("utf-8", "replace").strip())
                             for m in INCLUDE.finditer(data)]
        return self.raw[key]

    def resolve(self, name: str, quote: str, current_dir: str, dirs: tuple[str, ...]) -> str | None:
        key = (name, quote == '"' and current_dir, dirs)
        if key not in self.resolved:
            found = None
            for d in ((current_dir,) if quote == '"' else ()) + dirs:
                candidate = os.path.join(d, name)
                if os.path.isfile(candidate):
                    found = os.path.normpath(candidate)
                    break
            self.resolved[key] = found
        return self.resolved[key]

    def scan(self, source: str, dirs: tuple[str, ...]) -> tuple[set[str], set[str]]:
        """(the files reached, normalised; the #include names seen, as written and by file name)"""
        files, names, todo = set(), set(), [os.path.normpath(source)]
        while todo and len(files) < self.max_files:
            path = todo.pop()
            key = norm(path)
            if key in files:
                continue
            files.add(key)
            for quote, name in self.includes(path):
                names.add(name)
                names.add(name.rsplit("/", 1)[-1])
                found = self.resolve(name, quote, os.path.dirname(path), dirs)
                if found and norm(found) not in files:
                    todo.append(found)
        return files, names


def include_dirs(flags: list[str], directory: str) -> tuple[str, ...]:
    dirs, i = [], 0
    while i < len(flags):
        a = flags[i]
        for f in ("-I", "-isystem", "-iquote", "-idirafter"):
            if a == f and i + 1 < len(flags):
                dirs.append(flags[i + 1])
                i += 1
                break
            if a.startswith(f) and len(a) > len(f) and f == "-I":
                dirs.append(a[2:])
                break
        i += 1
    return tuple(os.path.normpath(os.path.join(directory, d)) for d in dirs)


# ---- Checks -------------------------------------------------------------------

@dataclasses.dataclass
class Job:
    rel: str                  # the translation unit, relative to the repository
    entry: Entry
    flags: list[str]
    warnings: bool
    targets: tuple[str, ...]
    note: str = ""            # e.g. "for host/include/x.hpp" or "flags of y.cpp"
    borrowed: bool = False    # flags taken from another file (one the build here doesn't compile)


@dataclasses.dataclass
class Result:
    status: str               # PASS FAIL KNOWN SKIP
    target: str
    detail: list[str] = dataclasses.field(default_factory=list)


ERROR_LINE = re.compile(r"(error|fatal error):")


def error_lines(output: str) -> list[str]:
    return [line.rstrip() for line in output.splitlines() if ERROR_LINE.search(line)]


def language_driver(path: str, args: list[str]) -> str:
    ext = Path(path).suffix.lower()
    if ext in (".c", ".m"):
        return "cc"
    return "c++"


def build_command(zig: str, job: Job, target: str, include_names: set[str] | None,
                  output: str = os.devnull) -> tuple[list[str], list[str]]:
    """The zig command for one target, and the known issues applied. zig 0.17.1 can't
    -fsyntax-only (it then fails to rename the object it didn't write), so this compiles
    an object at -O0 (the warnings are the front end's) into output, thrown away."""
    known_extra, applied = [], []
    for issue in KNOWN_ISSUES:
        if issue.applies(target, include_names):
            known_extra += issue.extra
            applied.append(issue.name)
    warn = (CI_WARNINGS + CLANG_ONLY_WARNINGS + ["-Werror"]) if job.warnings else ["-w"]
    flags = [f for f in job.flags if not re.fullmatch(r"-O.*", f)]
    cmd = [zig, language_driver(job.entry.file, job.flags), "-target", target, *warn, *flags, *known_extra,
           "-O0", "-fno-color-diagnostics", "-c", "-o", output, job.entry.file]
    return cmd, applied


def check(zig: str, job: Job, target: str, include_names: set[str] | None, runner=subprocess.run) -> Result:
    with tempfile.TemporaryDirectory(prefix="qilin-preflight-") as out:
        cmd, applied = build_command(zig, job, target, include_names, os.path.join(out, "check.o"))
        try:
            proc = runner(cmd, cwd=job.entry.directory or None, capture_output=True, text=True,
                          encoding="utf-8", errors="replace", timeout=COMPILE_TIMEOUT)
        except subprocess.TimeoutExpired:
            return Result("FAIL", target, [f"timed out after {COMPILE_TIMEOUT} s"])
        except OSError as e:
            raise Error(f"can't run zig ({zig}): {e}")
    output = (proc.stdout or "") + (proc.stderr or "")
    note = [f"(applied known issue {', '.join(applied)})"] if applied else []
    shadows = lambda_shadows(output, job.entry.directory)
    if proc.returncode == 0 and shadows:
        return Result("FAIL", target, shadows[:MAX_ERROR_LINES])
    if proc.returncode == 0:
        return Result("PASS", target, note)
    other = other_platform_header(target, output)
    if other:
        why = ("zig has no macOS SDK frameworks" if "macos" in target and APPLE_HEADER.search(other)
               else "not built for this target")
        return Result("SKIP", target, [f"needs <{other}>: {why}"])
    errors = error_lines(output) or [line for line in output.splitlines() if line.strip()][:MAX_ERROR_LINES]
    missing = MISSING_HEADER.search(output)
    if job.borrowed and missing:  # the borrowed flags lack this file's own include folders: unchecked, not wrong
        return Result("SKIP", target, [f"borrowed flags don't find <{missing.group(1) or missing.group(2)}>"])
    for issue in KNOWN_ISSUES:
        if issue.tolerates(target, errors):
            return Result("KNOWN", target, [f"{issue.name}: {issue.reason}"] + errors[:2])
    return Result("FAIL", target, errors[:MAX_ERROR_LINES] + (
        [f"... and {len(errors) - MAX_ERROR_LINES} more errors"] if len(errors) > MAX_ERROR_LINES else []) + note)


def borrow_entry(db: dict[str, list[Entry]], path: Path, root: Path) -> Entry | None:
    """A source the build doesn't compile here (another platform's file): the flags of a
    compiled file in the same folder (or the nearest above it, within the repository)."""
    folder = path.parent
    root_key = norm(root)
    while True:
        key = norm(folder)
        candidates = [e[0] for k, e in sorted(db.items()) if os.path.dirname(k) == key and kind(k) == "source"]
        if candidates:   # the one with the most include folders (the program's, more than a library's)
            return max(candidates, key=lambda e: sum(a.startswith(("-I", "/I", "-isystem")) for a in e.args))
        if key == root_key or folder.parent == folder:
            return None
        folder = folder.parent


def cmake_commands(text: str) -> list[tuple[str, list[str]]]:
    """A CMake file's commands, each with its arguments (quotes removed, ${...} and $<...> kept as written);
    comments dropped. Enough for set_source_files_properties and target_compile_options, not a CMake parser."""
    out: list[tuple[str, list[str]]] = []
    i, n = 0, len(text)
    name_re = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)[ \t]*\(")
    bracket_re = re.compile(r"#\[(=*)\[")
    while i < n:
        c = text[i]
        if c == "#":
            bracket = bracket_re.match(text, i)
            end = text.find("]" + bracket.group(1) + "]", i) if bracket else text.find("\n", i)
            i = n if end < 0 else end + 1
            continue
        m = name_re.match(text, i) if (c.isalpha() or c == "_") and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")) else None
        if not m:
            i += 1
            continue
        i = m.end()
        args: list[str] = []
        cur: list[str] = []
        depth, have = 0, False
        while i < n:
            c = text[i]
            if c == '"':
                j = i + 1
                while j < n and text[j] != '"':
                    j += 2 if text[j] == "\\" else 1
                cur.append(text[i + 1:j].replace('\\"', '"'))
                have = True
                i = j + 1
                continue
            if c == "#":
                end = text.find("\n", i)
                i = n if end < 0 else end
                continue
            if c == "(":
                depth += 1
            elif c == ")":
                if depth == 0:
                    i += 1
                    break
                depth -= 1
            if c.isspace() and depth == 0:
                if have:
                    args.append("".join(cur))
                cur, have = [], False
            else:
                cur.append(c)
                have = True
            i += 1
        if have:
            args.append("".join(cur))
        out.append((m.group(1).lower(), args))
    return out


def cmake_names_file(token: str, cmake_dir: Path, root: Path, path: Path) -> bool:
    """Whether a source named in a CMake file (`token`, in the file in `cmake_dir`) is `path`."""
    if "$<" in token:
        return False
    for var in ("CMAKE_CURRENT_SOURCE_DIR", "CMAKE_CURRENT_LIST_DIR"):
        token = token.replace("${" + var + "}", cmake_dir.as_posix())
    for var in ("CMAKE_SOURCE_DIR", "PROJECT_SOURCE_DIR"):
        token = token.replace("${" + var + "}", root.as_posix())
    lead = re.match(r"\$\{[^}]+\}/(.+)", token)
    if lead:  # another folder variable (host.cmake's ${dir}): the rest of the path, two parts at least
        rest = lead.group(1)
        if "${" in rest or rest.count("/") < 1:
            return False
        return norm(path).endswith(norm("/" + rest))
    if "${" in token:
        return False
    return norm(token if os.path.isabs(token) else cmake_dir / token) == norm(path)


def cmake_own_flags(root: Path, path: Path, tracked: set[str]) -> list[str]:
    """A source's own compile options and definitions as the repository's CMake files give them
    (set_source_files_properties, and target_compile_options/-definitions of the targets that list
    it), GCC/Clang spellings only: for a file the configure here doesn't build (built only with the
    generated game code), whose borrowed flags lack them."""
    flags: list[str] = []
    files = sorted(t for t in tracked if os.path.basename(t).lower() == "cmakelists.txt" or t.lower().endswith(".cmake"))
    commands = []
    for rel in files:
        try:
            text = (root / rel).read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        commands += [((root / rel).parent, name, args) for name, args in cmake_commands(text)]
    targets: set[str] = set()
    for cmake_dir, name, args in commands:
        if name == "set_source_files_properties" and "PROPERTIES" in args:
            k = args.index("PROPERTIES")
            if not any(cmake_names_file(t, cmake_dir, root, path) for a in args[:k] for t in a.split(";")):
                continue
            props = args[k + 1:]
            for prop, value in zip(props[0::2], props[1::2]):
                values = [v for v in value.split(";") if v and "${" not in v and "$<" not in v]
                if prop == "COMPILE_OPTIONS":
                    flags += [v for v in values if v.startswith("-")]
                elif prop == "COMPILE_FLAGS":
                    flags += [v for v in value.split() if v.startswith("-") and "${" not in v]
                elif prop == "COMPILE_DEFINITIONS":
                    flags += ["-D" + v for v in values]
        elif name in ("add_executable", "add_library") and len(args) > 1:
            if any(cmake_names_file(t, cmake_dir, root, path) for a in args[1:] for t in a.split(";")):
                targets.add(args[0])
    for _, name, args in commands:
        if name in ("target_compile_options", "target_compile_definitions") and args and args[0] in targets:
            values = [v for a in args[1:] if a not in ("PRIVATE", "PUBLIC", "INTERFACE", "BEFORE")
                      for v in a.split(";") if v and "${" not in v and "$<" not in v]
            if name == "target_compile_options":
                flags += [v for v in values if v.startswith("-")]
            else:
                flags += [v if v.startswith("-D") else "-D" + v for v in values]
    return list(dict.fromkeys(flags))


def own_sources(root: Path, db: dict[str, list[Entry]], tracked: set[str]) -> list[tuple[str, Entry]]:
    """The database's sources that are this repository's files (not fetched or generated ones)."""
    out = []
    for key, entries in db.items():
        try:
            rel = Path(entries[0].file).resolve().relative_to(root.resolve()).as_posix()
        except ValueError:
            continue
        if norm(rel) in tracked:
            out.append((rel, entries[0]))
    return sorted(out)


def plan(root: Path, files: list[str], db: dict[str, list[Entry]], targets: tuple[str, ...], header_tus: int,
         scanner: IncludeScanner, tracked: set[str], variants: int = 1) -> tuple[list[Job], list[str]]:
    """The compile jobs for the changed files, and notes (headers and files not checked)."""
    jobs: list[Job] = []
    notes: list[str] = []
    planned: set[str] = set()

    def add(rel: str, entry: Entry, note: str = "", borrowed: bool = False) -> None:
        file_targets = platform_targets(rel, targets)
        if not file_targets:
            notes.append(f"SKIP  {rel}: a Windows file by its name (MSVC checks it)")
            planned.add(norm(rel))
            return
        flags, warnings = map_flags(entry.args, entry.file, entry.directory)
        jobs.append(Job(rel, entry, flags, warnings, file_targets, note, borrowed))
        planned.add(norm(rel))

    sources = [f for f in files if kind(f) == "source"]
    headers = [f for f in files if kind(f) == "header"]
    for rel in sources:
        path = root / rel
        entries = db.get(norm(path))
        if entries:
            seen = []
            for entry in entries:
                key = map_flags(entry.args, entry.file, entry.directory)
                if key in seen:
                    continue
                seen.append(key)
                if len(seen) > variants:
                    break
                add(rel, entry, "" if len(seen) == 1 else f"variant {len(seen)}")
            continue
        borrowed = borrow_entry(db, path, root)
        if borrowed is None:
            notes.append(f"SKIP  {rel}: not in the compile database, and nothing near it is")
            continue
        borrowed_rel = os.path.relpath(borrowed.file, root).replace("\\", "/")
        entry = Entry(str(path), borrowed.directory, borrowed.args)
        entry.args = [str(path) if norm(a) == norm(borrowed.file) else a for a in borrowed.args]
        # (Another language's standard doesn't apply: a .c file borrowing a .cpp file's flags.)
        c_file = path.suffix.lower() == ".c"
        entry.args = [a for a in entry.args
                      if not (c_file and re.match(r"[-/]std[:=]c\+\+", a))
                      and not (not c_file and re.match(r"[-/]std[:=]c(?!\+)\w", a))]
        # The file's own options from the CMake files (e.g. a -Wno-... set for it alone): the neighbour's
        # flags lack them, and the file then failed on a warning its own build turns off.
        own = cmake_own_flags(root, path, tracked)
        entry.args = entry.args + own
        add(rel, entry, f"not built here; flags of {borrowed_rel}" + (f" + its own {' '.join(own)}" if own else ""),
            borrowed=True)

    if headers:
        candidates = own_sources(root, db, tracked)
        reach: dict[str, set[str]] = {}
        for rel, entry in candidates:
            flags, _ = map_flags(entry.args, entry.file, entry.directory)
            reach[rel] = scanner.scan(entry.file, include_dirs(flags, entry.directory))[0]
        for header in headers:
            key = norm(root / header)
            users = [rel for rel, _ in candidates if key in reach[rel]]
            if not users:
                notes.append(f"NOTE  {header}: no compiled file includes it (not checked)")
                continue
            covered = [u for u in users if norm(u) in planned]
            same_dir = [u for u in users if os.path.dirname(u) == os.path.dirname(header) and u not in covered]
            rest = [u for u in users if u not in covered and u not in same_dir]
            chosen = (same_dir + rest)[:max(0, header_tus - len(covered))]
            for rel in chosen:
                add(rel, dict(candidates)[rel], f"includes {header}")
            through = covered + chosen
            notes.append(f"NOTE  {header}: checked through {', '.join(through)}"
                         + (f" ({len(users) - len(through)} more include it)" if len(users) > len(through) else ""))
    return jobs, notes


# ---- Configure ----------------------------------------------------------------

def default_zig() -> str | None:
    try:
        import ziglang  # type: ignore
        exe = Path(ziglang.__file__).parent / ("zig.exe" if os.name == "nt" else "zig")
        if exe.is_file():
            return str(exe)
    except ImportError:
        pass
    return shutil.which("zig")


def find_ninja(given: str | None) -> str:
    if given:
        return given
    found = shutil.which("ninja")
    if found:
        return found
    if os.name == "nt":
        for base in (os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"),
                     os.environ.get("ProgramFiles", r"C:\Program Files")):
            hits = sorted(glob.glob(os.path.join(base, "Microsoft Visual Studio", "*", "*", "Common7", "IDE",
                                                 "CommonExtensions", "Microsoft", "CMake", "Ninja", "ninja.exe")))
            if hits:
                return hits[-1]
    raise Error("ninja not found: put it on PATH or pass --ninja (Visual Studio's CMake tools include one)")


def cache_root() -> Path:
    return Path(tempfile.gettempdir()) / "qilin-preflight"


def build_folder(root: Path) -> Path:
    return cache_root() / f"{root.name}-{hashlib.sha1(norm(root).encode()).hexdigest()[:8]}"


def configure_stamp(root: Path, args: list[str], tracked_names: list[str]) -> str:
    h = hashlib.sha256("\0".join(args).encode())
    for rel in sorted(n for n in tracked_names if CMAKE_INPUTS.search(n)):
        try:
            h.update(rel.encode() + b"\0" + (root / rel).read_bytes())
        except OSError:
            pass
    return h.hexdigest()


def write_wrappers(folder: Path, zig: str) -> tuple[str, str]:
    folder.mkdir(parents=True, exist_ok=True)
    tools = []
    for tool in ("ar", "ranlib"):
        if os.name == "nt":
            p = folder / f"zig-{tool}.cmd"
            p.write_text(f'@"{zig}" {tool} %*\r\n', encoding="utf-8")
        else:
            p = folder / f"zig-{tool}"
            p.write_text(f'#!/bin/sh\nexec "{zig}" {tool} "$@"\n', encoding="utf-8")
            p.chmod(0o755)
        tools.append(p.as_posix())
    return tools[0], tools[1]


def configure(root: Path, zig: str, ninja: str | None, cmake_args: list[str], tracked_names: list[str],
              reconfigure: bool) -> tuple[Path, str]:
    folder = build_folder(root)
    build = folder / "build"
    db = build / "compile_commands.json"
    args = ["-DCMAKE_BUILD_TYPE=Release", "-DQILIN_WERROR=ON", *cmake_args]
    stamp = configure_stamp(root, args + [zig], tracked_names)
    stamp_file = folder / "stamp"
    if not reconfigure and db.is_file() and stamp_file.is_file() and stamp_file.read_text() == stamp:
        return db, "reused"
    cmake = shutil.which("cmake")
    if not cmake:
        raise Error("cmake not found on PATH (or pass --compile-db)")
    ar, ranlib = write_wrappers(folder / "tools", zig)
    zig_path = Path(zig).as_posix()
    cmd = [cmake, "-S", str(root), "-B", str(build), "-G", "Ninja", f"-DCMAKE_MAKE_PROGRAM={find_ninja(ninja)}",
           f"-DCMAKE_C_COMPILER={zig_path}", "-DCMAKE_C_COMPILER_ARG1=cc",
           f"-DCMAKE_CXX_COMPILER={zig_path}", "-DCMAKE_CXX_COMPILER_ARG1=c++",
           f"-DCMAKE_AR={ar}", f"-DCMAKE_RANLIB={ranlib}", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", *args]
    print(f"configuring {root.name} in {build} (the first time takes a few minutes)...", flush=True)
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0 or not db.is_file():
        tail = "\n".join((proc.stdout + proc.stderr).strip().splitlines()[-25:])
        raise Error(f"configure failed (pass --compile-db or --cmake-arg):\n{tail}")
    stamp_file.write_text(stamp)
    return db, "configured"


def remove_tree(folder: Path) -> None:
    """shutil.rmtree, also for read-only files (git's packs in fetched sources, on Windows)."""
    def retry(function, path, _):
        os.chmod(path, stat.S_IWRITE)
        function(path)
    if sys.version_info >= (3, 12):
        shutil.rmtree(folder, onexc=retry)
    else:
        shutil.rmtree(folder, onerror=retry)


def sync_check(root: Path) -> tuple[bool, str] | None:
    if not (root / "tools/shared/manifest.json").is_file() or not (root / "tools/shared/sync.py").is_file():
        return None
    proc = subprocess.run([sys.executable, "-B", str(root / "tools/shared/sync.py"), "--check"], cwd=root,
                          capture_output=True, text=True, encoding="utf-8", errors="replace")
    return proc.returncode == 0, (proc.stdout + proc.stderr).strip()


# ---- Main ---------------------------------------------------------------------

def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                     formatter_class=argparse.RawDescriptionHelpFormatter,
                                     epilog=__doc__.split("\n\n", 1)[1])
    parser.add_argument("paths", nargs="*", help="files or folders to check (default: the changed ones)")
    parser.add_argument("--repo", help="the repository (default: the one the current folder is in)")
    parser.add_argument("--base", help="diff against the merge base with this (default origin/main)")
    parser.add_argument("--compile-db", help="an existing compile_commands.json, or the build folder with one")
    parser.add_argument("--zig", default=None, help="zig executable (default: the ziglang Python package's)")
    parser.add_argument("--ninja", help="ninja for the configure (default: PATH, then Visual Studio's)")
    parser.add_argument("--cmake-arg", action="append", default=[], help="another configure option (repeatable)")
    parser.add_argument("--target", action="append",
                        help=f"zig target (repeatable; default {', '.join(DEFAULT_TARGETS)})")
    parser.add_argument("--header-tus", type=int, default=3, help="files checked for each changed header (default 3)")
    parser.add_argument("--variants", type=int, default=1,
                        help="flag sets checked when a file is built more than once (default 1)")
    parser.add_argument("--jobs", "-j", type=int, default=min(8, os.cpu_count() or 4))
    parser.add_argument("--reconfigure", action="store_true", help="configure again even if the cache looks current")
    parser.add_argument("--clean", action="store_true", help="delete the cached configure folders and stop")
    parser.add_argument("--no-sync", action="store_true", help="skip tools/shared/sync.py --check")
    parser.add_argument("--list", action="store_true", help="only list the files that would be checked")
    opts = parser.parse_args(argv)

    try:
        if opts.clean:
            folder = cache_root()
            if folder.exists():
                remove_tree(folder)
                print(f"deleted {folder}")
            return 0
        start = Path(opts.repo) if opts.repo else Path.cwd()
        root = Path(run_git(start, "rev-parse", "--show-toplevel").decode().strip()).resolve()
        targets = tuple(opts.target or DEFAULT_TARGETS)
        if opts.paths:
            files, against = explicit_files(root, opts.paths), "the files given"
        else:
            base_commit, base_name = find_base(root, opts.base)
            files, against = changed_files(root, base_commit), f"changes against {base_name}"
        n_src = sum(kind(f) == "source" for f in files)
        print(f"preflight {root.name}: {len(files)} C/C++ files ({n_src} sources, {len(files) - n_src} headers), "
              f"{against}")
        if opts.list:
            for f in files:
                print(f"  {f}")
            return 0

        failed = 0
        if files:
            zig = opts.zig or default_zig()
            if not zig or not Path(zig).exists() and not shutil.which(zig):
                raise Error("zig not found: pip install ziglang, or pass --zig")
            tracked_names = parse_name_list(run_git(root, "ls-files", "-z", "--cached", "--others",
                                                    "--exclude-standard"))
            if opts.compile_db:
                db_path = Path(opts.compile_db)
                if db_path.is_dir():
                    db_path = db_path / "compile_commands.json"
                how = "given"
            else:
                db_path, how = configure(root, zig, opts.ninja, opts.cmake_arg, tracked_names, opts.reconfigure)
            print(f"compile database: {db_path} ({how})")
            db = load_compile_db(db_path)
            scanner = IncludeScanner()
            jobs, notes = plan(root, files, db, targets, opts.header_tus, scanner,
                               {norm(n) for n in tracked_names}, opts.variants)

            def run(job: Job) -> list[Result]:
                names = None
                if any(issue.may_apply(t) for issue in KNOWN_ISSUES for t in job.targets):
                    names = scanner.scan(job.entry.file, include_dirs(job.flags, job.entry.directory))[1]
                return [check(zig, job, t, names) for t in job.targets]

            with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, opts.jobs)) as pool:
                futures = [(job, pool.submit(run, job)) for job in jobs]
                width = max((len(j.rel) for j in jobs), default=0)
                for job, future in futures:
                    results = future.result()
                    worst = next((s for s in ("FAIL", "KNOWN", "SKIP") if any(r.status == s for r in results)), "PASS")
                    note = f"  ({job.note})" if job.note else ""
                    summary = ", ".join(f"{r.target} {r.status}" if r.status != "PASS" else r.target for r in results)
                    print(f"{worst:5} {job.rel:{width}}  {summary}{note}")
                    for r in results:
                        for line in r.detail:
                            if r.status != "PASS" or line.startswith("("):
                                print(f"        [{r.target}] {line}" if len(results) > 1 else f"        {line}")
                    failed += any(r.status == "FAIL" for r in results)
            for line in notes:
                print(line)

        if not opts.no_sync:
            result = sync_check(root)
            if result is not None:
                ok, text = result
                print(f"{'PASS' if ok else 'FAIL':5} tools/shared/sync.py --check")
                if not ok:
                    failed += 1
                    for line in text.splitlines()[:10]:
                        print(f"        {line}")
        print(f"preflight {root.name}: {'FAIL (' + str(failed) + ')' if failed else 'PASS'}")
        return 1 if failed else 0
    except Error as e:
        print(f"preflight: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
