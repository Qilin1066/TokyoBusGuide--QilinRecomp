"""preflight.py's parts, without zig, CMake or a configured build (zig calls are mocked)."""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import preflight  # noqa: E402

MAC = "aarch64-macos"
LINUX = "x86_64-linux-gnu"


class DiffTests(unittest.TestCase):
    def test_name_list(self):
        self.assertEqual(preflight.parse_name_list(b"a/b.cpp\0c.hpp\0"), ["a/b.cpp", "c.hpp"])
        self.assertEqual(preflight.parse_name_list(b""), [])
        self.assertEqual(preflight.parse_name_list(b"dir\\x.c"), ["dir/x.c"])

    def test_kind(self):
        self.assertEqual(preflight.kind("a/b.cpp"), "source")
        self.assertEqual(preflight.kind("a/b.MM"), "source")
        self.assertEqual(preflight.kind("a/shaders.inc"), "header")
        self.assertEqual(preflight.kind("a/b.hpp"), "header")
        self.assertIsNone(preflight.kind("CMakeLists.txt"))
        self.assertIsNone(preflight.kind("a/sort.comp"))

    def test_changed_files_merges_diff_and_new_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name in ("a.cpp", "b.hpp", "new.c", "notes.md"):
                (root / name).write_text("")
            outputs = {"diff": b"a.cpp\0b.hpp\0deleted.cpp\0notes.md\0", "ls-files": b"new.c\0a.cpp\0"}
            with patch.object(preflight, "run_git", side_effect=lambda r, cmd, *a: outputs[cmd]):
                self.assertEqual(preflight.changed_files(root, "base"), ["a.cpp", "b.hpp", "new.c"])

    def test_base_falls_back_to_head_without_origin(self):
        def git(root, *args):
            raise preflight.Error("no origin/main")
        with patch.object(preflight, "run_git", side_effect=git):
            self.assertEqual(preflight.find_base(Path("."), None)[0], "HEAD")
            with self.assertRaises(preflight.Error):
                preflight.find_base(Path("."), "upstream/main")


