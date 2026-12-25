#!/usr/bin/env python3
"""Checks a network's image file (deploy/networks/<network>.json) and prints it in the form the deploy writes.

A file is one JSON object with exactly two keys: "tag", an image tag of ghcr.io/<owner>/pp-ledger
(X.Y.Z or X.Y.Z-<pre>), and "digest", the sha256 digest of the image that tag names when the file is written.

Usage:
  network_image.py FILE...              check each file; exit 1 naming what is wrong
  network_image.py --print FILE         check one file and print {"tag":...,"digest":...} on one line
  network_image.py --field tag|digest FILE
"""
import json
import re
import sys

TAG = re.compile(r"[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?")
DIGEST = re.compile(r"sha256:[0-9a-f]{64}")


def load(path):
    with open(path, encoding="utf-8") as f:
        value = json.load(f)
    if not isinstance(value, dict) or set(value) != {"tag", "digest"}:
        raise ValueError('must be one object with exactly the keys "tag" and "digest"')
    tag, digest = value["tag"], value["digest"]
    if not isinstance(tag, str) or not TAG.fullmatch(tag):
        raise ValueError(f'"tag" {tag!r} is not X.Y.Z or X.Y.Z-<pre>')
    if not isinstance(digest, str) or not DIGEST.fullmatch(digest):
        raise ValueError(f'"digest" {digest!r} is not sha256:<64 lowercase hex>')
    return {"tag": tag, "digest": digest}


def main(argv):
    mode, field = "check", None
    if argv[:1] == ["--print"]:
        mode, argv = "print", argv[1:]
    elif argv[:1] == ["--field"] and len(argv) >= 2 and argv[1] in ("tag", "digest"):
        mode, field, argv = "field", argv[1], argv[2:]
    if not argv or (mode != "check" and len(argv) != 1):
        print(__doc__, file=sys.stderr)
        return 2
    failed = False
    for path in argv:
        try:
            image = load(path)
        except (OSError, ValueError) as e:  # json.JSONDecodeError is a ValueError
            print(f"{path}: {e}", file=sys.stderr)
            failed = True
            continue
        if mode == "print":
            print(json.dumps(image, separators=(",", ":")))
        elif mode == "field":
            print(image[field])
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
