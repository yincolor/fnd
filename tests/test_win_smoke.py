#!/usr/bin/env python3
"""Portable Windows smoke/integration tests for fnd.exe.

Only uses the Python standard library and works without symlink privileges.
"""
import os
import shutil
import subprocess
import sys
import tempfile


def run(fnd, args, cwd, stdin_data=None):
    return subprocess.run(
        [fnd, *args],
        cwd=cwd,
        input=stdin_data,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=60,
    )


def lines(res):
    return sorted(x for x in res.stdout.decode("utf-8", "replace").splitlines() if x)


def main():
    if len(sys.argv) != 2:
        sys.stderr.write("usage: test_win_smoke.py <fnd.exe>\n")
        return 2
    fnd = os.path.abspath(sys.argv[1])
    root = tempfile.mkdtemp(prefix="fnd_win_smoke_")
    failures = 0
    checks = 0

    def check(name, cond, detail=""):
        nonlocal failures, checks
        checks += 1
        if cond:
            print(f"PASS {name}")
        else:
            failures += 1
            print(f"FAIL {name}")
            if detail:
                print(detail[:3000])

    try:
        # Exercise non-ASCII and space-containing paths.
        uni_dir = os.path.join(root, "space dir", "中文目录")
        sub = os.path.join(root, "sub")
        empty = os.path.join(root, "empty")
        os.makedirs(uni_dir)
        os.makedirs(sub)
        os.makedirs(empty)
        with open(os.path.join(root, "a.txt"), "wb") as f:
            f.write(b"hello")
        with open(os.path.join(sub, "b.log"), "wb") as f:
            f.write(b"world!")
        with open(os.path.join(uni_dir, "文件.txt"), "wb") as f:
            f.write(b"unicode")
        # Create a minimal git repo marker so .gitignore rules are active.
        os.makedirs(os.path.join(root, ".git"))
        with open(os.path.join(root, ".gitignore"), "wb") as f:
            f.write(b"*.log\n")
        with open(os.path.join(root, "ignored.log"), "wb") as f:
            f.write(b"x")

        r = run(fnd, ["--version"], root)
        check("version", r.returncode == 0 and r.stdout.startswith(b"fnd "), r.stderr.decode("utf-8", "replace"))

        r = run(fnd, ["--mode=fd", "--no-ignore", "."], root)
        out = lines(r)
        detail = f"rc={r.returncode} out={out!r} err={r.stderr.decode('utf-8', 'replace')!r}"
        check("fd list",
              r.returncode == 0 and "a.txt" in out and "sub/b.log" in out
              and any("文件.txt" in x for x in out), detail)

        r = run(fnd, ["--mode=fd", "."], root)
        out = lines(r)
        detail = f"rc={r.returncode} out={out!r} err={r.stderr.decode('utf-8', 'replace')!r}"
        check("fd ignore",
              r.returncode == 0 and "a.txt" in out
              and not any(x.endswith(".log") for x in out), detail)

        r = run(fnd, ["--mode=find", ".", "-type", "f", "-name", "*.txt"], root)
        out = lines(r)
        check("find name", r.returncode == 0 and any(x.endswith("a.txt") for x in out) and any(x.endswith("文件.txt") for x in out), r.stderr.decode("utf-8", "replace"))

        r = run(fnd, ["--mode=find", ".", "-empty"], root)
        out = lines(r)
        check("find empty", r.returncode == 0 and any(x.endswith("empty") for x in out), r.stderr.decode("utf-8", "replace"))

        r = run(fnd, ["--mode=find", ".", "-type", "f", "-size", "+0c"], root)
        check("find size", r.returncode == 0 and len(lines(r)) >= 3, r.stderr.decode("utf-8", "replace"))

        # -files0-from reading paths from stdin.
        data = (os.path.join(root, "sub") + "\0").encode("utf-8")
        r = run(fnd, ["--mode=find", "-files0-from", "-", "-type", "f"], root, stdin_data=data)
        out = lines(r)
        check("files0 stdin", r.returncode == 0 and any(x.endswith("b.log") for x in out), r.stderr.decode("utf-8", "replace"))

        # -delete removes a temporary file tree subtree.
        delroot = os.path.join(root, "del")
        os.makedirs(delroot)
        target = os.path.join(delroot, "x.txt")
        with open(target, "wb") as f:
            f.write(b"x")
        r = run(fnd, ["--mode=find", ".", "-delete"], delroot)
        check("delete", r.returncode == 0 and not os.path.exists(target), r.stderr.decode("utf-8", "replace"))

        # Run a command via -exec.
        r = run(fnd, ["--mode=find", ".", "-name", "a.txt", "-exec", "cmd.exe", "/c", "echo", "ok", ";"], root)
        check("exec", r.returncode == 0 and b"ok" in r.stdout, r.stderr.decode("utf-8", "replace"))

        # Symlink behavior when unprivileged creation is available.
        try:
            os.symlink("a.txt", os.path.join(root, "link.txt"))
        except OSError:
            pass
        else:
            r = run(fnd, ["--mode=find", ".", "-type", "l"], root)
            out = lines(r)
            check("symlink type", r.returncode == 0 and any(x.endswith("link.txt") for x in out), r.stderr.decode("utf-8", "replace"))
            r = run(fnd, ["--mode=find", ".", "-type", "f", "-size", "5c"], root)
            out = lines(r)
            check("symlink target size follow off", r.returncode == 0, r.stderr.decode("utf-8", "replace"))
    finally:
        shutil.rmtree(root, ignore_errors=True)

    if failures:
        print(f"windows smoke: {failures}/{checks} failed")
        return 1
    print(f"windows smoke: {checks} checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
