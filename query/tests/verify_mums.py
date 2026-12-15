"""Check a trusted, real servicing package directory against an independent XML reader."""
from collections import Counter
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

NS = "{urn:schemas-microsoft-com:asm.v3}"
PATHS = {
    "parent": ("parent", "package"),
    "update/package": ("package", "package"),
    "update/component": ("component", "assembly"),
    "update/driver": ("driver", "assembly"),
    "update/applicable/updateComponent": ("applicable", "assembly"),
    "declareCapability/capability": ("declares_capability", "capability"),
    "update/capability": ("updates_capability", "capability"),
}


def identity(attrs):
    return tuple(sorted(attrs.items()))


def declarations(folder):
    for path in folder.rglob("*"):
        if path.is_symlink() or not path.is_file() or path.suffix.lower() != ".mum":
            continue
        root = ET.parse(path).getroot()
        package = root.find(NS + "package")
        source = identity(root.find(NS + "assemblyIdentity").attrib)
        for pattern, (relation, kind) in PATHS.items():
            xpath = "/".join(NS + part for part in pattern.split("/"))
            if relation == "parent":
                xpath = ".//" + xpath
            element = "capabilityIdentity" if kind == "capability" else "assemblyIdentity"
            for target in package.findall(xpath + "/" + NS + element):
                yield (path.relative_to(folder).as_posix(), source, relation, kind,
                       identity(target.attrib))


def verify(exe, folder, snapshot):
    def run(*args):
        return json.loads(subprocess.check_output([exe, *map(str, args), "--json"]))

    summary = run("import", folder, "--out", snapshot)
    print(summary)
    expected = Counter(declarations(folder))
    with sqlite3.connect(snapshot.as_uri() + "?mode=ro", uri=True) as db:
        actual = Counter(
            (path, identity(json.loads(source)), relation, kind, identity(json.loads(target)))
            for path, source, relation, kind, target in db.execute("""
            SELECT r.path,a.identity,r.relation,b.kind,b.identity FROM ref r
            JOIN entity a ON r.source=a.id JOIN entity b ON r.target=b.id"""))
        if not expected or expected != actual:
            raise AssertionError(((expected - actual).most_common(1), (actual - expected).most_common(1)))
        samples = db.execute("SELECT relation,min(id) FROM ref GROUP BY relation").fetchall()
        for relation, rid in samples:
            src, dst = db.execute("SELECT source,target FROM ref WHERE id=?", (rid,)).fetchone()
            results = []
            for node, flag in [(src, "--out"), (dst, "--in")]:
                rows = run("--snapshot", snapshot, "refs", node, flag)["rows"]
                results.append(next(row for row in rows if row["id"] == rid))
            if results[0] != results[1]:
                raise AssertionError(results)
            print(relation, src, "->", dst, results[0]["path"], results[0]["line"])
    db.close()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        verify(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(temp) / "check.db")
