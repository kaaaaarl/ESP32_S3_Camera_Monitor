#!/usr/bin/env python3
"""
Check that a header made by compress_html.py decompresses to valid HTML and,
optionally, that it matches the HTML source (i.e. it was regenerated).

Usage:
    uv run python tools/verify_gzip.py web_index_html_gz.h [web/index.html]
"""

import gzip
import re
import sys


def verify_gzip(header_file, source_file=None):
    with open(header_file, "r", encoding="utf-8") as f:
        content = f.read()

    m = re.search(r"const uint8_t \w+\[\]\s*=\s*\{(.*?)\};", content, re.S)
    if not m:
        print("No byte array found")
        return False
    data = bytes(int(h, 16) for h in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1)))

    m_len = re.search(r"#define \w+_LEN (\d+)", content)
    if m_len and int(m_len.group(1)) != len(data):
        print(f"Length mismatch: _LEN {m_len.group(1)} != array {len(data)}")
        return False

    try:
        html = gzip.decompress(data)
    except Exception as e:  # noqa: BLE001
        print(f"Decompression failed: {e}")
        return False
    print(f"Compressed {len(data)} bytes, decompressed {len(html)} bytes")

    text = html.decode("utf-8")
    if "<!DOCTYPE html>" not in text or "</html>" not in text:
        print("Decompressed data is not a complete HTML document")
        return False

    if source_file:
        with open(source_file, "rb") as f:
            if f.read() != html:
                print(f"Header is out of date: regenerate it from {source_file}")
                return False
        print(f"Header matches {source_file}")
    print("OK")
    return True


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)
    sys.exit(0 if verify_gzip(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else None) else 1)
