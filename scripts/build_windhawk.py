#!/usr/bin/env python3
"""Assemble the two development sources into the installable Windhawk mod."""
import argparse
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HISTORY = ROOT / "src" / "explorer-persistent-tab-history.cpp"
GROUPS = ROOT / "src" / "explorer-tab-groups.cpp"
OUTPUT = ROOT / "explorer-persistent-tab-history.wh.cpp"

INCLUDES = "// @windhawk-inline group-includes"
IMPLEMENTATION = "// @windhawk-inline group-implementation\n"
SEPARATOR = "\n// @windhawk-module implementation\n"


def assemble(history: str, groups: str) -> str:
    if history.count(INCLUDES) != 1 or history.count(IMPLEMENTATION) != 1:
        raise ValueError("Expected exactly one of each group insertion marker in the history source")
    if groups.count(SEPARATOR) != 1:
        raise ValueError("Expected exactly one group module section separator")
    includes, implementation = groups.split(SEPARATOR)
    if not includes.strip() or not implementation.strip():
        raise ValueError("Both group module sections must be non-empty")
    result = history.replace(INCLUDES, includes, 1).replace(IMPLEMENTATION, implementation, 1)
    if result.count("// ==WindhawkMod==") != 1 or result.count("// ==/WindhawkMod==") != 1:
        raise ValueError("Generated source must contain exactly one Windhawk mod metadata block")
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Fail if the committed mod is out of date")
    args = parser.parse_args()
    try:
        generated = assemble(HISTORY.read_text(encoding="utf-8"), GROUPS.read_text(encoding="utf-8"))
        if args.check:
            if not OUTPUT.exists() or OUTPUT.read_text(encoding="utf-8") != generated:
                parser.exit(1, "Generated mod is out of date. Run scripts/build_windhawk.py.\n")
            print("Generated Windhawk source is up to date.")
        else:
            with OUTPUT.open("w", encoding="utf-8", newline="\n") as output:
                output.write(generated)
            print(f"Wrote {OUTPUT.relative_to(ROOT)}")
    except (OSError, ValueError) as error:
        parser.exit(1, f"Build failed: {error}\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
