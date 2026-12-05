#!/usr/bin/env python3
"""UNIVERSAL PROJECT LOADING: what changed in the other apps since this app's rules were checked against them.

  tools/universal-drift.py                 each app of src/services/universal/upstreams.tsv: the commits after its pin
                                           that touch the watched paths, and their diff summary
  tools/universal-drift.py --fetch         fetch each remote first (a missing one is added fetch-only, push disabled)
  tools/universal-drift.py --app NAME      only that app (repeatable)
  tools/universal-drift.py --diff          the whole diff of the watched paths, not only its summary
  tools/universal-drift.py --bump NAME     move NAME's pin to its ref's commit (after the rules were updated and tested)
  tools/universal-drift.py --check         the table's format only: no git, for the tests

An app whose source is "env VARIABLE" is read from the checkout that variable names; without it the app is skipped.
Exit status: 0 nothing changed, 1 a watched path changed (or a ref is missing), 2 the table or git failed.
"""
import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FACILITY = ROOT / "src" / "services" / "universal"
TABLE = FACILITY / "upstreams.tsv"
COLUMNS = ("app", "rules", "source", "ref", "pin", "watched")
FULL_HASH = re.compile(r"^[0-9a-f]{40}$")


class TableError(Exception):
    pass


def read_table():
    rows = []
    for number, line in enumerate(TABLE.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        cells = line.split("\t")
        if len(cells) != len(COLUMNS):
            raise TableError(f"{TABLE.name}:{number}: {len(cells)} columns, expected {len(COLUMNS)} ({', '.join(COLUMNS)})")
        row = dict(zip(COLUMNS, cells))
        row["line"] = number
        row["rules"] = row["rules"].split()
        row["watched"] = row["watched"].split()
        row["source"] = row["source"].split()
        rows.append(row)
    return rows


def check_row(row):
    where = f"{TABLE.name}:{row['line']} ({row['app']})"
    problems = []
    if not FULL_HASH.match(row["pin"]):
        problems.append(f"{where}: the pin is not a full commit id")
    kind = row["source"][0] if row["source"] else ""
    if not ((kind == "remote" and len(row["source"]) == 3 and row["source"][2].startswith("https://"))
            or (kind == "env" and len(row["source"]) == 2 and re.match(r"^[A-Z][A-Z0-9_]*$", row["source"][1]))):
        problems.append(f"{where}: the source is neither 'remote NAME https://URL' nor 'env VARIABLE'")
    if kind == "remote" and not row["ref"].startswith(row["source"][1] + "/"):
        problems.append(f"{where}: the ref is not a branch of remote {row['source'][1]}")
    if not row["rules"]:
        problems.append(f"{where}: no rules file")
    for rule in row["rules"]:
        if not (FACILITY / rule).is_file():
            problems.append(f"{where}: rules file {rule} is not in src/services/universal")
    if not row["watched"]:
        problems.append(f"{where}: nothing watched")
    for path in row["watched"]:
        if path.startswith("/") or ".." in Path(path).parts:
            problems.append(f"{where}: watched path {path} is not relative to the other app's root")
    return problems


def git(repo, *args, check=True):
    done = subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True)
    if check and done.returncode != 0:
        raise subprocess.CalledProcessError(done.returncode, done.args, done.stdout, done.stderr)
    return done


def repository_of(row):
    """The checkout to run git in, or None (with why) when the app cannot be read here."""
    kind = row["source"][0]
    if kind == "remote":
        return ROOT, None
    variable = row["source"][1]
    value = os.environ.get(variable, "")
    if not value:
        return None, f"skipped: {variable} names no checkout"
    path = Path(value).expanduser()
    if git(path, "rev-parse", "--git-dir", check=False).returncode != 0:
        return None, f"skipped: {variable} ({path}) is not a git checkout"
    return path, None


