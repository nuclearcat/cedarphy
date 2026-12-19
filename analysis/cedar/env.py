"""Locate the ESP-IDF checkout, the toolchain and the original PHY library."""

import glob
import hashlib
import os
import shutil
import subprocess

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

# target -> binutils triple. Only esp32 is supported so far.
TRIPLES = {
    "esp32": "xtensa-esp32-elf",
}


def idf_path():
    p = os.environ.get("IDF_PATH") or os.path.join(REPO, "..", "esp-idf")
    p = os.path.abspath(p)
    if not os.path.isdir(os.path.join(p, "components", "esp_phy")):
        raise SystemExit(f"ESP-IDF not found at {p}; set IDF_PATH")
    return p


def tool(target, name):
    """Path of a binutils program (objdump, nm, ld, ...) for the target."""
    exe = f"{TRIPLES[target]}-{name}"
    found = shutil.which(exe)
    if found:
        return found
    root = os.environ.get("IDF_TOOLS_PATH") or os.path.expanduser("~/.espressif")
    hits = sorted(glob.glob(os.path.join(root, "tools", "*-esp-elf", "*", "*", "bin", exe)))
    if not hits:
        raise SystemExit(f"{exe} not found on PATH or under {root}/tools")
    return hits[-1]


def run(target, name, *args, check=True):
    r = subprocess.run([tool(target, name), *args], capture_output=True, text=True)
    if check and r.returncode != 0:
        raise SystemExit(f"{name} {' '.join(args)} failed:\n{r.stderr}")
    return r.stdout


def blob(target, lib="libphy.a"):
    return os.path.join(idf_path(), "components", "esp_phy", "lib", target, lib)


def rom_ld_dir(target):
    return os.path.join(idf_path(), "components", "esp_rom", target, "ld")


def ref_dir(target):
    """Generated reference material (not committed)."""
    d = os.path.join(REPO, "build", "ref", target)
    os.makedirs(d, exist_ok=True)
    return d


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def check_pin(target, lib="libphy.a"):
    """Compare the library against the hash this analysis was done on."""
    pin = os.path.join(REPO, "ref", target, lib + ".sha256")
    actual = sha256(blob(target, lib))
    if not os.path.exists(pin):
        return actual, None
    with open(pin) as f:
        expected = f.read().split()[0]
    return actual, expected
