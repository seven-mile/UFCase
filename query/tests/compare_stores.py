"""Compare assembly definitions and declarations in two UFCase v2 snapshots, read-only."""
from collections import Counter, defaultdict
from contextlib import closing
import hashlib
from itertools import groupby
import json
from pathlib import Path
import sqlite3
import sys


def fingerprint(records):
    # Sort within one document so different enumeration orders are harmless.
    digest = hashlib.sha256()
    for row in sorted(records):
        digest.update(json.dumps(row, ensure_ascii=False).encode("utf-8"))
        digest.update(b"\n")
    return digest.digest()


def inventory(path):
    with closing(sqlite3.connect(Path(path).resolve().as_uri() + "?mode=ro", uri=True)) as db:
        if db.execute("PRAGMA user_version").fetchone() != (2,):
            raise ValueError("expected UFCase database version 2")
        failed, = db.execute("SELECT count(error) FROM document").fetchone()
        if failed:
            raise ValueError(f"{path}: {failed} rejected inputs, inspect issues first")
        docs = dict(db.execute("""
            SELECT d.id,e.identity FROM document d JOIN entity e ON e.id=d.root
            WHERE e.kind='assembly'"""))
        if not docs:
            raise ValueError(f"{path}: no assembly definitions")

        resources = defaultdict(Counter)
        rows = db.execute("SELECT doc,kind,name,location,attributes FROM resource ORDER BY doc,id")
        for doc, items in groupby(rows, lambda row: row[0]):
            if doc in docs:
                resources[docs[doc]][fingerprint(row[1:] for row in items)] += 1

        refs = defaultdict(Counter)
        for source, relation, kind, identity, context in db.execute("""
            SELECT s.identity,r.relation,t.kind,t.identity,r.context FROM ref r
            JOIN entity s ON s.id=r.source JOIN entity t ON t.id=r.target
            WHERE s.kind='assembly'"""):
            refs[source][relation, kind, identity, context] += 1
        return Counter(docs.values()), resources, refs


def compare(left, right):
    a, ar, ae = inventory(left)
    b, br, be = inventory(right)
    common = a.keys() & b.keys()
    return {
        "shared_definitions": len(common),
        "left_only": sorted(a.keys() - b.keys()),
        "right_only": sorted(b.keys() - a.keys()),
        "different_document_counts": sorted(k for k in common if a[k] != b[k]),
        "different_resources": sorted(k for k in common if ar.get(k) != br.get(k)),
        "different_references": sorted(k for k in common if ae.get(k) != be.get(k)),
    }


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: compare_stores.py RAW_DB WCP_DB")
    print(json.dumps(compare(*sys.argv[1:]), indent=2))
