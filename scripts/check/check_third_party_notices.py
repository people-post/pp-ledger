#!/usr/bin/env python3
"""THIRD_PARTY_NOTICES.md says what this repository carries (pp-specs cpp-source-layout CS023).

The canonical copy is pp-cpp-common's scripts/check_third_party_notices.py; every repository copies it unchanged (any
path; it finds the repository's root through git). A fix goes to pp-cpp-common first.

  python3 scripts/check_third_party_notices.py

The components are listed in UPSTREAM.json, at the repository's root or in third_party/ (both are read): a JSON
object keyed by an id of the repository's choosing (other fields, such as notes on the import, are ignored):

  "<key>": {
    "name": "FreeType",             # the section's heading (default: the key)
    "version": "2.13.3",            # the version or commit carried (default: "tag")
    "path": "third_party/freetype", # where it sits, a string or a list (default: the key, beside UPSTREAM.json)
    "spdx": "FTL",                  # SPDX id; where the authors offer a choice, the one chosen
    "shipped": true,                # false: used only to build or test, never in a consumer's binary or package
    "licence_files": ["third_party/freetype/LICENSE.TXT"],  # each one's text is in the section, unchanged; "f:3-20"
                                    # quotes lines 3 to 20 of f (a notice that lives in a source file's header)
    "fetched_in": "CMakeLists.txt", # a fetched component: the file, from the repository's root, whose
                                    # FetchContent_Declare fetches it; a list when several files do. It needs no
                                    # path, but may have one when it is vendored as well
    "tag": "v1.14.0"                # a fetched component: its GIT_TAG (or URL), as those files have it
  }

THIRD_PARTY_NOTICES.md has a "## Shipped" and/or a "## Build and test only" part; in it, one "### <name>" section
per component with these lines, then for each licence file a "#### `<file>`" heading and a fenced block holding the
file's text:

  - **Version:** 2.13.3 (tag `VER-2-13-3`)      starts with the entry's version
  - **Source:** https://...
  - **Licence:** `FTL` (FreeType offers FTL or GPL-2.0; pp uses FTL)   the code is the entry's spdx
  - **In this repository:** `third_party/freetype`                     the entry's (first) path, else fetched_in
  - **Changed by pp:** no                                              what pp changed, or where its patches are

The check fails when: a component has no section, or a section no component; a field disagrees with UPSTREAM.json;
a path or licence file is gone; a quoted licence text differs from its file; a shipped, vendored component quotes no
licence file; a folder under third_party/, vendor/ or extern/ is no component's; a third-party FetchContent_Declare
(any repository outside people-post) has no component with its tag, or a fetched component's file no longer fetches
it. A repository that carries none has no UPSTREAM.json and a notices file with no sections.
"""

import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(
    subprocess.run(
        ["git", "rev-parse", "--show-toplevel"],
        cwd=Path(__file__).resolve().parent,
        capture_output=True,
        text=True,
        check=True,
    ).stdout.strip()
)
NOTICES = ROOT / "THIRD_PARTY_NOTICES.md"
GROUPS = {"Shipped": True, "Build and test only": False}
FIELDS = ("Version", "Source", "Licence", "In this repository", "Changed by pp")
FIELD = re.compile(r"^- \*\*(?P<key>[^*]+):\*\* (?P<value>.+)$")
DECLARE = re.compile(r"FetchContent_Declare\s*\(\s*([\w-]+)([^)]*)\)", re.S)
REPOSITORY = re.compile(r"GIT_REPOSITORY\s+(\S+)")
TAG = re.compile(r"GIT_TAG\s+(\S+)")
URL = re.compile(r"\bURL\s+(\S+)")
VENDORED = re.compile(r"^(?:.*/)?(?:third_party|vendor|extern)/[^/]+(?=/)")


def tracked(*patterns):
    out = subprocess.run(["git", "ls-files", *patterns], cwd=ROOT, capture_output=True, text=True, check=True)
    return [line for line in out.stdout.splitlines() if line]


def read_text(path):
    return path.read_bytes().decode("utf-8", errors="replace").replace("\r\n", "\n").rstrip("\n")


