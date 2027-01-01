"""Stage a verified three-platform CommTool release. Offline unless explicitly publishing."""
from __future__ import annotations
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from urllib import error, parse, request
import uuid

ROOT = Path(__file__).resolve().parents[1]
REPO = "heropml/SerialTool"
VERSION = json.loads((ROOT / "native/resources/catalog.json").read_text("utf8"))["version"]
if not re.fullmatch(r"\d+\.\d+\.\d+", VERSION):
    raise ValueError("Invalid release version")
TAG = f"comm-v{VERSION}"
TITLE = f"CommTool v{VERSION}"
FILES = {
    "Windows": ("", f"CommTool_Setup_v{VERSION}.exe", "x86_64"),
    "Darwin": ("_mac", f"CommTool_v{VERSION}.dmg", "arm64"),
    "Linux": ("_linux", f"CommTool_Setup_v{VERSION}_linux_x86_64.run", "x86_64"),
}
LIMIT = 100 * 1024 * 1024


def require(ok, why):
    if not ok:
        raise ValueError(why)


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def asset_url(site, name):
    return f"https://{site}.com/{REPO}/releases/download/{TAG}/{name}"


def prepare(source, out):
    """Validate file identities, SHA-256, runtime imports, rollback and common source revision."""
    files, revisions = {}, set()
    notes = (ROOT / "docs/RELEASE_NOTES.md").read_text("utf8").strip()
    require(TITLE in notes, "Release notes version mismatch")
    manifest = {"version": VERSION, "notes": notes.split("\n\n")[1]}
    for path in source.rglob("candidate.json"):
        record = json.loads(path.read_text("utf8"))
        system = record["system"]
        require(system in FILES and system not in files, "Duplicate or unknown platform")
        suffix, name, arch = FILES[system]
        require((record["filename"], record["version"], record["arch"], record["channel"]) ==
                (name, VERSION, arch, "commtool-qt6-internal"), "Invalid build identity")
        revision = record.get("commit", "")
        require(re.fullmatch("[0-9a-f]{40}", revision) and not record.get("dirty", True),
                "Use packages built from clean tracked sources")
        revisions.add(revision)
        report = json.loads(path.with_name("rehearsal.json").read_text("utf8"))
        require({"rollback", "loop://", "eight-profiles", "runtime"}.issubset(report["passed"]),
                "Incomplete rehearsal")
        packages = {k.lower().replace("_", "-") for k in record["runtime"]["packages"]}
        require({"pyserial", "pylink-square", "bleak", "openpyxl"}.issubset(packages), "Missing runtime")
        item = path.with_name(name)
        require(not item.is_symlink() and item.stat().st_size == record["size"] > 512
                and digest(item) == record["sha256"], "Size or digest mismatch: " + name)
        with item.open("rb") as package:
            if system == "Darwin":
                package.seek(-512, 2)
                require(package.read(4) == b"koly", "Invalid DMG")
            else:
                require(package.read(2) == (b"MZ" if not suffix else b"#!"), "Invalid package")
        if system != "Linux":
            require(record["size"] <= LIMIT, "Required Gitee package exceeds upload limit")
        files[system] = item
        manifest["url" + suffix] = asset_url("github" if suffix else "gitee", name)
        for field in ("size", "sha256"):
            manifest[field + suffix] = record[field]
    require(set(files) == set(FILES) and len(revisions) == 1, "Need all three systems at one commit")
    out.mkdir(parents=True, exist_ok=False)
    gitee = []
    for system in FILES:
        path = files[system]
        shutil.copyfile(path, out / path.name)
        if path.stat().st_size <= LIMIT:
            gitee.append(path.name)
        else:
            notes += f"\n\nLinux 请从 [GitHub]({asset_url('github', path.name)}) 下载。"
    for name, data in [("latest.json", manifest), ("plan.json", dict(commit=revisions.pop(), tag=TAG,
                       github=[files[s].name for s in FILES], gitee=gitee))]:
        (out / name).write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", "utf8", newline="\n")
    (out / "notes.md").write_text(notes + "\n", "utf8", newline="\n")
    return manifest


def run(*args):
    return subprocess.check_output(args, cwd=ROOT, text=True, encoding="utf8").strip()


