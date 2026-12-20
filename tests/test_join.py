"""Launcher safety checks using only placeholders and a harmless script stub."""
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def title_header(stamp=1794606036, machine=0x8664, characteristics=0x22):
    """Header-only PE fixture. No sections, entry point or executable code."""
    data = bytearray(512)
    data[:2] = b"MZ"
    struct.pack_into("<I", data, 60, 128)
    struct.pack_into("<4sHHIIIHH", data, 128, b"PE\0\0", machine, 0, stamp,
                     0, 0, 240, characteristics)
    struct.pack_into("<H", data, 152, 0x20B)
    return bytes(data)


class JoinTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="vicewire-join-test-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.game = self.root / "game"
        for rel in ("scripts/play-foxhound.ps1", "target/release/victory.exe",
                    "game/game_scarlett_master.exe", "game/shvi/shvi_core.dll",
                    "game/shvi/plugins/vicewire_remote.asi", "game/shvi/natives/1794606036.json"):
            path = self.root / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"placeholder")
        (self.game / "game_scarlett_master.exe").write_bytes(title_header())
        shutil.copyfile(ROOT / "runtime/Join.ps1", self.root / "Join.ps1")
        (self.root / "code.txt").write_text("test-only-room", encoding="utf-8")
        (self.root / "scripts/play-foxhound.ps1").write_text('''
param($Exe, $Dlss, $More, [switch]$SeriesS, [switch]$FrameGen, [switch]$PrepareOnly)
$base = Split-Path $PSScriptRoot -Parent
if ($PrepareOnly) {
    if (Test-Path "$base/friend.cfg") { throw 'Unexpected config during preparation' }
} else {
    if (-not (Test-Path "$base/friend.cfg")) { throw 'Missing temporary config' }
    $independent = Test-Path "$base/independent"
    $expected = if ($independent) { 'on' } else { 'on ghost' }
    if (Test-Path "$base/expect-passenger") {
        $expected = if (Test-Path "$base/expect-follow") { 'on follow' } else { 'on ride' }
        if (Test-Path "$base/game/shvi/remote_meet.txt") { throw 'Unexpected rendezvous' }
    }
    if (Test-Path "$base/expect-gaits") {
        $expected = 'on gaits'
        if (Test-Path "$base/game/shvi/remote_meet.txt") { throw 'Unexpected gait rendezvous' }
    }
    $setting = if ($independent) { 'ghost = off' } else { 'ghost = on' }
    $config = Get-Content "$base/friend.cfg"
    $shared = Test-Path "$base/expect-car"
    $options = @($config | Where-Object { $_ -like 'shared_car*' })
    if ($shared -and ($options.Count -ne 1 -or $options[0] -cne 'shared_car = on')) { throw 'Missing seat controls' }
    if (-not $shared -and $options.Count) { throw 'Unexpected seat controls' }
    if ($config -notcontains $setting -or $config -notcontains 'remote_peds = on') { throw 'Incorrect replica settings' }
    if ((Get-Content (Join-Path (Split-Path $Exe) 'shvi/remote.txt') -Raw).Trim() -ne $expected) { throw 'Missing plugin switch' }
}
[IO.File]::WriteAllText("$base/invoked", "$PrepareOnly")
if (Test-Path "$base/lock") {
    $global:held = [IO.File]::Open("$base/game/shvi/remote.txt", 'Open', 'ReadWrite', 'None')
}
if (Test-Path "$base/fail") { throw 'Mock launcher failure' }
''', encoding="utf-8")

    def snapshot(self):
        return {str(p.relative_to(self.root)): p.read_bytes()
                for p in self.root.rglob("*") if p.is_file()}

    def run_join(self, options=None):
        args = {"Game": str(self.game), "CodeFile": str(self.root / "code.txt"),
                "Relay": "example.invalid:47860"}
        args.update(options or {})
        if args["Relay"] is None:
            del args["Relay"]
        (self.root / "args.json").write_text(json.dumps(args), encoding="utf-8")
        wrapper = self.root / "run.ps1"
        wrapper.write_text('''
$ErrorActionPreference = 'Stop'
function Get-FileHash { param($LiteralPath, $Algorithm)
    if ($LiteralPath.EndsWith('victory.exe')) { return @{ Hash = 'A' * 64 } }
    if ($LiteralPath.EndsWith('vicewire_remote.asi')) { return @{ Hash = 'B' * 64 } }
    if ($LiteralPath.EndsWith('Join.ps1')) { return @{ Hash = 'D' * 64 } }
    @{ Hash = '4cf36d398780c4bc669eb61cebbcdf2d92eb7c75423119fa1d4561264198f4f7' }
}
function Get-Process { param($Name, $ErrorAction) }
$options = Get-Content "$PSScriptRoot/args.json" -Raw | ConvertFrom-Json -AsHashtable
Set-Location -LiteralPath $PSScriptRoot
try { & "$PSScriptRoot/Join.ps1" @options } catch { Write-Output $_.Exception.Message; exit 1 }
''', encoding="utf-8")
        return subprocess.run(["pwsh", "-NoProfile", "-File", str(wrapper)],
                              capture_output=True, text=True, timeout=20)

    def test_shared_car_checks_pair_before_reading_code(self):
        stamp = self.root / "shared-car.sha256"
        good = "a" * 64 + " *victory.exe\n" + "b" * 64 + " *vicewire_remote.asi\n"
        options = {"SharedCar": True, "CheckOnly": True, "CodeFile": "missing"}
        for entry in (None, "", good.replace("a" * 64, "c" * 64),
                      good.replace("b" * 64, "c" * 64), good + good):
            with self.subTest(entry=entry):
                if entry is not None:
                    stamp.write_text(entry)
                result = self.run_join(options)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("shared-car.sha256", result.stdout)
                self.assertFalse((self.root / "invoked").exists())
                self.assertFalse((self.root / "friend.cfg").exists())
        stamp.write_text(good)
        result = self.run_join(dict(options, CodeFile=""))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertFalse((self.root / "invoked").exists())

    def test_shared_car_is_explicit_and_temporary(self):
        (self.root / "shared-car.sha256").write_text(
            "a" * 64 + " *victory.exe\n" + "b" * 64 + " *vicewire_remote.asi\n")
        (self.root / "expect-car").touch()
        for extra in ({"PrepareOnly": True}, {"Relay": None}):
            result = self.run_join({"SharedCar": True, **extra})
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("explicit -Relay", result.stdout)
            self.assertFalse((self.root / "invoked").exists())
        for fail in (False, True):
            if fail:
                (self.root / "fail").touch()
            result = self.run_join({"SharedCar": True})
            self.assertEqual(result.returncode, int(fail), result.stdout + result.stderr)
            self.assertNotIn("test-only-room", result.stdout + result.stderr)
            self.assertFalse((self.root / "friend.cfg").exists())
            self.assertFalse((self.game / "shvi/remote.txt").exists())

    def test_passenger_requires_rebuilt_pair_and_independent_replica(self):
        for flags in ({}, {"SharedCar": True}, {"IndependentPeds": True}):
            result = self.run_join({"RenderPassenger": True, **flags})
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("requires both", result.stdout)
        flags = {"SharedCar": True, "IndependentPeds": True, "RenderPassenger": True}
        result = self.run_join(flags)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("shared-car.sha256", result.stdout)
        (self.root / "shared-car.sha256").write_text(
            "a" * 64 + " *victory.exe\n" + "b" * 64 + " *vicewire_remote.asi\n")
        result = self.run_join(flags)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("shared-car.sha256", result.stdout)
        (self.root / "shared-car.sha256").write_text(
            "a" * 64 + " *victory.exe\n" + "b" * 64 + " *vicewire_remote.asi\n"
            + "d" * 64 + " *Join.ps1\n")
        result = self.run_join(flags)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("remote_models.txt", result.stdout)
        self.assertFalse((self.root / "invoked").exists())
        (self.game / "shvi/remote_models.txt").write_text("0x6B13B6B43F959856\n")
        for marker in ("expect-passenger", "independent", "expect-car"):
            (self.root / marker).touch()
        mode = self.game / "shvi/remote.txt"
        mode.write_bytes(b"off\r\n")
        meet = self.game / "shvi/remote_meet.txt"
        meet.write_bytes(b"42 24 12")
        result = self.run_join(dict(flags, CheckOnly=True, CodeFile=""))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertFalse((self.root / "invoked").exists())
        for fail in (False, True):
            if fail:
                (self.root / "fail").touch()
            result = self.run_join(flags)
            self.assertEqual(result.returncode, int(fail), result.stdout + result.stderr)
            self.assertEqual(mode.read_bytes(), b"off\r\n")
            self.assertEqual(meet.read_bytes(), b"42 24 12")
            self.assertFalse((self.root / "friend.cfg").exists())

    def test_follow_driver_requires_explicit_paired_mode_and_no_meeting_point(self):
        flags = {"SharedCar": True, "IndependentPeds": True, "FollowDriver": True}
        for options in (flags, dict(flags, RenderPassenger=True, Meet="1 2 3")):
            result = self.run_join(options)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("FollowDriver requires", result.stdout)
        flags["RenderPassenger"] = True
        (self.root / "shared-car.sha256").write_text(
            "a" * 64 + " *victory.exe\n" + "b" * 64 + " *vicewire_remote.asi\n"
            + "d" * 64 + " *Join.ps1\n")
        (self.game / "shvi/remote_models.txt").write_text("0x6B13B6B43F959856\n")
        for marker in ("expect-passenger", "expect-follow", "independent", "expect-car"):
            (self.root / marker).touch()
        mode = self.game / "shvi/remote.txt"
        mode.write_bytes(b"off\r\n")
        meet = self.game / "shvi/remote_meet.txt"
        meet.write_bytes(b"42 24 12")
        result = self.run_join(dict(flags, CheckOnly=True, CodeFile=""))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertFalse((self.root / "invoked").exists())
        result = self.run_join(flags)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue((self.root / "invoked").exists())
        self.assertEqual(mode.read_bytes(), b"off\r\n")
        self.assertEqual(meet.read_bytes(), b"42 24 12")
        self.assertFalse((self.root / "friend.cfg").exists())

    def test_gaits_rejects_invalid_mode_combinations_before_changes(self):
        for extra in ({"IndependentPeds": False}, {"Relay": None},
                      {"SharedCar": True}, {"PrepareOnly": True},
                      {"RenderPassenger": True}, {"FollowDriver": True},
                      {"Meet": "10 20 3"}, {"Meet": " "}):
            with self.subTest(extra=extra):
                result = self.run_join({"TestGaits": True, "IndependentPeds": True,
                                        "CheckOnly": True, "CodeFile": "missing", **extra})
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("TestGaits requires", result.stdout)
                self.assertFalse((self.root / "invoked").exists())
                self.assertFalse((self.root / "friend.cfg").exists())
                self.assertFalse((self.game / "shvi/remote.txt").exists())
                self.assertFalse((self.game / "shvi/remote_meet.txt").exists())

    def test_gaits_checks_exact_three_file_match_before_code(self):
        stamp = self.root / "shared-car.sha256"
        good = ("a" * 64 + " *victory.exe\n" + "b" * 64 + " *vicewire_remote.asi\n"
                + "d" * 64 + " *Join.ps1\n")
        models = self.game / "shvi/remote_models.txt"
        models.write_text("0x6B13B6B43F959856\n")
        options = {"TestGaits": True, "IndependentPeds": True,
                   "CheckOnly": True, "CodeFile": "missing"}
        for entry in (None, "", "\n".join(good.splitlines()[:2]) + "\n",
                      good.replace("a" * 64, "c" * 64),
                      good.replace("b" * 64, "c" * 64),
                      good.replace("d" * 64, "c" * 64), good + good):
            with self.subTest(entry=entry):
                if entry is not None:
                    stamp.write_text(entry)
                result = self.run_join(options)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("shared-car.sha256", result.stdout)
                self.assertFalse((self.root / "invoked").exists())
                self.assertFalse((self.root / "friend.cfg").exists())
        stamp.write_text(good)
        models.unlink()
        result = self.run_join(options)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("remote_models.txt", result.stdout)
        models.write_text("0x6B13B6B43F959856\n")
        checked = dict(options, CodeFile="")
        result = self.run_join(checked)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        before = self.snapshot()
        result = self.run_join(checked)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(self.snapshot(), before)
        self.assertFalse((self.root / "invoked").exists())

    def test_gaits_stub_join_has_no_shared_car_or_rendezvous_and_restores_settings(self):
        (self.root / "shared-car.sha256").write_text(
            "a" * 64 + " *victory.exe\n" + "b" * 64 + " *vicewire_remote.asi\n"
            + "d" * 64 + " *Join.ps1\n")
        models = self.game / "shvi/remote_models.txt"
        original_models = b"0x6B13B6B43F959856\r\n"
        models.write_bytes(original_models)
        for marker in ("expect-gaits", "independent"):
            (self.root / marker).touch()
        mode = self.game / "shvi/remote.txt"
        meet = self.game / "shvi/remote_meet.txt"
        mode.write_bytes(b"off\r\n")
        meet.write_bytes(b"42 24 12")
        for fail in (False, True):
            for explicit_meet in (False, True):
                with self.subTest(fail=fail, explicit_meet=explicit_meet):
                    (self.root / "invoked").unlink(missing_ok=True)
                    if fail:
                        (self.root / "fail").touch()
                    flags = {"TestGaits": True, "IndependentPeds": True}
                    if explicit_meet:
                        flags["Meet"] = ""
                    result = self.run_join(flags)
                    self.assertEqual(result.returncode, int(fail), result.stdout + result.stderr)
                    self.assertTrue((self.root / "invoked").exists())
                    self.assertNotIn("test-only-room", result.stdout + result.stderr)
                    self.assertEqual(mode.read_bytes(), b"off\r\n")
                    self.assertEqual(meet.read_bytes(), b"42 24 12")
                    self.assertEqual(models.read_bytes(), original_models)
                    self.assertFalse((self.root / "friend.cfg").exists())

    def test_wrong_or_truncated_title_stops_before_settings_and_code(self):
        image = self.game / "game_scarlett_master.exe"
        for data in (b"", b"not a title", title_header()[:150], title_header(0),
                     title_header(1794606035), title_header(machine=0x14C),
                     title_header(characteristics=0x2022)):
            with self.subTest(size=len(data)):
                image.write_bytes(data)
                result = self.run_join({"CheckOnly": True, "CodeFile": "missing"})
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("title build", result.stdout)
                self.assertEqual(image.read_bytes(), data)
                self.assertFalse((self.root / "invoked").exists())
                self.assertFalse((self.root / "friend.cfg").exists())
                self.assertFalse((self.game / "shvi/remote.txt").exists())
        self.assertNotEqual(self.run_join().returncode, 0)
        self.assertFalse((self.root / "invoked").exists())

    def test_plugin_heap_override_must_match_before_the_room_prompt(self):
        heap = self.game / "shvi/script_heap.txt"
        for value in (b"auto", b"0", b"1", b"off", b" ", b"2\x00", b"\xef\xbb\xbf2", b"2" + b" " * 256):
            with self.subTest(value=value[:8]):
                heap.write_bytes(value)
                result = self.run_join({"CheckOnly": True, "CodeFile": "missing"})
                self.assertEqual(result.returncode, 1)
                self.assertIn("script_heap.txt", result.stdout)
                self.assertEqual(heap.read_bytes(), value)
                self.assertFalse((self.root / "invoked").exists())
                self.assertFalse((self.root / "friend.cfg").exists())
        for value in (b"", b"2", b"\t2\r\n", b"2" + b" " * 255):
            heap.write_bytes(value)
            result = self.run_join({"CheckOnly": True, "CodeFile": ""})
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(heap.read_bytes(), value)
        heap.write_bytes(b"off")
        result = self.run_join()
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((self.root / "invoked").exists())
        self.assertFalse((self.root / "friend.cfg").exists())
        self.assertEqual(self.run_join({"PrepareOnly": True}).returncode, 0)

    def test_check_only_is_non_mutating(self):
        result = self.run_join({"CheckOnly": True})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertFalse((self.root / "invoked").exists())
        self.assertFalse((self.root / "friend.cfg").exists())
        self.assertFalse((self.game / "shvi/remote.txt").exists())
        before = self.snapshot()
        result = self.run_join({"CheckOnly": True})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(self.snapshot(), before)

    def test_invalid_values_leave_settings_untouched(self):
        for options in ({"Name": "injected\nmode=circle"}, {"Name": "a#b"},
                        {"Name": "界" * 11}, {"Relay": "host:0"},
                        {"Relay": "host:65536"}, {"Relay": "bad host:8"},
                        {"Meet": "NaN 20 3"}, {"Meet": "20000 20 3"},
                        {"Meet": "0 0 3"}, {"Meet": "10 20 3\nmode=on"}):
            with self.subTest(options=options):
                result = self.run_join(options)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse((self.root / "friend.cfg").exists())
                self.assertFalse((self.root / "invoked").exists())
                self.assertFalse((self.game / "shvi/remote.txt").exists())

    def test_room_code_injection_rejected_without_echo(self):
        marker = "private-test-marker"
        (self.root / "code.txt").write_text(marker + "\nmode=circle")
        result = self.run_join()
        self.assertNotEqual(result.returncode, 0)
        self.assertNotIn(marker, result.stdout + result.stderr)
        self.assertFalse((self.game / "shvi/remote.txt").exists())

    def test_independent_mode_requires_valid_local_models(self):
        models = self.game / "shvi/remote_models.txt"
        options = {"IndependentPeds": True, "CheckOnly": True}
        key = "0x6B13B6B43F959856"
        for raw in (None, b"", b"# empty", b"0x00000000ffffffff",
                    (key + "\n" + key.lower()).encode(), b"0X1234567890abcdef",
                    b" " * 4097, "\n".join(f"0x100000000000000{i}" for i in range(9)).encode()):
            with self.subTest(size=len(raw) if raw else None):
                if raw is not None:
                    models.write_bytes(raw)
                result = self.run_join(options)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("remote_models.txt", result.stdout)
                self.assertFalse((self.root / "invoked").exists())
                self.assertFalse((self.game / "shvi/remote.txt").exists())

    def test_independent_mode_disables_single_ghost_and_restores_settings(self):
        models = self.game / "shvi/remote_models.txt"
        original = b"# permitted\r\n0x6B13B6B43F959856 # first\r\n0xf123456789abcdef\n"
        models.write_bytes(original)
        previous = self.game / "shvi/remote.txt"
        previous.write_bytes(b"off")
        (self.root / "independent").touch()
        result = self.run_join({"IndependentPeds": True, "Game": "game"})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue((self.root / "invoked").exists())
        self.assertEqual(previous.read_bytes(), b"off")
        self.assertEqual(models.read_bytes(), original)
        self.assertFalse((self.root / "friend.cfg").exists())

    def test_existing_config_preserved(self):
        config = self.root / "friend.cfg"
        config.write_bytes(b"existing bytes\x00")
        result = self.run_join()
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(config.read_bytes(), b"existing bytes\x00")
        self.assertFalse((self.game / "shvi/remote.txt").exists())

    def test_success_and_failure_restore_settings(self):
        switch = self.game / "shvi/remote.txt"
        meet = self.game / "shvi/remote_meet.txt"
        for fail in (False, True):
            with self.subTest(fail=fail):
                switch.write_bytes(b"off\r\n")
                meet.write_bytes(b"10 20 3\r\n")
                if fail:
                    (self.root / "fail").touch()
                result = self.run_join({"Meet": ""})
                self.assertEqual(result.returncode, int(fail), result.stdout + result.stderr)
                self.assertEqual(switch.read_bytes(), b"off\r\n")
                self.assertEqual(meet.read_bytes(), b"10 20 3\r\n")
                self.assertFalse((self.root / "friend.cfg").exists())

    def test_relative_game_path_and_preflight_without_code(self):
        switch = self.game / "shvi/remote.txt"
        switch.write_bytes(b"off\r\n")
        result = self.run_join({"Game": "game", "CheckOnly": True, "CodeFile": ""})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Room code skipped", result.stdout)
        self.assertFalse((self.root / "invoked").exists())
        result = self.run_join({"Game": "game"})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(switch.read_bytes(), b"off\r\n")

    def test_locked_switch_does_not_prevent_meeting_restore(self):
        (self.game / "shvi/remote.txt").write_bytes(b"off")
        meet = self.game / "shvi/remote_meet.txt"
        meet.write_bytes(b"10 20 3")
        (self.root / "lock").touch()
        result = self.run_join()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Could not restore plugin settings (remote.txt)", result.stdout)
        self.assertFalse((self.root / "friend.cfg").exists())
        self.assertEqual(meet.read_bytes(), b"10 20 3")

    def test_absent_settings_remain_absent(self):
        result = self.run_join()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        for rel in ("shvi/remote.txt", "shvi/remote_meet.txt"):
            self.assertFalse((self.game / rel).exists())

    def test_empty_settings_are_restored_as_files(self):
        paths = [self.game / rel for rel in ("shvi/remote.txt", "shvi/remote_meet.txt")]
        for path in paths:
            path.touch()
        result = self.run_join()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        for path in paths:
            self.assertEqual(path.read_bytes(), b"")

    def test_prepare_only_needs_no_code_or_multiplayer_writes(self):
        result = self.run_join({"PrepareOnly": True, "CodeFile": "missing"})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual((self.root / "invoked").read_text(), "True")
        self.assertFalse((self.root / "friend.cfg").exists())
        self.assertFalse((self.game / "shvi/remote.txt").exists())


if __name__ == "__main__":
    unittest.main()
