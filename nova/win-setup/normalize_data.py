"""Stage portable Nova data for Windows without changing plugin manifests."""
import argparse
import hashlib
from pathlib import Path
import re
import stat


DEVICES = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"}
DEVICES.update(prefix + digit for prefix in ("COM", "LPT") for digit in "123456789¹²³")


def windows_name(name):
    stem = name.split(".", 1)[0].rstrip(" ").upper()
    return (stem not in DEVICES and not name.endswith((" ", "."))
            and not any(c in name for c in '<>:"/\\|?*')
            and not any(ord(c) < 32 for c in name))


def regular(path):
    info = path.lstat()
    if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & 0x400:
        raise ValueError(f"Links/reparse points are not allowed: {path}")
    return info


def normalize_data(root, check_only=False):
    root = Path(root)
    if not stat.S_ISDIR(regular(root).st_mode):
        raise ValueError(f"Not a data directory: {root}")
    paths = sorted(root.rglob("*"))
    for path in paths:
        regular(path)
    renames = {}
    for manifest in sorted((root / "plugins").glob("*/manifest.yaml")):
        text = manifest.read_text(encoding="utf-8-sig")
        if not re.search(r"^type:\s*aux\s*$", text, re.M):
            continue
        matches = re.findall(r"^  (aux\.tsv|codes\.tsv):[ \t]*([a-fA-F0-9]{64})[ \t]*$", text, re.M)
        if len(matches) != 1:
            raise ValueError(f"Missing or ambiguous auxiliary table digest: {manifest}")
        filename, expected = matches[0]
        if filename == "codes.tsv":
            table = manifest.parent / filename
            if not stat.S_ISREG(regular(table).st_mode):
                raise ValueError(f"Not a regular table: {table}")
            data = table.read_bytes()
            if not data or hashlib.sha256(data).hexdigest() != expected.lower():
                raise ValueError(f"Auxiliary table digest mismatch: {table}")
            continue
        old, safe = manifest.parent / "aux.tsv", manifest.parent / "_aux.tsv"
        # Enumerate names instead of probing AUX through ordinary Win32 APIs.
        names = {p.name: p for p in manifest.parent.iterdir()}
        if "aux.tsv" in names and "_aux.tsv" in names:
            raise ValueError(f"Conflicting auxiliary tables: {manifest.parent}")
        if "aux.tsv" in names:
            if check_only:
                raise ValueError(f"Reserved Windows filename: {old}")
            table = old
            renames[old] = safe
        elif "_aux.tsv" in names:
            table = safe
        else:
            raise ValueError(f"Missing auxiliary table: {manifest.parent}")
        if not stat.S_ISREG(regular(table).st_mode):
            raise ValueError(f"Not a regular table: {table}")
        data = table.read_bytes()
        if not data or hashlib.sha256(data).hexdigest() != expected.lower():
            raise ValueError(f"Auxiliary table digest mismatch: {table}")
    for path in paths:
        if not windows_name(path.name) and path not in renames:
            raise ValueError(f"Invalid Windows filename: {path}")
    for old, safe in renames.items():
        old.rename(safe)
    return len(renames)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("data_directory", type=Path)
    parser.add_argument("--check", action="store_true", help="validate without renaming")
    args = parser.parse_args()
    count = normalize_data(args.data_directory, args.check)
    print(f"Windows data validated; {count} auxiliary tables renamed")


if __name__ == "__main__":
    main()
