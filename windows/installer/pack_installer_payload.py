#!/usr/bin/env python3
import hashlib
import struct
import sys
import zlib
from pathlib import Path

def main():
    out_path = Path(sys.argv[1])
    uninstall_exe = Path(sys.argv[2])
    stage_dir = Path(sys.argv[3])
    pub_dir = Path(sys.argv[4])

    items: list[tuple[str, Path]] = [
        ("bin/Wingpin.exe", stage_dir / "Wingpin.exe"),
        ("bin/ecu-hub.exe", stage_dir / "ecu-hub.exe"),
        ("bin/ecu-mcp.exe", stage_dir / "ecu-mcp.exe"),
        ("Uninstall.exe", uninstall_exe),
        ("LICENSE", pub_dir / "LICENSE"),
        ("README.zh-CN.md", pub_dir / "README.zh-CN.md"),
        ("FEATURE_PARITY.md", pub_dir / "FEATURE_PARITY.md"),
        ("LATENCY.md", pub_dir / "LATENCY.md"),
        ("protocol/ex_c_use-protocol.v1.json", pub_dir / "protocol/ex_c_use-protocol.v1.json"),
    ]
    for sub in ("licenses", "dependencies/webrtc/licenses"):
        d = pub_dir / sub
        if d.is_dir():
            for f in sorted(d.iterdir()):
                if f.is_file():
                    items.append((f"{sub}/{f.name}", f))

    buf = bytearray()
    buf += b"WPINPK01"
    buf += struct.pack("<I", len(items))
    total_raw = 0
    total_z = 0
    for rel, path in items:
        assert path.is_file(), f"missing {path}"
        raw = path.read_bytes()
        z = zlib.compress(raw, level=9)
        digest = hashlib.sha256(raw).digest()
        rel_b = rel.encode("utf-8")
        assert ".." not in rel and not rel.startswith("/") and ":" not in rel
        buf += struct.pack("<HII", len(rel_b), len(raw), len(z))
        buf += digest
        buf += rel_b
        buf += z
        total_raw += len(raw)
        total_z += len(z)
        print(f"  PACK {rel}: {len(raw):>9} -> {len(z):>9} ({hashlib.sha256(raw).hexdigest()[:12]})")

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(buf)
    print(f"DONE {out_path} files={len(items)} raw={total_raw} zlib={total_z} pack={len(buf)}")

if __name__ == "__main__":
    main()
