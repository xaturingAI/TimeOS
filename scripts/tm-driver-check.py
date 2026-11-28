#!/usr/bin/env python3
# PROJECT:  TimeOS
# LICENSE:  GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:  Check whether a vendor Windows driver (.sys) can load on TimeOS:
#           compare its imports with the exports of the TimeOS kernel
#           modules in a build tree and list what is missing.
#
# Usage: scripts/tm-driver-check.py [--build DIR] [--verbose] DRIVER.sys ...
#
# The driver files are only read, never run. Vendor drivers are the user's own
# downloads; do not commit them to this repository.
import argparse
import os
import re
import sys

try:
    import pefile
except ImportError:
    sys.exit("tm-driver-check: needs the Python 'pefile' module (pip install pefile)")

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
DEFAULT_BUILD = os.path.join(ROOT, "output-Clang-amd64-debug")
APISET_TABLE = os.path.join(ROOT, "sdk", "lib", "apisets", "apisets.table.c")
# Kernel-mode import names that map onto another file name in the image.
ALIASES = {"ntoskrnl.exe": ["ntoskrnl.exe", "ntkrnlmp.exe"]}


def load_apisets():
    """API set table entries usable on a Windows 10 personality, in table order:
    list of (lower-case name without .dll, host DLL)."""
    entries = []
    pat = re.compile(r'L"((?:api|ext)-[^"]+)"\),\s*RTL_CONSTANT_STRING\(L"([^"]*)"\),\s*([A-Z0-9_| ]+)', re.I)
    with open(APISET_TABLE, encoding="utf-8", errors="replace") as f:
        for name, host, flags in pat.findall(f.read()):
            if "APISET_WIN10" in flags:
                entries.append((name.lower(), host.lower()))
    return entries


def _contract(name):
    base, _, minor = name.rpartition("-")
    return base if minor.isdigit() and base else None


def resolve_apiset(dll, apisets):
    """Same order as ApiSetResolveToHost in sdk/lib/apisets/apisets.c: the exact
    name first, then the first entry of the same contract (any minor version)."""
    name = dll[:-4] if dll.endswith(".dll") else dll
    if not name.startswith(("api-", "ext-")):
        return None
    for n, host in apisets:
        if n == name:
            return host or None
    contract = _contract(name)
    for n, host in apisets:
        if contract and _contract(n) == contract:
            return host or None
    return None


def machine_of(path):
    pe = pefile.PE(path, fast_load=True)
    return pe.FILE_HEADER.Machine


def find_modules(build):
    """Map lower-case file name -> list of paths for every PE module in the build tree."""
    found = {}
    for root, dirs, files in os.walk(build):
        # symbols/ holds the debug-info copies; their import tables don't parse.
        dirs[:] = sorted(d for d in dirs if d != "symbols")
        for f in files:
            low = f.lower()
            if low.endswith((".sys", ".dll", ".exe")):
                found.setdefault(low, []).append(os.path.join(root, f))
    return found


def pick_module(modules, names, machine):
    """First copy of any of these names built for the driver's CPU type."""
    for n in names:
        for path in modules.get(n, []):
            try:
                if machine_of(path) == machine:
                    return path
            except pefile.PEFormatError:
                continue
    return None


def exports_of(path, cache={}):
    if path in cache:
        return cache[path]
    names, ordinals = set(), set()
    pe = pefile.PE(path, fast_load=True)
    pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXPORT"]])
    export_dir = getattr(pe, "DIRECTORY_ENTRY_EXPORT", None)
    for e in export_dir.symbols if export_dir else []:
        if e.name:
            names.add(e.name.decode(errors="replace"))
        ordinals.add(e.ordinal)
    cache[path] = (names, ordinals)
    return cache[path]


def imports_of(path):
    pe = pefile.PE(path, fast_load=True)
    pe.parse_data_directories(directories=[
        pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"],
        pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT"]])
    result = {}
    for attr in ("DIRECTORY_ENTRY_IMPORT", "DIRECTORY_ENTRY_DELAY_IMPORT"):
        for entry in getattr(pe, attr, []):
            dll = entry.dll.decode(errors="replace").lower()
            syms = result.setdefault(dll, [])
            for imp in entry.imports:
                syms.append(imp.name.decode(errors="replace") if imp.name else imp.ordinal)
    return pe.FILE_HEADER.Machine, result


def check(driver, modules, apisets, verbose):
    machine, imports = imports_of(driver)
    total = missing_total = 0
    print(f"== {os.path.basename(driver)} ({pefile.MACHINE_TYPE.get(machine, hex(machine))})")
    for dll in sorted(imports):
        syms = imports[dll]
        total += len(syms)
        host = resolve_apiset(dll, apisets)
        target = host or dll
        label = f"{dll} -> {host}" if host else dll
        path = pick_module(modules, ALIASES.get(target, [target]), machine)
        if path is None:
            missing_total += len(syms)
            why = "API SET NOT IN TABLE" if dll.startswith(("api-", "ext-")) and not host else "MODULE MISSING"
            print(f"  {label}: {why} ({len(syms)} imports)")
            if verbose:
                for s in syms:
                    print(f"      {s}")
            continue
        names, ordinals = exports_of(path)
        missing = [s for s in syms if (s not in ordinals if isinstance(s, int) else s not in names)]
        missing_total += len(missing)
        print(f"  {label}: {len(syms) - len(missing)}/{len(syms)} present")
        for s in missing:
            print(f"      missing: {s}")
    ok = total - missing_total
    print(f"  total: {ok}/{total} imports resolved"
          + ("  -> would link" if missing_total == 0 else f"  -> {missing_total} missing, would not load"))
    return missing_total == 0


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--build", default=DEFAULT_BUILD, help="TimeOS build tree (default: %(default)s)")
    ap.add_argument("--verbose", action="store_true", help="list every import of a missing module")
    ap.add_argument("drivers", nargs="+")
    args = ap.parse_args()
    if not os.path.isdir(args.build):
        sys.exit(f"tm-driver-check: no build tree at {args.build}")
    modules = find_modules(args.build)
    apisets = load_apisets()
    all_ok = True
    for d in args.drivers:
        try:
            all_ok &= check(d, modules, apisets, args.verbose)
        except (OSError, pefile.PEFormatError) as e:
            print(f"== {d}: cannot read: {e}")
            all_ok = False
    print("\nNote: resolving every import is necessary, not sufficient. The driver can "
          "still fail on behavior (registry, PnP, WDDM callbacks); boot-test it.")
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
