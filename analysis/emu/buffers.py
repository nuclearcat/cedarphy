"""Buffer arguments of the initialisation entry points.

register_chipv7_phy(init_data, cal_data, mode) takes pointers to two
structures that ESP-IDF's public header esp_phy_init.h declares:
esp_phy_init_data_t (128 bytes on the ESP32) and
esp_phy_calibration_data_t (1904 bytes). This module puts them into the
memory of a Machine and gets the calibration structure back out.

The default init data is read from the open ESP-IDF source
(components/esp_phy/esp32/phy_init_data.c) each time; it is not copied
into this repository. Calibration structures written by the original
are analysis material and are saved under build/ only.
"""

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from cedar import env  # noqa: E402

INIT_DATA_SIZE = 128
CAL_DATA_SIZE = 1904
# Free RAM in the model: neither the reference ELF nor the ROM data nor
# the stack of the interpreter (below 0x3ffe8000) is near.
INIT_ADDR, CAL_ADDR = 0x3FFD0000, 0x3FFD1000
MODES = {"partial": 0, "none": 1, "full": 2}     # esp_phy_calibration_mode_t
OUT_DIR = os.path.join(env.REPO, "build", "emu")


def default_init_data(max_tx_power=20, target="esp32"):
    """ESP-IDF's default init data as bytes. max_tx_power stands for
    CONFIG_ESP_PHY_MAX_TX_POWER (dBm; 20 is the Kconfig default)."""
    path = os.path.join(env.idf_path(), "components", "esp_phy", target, "phy_init_data.c")
    with open(path) as f:
        text = f.read()
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    m = re.search(r"\bphy_init_data\s*=\s*\{\s*\{(.*?)\}\s*\}", text, re.S)
    if not m:
        raise SystemExit(f"no initialiser of phy_init_data found in {path}")
    items, depth, cur = [], 0, ""
    for ch in m.group(1):
        depth += (ch == "(") - (ch == ")")
        if ch == "," and depth == 0:
            items.append(cur)
            cur = ""
        else:
            cur += ch
    items.append(cur)

    def limit(val, low, high):           # the LIMIT macro of phy_init_data.h
        return low if val < low else high if val > high else val

    out = []
    for item in (i.strip() for i in items):
        if not item:
            continue
        expr = item.replace("CONFIG_ESP_PHY_MAX_TX_POWER", str(int(max_tx_power)))
        if not re.fullmatch(r"(?:LIMIT|0[xX][0-9a-fA-F]+|[0-9]+|[\s()*+,-])+", expr):
            raise SystemExit(f"{path}: cannot evaluate '{item}'")
        out.append(eval(expr, {"__builtins__": {}}, {"LIMIT": limit}) & 0xFF)
    if not 0 < len(out) <= INIT_DATA_SIZE:
        raise SystemExit(f"{path}: {len(out)} parameters, expected at most {INIT_DATA_SIZE}")
    return bytes(out).ljust(INIT_DATA_SIZE, b"\0")     # C zero-fills the rest


def out_path(name):
    """Where a file produced from the original may be written: a relative
    name goes to build/emu/; nothing goes into the repository outside
    build/."""
    path = name if os.path.isabs(name) else os.path.join(OUT_DIR, name)
    path = os.path.abspath(path)
    repo, build = os.path.abspath(env.REPO), os.path.abspath(os.path.join(env.REPO, "build"))
    if (path + os.sep).startswith(repo + os.sep) and not path.startswith(build + os.sep):
        raise SystemExit(f"{path} is inside the repository but not under build/")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    return path


def in_path(name):
    """An existing file as given, else the same name under build/emu/."""
    if os.path.exists(name) or os.path.isabs(name):
        return name
    return os.path.join(OUT_DIR, name)


def load_cal(name):
    with open(in_path(name), "rb") as f:
        data = f.read()
    if len(data) != CAL_DATA_SIZE:
        raise SystemExit(f"{name}: {len(data)} bytes, a calibration structure has {CAL_DATA_SIZE}")
    return data


def place(machine, init=None, cal=None):
    """Put the two structures into the machine's memory (defaults: the
    ESP-IDF init data, a zeroed calibration structure). Returns their
    addresses."""
    machine.poke(INIT_ADDR, default_init_data() if init is None else init)
    machine.poke(CAL_ADDR, bytes(CAL_DATA_SIZE) if cal is None else cal)
    return INIT_ADDR, CAL_ADDR


def read_cal(machine):
    return machine.mem.raw(CAL_ADDR, CAL_DATA_SIZE)


def save_cal(machine, name):
    path = out_path(name)
    with open(path, "wb") as f:
        f.write(read_cal(machine))
    return path