LINES = re.compile(r"^(?P<file>.+):(?P<first>\d+)-(?P<last>\d+)$")


def licence_text(spec):
    """A licence_files entry's text, or None when its file is gone: a whole file, or "file:first-last" (1-based)."""
    m = LINES.match(spec)
    path = ROOT / (m["file"] if m else spec)
    if not path.is_file():
        return None
    text = read_text(path)
    if not m:
        return text
    lines = text.split("\n")
    first, last = int(m["first"]), int(m["last"])
    if not 1 <= first <= last <= len(lines):
        return None
    return "\n".join(lines[first - 1 : last]).rstrip("\n")


def components():
    found = {}
    for listing in ("UPSTREAM.json", "third_party/UPSTREAM.json"):
        if (ROOT / listing).is_file():
            base = Path(listing).parent
            for key, entry in json.loads((ROOT / listing).read_text(encoding="utf-8")).items():
                entry = dict(entry)
                entry.setdefault("name", key)
                if "version" not in entry and "tag" in entry:
                    entry["version"] = entry["tag"]
                fetched_in = entry.get("fetched_in") or []
                entry["fetched"] = [fetched_in] if isinstance(fetched_in, str) else list(fetched_in)
                if "path" in entry or not entry["fetched"]:
                    paths = entry.get("path", (base / key).as_posix())
                    entry["paths"] = [paths] if isinstance(paths, str) else list(paths)
                else:
                    entry["paths"] = []
                found[key] = entry
    return found


def fetches():
    """Third-party FetchContent_Declare calls in tracked CMake files: [(name, tag or URL, file)]."""
    out = []
    for path in tracked("*.cmake", "*CMakeLists.txt"):
        if not (ROOT / path).is_file():
            continue
        text = (ROOT / path).read_text(encoding="utf-8", errors="replace")
        for m in DECLARE.finditer(text):
            body = m.group(2)
            repository, tag, url = REPOSITORY.search(body), TAG.search(body), URL.search(body)
            where = repository.group(1) if repository else (url.group(1) if url else "")
            if not where or "people-post" in where or where.startswith("${"):
                continue
            out.append((m.group(1), tag.group(1) if (repository and tag) else where, path))
    return out


def sections(text):
    """{name: {"shipped": bool|None, "fields": {}, "blocks": {file: text}}} and parse errors."""
    out, errors = {}, []
    group, current, name = None, None, None
    lines = text.split("\n")
    i = 0
    while i < len(lines):
        line = lines[i]
        if line.startswith("## "):
            title = line[3:].strip()
            group, current = GROUPS.get(title), None
            if title not in GROUPS:
                errors.append(f"unknown part '## {title}' (the parts: {', '.join('## ' + g for g in GROUPS)})")
        elif line.startswith("### "):
            name = line[4:].strip()
            if group is None:
                errors.append(f"section '{name}' is outside '## Shipped' and '## Build and test only'")
            if name in out:
                errors.append(f"section '{name}' appears twice")
            current = out[name] = {"shipped": group, "fields": {}, "blocks": {}}
        elif current is not None and (m := FIELD.match(line)):
            current["fields"][m["key"]] = m["value"].strip()
        elif current is not None and (m := re.match(r"^#### `([^`]+)`\s*$", line)):
            start = i + 1
            while start < len(lines) and not lines[start].strip():
                start += 1
            fence = re.match(r"^(`{3,}|~{3,})", lines[start]) if start < len(lines) else None
            if not fence:
                errors.append(f"'{name}': '#### `{m[1]}`' is not followed by a fenced block")
            else:
                end = start + 1
                while end < len(lines) and lines[end].rstrip() != fence[1]:
                    end += 1
                current["blocks"][m[1]] = "\n".join(lines[start + 1 : end]).rstrip("\n")
                i = end
        i += 1
    return out, errors


def code(value):
    m = re.match(r"`([^`]+)`", value)
    return m[1] if m else value


