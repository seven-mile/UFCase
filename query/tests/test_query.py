"""CLI integration tests. No admin privileges, Windows image or third-party Python modules."""
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

EXE = Path(sys.argv.pop(1)).resolve()
ASM = "urn:schemas-microsoft-com:asm.v3"


def cli(*args, code=0):
    p = subprocess.run([EXE, *map(str, args), "--json"], capture_output=True, timeout=30)
    if p.returncode != code:
        raise AssertionError((p.args, p.returncode, p.stderr, p.stdout[:500]))
    if code == 1:
        assert not p.stdout and p.stderr
        return
    result = json.loads(p.stdout)
    assert result["schema_version"] == 1
    return result


def mum(name, body):
    return (f'<assembly xmlns="{ASM}"><assemblyIdentity name="{name}" version="1"/>'
            f'<package>{body}</package></assembly>')


class QueryTest(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name) / "离线 image"
        self.root.mkdir()
        self.db = self.root / "快照.db"

    def write(self, path, text):
        f = self.root / path
        f.parent.mkdir(exist_ok=True)
        f.write_text(text, encoding="utf-8")
        return f

    def rows(self, *args):
        return cli("--snapshot", self.db, *args)["rows"]

    def test_cycle_and_parents(self):
        self.write("a.mum", mum("A", """
          <parent><assemblyIdentity name="A" version="1"/>
            <parent buildCompare="EQ"><assemblyIdentity version="1" name="B"/></parent>
          </parent><parent><assemblyIdentity name="C"/></parent>"""))
        self.write("sub/b.MUM", mum("B", """
          <update><package><assemblyIdentity name="A" version="1"/></package></update>"""))
        stats = cli("import", self.root, "--out", self.db)
        self.assertEqual((stats["imported"], stats["references"], stats["entities"]), (2, 4, 3))
        a, = self.rows("find", "a", "--kind", "package")
        b, = self.rows("find", "B")
        self.assertTrue(b["defined"])
        self.assertFalse(self.rows("find", "C")[0]["defined"])
        first = self.rows("refs", a["id"])
        self.assertEqual(len(first), 3)
        self.assertEqual(first[0]["source"], first[0]["target"])
        incoming, = self.rows("refs", b["id"], "--in")
        self.assertEqual(incoming, first[1])
        self.assertEqual(incoming["context"][-1]["attrs"]["buildCompare"], "EQ")
        self.assertIn("/parent[1]/parent[1]", incoming["locator"])
        for direction in ["--in", "--out"]:
            result = self.rows("refs", a["id"], direction, "--depth", 64)
            self.assertEqual([r["depth"] for r in result],
                             [1, 1, 2] if direction == "--in" else [1, 1, 1, 2])
            self.assertEqual(len(result), len({r["id"] for r in result}))
        with sqlite3.connect(self.db) as db:
            self.assertEqual(db.execute("PRAGMA integrity_check").fetchone(), ("ok",))
            self.assertFalse(db.execute("PRAGMA foreign_key_check").fetchall())
        db.close()

    def test_relations_and_evidence(self):
        path = self.write("u.mum", mum("X", """
          <declareCapability><capability><capabilityIdentity name="X"/></capability></declareCapability>
          <update name="one &amp; two">
            <component><assemblyIdentity name="X" version="1"/></component>
            <driver><assemblyIdentity version="1" name="X"/></driver>
            <component><assemblyIdentity name="X" version="2"/></component>
            <applicable><updateComponent><assemblyIdentity name="X" version="1"/></updateComponent></applicable>
            <capability><capabilityIdentity name="X"/></capability>
            <component xmlns="urn:foreign"><assemblyIdentity name="ignore"/></component>
          </update>"""))
        stats = cli("import", path, "--out", self.db)
        self.assertEqual(stats["references"], 6)
        self.assertEqual(len(self.rows("find", "X")), 4)
        self.assertFalse(self.rows("find", "ignore"))
        x, y = self.rows("find", "X", "--kind", "assembly")
        self.assertNotEqual(x["identity"]["version"], y["identity"]["version"])
        incoming = self.rows("refs", x["id"], "--in")
        self.assertEqual([r["relation"] for r in incoming], ["component", "driver", "applicable"])
        self.assertEqual(incoming[0]["context"][-1]["attrs"]["name"], "one & two")
        self.assertEqual(incoming[0]["line"], 4)
        cap, = self.rows("find", "X", "--kind", "capability")
        self.assertEqual([r["relation"] for r in self.rows("refs", cap["id"], "--in")],
                         ["declares_capability", "updates_capability"])

    def test_rejected_files_are_isolated(self):
        self.write("bad.mum", mum("ghost", '<parent><assemblyIdentity name="P"/></parent>')[:-3])
        self.write("doctype.mum", '<!DOCTYPE assembly [<!ENTITY x "evil">]>'+mum("&x;", ""))
        self.write("unknown.mum", mum("X", '<unknown><assemblyIdentity name="P"/></unknown>'))
        self.write("wrong.mum", "<assembly/>")
        self.write("good.mum", f'<m:assembly xmlns:m="{ASM}"><m:assemblyIdentity name="a&quot;b"/>'
                   '<m:package/></m:assembly>')
        stats = cli("import", self.root, "--out", self.db, code=2)
        self.assertEqual((stats["failed"], stats["entities"], stats["references"]), (4, 1, 0))
        self.assertEqual(len(self.rows("issues")), 4)
        self.assertFalse(self.rows("find", "ghost"))
        self.assertEqual(self.rows("show", 1)[0]["name"], 'a"b')
        self.assertEqual(cli("--snapshot", self.db, "stats"), stats)

    def test_cursor_and_utf16(self):
        (self.root / "a.mum").write_bytes(mum("A", "").encode("utf-16"))
        self.write("b.mum", mum("B", '<update><component><assemblyIdentity name="C"/></component></update>'))
        cli("import", self.root, "--out", self.db)
        a, = self.rows("list", "--limit", 1)
        b, = self.rows("list", "--after", a["id"], "--kind", "package")
        self.assertEqual((a["name"], b["name"]), ("A", "B"))
        self.assertFalse(self.rows("list", "--after", b["id"], "--kind", "package"))
        cli("--snapshot", self.db, "list", "--limit", 1001, code=1)

    def test_errors_and_read_only(self):
        cli("import", self.root, "--out", self.db, code=1)
        cli("--snapshot", self.db, "stats", code=1)
        self.assertFalse(self.db.exists())
        self.write("one.mum", mum("one", ""))
        cli("import", self.root, "--out", self.db)
        original = self.db.read_bytes()
        cli("import", self.root, "--out", self.db, code=1)
        for args in [("refs", 1, "--depth", 0), ("refs", 1, "--depth", 65),
                     ("refs", 1, "--in", "--out"), ("show", 999), ("show", "1a")]:
            cli("--snapshot", self.db, *args, code=1)
        self.assertFalse(self.rows("find", "' OR 1=1 --"))
        self.assertEqual(self.db.read_bytes(), original)
        self.db.write_bytes(b"not a database")
        cli("--snapshot", self.db, "stats", code=1)


if __name__ == "__main__":
    unittest.main()
