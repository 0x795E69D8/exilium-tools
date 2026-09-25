#!/usr/bin/env python3
"""
How it works:
    1. Parses catalog.bin and builds a map of:
           internal build-time bundle_name  ->  canonical on-disk filename
       (taken from each ".bundle"-keyed entry's AssetBundleRequestOptions.data)
    2. Opens every bundle file in the input folder with UnityPy, reads its
       embedded Unity `AssetBundle` object (m_Name / m_AssetBundleName),
       and looks that name up in the map from step 1.
    3. Renames (or copies) the file to its resolved canonical name.

Files that can't be resolved (no AssetBundle object, or name not found in
the catalog) are left untouched and logged to unresolved.txt in the output
report, along with a reason.

Usage:
    python rename_bundles_by_catalog.py --catalog <catalog.bin> --bundles-dir <in_dir>
    python rename_bundles_by_catalog.py --catalog <catalog.bin> --bundles-dir <in_dir> --output-dir <out_dir> --dry-run
    python rename_bundles_by_catalog.py --catalog <catalog.bin> --bundles-dir <in_dir> --recursive
"""

import argparse
import gc
import shutil
import sys
from pathlib import Path

try:
    import UnityPy
except ImportError:
    sys.exit("UnityPy is required: pip install UnityPy")

try:
    from addressablestools import parse_binary
except ImportError:
    sys.exit("addressablestools is required: pip install addressablestools")


def normalize(name: str) -> str:
    """Normalize a bundle name for matching (case/path-prefix insensitive)."""
    if not name:
        return ""
    name = name.replace("\\", "/").strip()
    name = name.rsplit("/", 1)[-1]  # strip any path prefix
    return name.lower()


def build_bundle_name_map(catalog_path: Path) -> dict:
    """
    Returns: { normalized internal bundle_name : (canonical_filename, bundle_size) }
    """
    data = catalog_path.read_bytes()
    catalog = parse_binary(data)

    mapping = {}
    collisions = 0

    for key, locs in catalog.resources.items():
        if not isinstance(key, str) or not key.endswith(".bundle"):
            continue
        for loc in locs:
            d = getattr(loc, "data", None)
            if d is None or not hasattr(d, "bundle_name"):
                continue

            internal_name = normalize(d.bundle_name)
            canonical_filename = (loc.internal_id or "").lstrip("\\/")
            bundle_size = getattr(d, "bundle_size", None)

            if not internal_name or not canonical_filename:
                continue

            if internal_name in mapping and mapping[internal_name][0] != canonical_filename:
                collisions += 1
            mapping[internal_name] = (canonical_filename, bundle_size)

    print(f"Catalog parsed: {len(mapping)} bundle_name -> filename mappings"
          f"{f' ({collisions} name collisions encountered)' if collisions else ''}")
    return mapping


def read_embedded_bundle_name(fpath: Path):
    """
    Returns (internal_name, error_reason). internal_name is None on failure.
    """
    try:
        env = UnityPy.load(str(fpath))
    except Exception as e:
        return None, f"UnityPy failed to load: {e}"

    for obj in env.objects:
        if obj.type.name == "AssetBundle":
            try:
                data = obj.read()
            except Exception as e:
                return None, f"failed to read AssetBundle object: {e}"
            name = getattr(data, "m_Name", None) or getattr(data, "m_AssetBundleName", None)
            if name:
                name = name.removesuffix(".bundle")
                return name, None
            return None, "AssetBundle object had no m_Name/m_AssetBundleName"

    return None, "no AssetBundle object found in file"


def iter_bundle_files(bundles_dir: Path, recursive: bool):
    pattern = "**/*" if recursive else "*"
    for p in bundles_dir.glob(pattern):
        if p.is_file():
            yield p


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--catalog", required=True, type=Path, help="Path to catalog.bin")
    ap.add_argument("--bundles-dir", required=True, type=Path, help="Folder of bundle files to resolve/rename")
    ap.add_argument("--output-dir", type=Path, default=None,
                     help="If set, copy resolved files here instead of renaming in place")
    ap.add_argument("--recursive", action="store_true", help="Recurse into subfolders of --bundles-dir")
    ap.add_argument("--dry-run", action="store_true", help="Report what would happen without touching files")
    ap.add_argument("--verify-size", action="store_true",
                     help="Also compare file size against the catalog's recorded bundle_size and warn on mismatch")
    args = ap.parse_args()

    if not args.catalog.is_file():
        sys.exit(f"Catalog not found: {args.catalog}")
    if not args.bundles_dir.is_dir():
        sys.exit(f"Bundles dir not found: {args.bundles_dir}")

    name_map = build_bundle_name_map(args.catalog)

    if args.output_dir:
        args.output_dir.mkdir(parents=True, exist_ok=True)

    resolved = []
    unresolved = []
    size_mismatches = []

    files = list(iter_bundle_files(args.bundles_dir, args.recursive))
    print(f"Scanning {len(files)} file(s) in {args.bundles_dir} ...")

    for i, fpath in enumerate(files, 1):
        internal_name, err = read_embedded_bundle_name(fpath)
        gc.collect()

        if internal_name is None:
            unresolved.append((fpath, err))
            continue

        norm = normalize(internal_name)
        entry = name_map.get(norm)

        if entry is None:
            unresolved.append((fpath, f"internal name '{internal_name}' not present in catalog"))
            continue

        canonical_filename, expected_size = entry

        if args.verify_size and expected_size is not None:
            actual_size = fpath.stat().st_size
            if actual_size != expected_size:
                size_mismatches.append((fpath, canonical_filename, expected_size, actual_size))

        target_dir = args.output_dir if args.output_dir else fpath.parent
        target_path = target_dir / canonical_filename

        if target_path.resolve() == fpath.resolve():
            resolved.append((fpath, target_path))
            continue

        if target_path.exists() and target_path.resolve() != fpath.resolve():
            unresolved.append((fpath, f"target '{canonical_filename}' already exists, skipped to avoid overwrite"))
            continue

        resolved.append((fpath, target_path))

        if args.dry_run:
            print(f"[dry-run] {fpath.name}  ->  {canonical_filename}")
            continue

        if args.output_dir:
            shutil.copy2(fpath, target_path)
        else:
            fpath.rename(target_path)

        if i % 200 == 0:
            print(f"  ...{i}/{len(files)} processed")

    # ---------- summary ----------
    print()
    print(f"Resolved:   {len(resolved)}")
    print(f"Unresolved: {len(unresolved)}")
    if args.verify_size:
        print(f"Size mismatches (resolved anyway): {len(size_mismatches)}")

    report_dir = args.output_dir if args.output_dir else args.bundles_dir
    if len(unresolved) > 0:
        unresolved_log = report_dir / "unresolved.txt"
        with open(unresolved_log, "w", encoding="utf-8") as f:
            for fpath, reason in unresolved:
                f.write(f"{fpath}\t{reason}\n")
        print(f"Unresolved file list written to: {unresolved_log}")

    if args.verify_size and size_mismatches:
        mismatch_log = report_dir / "size_mismatches.txt"
        with open(mismatch_log, "w", encoding="utf-8") as f:
            for fpath, canonical, expected, actual in size_mismatches:
                f.write(f"{fpath}\t{canonical}\texpected={expected}\tactual={actual}\n")
        print(f"Size mismatch list written to: {mismatch_log}")

    if args.dry_run:
        print("\n(dry run — no files were actually renamed/copied)")


if __name__ == "__main__":
    main()