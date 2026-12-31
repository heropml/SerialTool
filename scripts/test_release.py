"""Offline contract tests. Never contact a release service or read credentials."""
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import release as r


class Staging(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.source = self.root / "ci"
        self.out = self.root / "stage"
        self.sha = "1" * 40
        network = patch.object(r.request, "urlopen", side_effect=AssertionError("network"))
        network.start()
        self.addCleanup(network.stop)
        pins = (r.ROOT / "constraints-runtime.txt").read_text("utf8").splitlines()
        versions = dict(line.split("==") for line in pins if "==" in line and not line.startswith("#"))
        for system, (suffix, name, arch) in r.FILES.items():
            folder = self.source / system
            folder.mkdir(parents=True)
            item = folder / name
            item.write_bytes({"Windows": b"MZ" + bytes(620), "Linux": b"#!" + bytes(1100),
                              "Darwin": bytes(150) + b"koly" + bytes(508)}[system])
            record = dict(system=system, filename=name, arch=arch, commit=self.sha, dirty=False,
                          version=r.VERSION, channel="commtool-qt6-internal", runtime=dict(packages=versions),
                          size=item.stat().st_size, sha256=r.digest(item))
            (folder / "candidate.json").write_text(json.dumps(record), "utf8")
            (folder / "rehearsal.json").write_text(json.dumps(
                dict(sha256=record["sha256"], passed=["rollback", "loop://", "runtime", "eight-profiles", "installed-smoke"])), "utf8")

    def test_summary(self):
        heading = "# " + r.TITLE
        for bad in (heading, heading + "\n\n## heading", "# old\n\n" + r.TITLE, heading + "\n\n- list"):
            with self.assertRaises(ValueError):
                r.release_summary(bad)
        self.assertEqual(r.release_summary(heading + "\n\nPlain\ntext\n\n## Changes"), "Plain text")

    def test_installation_guard(self):
        (self.source / "Darwin/rehearsal.json").write_text(json.dumps(
            dict(passed=["rollback", "loop://", "runtime", "eight-profiles"])), "utf8")
        r.prepare(self.source, self.out)
        with self.assertRaisesRegex(ValueError, "Missing installed"):
            r.publish(self.out, r.TAG)

    def test_offline(self):
        manifest = r.prepare(self.source, self.out)
        for system, (suffix, name, _) in r.FILES.items():
            self.assertEqual(manifest["sha256" + suffix], r.digest(self.out / name))
            self.assertEqual(manifest["size" + suffix], (self.out / name).stat().st_size)
            self.assertEqual(manifest["url" + suffix], r.asset_url("github" if suffix else "gitee", name))
        with self.assertRaises(FileExistsError):
            r.prepare(self.source, self.out)
        with self.assertRaises(ValueError):
            r.publish(self.out, "wrong")

    def test_incomplete(self):
        path = self.source / "Windows/candidate.json"
        record = json.loads(path.read_text("utf8"))
        for change in (dict(commit="2"*40), dict(dirty=True), dict(arch="arm64"), dict(filename="../demo"),
                       dict(runtime=dict(packages={})), dict(sha256="0"*64), dict(size=0)):
            with self.subTest(change=change), self.assertRaises(ValueError):
                path.write_text(json.dumps({**record, **change}), "utf8")
                r.prepare(self.source, self.out)
        path.unlink()
        with self.assertRaises(ValueError):
            r.prepare(self.source, self.out)
        self.assertFalse(self.out.exists())

    def test_size_policy(self):
        with patch.object(r, "LIMIT", 1000):
            r.prepare(self.source, self.out)
        plan = json.loads((self.out / "plan.json").read_text("utf8"))
        self.assertEqual(len(plan["gitee"]), 2)
        self.assertEqual(len(plan["github"]), 3)
        self.assertIn(r.FILES["Linux"][1], (self.out / "notes.md").read_text("utf8"))
        with patch.object(r, "LIMIT", 600), self.assertRaises(ValueError):
            r.prepare(self.source, self.root / "small")

    def test_rehearsal(self):
        (self.source / "Darwin/rehearsal.json").write_text('{"passed":["runtime"]}', "utf8")
        with self.assertRaises(ValueError):
            r.prepare(self.source, self.out)

    def test_staged_change(self):
        r.prepare(self.source, self.out)
        (self.out / r.FILES["Darwin"][1]).write_bytes(b"changed")
        with patch.object(r, "run", side_effect=AssertionError("unexpected git command")):
            with self.assertRaisesRegex(ValueError, "Staged asset changed"):
                r.publish(self.out, r.TAG)

    def test_mock_dual_release(self):
        r.prepare(self.source, self.out)
        notes = (self.out / "notes.md").read_text("utf8").strip()
        refs = self.sha + " refs/heads/CommTool\n" + self.sha + " refs/tags/" + r.TAG
        with patch.object(r, "run", side_effect=[self.sha, "", "CommTool", self.sha, refs, refs,
                                                "[]", ""]) as cli, patch.object(r, "gitee",
                side_effect=[None, dict(id=1, name=r.TITLE, body=notes), [], {}, {}, {}]) as mirror, \
                patch.object(r, "remote_ok", return_value=True) as verify:
            r.publish(self.out, r.TAG)
        self.assertEqual(verify.call_count, 6)
        self.assertEqual(cli.call_args.args[:3], ("gh", "release", "create"))
        self.assertEqual(mirror.call_args_list[1].args[1]["body"], notes)

    def test_guides(self):
        for name in ("USAGE.md", "使用说明.md", "使用說明.md"):
            guide = (r.ROOT / "docs" / name).read_text("utf8")
            self.assertIn("## " + r.TITLE, guide)
            self.assertIn("config-v3", guide)
            self.assertEqual(sum(s.startswith("## ") and " v" in s and "." in s and
                                 any(c.isdigit() for c in s.split(" v")[-1][:1])
                                 for s in guide.splitlines()), 5)
            for _, file, _ in r.FILES.values():
                self.assertIn(file, guide)


if __name__ == "__main__":
    unittest.main()
