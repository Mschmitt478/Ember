# SPDX-License-Identifier: MPL-2.0
"""Read-only DBC fixture preflight for Ember's local Fusion lab."""
import argparse
import re
import sys
from pathlib import Path


SERVICES = ("login", "realm", "character", "world")
REPO = Path(__file__).resolve().parents[2]


def required_tables(source_root, services=SERVICES):
    """Use the same startup table declarations as the four Ember services."""
    required = set()
    for service in services:
        header = source_root / "src" / service / "DBCRequired.h"
        source = header.read_text(encoding="utf-8")
        source = re.sub(r"/\*.*?\*/|//[^\n]*", "", source, flags=re.S)
        match = re.search(
            r"std::array\s*<\s*std::string_view\s*,\s*(\d+)\s*>"
            r"\s+dbcs_required\s*\{([^}]+)\}\s*;", source
        )
        if not match:
            raise ValueError(f"unrecognized table declaration: {header}")
        entries = [item.strip() for item in match[2].split(",") if item.strip()]
        if len(entries) != int(match[1]) or not all(
            re.fullmatch(r'"[A-Za-z][A-Za-z0-9_]*"', item) for item in entries
        ):
            raise ValueError(f"unrecognized table list: {header}")
        required.update(item[1:-1] for item in entries)
    return sorted(required)


def check_fixtures(directory, tables):
    """Validate names and basic WDBC framing, not table contents or provenance."""
    errors = []
    for table in tables:
        path = directory / f"{table}.dbc"
        try:
            if not path.is_file():
                errors.append(f"{path.name}: missing or not a regular file")
                continue
            with path.open("rb") as source:
                header = source.read(20)
            if len(header) != 20 or header[:4] != b"WDBC":
                errors.append(f"{path.name}: not a complete WDBC header")
        except OSError:
            errors.append(f"{path.name}: unreadable")
    return errors


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dbc-dir", type=Path, required=True, help="local Ember DBC fixture directory")
    args = parser.parse_args(argv)
    if not args.dbc_dir.is_dir():
        print("DBC fixture directory is missing or is not a directory", file=sys.stderr)
        return 2
    try:
        tables = required_tables(REPO)
    except (OSError, ValueError) as exc:
        print(f"Cannot determine startup requirements: {exc}", file=sys.stderr)
        return 2
    errors = check_fixtures(args.dbc_dir, tables)
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print(f"Preflight OK: {len(tables)} required DBC headers found. Fusion startup not tested.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
