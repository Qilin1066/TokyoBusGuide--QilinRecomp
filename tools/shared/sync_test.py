"""Exercise shared-code synchronization in disposable Git repositories."""
import contextlib
import io
import json
import sys
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import sync


class CopyTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.source = Path(work.name) / "master"
        self.target = Path(work.name) / "sister"
        self.manifest = {
            "repos": {"master": {"marker": "master.txt", "name": "master"},
                      "sister": {"marker": "sister.txt", "name": "sister"}},
            "groups": {name: {"master": "master", "members": ["master", "sister"],
                              "paths": [name + "/"]} for name in ("first", "last")},
        }
        for name, root in (("master", self.source), ("sister", self.target)):
            root.mkdir()
            self.git(root, "init", "-q")
            self.put(root, name + ".txt", b"")
            self.put(root, sync.MANIFEST, json.dumps(self.manifest).encode("utf-8"))
            self.put(root, "first/file.txt", b"old\n")
            self.put(root, "last/file.txt", b"old\n")
            self.git(root, "add", ".")
            for group in self.manifest["groups"]:
                self.record(root, group)
            self.git(root, "add", ".")
            self.git(root, "-c", "user.name=Qilin test", "-c", "user.email=test@invalid",
                     "commit", "-qm", "base")

    @staticmethod
    def git(root, *args):
        subprocess.run(["git", "-C", str(root), *args], check=True, capture_output=True)

    @staticmethod
    def put(root, name, data):
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)

    def record(self, root, group):
        sync.write_record(root, group, sync.group_files(root, self.manifest, group))

    def copy(self, **options):
        with contextlib.redirect_stdout(io.StringIO()):
            return sync.copy(self.source, self.target, False, False, **options)

    def test_modified_destination_prevents_any_change(self):
        for group in self.manifest["groups"]:
            self.put(self.source, group + "/file.txt", b"new\n")
            self.record(self.source, group)
        self.put(self.target, "last/file.txt", b"local\n")
        with self.assertRaisesRegex(sync.Error, "last/file.txt"):
            self.copy()
        self.assertEqual((self.target / "first/file.txt").read_bytes(), b"old\n")
        self.assertEqual((self.target / "last/file.txt").read_bytes(), b"local\n")
        self.assertEqual(self.copy(overwrite_local=True), 0)
        self.assertEqual((self.target / "last/file.txt").read_bytes(), b"new\n")

    def test_untracked_destination_file_is_preserved(self):
        self.put(self.target, "first/local.txt", b"local")
        with self.assertRaisesRegex(sync.Error, "first/local.txt"):
            self.copy()
        self.assertEqual((self.target / "first/local.txt").read_bytes(), b"local")

    def test_ignored_destination_file_is_preserved(self):
        self.put(self.source, "first/add.txt", b"new")
        self.record(self.source, "first")
        self.put(self.target, ".gitignore", b"/first/add.txt\n")
        self.put(self.target, "first/add.txt", b"local")
        with self.assertRaisesRegex(sync.Error, "first/add.txt"):
            self.copy()
        self.assertEqual((self.target / "first/add.txt").read_bytes(), b"local")

    def test_committed_unrecorded_files_prevent_overwrite_and_deletion(self):
        self.put(self.source, "first/file.txt", b"new")
        self.record(self.source, "first")
        self.put(self.source, "last/collision.txt", b"master")
        self.record(self.source, "last")
        self.put(self.target, "last/collision.txt", b"local version")
        self.put(self.target, "last/local-only.txt", b"local only")
        self.git(self.target, "add", "last")
        self.git(self.target, "-c", "user.name=Qilin test", "-c", "user.email=test@invalid",
                 "commit", "-qm", "local additions")
        with self.assertRaisesRegex(sync.Error, "last/collision.txt"):
            self.copy()
        self.assertEqual((self.target / "first/file.txt").read_bytes(), b"old\n")
        self.assertEqual((self.target / "last/collision.txt").read_bytes(), b"local version")
        self.assertEqual((self.target / "last/local-only.txt").read_bytes(), b"local only")

        self.assertEqual(self.copy(overwrite_local=True), 0)
        self.assertEqual((self.target / "last/collision.txt").read_bytes(), b"master")
        self.assertFalse((self.target / "last/local-only.txt").exists())

    def test_recorded_deletions_and_matching_unrecorded_files_still_sync(self):
        (self.source / "first/file.txt").unlink()
        self.record(self.source, "first")
        self.put(self.source, "last/equal.txt", b"same")
        self.record(self.source, "last")
        self.put(self.target, "last/equal.txt", b"same")
        self.git(self.target, "add", "last/equal.txt")
        self.git(self.target, "-c", "user.name=Qilin test", "-c", "user.email=test@invalid",
                 "commit", "-qm", "matching file")
        self.assertEqual(self.copy(), 0)
        self.assertFalse((self.target / "first/file.txt").exists())
        self.assertIn("last/equal.txt", sync.read_record(self.target, "last"))

    def test_corrupt_target_record_can_be_repaired_when_files_match(self):
        stamp = sync.record_path("first")
        self.put(self.target, stamp, b"damaged checksum record\n")
        self.git(self.target, "add", stamp)
        self.git(self.target, "-c", "user.name=Qilin test", "-c", "user.email=test@invalid",
                 "commit", "-qm", "damaged checksum")
        self.assertEqual(self.copy(), 0)
        self.assertEqual(sync.read_record(self.target, "first"), sync.read_record(self.source, "first"))
    def test_bad_later_record_does_not_leave_earlier_group_copied(self):
        self.put(self.source, "first/file.txt", b"new\n")
        self.record(self.source, "first")
        self.put(self.source, "last/file.txt", b"new\n")
        with self.assertRaisesRegex(sync.Error, "last: the master's files differ"):
            self.copy()
        self.assertEqual((self.target / "first/file.txt").read_bytes(), b"old\n")

    def test_directory_destination_is_preflighted_even_with_overwrite(self):
        self.put(self.source, "first/file.txt", b"new")
        self.record(self.source, "first")
        self.put(self.source, "last/new.txt", b"shared")
        self.record(self.source, "last")
        collision = self.target / "last/new.txt"
        collision.mkdir()
        with self.assertRaisesRegex(sync.Error, "last/new.txt: expected a regular file"):
            self.copy(overwrite_local=True)
        self.assertEqual((self.target / "first/file.txt").read_bytes(), b"old\n")
        self.assertTrue(collision.is_dir())

    def test_sparse_source_cannot_discard_file_from_record(self):
        self.git(self.source, "sparse-checkout", "set", "--no-cone", "/*", "!/last/")
        index_record = self.source / sync.record_path("last")
        old_record = index_record.read_bytes()
        with self.assertRaisesRegex(sync.Error, "last/file.txt.*sparse checkout"):
            sync.record(self.source, False)
        self.assertEqual(index_record.read_bytes(), old_record)

    def test_sparse_destination_cannot_materialize_excluded_paths(self):
        self.git(self.target, "sparse-checkout", "set", "--no-cone", "/*", "!/last/")
        self.put(self.source, "last/file.txt", b"new\n")
        self.record(self.source, "last")
        with self.assertRaisesRegex(sync.Error, "last/file.txt.*sparse checkout"):
            self.copy()
        self.assertFalse((self.target / "last/file.txt").exists())

    def test_read_only_check_hashes_the_sparse_index_without_materializing_files(self):
        self.git(self.target, "sparse-checkout", "set", "--no-cone", "/*", "!/last/")
        missing = self.target / "last/file.txt"
        self.assertFalse(missing.exists())
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(sync.check([self.source, self.target], False), 0)
        self.put(self.source, "last/file.txt", b"new\n")
        self.record(self.source, "last")
        record = sync.record_path("last")
        (self.target / record).write_bytes((self.source / record).read_bytes())
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(sync.check([self.source, self.target], False), 1)
        self.assertFalse(missing.exists())

    def test_failed_replacement_preserves_existing_file(self):
        path = self.target / "first/file.txt"
        with patch.object(sync.os, "replace", side_effect=OSError("disk full")):
            with self.assertRaisesRegex(OSError, "disk full"):
                sync.write_atomic(path, b"new")
        self.assertEqual(path.read_bytes(), b"old\n")
        self.assertEqual(list(path.parent.iterdir()), [path])

    def test_duplicate_record_entry_reports_filename_and_line(self):
        rel = sync.record_path("first")
        path = self.source / rel
        contents = path.read_bytes()
        path.write_bytes(contents + contents.splitlines()[-1] + b"\n")
        with self.assertRaisesRegex(sync.Error, r"first\.sha256:3:"):
            sync.read_record(self.source, "first")

    def test_checksum_paths_can_include_unicode_line_separator(self):
        rel = "first/divider\u2028example.txt"
        self.put(self.source, rel, b"text\n")
        self.record(self.source, "first")
        self.assertIn(rel, sync.read_record(self.source, "first"))

    def test_manifest_rejects_relative_traversal_and_duplicate_ownership(self):
        for bad in ("../file", ".git/config", "C:/outside.txt", "/absolute.txt"):
            self.manifest["groups"]["first"]["paths"] = [bad]
            self.put(self.source, sync.MANIFEST, json.dumps(self.manifest).encode("utf-8"))
            with self.assertRaisesRegex(sync.Error, "invalid shared path"):
                sync.read_manifest(self.source)
        self.manifest["groups"]["first"]["paths"] = ["last/"]
        self.put(self.source, sync.MANIFEST, json.dumps(self.manifest).encode("utf-8"))
        with self.assertRaisesRegex(sync.Error, "belongs to both"):
            sync.read_manifest(self.source)

    def test_git_matches_explicit_paths_literally(self):
        wanted, unrelated = "first/item[1].txt", "first/item1.txt"
        self.put(self.source, wanted, b"shared")
        self.put(self.source, unrelated, b"other")
        self.manifest["groups"]["first"]["paths"] = [wanted]
        self.assertEqual(sync.group_files(self.source, self.manifest, "first").keys(), {wanted})

    def test_rejects_two_checkouts_for_the_same_project(self):
        clone = self.target.parent / "other"
        self.git(self.target, "clone", "-q", str(self.target), str(clone))
        with self.assertRaisesRegex(sync.Error, "multiple checkouts for sister"):
            sync.check([self.source, self.target, clone], False)

    def test_rejects_linked_shared_parent(self):
        base = self.target / "last"
        moved = self.target / "moved"
        base.rename(moved)
        try:
            if sys.platform == "win32":
                import _winapi
                _winapi.CreateJunction(str(moved), str(base))
                self.addCleanup(base.rmdir)
            else:
                base.symlink_to(moved, target_is_directory=True)
        except (OSError, NotImplementedError):
            self.skipTest("creating symlinks is unavailable")
        with self.assertRaisesRegex(sync.Error, "last: expected a regular directory"):
            sync.group_files(self.target, self.manifest, "last")
        self.assertEqual((moved / "file.txt").read_bytes(), b"old\n")

    def test_binary_files_keep_line_ending_bytes(self):
        self.assertEqual(sync.normalised(b"\xff\r\n\xfe"), b"\xff\r\n\xfe")
        self.assertEqual(sync.normalised("é\r\n".encode("utf-8")), "é\n".encode("utf-8"))

    def test_cli_rejects_conflicting_commands_and_ignored_options(self):
        for args in (["--check", "--record"], ["--check", "--dry-run"], ["--record", "--group", "first"]):
            with patch.object(sys, "argv", ["sync.py", *args]), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as error:
                    sync.main()
                self.assertEqual(error.exception.code, 2)
        with self.assertRaisesRegex(sync.Error, "unknown shared group"):
            sync.list_files(self.source, "missing", False)

    def test_check_of_a_checkout_not_adopted_is_a_setup_error(self):
        stranger = self.source.parent / "stranger"
        stranger.mkdir()
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(sync.check([stranger], False), 2)
            self.assertEqual(sync.check([self.source], False), 0)

    @unittest.skipIf(sys.platform == "win32", "POSIX file modes")
    def test_new_record_is_readable_by_others(self):
        target = self.source / "new" / "record.sha256"
        sync.write_atomic(target, b"x\n")
        self.assertTrue(target.stat().st_mode & 0o044)

    @unittest.skipIf(sys.platform == "win32", "POSIX file modes")
    def test_executable_bit_reaches_the_copy(self):
        (self.source / "first/file.txt").chmod(0o755)
        self.assertEqual(self.copy(), 0)
        self.assertTrue((self.target / "first/file.txt").stat().st_mode & 0o100)
        (self.source / "first/file.txt").chmod(0o644)
        self.assertEqual(self.copy(overwrite_local=True), 0)
        self.assertFalse((self.target / "first/file.txt").stat().st_mode & 0o100)


if __name__ == "__main__":
    unittest.main()
