"""Offline regressions for the shared host shader generator."""
import hashlib
import http.client
import io
import os
from pathlib import Path
import ssl
import stat
import struct
from subprocess import CompletedProcess
import sys
import tempfile
import unittest
import urllib.error
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shader_build_common as shaders


WORDS = (0x07230203, 0x00010600, 0, 1, 0, 0x00010000)


class ShaderBuildTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def test_cpp_reserved_names_are_refused(self):
        # Metal's language is C++: a shader with a variable named `register` is refused there.
        def module(name, member=False):
            text = name.encode() + b"\0"
            text += b"\0" * (-len(text) % 4)
            body = struct.unpack(f"<{len(text) // 4}I", text)
            operands = (1, 0, *body) if member else (1, *body)
            return (0x07230203, 0x00010600, 0, 2, 0, (len(operands) + 1) << 16 | (6 if member else 5), *operands)

        for name, member in (("register", False), ("register", True), ("template", False), ("this(u1;", False)):
            with self.subTest(name=name, member=member), self.assertRaisesRegex(ValueError, "reserved word in C"):
                shaders.checked_words(module(name, member), "shader")
        for name in ("reg", "registers", "main", ""):
            with self.subTest(name=name):
                shaders.checked_words(module(name), "shader")

    def test_generated_shader_structure(self):
        text = "inline constexpr uint32_t fixture[] = {" + "".join(f"0x{w:08x}," for w in WORDS) + "};"
        shaders.check_generated(text, ["fixture"], "shader.inc")
        for damaged in (text.replace("0x07230203", "0x12345678"), text.replace("0x00010000", "0x00020000"),
                        text.replace("0x00010000", "0x00000000"), text.replace("0x00010000,", "256,"),
                        text + text):
            with self.assertRaises(ValueError):
                shaders.check_generated(damaged, ["fixture"], "shader.inc")

    def test_distinct_compiler_outputs_and_diagnostics(self):
        source, binary = self.root / "a.vert", self.root / "out.spv"
        binary.write_bytes(struct.pack("<6I", *WORDS))
        with patch.object(shaders.subprocess, "run", return_value=CompletedProcess([], 0, "")):
            with self.assertRaises(FileNotFoundError):
                shaders.compile_words("fake-glslang", source, binary)

        def short_output(*args, **kwargs):
            binary.write_bytes(b"three")
            return CompletedProcess([], 0, "")

        with patch.object(shaders.subprocess, "run", side_effect=short_output):
            with self.assertRaisesRegex(ValueError, "complete SPIR-V word"):
                shaders.compile_words("fake-glslang", source, binary)
        with patch.object(shaders.subprocess, "run", return_value=CompletedProcess([], 1, "shader syntax error")):
            with self.assertRaisesRegex(ValueError, "shader syntax error"):
                shaders.compile_words("fake-glslang", source, binary)

    def test_atomic_generated_write_and_reuse(self):
        target = self.root / "shader.inc"
        target.write_bytes(b"last good\n")
        with patch.object(shaders.os, "replace", side_effect=PermissionError):
            with self.assertRaises(PermissionError):
                shaders.write_generated(target, ["new shader"])
            shaders.write_generated(target, ["last good"])
        self.assertEqual(list(self.root.iterdir()), [target])
        self.assertEqual(target.read_bytes(), b"last good\n")
        shaders.write_generated(target, ["new shader"])
        self.assertEqual(target.read_bytes(), b"new shader\n")

    @unittest.skipIf(os.name == "nt", "POSIX file modes")
    def test_generated_file_modes(self):
        # A new file is an ordinary one (umask respected), not NamedTemporaryFile's 0600;
        # a replaced one keeps its own.
        target = self.root / "new.inc"
        old = os.umask(0o022)
        try:
            shaders.write_generated(target, ["new"])
        finally:
            os.umask(old)
        self.assertEqual(stat.S_IMODE(target.stat().st_mode), 0o644)
        target.chmod(0o640)
        shaders.write_generated(target, ["changed"])
        self.assertEqual(stat.S_IMODE(target.stat().st_mode), 0o640)

    def test_messages_name_the_running_script(self):
        src = self.root / "src"
        src.mkdir()
        (src / "a.frag").write_bytes(b"fixture")
        target = self.root / "shader.inc"
        target.write_text("stale\n", encoding="utf-8")
        script = self.root / "tools" / "fsr3_sdk.py"
        with patch.object(shaders.sys, "argv", [str(script)]):
            with self.assertRaisesRegex(ValueError, r"out of date: run tools/fsr3_sdk\.py"):
                shaders.run_group(self.root, None, src, target, [("a.frag", "fixture", ())], checking=True)
            with patch.object(shaders, "compile_words", return_value=WORDS):
                shaders.run_group(self.root, "test-compiler", src, target, [("a.frag", "fixture", ())], checking=False)
        self.assertTrue(target.read_text(encoding="utf-8").startswith("// Generated by tools/fsr3_sdk.py from src/"))

    def test_bad_pins_failed_before_download(self):
        pin = self.root / "third_party.txt"
        for path in ("../elsewhere.glsl", "/elsewhere.glsl", "C:/elsewhere.glsl"):
            pin.write_text(f"{'a' * 64} {path} https://example.test/header\n", encoding="utf-8")
            with patch.object(shaders.urllib.request, "urlopen") as request:
                with self.assertRaisesRegex(ValueError, "include path"):
                    shaders.third_party(self.root, self.root, self.root)
                request.assert_not_called()
        pin.write_text("no digest\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            shaders.third_party(self.root, self.root, self.root)

    def test_pins_stage_only_verified_bytes(self):
        src = self.root / "src"
        src.mkdir()
        first = self.root / "build-first/_deps/qilin_post/includes"
        second = self.root / "build-second/_deps/qilin_post/includes"
        first.mkdir(parents=True)
        second.mkdir(parents=True)
        (first / "a.h").write_bytes(b"first pin")
        (first / "b.h").write_bytes(b"stale cache")
        (first / "ignored.h").write_bytes(b"unlisted")
        (second / "b.h").write_bytes(b"second pin")
        pins = src / "third_party.txt"
        pins.write_text("".join(f"{hashlib.sha256(data).hexdigest()} includes/{name} https://example.test/{name}\n"
                                for name, data in (("a.h", b"first pin"), ("b.h", b"second pin"))),
                        encoding="utf-8")
        with patch.object(shaders.urllib.request, "urlopen") as request:
            includes = shaders.third_party(self.root, src, self.root / "scratch")
            request.assert_not_called()
        self.assertEqual(len(includes), 1)
        staged = Path(includes[0][2:])
        self.assertEqual({p.name: p.read_bytes() for p in staged.iterdir()},
                         {"a.h": b"first pin", "b.h": b"second pin"})

    def test_download_second_address(self):
        first = "https://raw.githubusercontent.com/owner/name/c0/a/file.h"
        second = "https://cdn.jsdelivr.net/gh/owner/name@c0/a/file.h"
        self.assertEqual(shaders.second_address(first), second)
        for other in ("https://raw.githubusercontent.com/Qilin1066/name/c0/a.h", "https://example.invalid/a/b/c/d"):
            self.assertIsNone(shaders.second_address(other))

        def tried(second_answers):
            asked = []

            def urlopen(request, timeout):
                asked.append(request.full_url)
                if request.full_url == second and second_answers:
                    return io.BytesIO(b"whole")
                raise urllib.error.HTTPError(request.full_url, 503, "refused", None, None)

            with patch.object(shaders.urllib.request, "urlopen", urlopen), patch.object(shaders.time, "sleep"), \
                 patch.object(shaders.sys, "stderr", io.StringIO()):
                try:
                    return shaders.download(first), asked
                except OSError as error:
                    return error.code, asked

        # Refused twice: then the second address, and the first again where that has nothing either.
        self.assertEqual(tried(True), (b"whole", [first, first, second]))
        self.assertEqual(tried(False), (503, [first, first, second, first, second, first]))

    def test_download_tries_again(self):
        class Answer:
            def __init__(self, data):
                self.data = data

            def __enter__(self):
                return self

            def __exit__(self, *_):
                return False

            def read(self):
                if isinstance(self.data, Exception):
                    raise self.data
                return self.data

        def refused(code):
            return urllib.error.HTTPError("https://example.invalid/a", code, "refused", None, None)

        def tried(answers):
            with patch.object(shaders.urllib.request, "urlopen", side_effect=answers) as urlopen, \
                 patch.object(shaders.time, "sleep") as sleep, patch.object(shaders.sys, "stderr", io.StringIO()):
                try:
                    data = shaders.download("https://example.invalid/a")
                except OSError as error:
                    data = error
                return data, urlopen.call_count, [call.args[0] for call in sleep.call_args_list]

        # A busy server, a connection refused, one broken off in the middle: again, each time after a longer pause.
        broken = http.client.IncompleteRead(b"par")
        self.assertEqual(tried([refused(503), urllib.error.URLError(ConnectionResetError()), Answer(broken), Answer(b"whole")]),
                         (b"whole", 4, [3, 10, 30]))
        self.assertEqual(tried([refused(429), Answer(b"whole")]), (b"whole", 2, [3]))
        # Not without end, and not for an answer that stays the same.
        error, tries, _ = tried([refused(503)] * 9)
        self.assertEqual((error.code, tries), (503, 4))
        for lasting in (refused(404), refused(403), urllib.error.URLError(ssl.SSLCertVerificationError("not trusted"))):
            error, tries, _ = tried([lasting] * 9)
            self.assertIs(error, lasting)
            self.assertEqual(tries, 1)

        # What came is still held to its checksum, and a wrong file isn't fetched again.
        (self.root / "third_party.txt").write_text(f"{'a' * 64} file.h https://example.invalid/a\n", encoding="utf-8")
        with patch.object(shaders.urllib.request, "urlopen", return_value=io.BytesIO(b"other")) as request:
            with self.assertRaisesRegex(ValueError, "pinned SHA-256"):
                shaders.third_party(self.root, self.root, self.root / "scratch")
            request.assert_called_once()

    def test_conflicting_pins_preflight(self):
        pin = self.root / "third_party.txt"
        for conflicting in ("file.h", "alias/../file.h", "FILE.h"):
            pin.write_text(f"{'a' * 64} file.h https://example.test/first\n"
                           f"{'b' * 64} {conflicting} https://example.test/second\n", encoding="utf-8")
            with patch.object(shaders.urllib.request, "urlopen") as request:
                with self.assertRaises(ValueError):
                    shaders.third_party(self.root, self.root, self.root / "scratch")
                request.assert_not_called()

    def test_recursive_sources_keep_flat_hash_compatible(self):
        (self.root / "a.frag").write_bytes(b"flat\r\n")
        expected = hashlib.sha256(b"[]a.frag\0flat\n\0").hexdigest()
        self.assertEqual(shaders.sources_hash(self.root, []), expected)
        folder = self.root / "includes"
        folder.mkdir()
        include = folder / "shared.glsl"
        include.write_bytes(b"first")
        first = shaders.sources_hash(self.root, [])
        self.assertNotEqual(first, expected)
        include.write_bytes(b"second")
        self.assertNotEqual(shaders.sources_hash(self.root, []), first)

    def test_optional_compiler_output_verification(self):
        src = self.root / "src"
        src.mkdir()
        (src / "a.frag").write_bytes(b"fixture")
        target = self.root / "shader.inc"
        entries = [("a.frag", "fixture", ())]
        with patch.object(shaders, "compile_words", return_value=WORDS):
            shaders.run_group(self.root, "test-compiler", src, target, entries, checking=False)
            shaders.run_group(self.root, "test-compiler", src, target, entries, checking=True, verify_output=True)
        with patch.object(shaders, "compile_words", return_value=WORDS[:3] + (2,) + WORDS[4:]):
            shaders.run_group(self.root, "test-compiler", src, target, entries, checking=True)
            with self.assertRaisesRegex(ValueError, "fixture differs from glslang output"):
                shaders.run_group(self.root, "test-compiler", src, target, entries, checking=True, verify_output=True)


if __name__ == "__main__":
    unittest.main()
