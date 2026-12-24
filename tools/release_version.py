"""Print the validated release version. No network or Git changes."""
from pathlib import Path
import re

root = Path(__file__).resolve().parents[1]
match = re.search(r"project\(noise_info_toolkit_gcc\s+VERSION\s+(\S+)",
                  (root / "CMakeLists.txt").read_text("utf-8"))
if not match:
    raise SystemExit("CMake project version not found")
version = match[1]

if not re.fullmatch(r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}", version):
    raise SystemExit("Expected a stable X.Y.Z version")
if (root / "RELEASE_NOTES.md").read_text("utf-8").splitlines()[0] != "# v" + version:
    raise SystemExit("Release notes do not match the project version")
print(version)
