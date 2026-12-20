"""Offline Windows preflight tests. No third-party software required."""
import hashlib
import importlib.util
from pathlib import Path
import tempfile
import tomllib
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1] / "source/revived"
spec = importlib.util.spec_from_file_location("prepare_host", ROOT / "prepare_host.py")
host = importlib.util.module_from_spec(spec)
spec.loader.exec_module(host)


class PrepareHost(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        base = Path(scratch.name)
        self.server = base / "original" / host.SERVER
        self.server.parent.mkdir()
        self.server.write_bytes(b"synthetic server fixture")
        self.out = base / "new host"
        self.digest = hashlib.sha256(self.server.read_bytes()).hexdigest()

    def stage(self):
        with patch.dict(host.EXPECTED, {host.SERVER: self.digest}):
            host.prepare(self.server, self.out)

    def test_exact_files_only(self):
        (self.server.parent / "unrelated.txt").write_text("preserve", encoding="utf-8")
        self.stage()
        actual = {p.relative_to(self.out).as_posix() for p in self.out.rglob("*") if p.is_file()}
        self.assertEqual(actual, set(host.EXPECTED))
        self.assertEqual((self.out / host.SERVER).read_bytes(), self.server.read_bytes())
        self.assertEqual((self.out / host.PLUGIN).read_bytes(), (ROOT / host.PLUGIN).read_bytes())
        config = tomllib.loads((self.out / host.CONFIG).read_text(encoding="utf-8"))
        self.assertEqual(config, dict(name="vicewire", bind="127.0.0.1", port=7777,
                                      lobby="local", max_players=2, experimental_players=False,
                                      list_key_file="", voice=False, pvp="off"))

    def test_reject_wrong_build_before_writing(self):
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            host.prepare(self.server, self.out)
        self.assertFalse(self.out.exists())

    def test_preserve_existing_files(self):
        self.out.mkdir()
        existing = self.out / host.CONFIG
        existing.write_bytes(b"preserve")
        with self.assertRaises(FileExistsError):
            self.stage()
        self.assertEqual(existing.read_bytes(), b"preserve")
        self.assertEqual(list(self.out.iterdir()), [existing])

    def test_refuse_nested_source_directory(self):
        self.out = self.server.parent / "host"
        with self.assertRaises(ValueError):
            self.stage()
        self.assertFalse(self.out.exists())

    def test_refuse_ambiguous_destinations(self):
        for path in [Path("relative"), self.out.parent / "..", self.out.parent / "host:stream"]:
            with self.subTest(path=path), self.assertRaises(ValueError):
                host.prepare(self.server, path)


if __name__ == "__main__":
    unittest.main()