class CompileDbTests(unittest.TestCase):
    def test_malformed_database_is_an_error_not_a_traceback(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / "compile_commands.json"
            for text in ('{"directory": "x"}', '[1, 2]', '[{"file": 3}]'):
                path.write_text(text, encoding="utf-8")
                with self.assertRaises(preflight.Error):
                    preflight.load_compile_db(path)
            path.write_text('[{"directory": "/b", "file": "a.cpp", "command": "c++ -c a.cpp"}]', encoding="utf-8")
            self.assertEqual(len(preflight.load_compile_db(path)), 1)


class CommandTests(unittest.TestCase):
    def test_windows_command_line(self):
        cmd = r'C:\zig.exe c++ -DQILIN_APP=\"toy\" -DTITLE="\"Toy Commander\"" "-IC:/a b/inc" -c C:\src\x.cpp'
        self.assertEqual(preflight.split_command(cmd, windows=True),
                         [r"C:\zig.exe", "c++", '-DQILIN_APP="toy"', '-DTITLE="Toy Commander"', "-IC:/a b/inc",
                          "-c", r"C:\src\x.cpp"])

    def test_posix_command_line(self):
        self.assertEqual(preflight.split_command("g++ '-DX=\"a b\"' -c x.cpp", windows=False),
                         ["g++", '-DX="a b"', "-c", "x.cpp"])


class FlagTests(unittest.TestCase):
    def test_gcc_style(self):
        args = ["zig.exe", "c++", "-DA=1", "-I", "inc", "-isystem", "sys", "-O3", "-std=c++23", "-Wall", "-Wextra",
                "-Wpedantic", "-Wshadow", "-Werror", "-Wno-missing-field-initializers", "-march=native", "-g",
                "-fsanitize=address", "-mllvm", "-fixup-byte-word-insts=false", "-MD", "-MT", "x.o", "-MF", "x.d",
                "-o", "x.o", "-c", "src/x.cpp"]
        flags, warnings = preflight.map_flags(args, "src/x.cpp", ".")
        self.assertTrue(warnings)
        self.assertEqual(flags, ["-DA=1", "-I", "inc", "-isystem", "sys", "-O3", "-std=c++23",
                                 "-Wno-missing-field-initializers"])

    def test_third_party_has_no_warnings(self):
        flags, warnings = preflight.map_flags(["cc", "-Idep", "-c", "dep.c"], "dep.c")
        self.assertFalse(warnings)
        self.assertEqual(flags, ["-Idep"])

    def test_msvc(self):
        args = ["cl.exe", "/nologo", "/TP", "-DWIN=1", "/DQILIN", "/I", "C:/inc", "/IC:/two", "/external:I",
                "C:/ext", "/std:c++20", "/W4", "/WX", "/wd4100", "/permissive-", "/utf-8", "/EHsc", "/O2", "/MD",
                "/FIpch.hpp", "/FoCMakeFiles/x.obj", "/FdTARGET", "/FS", "-c", "C:/src/x.cpp"]
        flags, warnings = preflight.map_flags(args, "C:/src/x.cpp", "C:/build")
        self.assertTrue(warnings)
        self.assertEqual(flags, ["-DWIN=1", "-DQILIN", "-I", "C:/inc", "-IC:/two", "-isystem", "C:/ext",
                                 "-std=c++20", "-include", "pch.hpp"])

    def test_response_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "flags.rsp").write_text("-DFROM_RSP -Iinc")
            flags, _ = preflight.map_flags(["cc", "@flags.rsp", "-c", "a.c"], "a.c", tmp)
            self.assertEqual(flags, ["-DFROM_RSP", "-Iinc"])

    def test_include_dirs(self):
        dirs = preflight.include_dirs(["-Ia", "-I", "b", "-isystem", "c", "-DX"], "/root")
        self.assertEqual(dirs, tuple(os.path.normpath(p) for p in ("/root/a", "/root/b", "/root/c")))


def job(rel="ui/menu.cpp", warnings=True, targets=(LINUX, MAC)):
    entry = preflight.Entry(os.path.abspath(rel), ".", ["zig", "c++", "-c", rel])
    return preflight.Job(rel, entry, ["-DX"], warnings, targets)


class Proc:
    def __init__(self, returncode, stderr=""):
        self.returncode, self.stdout, self.stderr = returncode, "", stderr