def gitee(path, fields=None, file=None):
    url = f"https://gitee.com/api/v5/repos/{REPO}/releases" + path
    data, headers = None, {}
    if fields is not None or file:
        token = os.environ.get("GITEE_TOKEN") or (ROOT / "scripts/.gitee_token").read_text("utf8").strip()
        require(token, "Missing Gitee token")
        if file:
            boundary = uuid.uuid4().hex
            data = (f'--{boundary}\r\nContent-Disposition: form-data; name="access_token"\r\n\r\n'
                    f'{token}\r\n--{boundary}\r\nContent-Disposition: form-data; name="file"; '
                    f'filename="{file.name}"\r\nContent-Type: application/octet-stream\r\n\r\n').encode()
            data += file.read_bytes() + f"\r\n--{boundary}--\r\n".encode()
            headers["Content-Type"] = "multipart/form-data; boundary=" + boundary
        else:
            data = parse.urlencode(dict(fields, access_token=token)).encode()
    try:
        with request.urlopen(request.Request(url, data, headers), timeout=300) as response:
            return json.load(response)
    except error.HTTPError as exc:
        if exc.code == 404 and data is None:
            return None
        raise RuntimeError(f"Gitee returned HTTP {exc.code}") from None


def remote_ok(site, path):
    with request.urlopen(asset_url(site, path.name), timeout=300) as response:
        require(response.url.startswith("https://"), "Insecure asset redirect")
        return hashlib.file_digest(response, "sha256").hexdigest() == digest(path)


def publish(out, approval):
    """An existing reviewed tag is mandatory. No force pushes, deletes or replacement uploads."""
    require(approval == TAG, "Explicit release tag required")
    plan = json.loads((out / "plan.json").read_text("utf8"))
    notes = (out / "notes.md").read_text("utf8").strip()
    commit = run("git", "rev-parse", "HEAD")
    require(not run("git", "status", "--porcelain", "--untracked-files=no"), "Tracked changes present")
    require(run("git", "branch", "--show-current") == "CommTool", "Stable branch required")
    require(run("git", "rev-parse", TAG + "^{}") == commit, "Release tag mismatch")
    require(commit == plan["commit"], "Unverified source revision")
    for site in ("github", "gitee"):
        refs = {line.split()[1]:line.split()[0] for line in run(
            "git", "ls-remote", site, "refs/heads/CommTool", "refs/tags/" + TAG,
            "refs/tags/" + TAG + "^{}").splitlines()}
        tag = "refs/tags/" + TAG
        require(refs.get("refs/heads/CommTool") == commit and refs.get(tag + "^{}", refs.get(tag)) == commit,
                site + " release refs differ")
    releases = json.loads(run("gh", "release", "list", "--repo", REPO, "--limit", "100",
                              "--json", "tagName,isDraft,isPrerelease"))
    existing = next((r for r in releases if r["tagName"] == TAG), None)
    if existing:
        info = json.loads(run("gh", "release", "view", TAG, "--repo", REPO, "--json", "name,body,assets"))
        require(not existing["isDraft"] and not existing["isPrerelease"] and info["name"] == TITLE
                and info["body"].strip() == notes, "Existing GitHub release differs")
        present = {a["name"] for a in info["assets"]}
        require(present <= set(plan["github"]), "Unexpected GitHub assets")
        for name in plan["github"]:
            if name not in present:
                run("gh", "release", "upload", TAG, str(out / name), "--repo", REPO)
    else:
        run("gh", "release", "create", TAG, "--repo", REPO, "--verify-tag", "--title", TITLE,
            "--notes-file", str(out / "notes.md"), *(str(out / n) for n in plan["github"]))
    for name in plan["github"]:
        require(remote_ok("github", out / name), "GitHub digest mismatch")
    release = gitee("/tags/" + TAG)
    if not release:
        release = gitee("", dict(tag_name=TAG, name=TITLE, body=notes, target_commitish="CommTool"))
    require(release["name"] == TITLE and release["body"].strip() == notes, "Gitee release differs")
    endpoint = f"/{int(release['id'])}/attach_files"
    present = {a["name"] for a in gitee(endpoint)}
    require(present <= set(plan["gitee"]), "Unexpected Gitee assets")
    for name in plan["gitee"]:
        if name not in present:
            gitee(endpoint, file=out / name)
        require(remote_ok("gitee", out / name), "Gitee digest mismatch")
    print("Both releases verified", TAG)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--input", required=True, type=Path, help="Three unpacked CI artifact directories")
    cli.add_argument("--out", required=True, type=Path, help="New staging directory")
    cli.add_argument("--publish", metavar="EXACT_TAG", help="Publish only after stable refs and manifest are reviewed")
    args = cli.parse_args()
    try:
        prepare(args.input, args.out)
        if args.publish:
            publish(args.out, args.publish)
        else:
            print("Offline preparation complete", args.out)
    except (ValueError, OSError, KeyError, RuntimeError, subprocess.CalledProcessError) as err:
        sys.exit(str(err))
