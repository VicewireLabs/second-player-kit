"""Windows source and package verification for this checkout.

This suite was added with the session patch. It needs a local Foxhound clone
containing BASE, a ScriptHook VI SDK and the Rust and Visual Studio toolchains.
It never starts a game, downloads a dependency or replaces a shipped binary.
"""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

KIT = Path(__file__).resolve().parents[1]
BASE = "297f58aee64f5141e6601909702ffeaf264565fc"
PATCHES = [
    ("foxhound-mp.patch", "4eb26df2626cb905f112f2b0ba4bf304290a351f"),
    ("foxhound-session.patch", "2a913ed35d9246e5cdd6453c56af9e2e330c3554"),
]
REQUIRED = {
    "runtime/Join.ps1", "runtime/scripts/play-foxhound.ps1",
    "runtime/target/release/victory.exe", "shvi/plugins/vicewire_remote.asi",
    "shvi/natives/1794606036.json",
}


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def verify_package():
    missing = REQUIRED.copy()
    for entry in (KIT / "SHA256SUMS.txt").read_text(encoding="utf-8-sig").splitlines():
        expected, _, name = entry.partition(" *")
        if name not in missing or digest(KIT / name) != expected:
            raise RuntimeError(f"Unexpected, repeated or damaged kit entry: {name}")
        missing.remove(name)
    if missing:
        raise RuntimeError(f"Incomplete checksum list: {sorted(missing)}")
    print(f"Verified all {len(REQUIRED)} packaged files.", flush=True)


def run(*args, cwd=KIT, env=None):
    print("+", *args, flush=True)
    subprocess.run(args, cwd=cwd, env=env, check=True)


def materialize(fox, work):
    # A private index checks each exact tree, including added files, without
    # switching branches or applying patches to the developer's working tree.
    env = dict(os.environ, GIT_INDEX_FILE=str(work / "index"))
    git = ["git", "-C", str(fox)]
    run(*git, "read-tree", BASE, env=env)
    for name, expected in PATCHES:
        whitespace = "nowarn" if name == "foxhound-mp.patch" else "error"
        run(*git, "apply", "--cached", "--whitespace=" + whitespace,
            KIT / "source" / name, env=env)
        actual = subprocess.check_output([*git, "write-tree"], env=env, text=True).strip()
        if actual != expected:
            raise RuntimeError(f"{name} produced unexpected source tree {actual}")
        print("Verified tree", actual, flush=True)
    source = work / "src"
    source.mkdir()
    run(*git, "checkout-index", "--all", "--prefix=" + source.as_posix() + "/", env=env)
    return source


def verify_rust(fox, out):
    with tempfile.TemporaryDirectory(dir=out, prefix="kit-") as scratch:
        source = materialize(fox, Path(scratch))
        env = dict(os.environ, CARGO_TARGET_DIR=str(out / "rust"))
        crates = ["-p", "g6mp-client", "-p", "g6mp-relay", "-p", "g6mp-proto"]
        flags = ["--locked", "--offline"]
        run("cargo", "clippy", *flags, *crates, "--all-targets", "--", "-D", "warnings",
            cwd=source, env=env)
        run("cargo", "test", *flags, *crates, cwd=source,
            env=dict(env, G6MP_TEST_REPLAY_DIR=scratch))
        replay = out / "plugin/Release/remote_runtime_tests.exe"
        for role in ("driver", "passenger"):
            run(replay, Path(scratch) / (role + ".vwr"), cwd=scratch)
            run(replay, "--ride", Path(scratch) / (role + ".vwr"), cwd=scratch)
            run(replay, "--follow", Path(scratch) / (role + ".vwr"), cwd=scratch)
            run(replay, "--gaits", Path(scratch) / (role + ".vwr"), cwd=scratch)
            run(replay, "--skew", Path(scratch) / ("skew-" + role + ".vwt"), cwd=scratch)
        run("cargo", "build", "--release", *flags, "--features", "victory/mp",
            "-p", "victory", "-p", "g6mp-relay", "--jobs", "6", cwd=source, env=env)


def main():
    if sys.platform != "win32" or sys.version_info < (3, 11):
        raise SystemExit("Requires Windows and Python 3.11 or newer.")
    verify_package()
    for key in ("VICEWIRE_FOXHOUND", "VICEWIRE_BUILD_DIR", "SHVI_SDK"):
        if not os.environ.get(key):
            raise SystemExit(f"Set {key} before running the Windows verification suite.")
    fox = Path(os.environ["VICEWIRE_FOXHOUND"]).resolve(strict=True)
    sdk = Path(os.environ["SHVI_SDK"]).resolve(strict=True)
    out = Path(os.environ["VICEWIRE_BUILD_DIR"]).resolve()
    if out.is_relative_to(KIT) or out.is_relative_to(fox) or out.is_relative_to(sdk):
        raise SystemExit("Use a dedicated build directory outside the source trees.")
    out.mkdir(parents=True, exist_ok=True)
    cmake = os.environ.get("CMAKE") or shutil.which("cmake")
    if not cmake:
        raise SystemExit("Set CMAKE to cmake.exe or add it to PATH.")
    ctest = Path(cmake).resolve(strict=True).with_name("ctest.exe")
    run(sys.executable, "-B", KIT / "tests/test_join.py")
    run(sys.executable, "-B", KIT / "tests/test_prepare_host.py")
    status_source = KIT / "source/revived/host_check.rs"
    status_tests = out / "host-check-tests.exe"
    run("rustc", "--edition=2021", "-Dwarnings", "--test", status_source, "-o", status_tests)
    run(status_tests)
    run("rustc", "--edition=2021", "-Dwarnings", "-C", "target-feature=+crt-static",
        "-O", status_source, "-o", out / "vicewire-host-check.exe")
    plugin = out / "plugin"
    run(cmake, "-S", KIT / "source/plugin", "-B", plugin, "-G", "Visual Studio 17 2022",
        "-A", "x64", "-DSHVI_SDK=" + sdk.as_posix())
    run(cmake, "--build", plugin, "--config", "Release")
    run(ctest, "--test-dir", plugin, "-C", "Release", "--no-tests=error", "--output-on-failure")
    verify_rust(fox, out)
    client = out / "rust/release/victory.exe"
    replica = out / "plugin/shvi/plugins/vicewire_remote.asi"
    manifest = f"{digest(client)} *{client.name}\n{digest(replica)} *{replica.name}\n"
    manifest += f"{digest(KIT / 'runtime/Join.ps1')} *Join.ps1\n"
    with tempfile.NamedTemporaryFile(dir=out, mode="w", encoding="ascii", delete=False) as stamp:
        stamp.write(manifest)
    Path(stamp.name).replace(out / "shared-car.sha256")
    for artifact in ("vicewire-host-check.exe", "rust/release/victory.exe", "rust/release/g6mp-relay.exe",
                     "plugin/shvi/plugins/vicewire_remote.asi"):
        print(digest(out / artifact), artifact)
    print("Windows build and synthetic sessions passed. Game rendering is unverified.")


if __name__ == "__main__":
    main()
