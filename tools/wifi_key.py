#!/usr/bin/env python3
"""Write the Wi-Fi key file that Coil OS reads from its boot volume.

usage: wifi_key.py WPA_SUPPLICANT_CONFIG OUTPUT

The file holds the network's name and the key derived from its password, never
the password itself. Nothing secret is printed. Whoever has the file can join
the network, so keep it out of the repository. src/wifi.coil reads it.
"""
import hashlib
import os
import re
import sys

ESCAPES = {"\\": b"\\", '"': b'"', "n": b"\n", "r": b"\r", "t": b"\t", "e": b"\x1b"}


def unescape(text):
    def one(match):
        code = match.group(1)
        if code[0] == "x":
            return bytes([int(code[1:], 16)]).decode("latin-1")
        if code[0] in "01234567":
            return bytes([int(code, 8) & 255]).decode("latin-1")
        return ESCAPES[code].decode("latin-1")

    raw = text.encode().decode("latin-1")
    return re.sub(r'\\(x[0-9a-fA-F]{1,2}|[0-7]{1,3}|[\\"nrte])', one, raw).encode("latin-1")


def value(block, name):
    found = re.search(rf"^\s*{name}=(.*?)\s*$", block, re.M)
    if not found:
        sys.exit(f"The network has no {name}")
    return found.group(1)


def quoted(text):
    return len(text) >= 2 and text[0] == '"' and text[-1] == '"'


def read_network(config):
    blocks = re.findall(r"^\s*network=\{(.*?)^\s*\}", config, re.M | re.S)
    if len(blocks) != 1:
        sys.exit(f"Expected one network in the configuration, found {len(blocks)}")
    ssid, psk = value(blocks[0], "ssid"), value(blocks[0], "psk")
    if ssid.startswith('P"') and quoted(ssid[1:]):
        name = unescape(ssid[2:-1])
    elif quoted(ssid):
        name = ssid[1:-1].encode()
    else:
        name = bytes.fromhex(ssid)
    if not 1 <= len(name) <= 32:
        sys.exit("The network's name must have 1 to 32 bytes")
    if quoted(psk):
        key = hashlib.pbkdf2_hmac("sha1", psk[1:-1].encode(), name, 4096, 32)
    else:
        key = bytes.fromhex(psk)
    if len(key) != 32:
        sys.exit("The network's key must have 32 bytes")
    return name, key


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[1], encoding="utf-8") as source:
        name, key = read_network(source.read())
    contents = b"COILWIFI" + len(name).to_bytes(4, "little") + name.ljust(32, b"\0") + key
    descriptor = os.open(sys.argv[2], os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(descriptor, "wb") as output:
        output.write(contents)
        output.flush()
        os.fsync(output.fileno())


main()
