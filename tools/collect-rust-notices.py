"""Collect license texts from a clean cargo vendor --versioned-dirs tree."""
import argparse
import hashlib
import json
from pathlib import Path
import tomllib


def collect(vendor: Path, output: Path) -> None:
    lock = Path(__file__).resolve().parents[1] / "pc/core/Cargo.lock"
    packages = tomllib.loads(lock.read_text(encoding="utf-8"))["package"]
    parts = [
        "WirelessCam | Rust dependency notices",
        "The lockfile includes optional packages and build-time dependencies.",
        "Upstream copyright and license notices are reproduced below.",
    ]
    count = 0
    for entry in packages:
        if "source" not in entry:
            continue
        name, version = entry["name"], entry["version"]
        path = vendor / f"{name}-{version}"
        digests = json.loads((path / ".cargo-checksum.json").read_text(encoding="utf-8"))
        if digests["package"] != entry["checksum"]:
            raise ValueError(f"Dependency mismatch for {path.name}")
        meta = tomllib.loads((path / "Cargo.toml").read_text(encoding="utf-8"))["package"]
        if (meta["name"], meta["version"]) != (name, version):
            raise ValueError(f"Metadata mismatch for {path.name}")
        parts += [
            "\n" + "=" * 72,
            f"{name} {version}  |  {meta.get('license', 'See files below')}",
            f"https://crates.io/crates/{name}/{version}",
        ]
        found = False
        for file in sorted(path.iterdir(), key=lambda f: f.name.lower()):
            if not file.is_file() or not file.name.lower().startswith(
                ("license", "licence", "copying", "copyright", "unlicense", "notice")
            ):
                continue
            data = file.read_bytes()
            if hashlib.sha256(data).hexdigest() != digests["files"].get(file.name):
                raise ValueError(f"Modified notice for {path.name}/{file.name}")
            parts += ["\n" + file.name + "\n", data.decode("utf-8-sig").rstrip()]
            found = True
        if not found:
            raise ValueError(f"Missing license for {path.name}")
        count += 1
    if not count:
        raise ValueError("No locked dependencies")
    output.write_text("\n".join(parts) + "\n", encoding="utf-8", newline="\n")
    print(f"Included notices for {count} locked Rust packages.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("vendor", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    collect(args.vendor, args.output)