class KnownIssueTests(unittest.TestCase):
    def setUp(self):
        self.issue = next(i for i in preflight.KNOWN_ISSUES if i.name == "zig-macos-flt-min")

    def test_every_issue_has_a_reason(self):
        for issue in preflight.KNOWN_ISSUES:
            self.assertTrue(issue.reason and issue.targets, issue.name)

    def test_cfloat_for_imgui_on_macos_only(self):
        names = {"imgui.h", "cmath"}
        self.assertTrue(self.issue.applies(MAC, names))
        self.assertFalse(self.issue.applies(LINUX, names))
        self.assertFalse(self.issue.applies(MAC, {"cmath"}))
        self.assertFalse(self.issue.applies(MAC, None))

    def test_not_with_random(self):
        self.assertFalse(self.issue.applies(MAC, {"imgui.h", "random"}))

    def test_command_carries_the_include(self):
        cmd, applied = preflight.build_command("zig", job(), MAC, {"imgui.h"})
        self.assertEqual(applied, ["zig-macos-flt-min"])
        i = cmd.index("-include")
        self.assertEqual(cmd[i + 1], "cfloat")
        cmd, applied = preflight.build_command("zig", job(), LINUX, {"imgui.h"})
        self.assertNotIn("-include", cmd)
        self.assertEqual(applied, [])

    def test_ci_warnings_only_for_own_code(self):
        cmd, _ = preflight.build_command("zig", job(), LINUX, set())
        for flag in preflight.CI_WARNINGS + ["-Werror", "-O0", "-c", "-target", LINUX]:
            self.assertIn(flag, cmd)
        self.assertEqual(cmd[cmd.index("-o") + 1], os.devnull)
        self.assertEqual(cmd[1], "c++")
        cmd, _ = preflight.build_command("zig", job(warnings=False), LINUX, set())
        self.assertNotIn("-Werror", cmd)
        self.assertEqual(preflight.build_command("zig", job("a/b.c"), LINUX, set())[0][1], "cc")

    def test_flt_min_errors_are_known_not_failures(self):
        err = "imgui.h:653:90: error: use of undeclared identifier 'FLT_MIN'\n"
        runner = lambda *a, **k: Proc(1, err)  # noqa: E731
        self.assertEqual(preflight.check("zig", job(), MAC, {"imgui.h", "random"}, runner).status, "KNOWN")
        self.assertEqual(preflight.check("zig", job(), LINUX, set(), runner).status, "FAIL")

    def test_other_errors_still_fail(self):
        err = ("imgui.h:653:90: error: use of undeclared identifier 'FLT_MIN'\n"
               "menu.cpp:12:5: error: declaration shadows a local variable [-Werror,-Wshadow]\n")
        result = preflight.check("zig", job(), MAC, set(), lambda *a, **k: Proc(1, err))
        self.assertEqual(result.status, "FAIL")
        self.assertIn("menu.cpp:12:5: error: declaration shadows a local variable [-Werror,-Wshadow]", result.detail)


class CheckTests(unittest.TestCase):
    def test_pass(self):
        calls = []

        def runner(cmd, **kwargs):
            calls.append(cmd)
            return Proc(0)
        self.assertEqual(preflight.check("zig", job(), LINUX, set(), runner).status, "PASS")
        self.assertEqual(calls[0][0], "zig")

    def test_other_platform_header_is_a_skip(self):
        err = "x.cpp:3:10: fatal error: 'windows.h' file not found\n"
        self.assertEqual(preflight.check("zig", job(), LINUX, set(), lambda *a, **k: Proc(1, err)).status, "SKIP")
        err = "x.cpp:3:10: fatal error: 'CoreFoundation/CoreFoundation.h' file not found\n"
        self.assertEqual(preflight.check("zig", job(), MAC, set(), lambda *a, **k: Proc(1, err)).status, "SKIP")
        err = "x.cpp:3:10: fatal error: 'qilin/missing.hpp' file not found\n"
        self.assertEqual(preflight.check("zig", job(), LINUX, set(), lambda *a, **k: Proc(1, err)).status, "FAIL")

    def test_borrowed_flags_missing_header_is_a_skip(self):
        err = "x.cpp:26:10: fatal error: 'SDL3/SDL.h' file not found\n"
        borrowed = job()
        borrowed.borrowed = True
        self.assertEqual(preflight.check("zig", borrowed, LINUX, set(), lambda *a, **k: Proc(1, err)).status, "SKIP")
        self.assertEqual(preflight.check("zig", job(), LINUX, set(), lambda *a, **k: Proc(1, err)).status, "FAIL")

    def test_error_lines_are_capped(self):
        err = "".join(f"x.cpp:{n}:1: error: e{n}\n" for n in range(20))
        result = preflight.check("zig", job(), LINUX, set(), lambda *a, **k: Proc(1, err))
        self.assertEqual(len(result.detail), preflight.MAX_ERROR_LINES + 1)

    def test_platform_files(self):
        targets = (LINUX, MAC)
        self.assertEqual(preflight.platform_targets("launcher/platform_win.cpp", targets), ())
        self.assertEqual(preflight.platform_targets("launcher/platform_posix.cpp", targets), targets)
        self.assertEqual(preflight.platform_targets("launcher/ios_install.cpp", targets), (MAC,))
        self.assertEqual(preflight.platform_targets("host/apple_tools.cpp", targets), (MAC,))
        self.assertEqual(preflight.platform_targets("host/window.mm", targets), (MAC,))
        self.assertEqual(preflight.platform_targets("runtime/host/d3d.cpp", targets), targets)
        self.assertEqual(preflight.platform_targets("src/window.cpp", targets), targets)


