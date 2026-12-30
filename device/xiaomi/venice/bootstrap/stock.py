# SPDX-License-Identifier: MIT
"""Turn the owner's stock inputs into private, per-build include files."""
import hashlib
import json
from pathlib import Path
import re
import struct
import zlib

PORT = Path(__file__).resolve().parents[1]
NATIVE = PORT / "native"
PANEL = "qcom,mdss_dsi_venice_42_0d_0a_mp_dsc_cmd"
TIMING = "timing@wqhd_auto_120_to_1hz_index_0"


def need(condition, message):
    if not condition:
        raise ValueError(message)


def panel_command(fdt):
    # Read the property from the flattened tree without exporting any other node.
    need(len(fdt) >= 40, "truncated FDT")
    magic, size, pos, strings, _, _, _, _, names_size, data_size = struct.unpack_from(">10I", fdt)
    end = pos + data_size
    need(magic == 0xd00dfeed and max(end, strings + names_size) <= size <= len(fdt), "bad FDT")
    stack, hits = [], []
    while pos + 4 <= end:
        token, = struct.unpack_from(">I", fdt, pos)
        pos += 4
        if token == 1:
            stop = fdt.index(b"\0", pos, end)
            stack.append(fdt[pos:stop].decode("ascii"))
            pos = (stop + 4) & ~3
        elif token == 2:
            need(stack, "invalid FDT nesting")
            stack.pop()
        elif token == 3:
            n, offset = struct.unpack_from(">II", fdt, pos)
            pos += 8
            need(offset < names_size and pos + n <= end, "bad FDT property")
            start = strings + offset
            key = fdt[start:fdt.index(b"\0", start, strings + names_size)]
            if key == b"qcom,mdss-dsi-on-command" and PANEL in stack and TIMING in stack:
                hits.append(fdt[pos:pos+n])
            pos = (pos + n + 3) & ~3
        elif token == 9:
            break
        else:
            need(token == 4, "bad FDT token")
    need(len(hits) == 1 and len(hits[0]) == 5677, "M261DB panel timing absent or ambiguous")
    return hits[0]


def stock_file(folder, relative, count=None, digest=None):
    path = folder / relative
    need(path.is_file() and path.resolve().is_relative_to(folder), "missing stock input " + relative)
    need(0 < path.stat().st_size <= 128 << 20, "invalid size for " + relative)
    data = path.read_bytes()
    if count is not None:
        need(len(data) == count, "wrong stock revision for " + relative)
    if digest:
        need(hashlib.sha256(data).hexdigest() == digest, "wrong stock file " + relative)
    return data


def array(name, data):
    lines = [", ".join(f"0x{x:02x}" for x in data[i:i+16]) for i in range(0, len(data), 16)]
    return "static const uint8_t %s[%d] = {\n%s\n};\n" % (name, len(data), ",\n".join(lines))


def rows(name, values):
    lines = [", ".join(f"0x{x:02x}" for x in bytes.fromhex(item)) for item in values]
    return "static const uint8_t %s[%d][32] = {\n%s\n};\n" % (
        name, len(lines), ",\n".join("{" + row + "}" for row in lines))


def regulatory_delta(stock):
    # The two supported files must be exactly the vendor's pinned pair.
    text = (NATIVE / "board/wifi/venice_fig_p175_regdb_delta.h").read_text()
    def pinned(which, path):
        content = text.split("venice_p175_regdb_" + which + "_sha[32] = {")[1].split("};")[0]
        digest = "".join(re.findall(r"0x([a-fA-F0-9]{2})", content)).lower()
        return stock_file(stock, path, 24278, digest)
    left = pinned("in", "fw/fig/regdb_xiaomi.bin")
    right = pinned("out", "modem/fig/regdb.bin")
    out = bytearray()
    pos = runs = changed = 0
    while pos < len(left):
        if left[pos] == right[pos]:
            pos += 1
            continue
        start = pos
        while pos < len(left) and left[pos] != right[pos] and pos < start + 255:
            pos += 1
        out += struct.pack("<HB", start, pos - start)
        out += bytes(left[i] ^ right[i] for i in range(start, pos))
        changed += pos - start
        runs += 1
    need((len(out), runs, changed) == (2038, 396, 850), "unrecognized vendor database pair")
    return out


def generate(stock, generated):
    stock = stock.resolve()
    boot = stock_file(stock, "modem/fig/amss20.bin")[:0x2f650]
    need(len(boot) == 194128 and zlib.adler32(boot) == 0x643dafa8, "unexpected Fig boot segment")
    packed = zlib.compress(boot, 9)
    trace = stock_file(stock, "modem/fig/qdss_trace_config_v2.cfg", 7280,
                       "6757dd9a9741487764fe528757d7d466aa4b2061b0cbf8dd257a5ac19c5a2c40")
    bt = stock_file(stock, "bluetooth/cgobtnv20.b27", 18768,
                    "2c0e7d918398eda2c6ef9f16466cd0b9f9ab5a0b3518ac10457526f6868649c2")
    on = panel_command(stock_file(stock, "android.fdt"))
    tables = json.loads((NATIVE / "fig_hashes.json").read_text())
    files = {
        "wifi/venice_sbl20_z.h":
            f"#define VENICE_SBL20_ZLIB_SIZE {len(packed)}u\n"
            "#define VENICE_SBL20_RAW_SIZE 194128u\n#define VENICE_SBL20_ADLER32 0x643dafa8u\n"
            + array("venice_sbl20_zlib", packed),
        "wifi/venice_fig_qdss_v2.h": "#define VENICE_FIG_QDSS_V2_BYTES 7280u\n"
            + array("venice_fig_qdss_v2_cfg", trace),
        "wifi/venice_fig_pins.h": rows("venice_fig_files_sha", tables["file_sha256"])
            + rows("venice_fig_frames_sha", tables["frame_sha256"]),
        "wifi/regdb_input.inc": array("venice_p175_regdb_delta", regulatory_delta(stock)),
        "bt_uart/cgobtnv20_b27_data.inc":
            "#define VBT_CGOBTNV20_B27_BYTES 18768u\n#define VBT_CGOBTNV20_B27_TAGS 89u\n"
            + array("vbt_cgobtnv20_b27_stock", bt),
        "venice_hfi_disp/m261db_dsi_on_cmd.h": "#define VENICE_M261DB_DSI_ON_CMD_COUNT 341u\n"
            + array("venice_m261db_dsi_on_cmds", on),
    }
    for name, body in files.items():
        path = generated / name
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("x") as stream:
            stream.write("#pragma once\n#include <stdint.h>\n" + body)