def ensure_remote(row):
    name, url = row["source"][1], row["source"][2]
    if git(ROOT, "remote", "get-url", name, check=False).returncode != 0:
        git(ROOT, "remote", "add", "-t", "main", "--no-tags", name, url)
        git(ROOT, "remote", "set-url", "--push", name, f"disabled://{name}")
        print(f"  added remote {name} (fetch only, push disabled)")
    git(ROOT, "fetch", "--no-tags", name)


def report(row, args):
    print(f"{row['app']}  (rules: {', '.join(row['rules'])})")
    repo, why = repository_of(row)
    if repo is None:
        print(f"  {why}")
        return 0
    if args.fetch and row["source"][0] == "remote":
        ensure_remote(row)
    ref = git(repo, "rev-parse", "--verify", "--quiet", row["ref"] + "^{commit}", check=False).stdout.strip()
    if not ref:
        hint = " (run with --fetch)" if row["source"][0] == "remote" else ""
        print(f"  {row['ref']} is not here{hint}")
        return 1
    if git(repo, "cat-file", "-e", row["pin"] + "^{commit}", check=False).returncode != 0:
        print(f"  the pin {row['pin'][:8]} is not in this checkout (fetch it, or the history was rewritten)")
        return 1
    span = f"{row['pin']}..{ref}"
    commits = git(repo, "log", "--oneline", "--no-decorate", span, "--", *row["watched"]).stdout.strip()
    behind = git(repo, "rev-list", "--count", span).stdout.strip()
    if not commits:
        print(f"  no change in the watched paths since {row['pin'][:8]} ({row['ref']} {ref[:8]}, {behind} commits later)")
        return 0
    print(f"  CHANGED since {row['pin'][:8]}: {row['ref']} is {ref[:8]}, "
          f"{len(commits.splitlines())} of {behind} commits touch the watched paths")
    for line in commits.splitlines():
        print(f"    {line}")
    diff = git(repo, "diff", "--stat" if not args.diff else "--patch", span, "--", *row["watched"]).stdout
    for line in diff.rstrip().splitlines():
        print(f"    {line}")
    return 1


def bump(rows, name):
    row = next((r for r in rows if r["app"] == name), None)
    if row is None:
        raise TableError(f"no app {name} in {TABLE.name}")
    repo, why = repository_of(row)
    if repo is None:
        raise TableError(f"{name}: {why}")
    ref = git(repo, "rev-parse", "--verify", row["ref"] + "^{commit}").stdout.strip()
    lines = TABLE.read_text(encoding="utf-8").splitlines(keepends=True)
    cells = lines[row["line"] - 1].rstrip("\n").split("\t")
    old = cells[COLUMNS.index("pin")]
    cells[COLUMNS.index("pin")] = ref
    lines[row["line"] - 1] = "\t".join(cells) + "\n"
    TABLE.write_text("".join(lines), encoding="utf-8")
    print(f"{name}: pin {old[:8]} -> {ref[:8]}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--fetch", action="store_true")
    parser.add_argument("--app", action="append", default=[])
    parser.add_argument("--diff", action="store_true")
    parser.add_argument("--bump", metavar="NAME")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    try:
        rows = read_table()
        problems = [p for row in rows for p in check_row(row)]
        names = [r["app"] for r in rows]
        problems += [f"{TABLE.name}: {n} is listed twice" for n in sorted(set(names)) if names.count(n) > 1]
        if problems:
            raise TableError("\n".join(problems))
        if args.check:
            print(f"universal upstreams: {len(rows)} apps, table well formed")
            return 0
        if args.bump:
            bump(rows, args.bump)
            return 0
        unknown = [a for a in args.app if a not in names]
        if unknown:
            raise TableError(f"no app {', '.join(unknown)} in {TABLE.name}")
        status = 0
        for row in rows:
            if args.app and row["app"] not in args.app:
                continue
            status = max(status, report(row, args))
        return status
    except TableError as e:
        print(e, file=sys.stderr)
        return 2
    except subprocess.CalledProcessError as e:
        print(f"git failed: {' '.join(e.cmd)}\n{e.stderr.strip()}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
