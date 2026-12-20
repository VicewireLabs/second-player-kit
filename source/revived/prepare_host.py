"""Prepare a fresh loopback host. Never starts a process or changes a game profile."""
import argparse
import hashlib
from pathlib import Path
import shutil
import stat
import sys


ROOT = Path(__file__).absolute().parent
SERVER = "revived-server.exe"
CONFIG = "revived-server.toml"
PLUGIN = "plugins/garage/server.lua"
EXPECTED = {
    SERVER: "377db925a8dc58eb219ab0917aa1af947d1fe92d39630624612f3d097151be22",
    CONFIG: "f32ab5318a8dca6b9a79fe312c8b845982970b4a9de4f2633185812b1dc3714e",
    PLUGIN: "b89aac115b857b60cdee75fe2149f39c170be78e448d8cd460fe35b4aef638e7",
}


def regular_path(path):
    if not path.is_absolute() or len(path.drive) != 2 or ".." in path.parts or ":" in str(path)[2:]:
        raise ValueError("Use an absolute local path without parent traversal or streams.")
    for item in (*reversed(path.parents), path):
        if item.lstat().st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT:
            raise ValueError("Linked paths are not supported.")


def verify(path, name):
    regular_path(path)
    if not path.is_file():
        raise ValueError(f"Expected a regular file for {name}")
    with path.open("rb") as stream:
        actual = hashlib.file_digest(stream, "sha256").hexdigest()
    if actual != EXPECTED[name]:
        raise ValueError(f"Unexpected SHA-256 for {name}")


def prepare(server, output):
    if server.name != SERVER:
        raise ValueError(f"Select the pinned {SERVER} file.")
    regular_path(output.parent)
    if not output.name or output.name == ".." or ":" in output.name:
        raise ValueError("Choose a new host directory.")
    if output.is_relative_to(ROOT.parents[1]) or output.is_relative_to(server.parent):
        raise ValueError("Keep the host outside the kit and the original server directory.")
    sources = {SERVER: server, CONFIG: ROOT / CONFIG, PLUGIN: ROOT / PLUGIN}
    for name, path in sources.items():
        verify(path, name)
    output.mkdir(exist_ok=False)
    regular_path(output)
    (output / "plugins").mkdir()
    (output / "plugins/garage").mkdir()
    # Install the executable last. No profile, credentials, database or other
    # plugin from the original installation belongs in this directory.
    for name in (CONFIG, PLUGIN, SERVER):
        dest = output / name
        dest.touch(exist_ok=False)
        shutil.copy2(sources[name], dest)
        verify(dest, name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("server", type=Path, help="Pinned 0.1.173 Windows server executable")
    parser.add_argument("output", type=Path, help="New directory under an existing local folder")
    args = parser.parse_args()
    if sys.platform != "win32" or sys.version_info < (3, 11):
        parser.error("Requires Windows and Python 3.11 or newer.")
    try:
        prepare(args.server, args.output)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print("Verified the local host files. No server started.")


if __name__ == "__main__":
    main()
