"""Exercise the production Swift H.264 converter on a generated video test card."""
import argparse
import base64
import json
import re
import struct
import subprocess
from pathlib import Path


def require(condition, text):
    if not condition:
        raise RuntimeError(text)


def run(args, source=b""):
    result = subprocess.run(args, input=source, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, timeout=120)
    if result.returncode:
        raise RuntimeError(result.stderr.decode(errors="replace")[-1200:])
    return result.stdout


def units(raw):
    result = []
    current = []
    for data in re.split(b"\x00\x00(?:\x00)?\x01", raw):
        if not data:
            continue
        if data[0] & 31 == 9:
            if current:
                result.append(current)
            current = []
        else:
            current.append(data)
    if current:
        result.append(current)
    return result


def b64(raw):
    return base64.b64encode(raw).decode("ascii")


def test(swift, ffmpeg):
    ff = [str(ffmpeg), "-nostdin", "-loglevel", "error"]
    codecs = run(ff + ["-encoders"])
    encoder = "libx264" if b"libx264 " in codecs else "libopenh264"
    card = run(ff + ["-f", "lavfi", "-i", "testsrc2=size=1280x720:rate=30",
                     "-an", "-frames:v", "45", "-c:v", encoder, "-pix_fmt", "yuv420p",
                     "-threads:v", "2", "-g", "15", "-bf", "0", "-b:v", "2400k",
                     "-bsf:v", "h264_metadata=aud=insert", "-f", "h264", "pipe:1"])
    access = units(card)
    require(len(access) == 45, "expected 45 access units")
    fixtures, keys, headers = [], [], {}
    for i, nals in enumerate(access):
        key = any(n[0] & 31 == 5 for n in nals)
        avcc = bytearray()
        for nal in nals:
            kind = nal[0] & 31
            if kind in (7, 8):
                headers[kind] = nal
            else:
                avcc.extend(struct.pack(">I", len(nal)))
                avcc.extend(nal)
        if key:
            keys.append(i)
        fixtures.append({"key": key, "ptsUs": i * 1_000_000 // 30,
                         "headers": [b64(headers[j]) for j in (7, 8)] if key else [],
                         "payload": b64(avcc)})
    require(len(keys) >= 3 and keys[0] == 0, "missing keyframes")
    stdin = b"".join(json.dumps(f).encode() + b"\n" for f in fixtures)
    result = run([str(swift), "--frames"], stdin).splitlines()
    require(len(result) == len(access), "Swift lost frames")
    frames = []
    for i, encoded in enumerate(result):
        block = base64.b64decode(encoded, validate=True)
        size, kind, key, pts = struct.unpack(">IBBq", block[:14])
        require(size == len(block) - 4 and kind == 2, "invalid wire header")
        require(pts == fixtures[i]["ptsUs"] and key == fixtures[i]["key"], "lost timestamp or keyframe flag")
        frames.append(block[14:])

    def decode(raw):
        rows = run(ff + ["-threads", "2", "-f", "h264", "-i", "pipe:0", "-an",
                         "-pix_fmt", "yuv420p", "-f", "framecrc", "pipe:1"], raw).splitlines()
        return [r.split(b",")[-1].strip() for r in rows if r and not r.startswith(b"#")]

    reference = decode(card)
    require(len(reference) == 45, "reference card incomplete")
    require(reference == decode(b"".join(frames)), "pixel mismatch after transport")
    for index in keys[1:]:
        require(reference[index:] == decode(b"".join(frames[index:])), "cannot resume at IDR")
    print(f"PASS 1280x720, 45 H.264 pictures, every frame CRC and timestamp matched, "
          f"{len(keys) - 1} decoder restarts")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("swift_test", type=Path)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    options = parser.parse_args()
    test(options.swift_test.resolve(), options.ffmpeg)
