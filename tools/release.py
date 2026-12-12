#!/usr/bin/env python3
"""Publish a release: build and test it, push, tag, and create the GitHub release.

    python tools/release.py [--iso <image.iso>] [--yes]

The version is GAME_PORT_VERSION in runtime/src/game_info.h. The release notes are
docs/releases/<version>.md: the first line is "# <release title>", the rest is the body;
"{sha256}" in the body becomes the zip's SHA-256. Both are committed before running this.

Steps (each skipped when already done, so running it again after a failure carries on):
  1. checks: committed tree, the notes file, gh logged in, no GitHub release for the tag yet;
  2. tools/make_release.py --iso <image> (build, package, player test, zip + .sha256); a build
     made earlier from the same commit (build/release/<version>/commit.txt) is reused;
  3. asks once before publishing (--yes skips the question);
  4. git push of the current branch, tag v<version> on HEAD, push of the tag;
  5. gh release create: title and notes from the notes file, the zip and the .sha256
     attached, marked pre-release when the version has a "-" (1.0.0-beta.4).
"""
import os
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
from game_info import info  # noqa: E402

DEFAULT_ISO = os.path.join(REPO, "place_game_iso_here", "Eternal Poison (USA).iso")


def run(cmd, **kw):
    print("+", " ".join(f'"{c}"' if " " in c else c for c in cmd), flush=True)
    subprocess.run(cmd, check=True, cwd=REPO, **kw)


def out(cmd):
    r = subprocess.run(cmd, cwd=REPO, capture_output=True, text=True)
    return r.returncode, r.stdout.strip()


def opt(argv, name):
    return argv[argv.index(name) + 1] if name in argv else None


def main(argv):
    gi = info()
    version = gi["GAME_PORT_VERSION"]
    tag = "v" + version
    rel = os.path.join(REPO, "build", "release", version)
    zname = f"{gi['GAME_PORT_NAME'].replace(' ', '-')}-{version}-Windows-x64.zip"   # as make_release.py
    zpath = os.path.join(rel, zname)
    iso = opt(argv, "--iso") or DEFAULT_ISO

    # 1. checks
    notes_path = os.path.join(REPO, "docs", "releases", version + ".md")
    if not os.path.isfile(notes_path):
        sys.exit(f"no release notes: {notes_path}")
    with open(notes_path, encoding="utf-8") as f:
        first, _, body = f.read().partition("\n")
    if not first.startswith("# "):
        sys.exit(f"{notes_path}: the first line must be '# <release title>'")
    title = first[2:].strip()
    _, dirty = out(["git", "status", "--porcelain", "--untracked-files=no"])
    if dirty:
        sys.exit("uncommitted changes in tracked files (commit first):\n" + dirty)
    _, head = out(["git", "rev-parse", "HEAD"])
    _, branch = out(["git", "branch", "--show-current"])
    if not branch:
        sys.exit("not on a branch")
    if out(["gh", "auth", "status"])[0]:
        sys.exit("gh is not logged in (gh auth login)")
    if out(["gh", "release", "view", tag])[0] == 0:
        sys.exit(f"the GitHub release {tag} exists already")
    code, tagged = out(["git", "rev-parse", "--verify", "--quiet", tag + "^{commit}"])
    if code == 0 and tagged != head:
        sys.exit(f"tag {tag} exists on another commit ({tagged[:7]}), not HEAD ({head[:7]})")
    print(f"release {version} from {branch} {head[:7]}: {title}")

    # 2. build and test
    stamp = os.path.join(rel, "commit.txt")
    built = open(stamp).read().strip() if os.path.isfile(stamp) else ""
    if built == head and os.path.isfile(zpath) and os.path.isfile(zpath + ".sha256"):
        print(f"reusing the build of {head[:7]} in {rel}")
    else:
        if not os.path.isfile(iso):
            sys.exit(f"no disc image: {iso} (--iso <image>)")
        pkg = os.path.join(rel, "package")
        if os.path.exists(pkg):
            sys.exit(f"{pkg} is from another commit: delete {rel} first")
        run([sys.executable, os.path.join(TOOLS, "make_release.py"), "--iso", iso])
        with open(stamp, "w", newline="\n") as f:
            f.write(head + "\n")
    with open(zpath + ".sha256") as f:
        sha = f.read().split()[0]
    notes_out = os.path.join(rel, "release_notes.md")
    with open(notes_out, "w", encoding="utf-8", newline="\n") as f:
        f.write(body.strip("\n").replace("{sha256}", sha) + "\n")

    # 3. confirm
    print(f"\n{title}\n  {zpath} ({os.path.getsize(zpath) / 1048576:.0f} MB)\n  sha256 {sha}\n"
          f"  notes: {notes_out}\n")
    if "--yes" not in argv:
        if input(f"Push {branch}, tag {tag} and publish the GitHub release? [y/N] ").strip().lower() != "y":
            sys.exit("stopped before publishing (run again to carry on)")

    # 4. push and tag
    run(["git", "push", "origin", branch])
    if out(["git", "rev-parse", "--verify", "--quiet", tag])[0]:
        run(["git", "tag", tag])
    run(["git", "push", "origin", tag])

    # 5. GitHub release
    cmd = ["gh", "release", "create", tag, zpath, zpath + ".sha256", "--verify-tag",
           "--title", title, "--notes-file", notes_out]
    if "-" in version:
        cmd.append("--prerelease")
    run(cmd)
    print(f"published {tag}")


if __name__ == "__main__":
    main(sys.argv)