class PlanTests(unittest.TestCase):
    def test_headers_reach_their_includers(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            files = {
                "inc/qilin/a.hpp": "#pragma once\n",
                "src/b.hpp": '#include "qilin/a.hpp"\n',
                "src/one.cpp": '#include "b.hpp"\n',
                "src/two.cpp": "#include <qilin/a.hpp>\n",
                "src/three.cpp": "#include <vector>\n",
                "src/posix_only.cpp": "",
            }
            for rel, text in files.items():
                (root / rel).parent.mkdir(parents=True, exist_ok=True)
                (root / rel).write_text(text)
            db = {}
            for rel in ("src/one.cpp", "src/two.cpp", "src/three.cpp"):
                path = str(root / rel)
                db[preflight.norm(path)] = [preflight.Entry(path, str(root), ["zig", "c++", "-Iinc", "-Wall",
                                                                              "-c", path])]
            tracked = {preflight.norm(rel) for rel in files}
            jobs, notes = preflight.plan(root, ["inc/qilin/a.hpp", "src/posix_only.cpp", "src/two.cpp"], db,
                                         (LINUX, MAC), 3, preflight.IncludeScanner(), tracked)
            rels = [j.rel for j in jobs]
            self.assertEqual(sorted(rels), ["src/one.cpp", "src/posix_only.cpp", "src/two.cpp"])
            borrowed = next(j for j in jobs if j.rel == "src/posix_only.cpp")
            self.assertIn("flags of", borrowed.note)
            self.assertIn("-Iinc", borrowed.flags)
            self.assertTrue(borrowed.borrowed)
            self.assertTrue(any("inc/qilin/a.hpp: checked through src/two.cpp, src/one.cpp" in n for n in notes),
                            notes)

            jobs, notes = preflight.plan(root, ["inc/qilin/a.hpp"], db, (LINUX,), 1, preflight.IncludeScanner(),
                                         tracked)
            self.assertEqual(len(jobs), 1)
            self.assertTrue(any("1 more include" in n for n in notes), notes)

    def test_borrowed_c_file_drops_the_cpp_standard(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            for rel in ("src/main.cpp", "src/trace.c"):
                (root / rel).parent.mkdir(parents=True, exist_ok=True)
                (root / rel).write_text("")
            path = str(root / "src/main.cpp")
            db = {preflight.norm(path): [preflight.Entry(path, str(root), ["zig", "c++", "-std=c++23", "-Wall",
                                                                           "-c", path])]}
            jobs, _ = preflight.plan(root, ["src/trace.c"], db, (LINUX,), 1, preflight.IncludeScanner(),
                                     {"src/main.cpp", "src/trace.c"})
            self.assertEqual(len(jobs), 1)
            self.assertFalse(any(f.startswith("-std=c++") for f in jobs[0].flags), jobs[0].flags)

    def test_cmake_commands(self):
        text = ('# a comment (with a paren\nset_source_files_properties(a.cpp "b c.cpp" PROPERTIES COMPILE_OPTIONS '
                '"-w;-x" # trailing\n  COMPILE_DEFINITIONS X=1)\n#[[ add_executable(hidden x.cpp) ]]\n'
                'if(NOT MSVC)\n  target_compile_options(t PRIVATE $<$<CONFIG:Debug>:-g> -Wno-y)\nendif()\n')
        commands = preflight.cmake_commands(text)
        self.assertEqual(commands[0], ("set_source_files_properties",
                                       ["a.cpp", "b c.cpp", "PROPERTIES", "COMPILE_OPTIONS", "-w;-x",
                                        "COMPILE_DEFINITIONS", "X=1"]))
        self.assertNotIn("add_executable", [c[0] for c in commands])
        self.assertIn(("target_compile_options", ["t", "PRIVATE", "$<$<CONFIG:Debug>:-g>", "-Wno-y"]), commands)

    def test_borrowed_file_keeps_its_own_cmake_options(self):
        # Ridge Racer 7's shader_check.cpp: built only with the generated game code (not configured
        # here), with -Wno-missing-field-initializers of its own; the neighbour's flags lacked it.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            files = {
                "game/src/main.cpp": "",
                "game/src/shader_check.cpp": "",
                "CMakeLists.txt": (
                    "if(QILIN_GEN_DIR)\n"
                    "  add_executable(game_shader_check game/src/shader_check.cpp \"${QILIN_GEN_DIR}/shaders.cpp\")\n"
                    "  target_compile_definitions(game_shader_check PRIVATE CHECKING)\n"
                    "  if(MSVC)\n    set_source_files_properties(game/src/shader_check.cpp PROPERTIES COMPILE_OPTIONS /w)\n"
                    "  else()\n    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/game/src/shader_check.cpp"
                    " PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)\n  endif()\nendif()\n"
                    "set_source_files_properties(game/src/main.cpp PROPERTIES COMPILE_OPTIONS -Wno-other)\n"),
                "host/host.cmake": "set_source_files_properties(${dir}/src/shader_check.cpp PROPERTIES COMPILE_OPTIONS -Wno-z)\n",
            }
            for rel, text in files.items():
                (root / rel).parent.mkdir(parents=True, exist_ok=True)
                (root / rel).write_text(text)
            path = str(root / "game/src/main.cpp")
            db = {preflight.norm(path): [preflight.Entry(path, str(root), ["zig", "c++", "-Wall", "-c", path])]}
            tracked = {preflight.norm(rel) for rel in files}
            jobs, _ = preflight.plan(root, ["game/src/shader_check.cpp"], db, (LINUX,), 1,
                                     preflight.IncludeScanner(), tracked)
            self.assertEqual(len(jobs), 1)
            flags = jobs[0].flags
            self.assertIn("-Wno-missing-field-initializers", flags)
            self.assertIn("-DCHECKING", flags)
            self.assertIn("-Wno-z", flags)  # (a folder variable: matched by the rest of the path)
            self.assertNotIn("-Wno-other", flags)
            self.assertNotIn("/w", flags)
            self.assertIn("its own", jobs[0].note)

    def test_scanner_names(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "menu.hpp").write_text('#include <cmath>\n#include "imgui.h"\n')
            Path(tmp, "imgui.h").write_text("#include <float.h>\n")
            Path(tmp, "menu.cpp").write_text('#include "menu.hpp"\n  #  include <random>\n')
            files, names = preflight.IncludeScanner().scan(str(Path(tmp, "menu.cpp")), ())
            self.assertEqual(len(files), 3)
            self.assertTrue({"cmath", "imgui.h", "float.h", "random"} <= names)


class GitTests(unittest.TestCase):
    """changed_files on a real repository (git only)."""

    def test_real_repository(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            git = lambda *a: subprocess.run(["git", "-C", tmp, *a], check=True, capture_output=True)  # noqa: E731
            git("init", "-q")
            (root / "kept.cpp").write_text("int a;\n")
            (root / "changed.hpp").write_text("int b;\n")
            git("add", ".")
            git("-c", "user.name=t", "-c", "user.email=t@invalid", "commit", "-qm", "base")
            (root / "changed.hpp").write_text("int c;\n")
            (root / "new.mm").write_text("")
            (root / ".gitignore").write_text("ignored.cpp\n")
            (root / "ignored.cpp").write_text("")
            self.assertEqual(preflight.changed_files(root, "HEAD"), ["changed.hpp", "new.mm"])


if __name__ == "__main__":
    unittest.main()