def check():
    if not NOTICES.is_file():
        return ["THIRD_PARTY_NOTICES.md is missing at the repository's root (CS023: every repository has one)"]
    comps = components()
    found, errors = sections(read_text(NOTICES))

    by_name = {}
    for key, entry in comps.items():
        for field in ("version", "spdx", "shipped"):
            if field not in entry:
                errors.append(f"UPSTREAM.json '{key}' has no '{field}'")
        if entry["name"] in by_name:
            errors.append(f"UPSTREAM.json names '{entry['name']}' twice")
        by_name[entry["name"]] = (key, entry)

    for name in found:
        if name not in by_name:
            errors.append(f"section '{name}' is no component in UPSTREAM.json (gone, or renamed?)")

    for name, (key, entry) in by_name.items():
        section = found.get(name)
        if section is None:
            errors.append(f"UPSTREAM.json '{key}' has no section '### {name}'")
            continue
        if section["shipped"] is not None and section["shipped"] != bool(entry.get("shipped")):
            errors.append(f"'{name}' belongs under '## {'Shipped' if entry.get('shipped') else 'Build and test only'}'")
        fields = section["fields"]
        for field in FIELDS:
            if field not in fields:
                errors.append(f"'{name}' has no '- **{field}:**' line")
        version = str(entry.get("version", ""))
        if "Version" in fields and not code(fields["Version"]).startswith(version):
            errors.append(f"'{name}': the notices say version {fields['Version']!r}, UPSTREAM.json {version!r}")
        if "Licence" in fields and code(fields["Licence"]) != entry.get("spdx"):
            errors.append(f"'{name}': the notices say licence {fields['Licence']!r}, UPSTREAM.json {entry.get('spdx')!r}")
        where = (entry["paths"] or entry["fetched"] or [""])[0]
        if "In this repository" in fields and code(fields["In this repository"]) != where:
            errors.append(f"'{name}': the notices say it sits at {fields['In this repository']!r}, UPSTREAM.json {where!r}")
        for fetched_in in entry["fetched"]:
            pin = ROOT / fetched_in
            tag = str(entry.get("tag", version))
            if not pin.is_file() or tag not in pin.read_text(encoding="utf-8", errors="replace"):
                errors.append(f"'{name}': {fetched_in} no longer fetches {tag!r}")
        for path in entry["paths"]:
            if not (ROOT / path).exists():
                errors.append(f"'{name}': {path} is gone")
        files = entry.get("licence_files", [])
        if entry.get("shipped") and entry["paths"] and not files:
            errors.append(f"UPSTREAM.json '{key}' is shipped but lists no licence_files")
        if entry.get("shipped") and not entry["paths"] and not section["blocks"]:
            errors.append(f"'{name}' is shipped but quotes no licence text")
        for file in files:
            wanted = licence_text(file)
            if wanted is None:
                errors.append(f"'{name}': licence file {file} is gone (or has fewer lines)")
            elif file not in section["blocks"]:
                errors.append(f"'{name}' lacks the text of {file} ('#### `{file}`' and a fenced block)")
            elif section["blocks"][file] != wanted:
                errors.append(f"'{name}': the quoted {file} differs from the file (quote it unchanged)")
        for file in section["blocks"]:
            if files and file not in files:
                errors.append(f"'{name}' quotes {file}, which is not in UPSTREAM.json's licence_files")

    covered = [Path(p) for e in comps.values() for p in e["paths"]]
    for folder in sorted({m.group(0) for p in tracked() if (m := VENDORED.match(p))}):
        rel = Path(folder)
        if not any(rel == p or p in rel.parents or rel in p.parents for p in covered):
            errors.append(f"{folder}/ is vendored, but no UPSTREAM.json component covers it")

    fetched = {(f, str(e.get("tag", e.get("version")))) for e in comps.values() for f in e["fetched"]}
    for name, tag, path in fetches():
        if (path, tag) not in fetched:
            errors.append(f"{path} fetches {name} at {tag}: no UPSTREAM.json component with that fetched_in and tag")
    return errors


def main():
    errors = check()
    for e in errors:
        print(f"third-party notices: {e}", file=sys.stderr)
    if errors:
        print("(pp-specs cpp-source-layout CS023; the format is in this script's docstring)", file=sys.stderr)
        return 1
    print(f"third-party notices: ok ({len(components())} components)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
