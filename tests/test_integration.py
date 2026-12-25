#!/usr/bin/env python3
import json
import os
import random
import re
import shutil
import signal
import time
import stat
import subprocess
import sys
import tempfile

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

def _parse_cli(argv):
    fnd = None
    fd = None
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--fd":
            if i + 1 >= len(argv):
                sys.stderr.write("test_integration.py: --fd requires a path\n")
                sys.exit(2)
            fd = argv[i + 1]
            i += 2
        elif a.startswith("--fd="):
            fd = a[5:]
            i += 1
        elif a in ("-h", "--help"):
            print("usage: test_integration.py <fnd> [--fd PATH]")
            sys.exit(0)
        elif a.startswith("-"):
            sys.stderr.write(f"test_integration.py: unknown option: {a}\n")
            sys.exit(2)
        elif fnd is None:
            fnd = a
            i += 1
        else:
            sys.stderr.write(f"test_integration.py: unexpected argument: {a}\n")
            sys.exit(2)
    if fnd is None:
        sys.stderr.write("test_integration.py: missing fnd executable\n")
        sys.exit(2)
    return os.path.abspath(fnd), fd

_FND_ARG, _FD_ARG = _parse_cli(sys.argv[1:])
FND = _FND_ARG
FD_EXPLICIT = bool(_FD_ARG or os.environ.get("FND_TEST_FD"))
FD = _FD_ARG or os.environ.get("FND_TEST_FD")
if not FD:
    FD = shutil.which("fd") or shutil.which("fdfind") or shutil.which("fd-find")
FIND = shutil.which("find")

passed = 0
failed = 0

def report(ok, name, detail=""):
    global passed, failed
    if ok:
        passed += 1
        print(f"PASS {name}")
    else:
        failed += 1
        print(f"FAIL {name}")
        if detail:
            print(detail[:4000])

def run(cmd, cwd, env=None):
    e = os.environ.copy()
    if env:
        e.update(env)
    return subprocess.run(cmd, cwd=cwd, env=e, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=30)

def out_lines(res, nul=False):
    if nul:
        return sorted(x for x in res.stdout.split(b"\0") if x != b"")
    return sorted(res.stdout.splitlines())

def compare(name, cmd_a, cmd_b, cwd, nul=False, env_a=None, env_b=None):
    ra = run(cmd_a, cwd, env_a)
    rb = run(cmd_b, cwd, env_b)
    la = out_lines(ra, nul)
    lb = out_lines(rb, nul)
    ok = (la == lb) and ra.returncode == rb.returncode
    detail = ""
    if not ok:
        sa = set(la); sb = set(lb)
        missing = sorted(sa - sb)[:20]
        extra = sorted(sb - sa)[:20]
        detail = (f"a_rc={ra.returncode} b_rc={rb.returncode}\n"
                  f"missing={missing}\nextra={extra}\n"
                  f"a_err={ra.stderr[:500]!r}\nb_err={rb.stderr[:500]!r}")
    report(ok, name, detail)

def build_tree(root):
    def w(rel, data=b""):
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
    for d in [".git/info", "sub", "sub/deep", "dir1/dir2", "nested",
              "node_modules/pkg", ".hidden", "logs", "build", "foo", "empty_dir"]:
        os.makedirs(os.path.join(root, d), exist_ok=True)
    w("a.c", b"12345")
    w("B.C", b"1234567890")
    w("ignored.log", b"x")
    w("keep.log", b"x")
    w("ignored.txt", b"x")
    w("plain.txt", b"12345")
    w("empty.txt", b"")
    w("exec.sh", b"#!/bin/sh\necho hi\n")
    os.chmod(os.path.join(root, "exec.sh"), 0o755)
    w(".dotfile", b"x")
    w(".hidden/h.c", b"x")
    w("node_modules/pkg/n.js", b"x")
    w("logs/l.log", b"x")
    w("build/out.o", b"x")
    w("foo/bar.txt", b"x")
    w("sub/d.c", b"x")
    w("sub/deep/e.txt", b"x")
    w("sub/x.tmp", b"x")
    w("dir1/dir2/file.txt", b"x")
    w("nested/n.txt", b"x")
    w("nested/important.txt", b"x")
    w(".gitignore", b"*.log\n!keep.log\n/logs/\nbuild/\n**/foo/\nignored.txt\n")
    w(".ignore", b"node_modules\n")
    w(".git/info/exclude", b"plain.txt\n")
    w("sub/.gitignore", b"deep/\n")
    w("sub/.fdignore", b"*.tmp\n")
    w("nested/.gitignore", b"*.txt\n!important.txt\n")
    os.symlink("dir1", os.path.join(root, "linkdir"))
    os.symlink("a.c", os.path.join(root, "linkfile"))
    os.mkfifo(os.path.join(root, "fifo"))
    # an older file for mtime tests
    old = os.path.join(root, "old.txt")
    w("old.txt", b"old")
    t = os.path.getmtime(old) - 3 * 86400
    os.utime(old, (t, t))

def make_large(root):
    big = os.path.join(root, "big")
    os.makedirs(big, exist_ok=True)
    for i in range(300):
        with open(os.path.join(big, f"f{i:04d}.txt"), "wb") as f:
            f.write(b"x")
    for i in range(20):
        d = os.path.join(big, f"d{i}")
        os.makedirs(d, exist_ok=True)
        for j in range(10):
            open(os.path.join(d, f"x{j}.c"), "wb").close()

def stats_from(stderr_text):
    m = re.search(r"fnd stats: (.*)", stderr_text)
    if not m:
        return {}
    out = {}
    for part in m.group(1).split():
        if "=" in part:
            k, v = part.split("=", 1)
            out[k] = v
    return out

def test_mode_and_find_fd_opts():
    root = tempfile.mkdtemp(prefix="fnd_mode_")
    try:
        os.makedirs(os.path.join(root, ".git", "info"))
        os.makedirs(os.path.join(root, "sub"))
        for rel in ["a.c", "b.txt", ".hidden.c", "sub/x.c", "sub/drop.log"]:
            p = os.path.join(root, rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "wb") as f:
                f.write(b"x")
        with open(os.path.join(root, ".gitignore"), "w") as f:
            f.write("*.log\n")

        # Default mode is find, with GNU find defaults (root + hidden entries).
        if FIND:
            compare("mode:default_find", [FIND], [FND], root)
            compare("mode:explicit_find", [FIND], [FND, "--mode=find"], root)
        r = run([FND], root)
        report(r.returncode == 0 and b"." in r.stdout.splitlines() and
               b"./.hidden.c" in r.stdout.splitlines(),
               "mode:default_find_root_hidden", f"out={r.stdout[:300]!r}")

        # fd mode works with both --mode=fd and --mode fd.
        if FD:
            compare("mode:fd_equals", [FD], [FND, "--mode=fd"], root)
            compare("mode:fd_space", [FD, "-t", "f"], [FND, "--mode", "fd", "-t", "f"], root)
        r = run([FND, "--mode=fd", "-t", "f"], root)
        report(r.returncode == 0 and b"a.c" in r.stdout and b".hidden.c" not in r.stdout,
               "mode:fd_basic", f"out={r.stdout[:200]!r}")

        # No silent fallback: wrong-mode options are usage errors with hints.
        r = run([FND, "-e", "c"], root)
        report(r.returncode != 0 and b"--mode=fd" in r.stderr,
               "mode:fd_option_in_find_error", f"rc={r.returncode} err={r.stderr!r}")
        r = run([FND, "--mode=fd", "-name", "*.c"], root)
        report(r.returncode != 0 and b"--mode=find" in r.stderr,
               "mode:find_option_in_fd_error", f"rc={r.returncode} err={r.stderr!r}")
        r = run([FND, "--mode=auto", "."], root)
        report(r.returncode != 0 and b"expected fd or find" in r.stderr,
               "mode:auto_removed", f"rc={r.returncode} err={r.stderr!r}")
        r = run([FND, "--mode=fd", "--mode=find", "."], root)
        report(r.returncode != 0 and b"more than once" in r.stderr,
               "mode:duplicate_error", f"rc={r.returncode} err={r.stderr!r}")

        # find-mode opt-in fd features keep GNU find defaults unless requested.
        r = run([FND, "--no-hidden", ".", "-type", "f"], root)
        lines = out_lines(r)
        report(r.returncode == 0 and b"./.hidden.c" not in lines and
               b"./a.c" in lines, "findopt:no_hidden", f"out={r.stdout[:300]!r}")
        r = run([FND, "--ignore", "--no-hidden", ".", "-type", "f"], root)
        lines = out_lines(r)
        report(r.returncode == 0 and b"./sub/drop.log" not in lines and
               b"./a.c" in lines, "findopt:ignore", f"out={r.stdout[:300]!r}")
        r = run([FND, "--no-ignore", "--no-hidden", ".", "-type", "f"], root)
        lines = out_lines(r)
        report(r.returncode == 0 and b"./sub/drop.log" in lines,
               "findopt:no_ignore", f"out={r.stdout[:300]!r}")

        # Default find output is uncolored; explicit --color=always colors it.
        r_def = run([FND, ".", "-name", "a.c"], root)
        r_col = run([FND, "--color=always", ".", "-name", "a.c"], root)
        report(r_def.returncode == 0 and b"\x1b[" not in r_def.stdout and
               r_col.returncode == 0 and b"\x1b[" in r_col.stdout,
               "findopt:color_optin",
               f"def={r_def.stdout[:100]!r} col={r_col.stdout[:100]!r}")

        r = run([FND, "--format", "{/}", ".", "-name", "*.c"], root)
        report(r.returncode == 0 and
               out_lines(r) == [b".hidden.c", b"a.c", b"x.c"],
               "findopt:format", f"rc={r.returncode} out={r.stdout[:200]!r}")
        r = run([FND, "--format", "{/}", ".", "-name", "*.c", "-print"], root)
        report(r.returncode != 0 and b"cannot be combined" in r.stderr,
               "findopt:format_explicit_action_error",
               f"rc={r.returncode} err={r.stderr!r}")
        r = run([FND, "--list-details", ".", "-name", "a.c"], root)
        report(r.returncode == 0 and b"-rw" in r.stdout and b"./a.c" in r.stdout,
               "findopt:list_details", f"rc={r.returncode} out={r.stdout[:200]!r}")
        r = run([FND, "--list-details", ".", "-name", "a.c", "-ls"], root)
        report(r.returncode != 0 and b"cannot be combined" in r.stderr,
               "findopt:list_details_action_error",
               f"rc={r.returncode} err={r.stderr!r}")
        r = run([FND, "--hyperlink=always", ".", "-name", "a.c"], root)
        report(r.returncode == 0 and b"\x1b]8;;file://" in r.stdout,
               "findopt:hyperlink", f"rc={r.returncode} out={r.stdout[:200]!r}")
        r = run([FND, "--max-results", "2", ".", "-type", "f"], root)
        report(r.returncode == 0 and len(r.stdout.splitlines()) == 2,
               "findopt:max_results", f"rc={r.returncode} out={r.stdout[:200]!r}")

        # Parallel batch exec is opt-in and produces the same path set.
        cmds = [FND, ".", "-name", "*.c", "-exec", "echo", "{}", "+"]
        rs = run(cmds, root)
        rp = run(cmds + ["--batch-size", "1", "--parallel-exec"], root)
        report(rs.returncode == 0 and rp.returncode == 0 and
               sorted(rs.stdout.split()) == sorted(rp.stdout.split()),
               "findopt:parallel_exec",
               f"serial={rs.stdout[:200]!r} par={rp.stdout[:200]!r}")
    finally:
        shutil.rmtree(root, ignore_errors=True)


def test_edge_cases():
    edge = tempfile.mkdtemp(prefix="fnd_edge_")
    unread = os.path.join(edge, "unread")
    try:
        os.makedirs(os.path.join(edge, "sub", "deep"))
        os.makedirs(os.path.join(edge, "empty_dir"))
        with open(os.path.join(edge, "file.txt"), "wb") as f:
            f.write(b"12345")
        with open(os.path.join(edge, "sub", "x.txt"), "wb") as f:
            f.write(b"x")
        os.symlink("sub", os.path.join(edge, "symdir"))
        os.symlink("file.txt", os.path.join(edge, "symfile"))
        os.symlink("nowhere", os.path.join(edge, "broken"))

        # find -P/-H/-L on command line symlink roots
        if FIND:
            for flag in ("-P", "-H", "-L"):
                compare(f"edge:symlink_root_dir{flag}",
                        [FIND, flag, "symdir", "-maxdepth", "0", "-type", "d"],
                        [FND, flag, "symdir", "-maxdepth", "0", "-type", "d"],
                        edge)
                compare(f"edge:symlink_root_link{flag}",
                        [FIND, flag, "symdir", "-maxdepth", "0", "-type", "l"],
                        [FND, flag, "symdir", "-maxdepth", "0", "-type", "l"],
                        edge)
                compare(f"edge:symlink_root_file{flag}",
                        [FIND, flag, "symfile", "-maxdepth", "0", "-type", "f"],
                        [FND, flag, "symfile", "-maxdepth", "0", "-type", "f"],
                        edge)
            compare("edge:broken_root",
                    [FIND, "broken", "-maxdepth", "0", "-type", "l"],
                    [FND, "broken", "-maxdepth", "0", "-type", "l"], edge)
            compare("edge:dup_roots",
                    [FIND, "sub", "./sub", "sub/../sub", "-name", "*.txt"],
                    [FND, "sub", "./sub", "sub/../sub", "-name", "*.txt"], edge)
            compare("edge:root_file_type_size",
                    [FIND, "file.txt", "-type", "f", "-size", "5c"],
                    [FND, "file.txt", "-type", "f", "-size", "5c"], edge)
            compare("edge:abs_root",
                    [FIND, os.path.join(edge, "sub"), "-maxdepth", "1", "-name", "*.txt"],
                    [FND, os.path.join(edge, "sub"), "-maxdepth", "1", "-name", "*.txt"],
                    edge)

        # symlink loop: output and exit status must match find -L
        loopdir = os.path.join(edge, "loop")
        os.makedirs(os.path.join(loopdir, "a", "b"))
        open(os.path.join(loopdir, "a", "f"), "wb").close()
        os.symlink("..", os.path.join(loopdir, "a", "self"))
        os.symlink("../..", os.path.join(loopdir, "a", "b", "up"))
        if FIND:
            compare("edge:loop_find_L",
                    [FIND, "-L", "loop", "-name", "*"],
                    [FND, "-L", "loop", "-name", "*"], edge)
        if FD:
            compare("edge:loop_fd_L", [FD, "-L", ".", "loop"],
                    [FND, "--mode=fd", "-L", ".", "loop"], edge)

        # errors: missing root and unreadable directory
        os.makedirs(os.path.join(unread))
        with open(os.path.join(unread, "secret"), "wb") as f:
            f.write(b"x")
        if os.geteuid() != 0:
            os.chmod(unread, 0o000)
            if FIND:
                compare("edge:unread_find_mode",
                        [FIND, ".", "-name", "*"],
                        [FND, ".", "-name", "*"], edge)
            # fd silently ignores an unreadable existing root and returns 0.
            rf = run([FND, "--mode=fd", ".", "unread"], edge)
            report(rf.returncode == 0 and not rf.stdout and not rf.stderr,
                   "edge:unread_fd_root",
                   f"fnd_rc={rf.returncode} fnd_err={rf.stderr[:200]!r}")
            if FD:
                compare("edge:unread_fd_subdir",
                        [FD, "-t", "d"], [FND, "--mode=fd", "-t", "d"], edge)
        if FIND:
            compare("edge:missing_root",
                    [FIND, "missing", "-name", "*"],
                    [FND, "missing", "-name", "*"], edge)
            r = run([FND, "--stats", "missing", "-name", "*"], edge)
            st = stats_from(r.stderr.decode("utf-8", "replace"))
            report(r.returncode != 0 and st.get("err_enoent") == "1" and
                   st.get("errors") == "1",
                   "edge:error_class_enoent", f"rc={r.returncode} stats={st}")
            if os.geteuid() != 0:
                r = run([FND, "--stats", ".", "-name", "*"], edge)
                st = stats_from(r.stderr.decode("utf-8", "replace"))
                report(r.returncode != 0 and int(st.get("err_eacces", "0")) >= 1,
                       "edge:error_class_eacces", f"rc={r.returncode} stats={st}")
        if FD:
            compare("edge:missing_fd_root",
                    [FD, ".", "missing"],
                    [FND, "--mode=fd", ".", "missing"], edge)
            compare("edge:missing_fd_partial_root",
                    [FD, ".", "missing", "sub"],
                    [FND, "--mode=fd", ".", "missing", "sub"], edge)

        # non-UTF-8 names
        bad = os.path.join(edge.encode(), b"badname")
        os.makedirs(os.path.join(bad, b"sub"))
        with open(os.path.join(bad, b"\xff\xfe.txt"), "wb") as f:
            f.write(b"x")
        if FD:
            compare("edge:non_utf8_fd",
                    [FD, ".", "badname"], [FND, "--mode=fd", ".", "badname"], edge)
        if FIND:
            compare("edge:non_utf8_find",
                    [FIND, "badname", "-name", "*.txt"],
                    [FND, "badname", "-name", "*.txt"], edge)
    finally:
        try:
            os.chmod(unread, 0o755)
        except OSError:
            pass
        shutil.rmtree(edge, ignore_errors=True)


def test_color_alignment():
    if not FD:
        print("SKIP color alignment (fd not installed)")
        return
    cdir = tempfile.mkdtemp(prefix="fnd_color_")
    sock = None
    try:
        os.makedirs(os.path.join(cdir, "d"))
        os.makedirs(os.path.join(cdir, "owd"))
        os.makedirs(os.path.join(cdir, "twd"))
        os.makedirs(os.path.join(cdir, "sticky"))
        os.makedirs(os.path.join(cdir, "stonly"))
        os.chmod(os.path.join(cdir, "owd"), 0o777)
        os.chmod(os.path.join(cdir, "twd"), 0o777)
        os.chmod(os.path.join(cdir, "sticky"), 0o1777)
        os.chmod(os.path.join(cdir, "stonly"), 0o1755)
        for rel in ["a.txt", "d/b.txt", "exe.sh", "suid", "sgid", "ss", "fifo"]:
            p = os.path.join(cdir, rel)
            if rel == "fifo":
                os.mkfifo(p)
            else:
                open(p, "wb").close()
        os.chmod(os.path.join(cdir, "exe.sh"), 0o755)
        os.chmod(os.path.join(cdir, "suid"), 0o4755)
        os.chmod(os.path.join(cdir, "sgid"), 0o2755)
        os.chmod(os.path.join(cdir, "ss"), 0o6755)
        os.symlink("a.txt", os.path.join(cdir, "linkf"))
        os.symlink("d", os.path.join(cdir, "linkd"))
        import socket as _socket
        sock = _socket.socket(_socket.AF_UNIX)
        sock.bind(os.path.join(cdir, "sock"))

        # Use a fixed palette for parity checks; the built-in default palette
        # differs across fd releases, so comparing defaults is version-dependent.
        palette = {
            "LS_COLORS": (
                "di=01;34:ln=01;36:ex=01;32:fi=00:pi=40;33:so=01;35:"
                "bd=40;33:cd=40;33:su=37;41:sg=30;43:tw=30;42:ow=34;42:"
                "st=37;44"
            )
        }
        compare("color:default", [FD, "-c", "always", "."],
                [FND, "--mode=fd", "-c", "always", "."], cdir,
                env_a=palette, env_b=palette)
        compare("color:explicit_dot", [FD, "-c", "always", ".", "./"],
                [FND, "--mode=fd", "-c", "always", ".", "./"], cdir,
                env_a=palette, env_b=palette)
        compare("color:root_dir", [FD, "-c", "always", ".", "d"],
                [FND, "--mode=fd", "-c", "always", ".", "d"], cdir,
                env_a=palette, env_b=palette)
        compare("color:print0", [FD, "-0", "-c", "always", "."],
                [FND, "--mode=fd", "-0", "-c", "always", "."], cdir, nul=True,
                env_a=palette, env_b=palette)
        compare("color:symlinks", [FD, "-c", "always", "-t", "l", "."],
                [FND, "--mode=fd", "-c", "always", "-t", "l", "."], cdir,
                env_a=palette, env_b=palette)
        compare("color:files", [FD, "-c", "always", "-t", "f", "."],
                [FND, "--mode=fd", "-c", "always", "-t", "f", "."], cdir,
                env_a=palette, env_b=palette)
        for lc in ("di=31:ex=35", "di=01;34:ln=31", "su=31:tw=35"):
            compare(f"color:LS_COLORS:{lc}",
                    [FD, "-c", "always", "-t", "d", "."],
                    [FND, "--mode=fd", "-c", "always", "-t", "d", "."], cdir,
                    env_a={"LS_COLORS": lc}, env_b={"LS_COLORS": lc})
    finally:
        if sock:
            sock.close()
        shutil.rmtree(cdir, ignore_errors=True)


def test_long_paths():
    base = tempfile.mkdtemp(prefix="fnd_deep_")
    try:
        dfd = os.open(base, os.O_RDONLY | os.O_DIRECTORY)
        comp = "d" * 40
        depth = 130
        for _ in range(depth):
            os.mkdir(comp, dir_fd=dfd)
            nfd = os.open(comp, os.O_RDONLY | os.O_DIRECTORY, dir_fd=dfd)
            os.close(dfd)
            dfd = nfd
        leaf = os.open("leaf.txt", os.O_WRONLY | os.O_CREAT, 0o644, dir_fd=dfd)
        os.close(leaf)
        os.mkdir("emptydeep", dir_fd=dfd)
        os.close(dfd)
        expected_path_len = 2 + depth * (len(comp) + 1) - 1  # display ./...
        assert expected_path_len > 4096

        r = run([FND, "--mode=fd", "--stats"], base)
        lines = r.stdout.splitlines()
        st = stats_from(r.stderr.decode("utf-8", "replace"))
        maxlen = max((len(x) for x in lines), default=0)
        report(r.returncode == 0 and len(lines) == depth + 2 and
               maxlen > 4096 and st.get("errors") == "0" and
               any(x.endswith(b"/leaf.txt") for x in lines),
               "longpath:fd_mode",
               f"rc={r.returncode} lines={len(lines)} maxlen={maxlen} stats={st} err={r.stderr[:300]!r}")

        r = run([FND, ".", "-type", "f", "-name", "leaf.txt"], base)
        lines = r.stdout.splitlines()
        report(r.returncode == 0 and len(lines) == 1 and len(lines[0]) > 4096,
               "longpath:find_mode",
               f"rc={r.returncode} lines={len(lines)} err={r.stderr[:300]!r}")

        r = run([FND, "--mode=fd", "-t", "e"], base)
        lines = r.stdout.splitlines()
        report(r.returncode == 0 and len(lines) == 2 and
               all(len(x) > 4096 for x in lines) and
               any(x.endswith(b"/leaf.txt") for x in lines) and
               any(x.endswith(b"/emptydeep/") for x in lines),
               "longpath:empty_predicate",
               f"rc={r.returncode} lines={len(lines)} err={r.stderr[:300]!r}")

        r = run([FND, "--mode=fd", "-S", "0b"], base)
        lines = r.stdout.splitlines()
        report(r.returncode == 0 and len(lines) == 1 and
               len(lines[0]) > 4096 and lines[0].endswith(b"/leaf.txt"),
               "longpath:batch_stat",
               f"rc={r.returncode} lines={len(lines)} err={r.stderr[:300]!r}")
    finally:
        shutil.rmtree(base, ignore_errors=True)


def test_ignore_edges():
    if not FD:
        print("SKIP ignore edge comparisons (fd not installed)")
        return
    root = tempfile.mkdtemp(prefix="fnd_ign_")
    helper = tempfile.mkdtemp(prefix="fnd_ign_helper_")
    try:
        os.makedirs(os.path.join(root, ".git", "info"))
        for d in ["parent", "parent/sub", "dir", "dir/sub", "a/x/b",
                  "abc/sub", "nested/sub", "build", "logs", "foodir"]:
            os.makedirs(os.path.join(root, d), exist_ok=True)
        files = [
            "foofile", "foo ", "#hash", "!bang", "foo bar", "a/foofile",
            "logs/x.log", "foo/x.txt", "parent/file", "parent/sub/f",
            "dir/keep.txt", "dir/drop.txt", "dir/keep.log", "a/x/b/z",
            "a/b", "abc/sub/q", "abc/root", "nested/important.txt",
            "nested/n.txt", "nested/sub/deep.txt", "build/a", "keep.log",
            "build2/x", "trail ", "trail", "x.tmp", "literal[1].txt",
            "literalx.txt",
        ]
        for rel in files:
            p = os.path.join(root, rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            open(p, "wb").close()
        with open(os.path.join(root, ".gitignore"), "w") as f:
            f.write("\n".join([
                "# comment", r"\#hash", r"\!bang", r"foo\ ", "foo",
                r"foo\ bar", "/parent/", "dir/*", "!dir/keep.txt",
                "dir/*.log", "!dir/keep.log", "a/**/b", "!a/x/b/z",
                "/logs/", "abc/**", "!abc/root", "**/important.txt",
                "!nested/sub/deep.txt", "build/", "build2", "*.log",
                "!keep.log", r"trail\ ", "[a-c]*.txt", "",
            ]))
        with open(os.path.join(root, "nested", ".gitignore"), "w") as f:
            f.write("*.txt\r\n!nested/n.txt\r\n")
        compare("ignore:edge_rules", [FD, "."], [FND, "--mode=fd", "."], root)
        compare("ignore:edge_rules_norg",
                [FD, "--no-require-git", "."],
                [FND, "--mode=fd", "--no-require-git", "."], root)

        # custom --ignore-file (low precedence; relative to search root)
        custom = os.path.join(helper, "custom.ignore")
        with open(custom, "w") as f:
            f.write("*.log\n!keep.log\n")
        compare("ignore:ignore_file",
                [FD, "--ignore-file", custom, "."],
                [FND, "--mode=fd", "--ignore-file", custom, "."], root)
        compare("ignore:ignore_file_sub",
                [FD, "--ignore-file", custom, ".", "a/x"],
                [FND, "--mode=fd", "--ignore-file", custom, ".", "a/x"], root)
        with open(custom, "w") as f:
            f.write("a/*.log\n")
        compare("ignore:ignore_file_relative_pattern",
                [FD, "--ignore-file", custom, "."],
                [FND, "--mode=fd", "--ignore-file", custom, "."], root)

        # Precedence: local .gitignore overrides low-precedence custom file.
        prec = os.path.join(root, "prec")
        os.makedirs(prec, exist_ok=True)
        with open(os.path.join(prec, ".gitignore"), "w") as f:
            f.write("!keep.log\n")
        open(os.path.join(prec, "keep.log"), "wb").close()
        open(os.path.join(prec, "drop.log"), "wb").close()
        with open(custom, "w") as f:
            f.write("*.log\n")
        compare("ignore:custom_precedence",
                [FD, "--ignore-file", custom, "."],
                [FND, "--mode=fd", "--ignore-file", custom, "."], root)

        # Nested git repository boundary:
        # outer .gitignore does not apply inside nested repo, outer .ignore does.
        nested = tempfile.mkdtemp(prefix="fnd_ign_nested_")
        try:
            for d in [".git", "nested/.git", "nested/.git/info"]:
                os.makedirs(os.path.join(nested, d), exist_ok=True)
            with open(os.path.join(nested, ".gitignore"), "w") as f:
                f.write("*.log\n")
            with open(os.path.join(nested, ".ignore"), "w") as f:
                f.write("*.tmp\n")
            with open(os.path.join(nested, "nested", ".gitignore"), "w") as f:
                f.write("!x.log\n")
            for rel in ["x.log", "keep.log", "keep.tmp", "nested/x.log",
                        "nested/keep.log", "nested/keep.tmp"]:
                open(os.path.join(nested, rel), "wb").close()
            compare("ignore:nested_repo",
                    [FD, "."], [FND, "--mode=fd", "."], nested)
            compare("ignore:nested_repo_norg",
                    [FD, "--no-require-git", "."],
                    [FND, "--mode=fd", "--no-require-git", "."], nested)
        finally:
            shutil.rmtree(nested, ignore_errors=True)

        # .git as a file (worktree/submodule)
        wt = tempfile.mkdtemp(prefix="fnd_ign_wt_")
        try:
            os.makedirs(os.path.join(wt, "sub"))
            with open(os.path.join(wt, ".git"), "w") as f:
                f.write("gitdir: ../fake\n")
            with open(os.path.join(wt, ".gitignore"), "w") as f:
                f.write("*.log\n")
            for rel in ["x.log", "a.txt", "sub/y.log"]:
                open(os.path.join(wt, rel), "wb").close()
            compare("ignore:git_file", [FD, "."], [FND, "--mode=fd", "."], wt)
        finally:
            shutil.rmtree(wt, ignore_errors=True)

        # Global git ignore (XDG_CONFIG_HOME/git/ignore) and core.excludesFile
        home = tempfile.mkdtemp(prefix="fnd_home_")
        repo = tempfile.mkdtemp(prefix="fnd_ign_repo_")
        nogit = tempfile.mkdtemp(prefix="fnd_ign_nogit_")
        try:
            os.makedirs(os.path.join(home, ".config", "git"))
            with open(os.path.join(home, ".config", "git", "ignore"), "w") as f:
                f.write("*.tmp\n")
            os.makedirs(os.path.join(repo, ".git"))
            open(os.path.join(repo, "a.tmp"), "wb").close()
            open(os.path.join(repo, "b.txt"), "wb").close()
            open(os.path.join(nogit, "c.tmp"), "wb").close()
            open(os.path.join(nogit, "d.txt"), "wb").close()
            env = {"HOME": home, "XDG_CONFIG_HOME": os.path.join(home, ".config")}
            compare("ignore:global_xdg_in_git",
                    [FD, "."], [FND, "--mode=fd", "."], repo, env_a=env, env_b=env)
            compare("ignore:global_xdg_no_require_git",
                    [FD, "--no-require-git", "."],
                    [FND, "--mode=fd", "--no-require-git", "."], nogit,
                    env_a=env, env_b=env)
            compare("ignore:global_xdg_outside_git",
                    [FD, "."], [FND, "--mode=fd", "."], nogit, env_a=env, env_b=env)
            r = run([FND, "--mode=fd", "--no-global-ignore-file", "--no-require-git", "."],
                    nogit, env)
            report(r.returncode == 0 and out_lines(r) == [b"c.tmp", b"d.txt"],
                   "ignore:no_global_ignore_file",
                   f"rc={r.returncode} out={out_lines(r)}")

            cfg_ignore = os.path.join(helper, "config.ignore")
            with open(cfg_ignore, "w") as f:
                f.write("*.log\n!keep.log\n")
            with open(os.path.join(home, ".gitconfig"), "w") as f:
                f.write(f"[core]\n\texcludesFile = {cfg_ignore}\n")
            open(os.path.join(nogit, "a.log"), "wb").close()
            open(os.path.join(nogit, "keep.log"), "wb").close()
            compare("ignore:core_excludes_file",
                    [FD, "--no-require-git", "."],
                    [FND, "--mode=fd", "--no-require-git", "."], nogit,
                    env_a=env, env_b=env)
        finally:
            shutil.rmtree(home, ignore_errors=True)
            shutil.rmtree(repo, ignore_errors=True)
            shutil.rmtree(nogit, ignore_errors=True)
    finally:
        shutil.rmtree(root, ignore_errors=True)
        shutil.rmtree(helper, ignore_errors=True)


def test_concurrency_stress():
    stress = tempfile.mkdtemp(prefix="fnd_stress_")
    try:
        big = os.path.join(stress, "big")
        os.makedirs(big)
        nfiles = 12000
        for i in range(nfiles):
            fd = os.open(os.path.join(big, f"f{i:05d}.txt"),
                         os.O_WRONLY | os.O_CREAT, 0o644)
            os.close(fd)
        for d in range(30):
            dp = os.path.join(big, f"d{d}")
            os.makedirs(dp)
            for j in range(20):
                open(os.path.join(dp, f"x{j}.c"), "wb").close()

        # Reference output with default shard chunk.
        ref = run([FND, "--mode=fd", "-j", "4", "."], stress)
        ref_lines = out_lines(ref)
        report(ref.returncode == 0 and len(ref_lines) == nfiles + 30 * 20 + 30 + 1,
               "stress:reference_count",
               f"rc={ref.returncode} lines={len(ref_lines)}")

        ok = True
        detail = []
        for chunk in ("17", "64", "512"):
            for rep in range(2):
                r = run([FND, "--mode=fd", "-j", "4", "."], stress,
                        {"FND_SHARD_CHUNK": chunk})
                if r.returncode != 0 or out_lines(r) != ref_lines:
                    ok = False
                    detail.append((chunk, rep, r.returncode,
                                   len(out_lines(r)), len(ref_lines)))
        report(ok, "stress:shard_chunk_variants", str(detail[:5]))

        # Find-mode filtering across the same sharded data.
        ref_f = run([FND, "-j", "4", ".", "-type", "f", "-name", "*.c"], stress)
        r = run([FND, "-j", "4", ".", "-type", "f", "-name", "*.c"], stress,
                {"FND_SHARD_CHUNK": "17"})
        report(ref_f.returncode == 0 and r.returncode == 0 and
               out_lines(ref_f) == out_lines(r) and
               len(out_lines(ref_f)) == 30 * 20,
               "stress:find_mode_sharded",
               f"rf_rc={ref_f.returncode} r_rc={r.returncode} "
               f"rf={len(out_lines(ref_f))} r={len(out_lines(r))}")

        # Early termination via max-results must be repeatable and bounded.
        mr_ok = True
        for rep in range(12):
            r = run([FND, "--mode=fd", "-j", "4", "--max-results", "50"], stress,
                    {"FND_SHARD_CHUNK": "17"})
            if r.returncode != 0 or len(r.stdout.splitlines()) != 50:
                mr_ok = False
                break
        report(mr_ok, "stress:max_results_repeatable")

        # SIGINT must terminate promptly with a signal exit status (130 after
        # graceful handler, or -SIGINT if it arrived before handler install).
        # Under ASan, a graceful exit also runs leak checking.
        if nfiles >= 1000:
            p = subprocess.Popen([FND, "--mode=fd", "-j", "4", "-S", "+0b"],
                                 cwd=stress, stdout=subprocess.DEVNULL,
                                 stderr=subprocess.PIPE)
            time.sleep(0.001)
            timed_out = False
            try:
                p.send_signal(signal.SIGINT)
                try:
                    _, err = p.communicate(timeout=5)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.communicate()
                    timed_out = True
                    err = b""
            except ProcessLookupError:
                _, err = p.communicate()
            rc = p.returncode
            if timed_out:
                report(False, "stress:sigint_terminates",
                       "process did not exit within 5s")
            elif rc == 0:
                # Extremely fast completion before signal arrived: acceptable
                # only if traversal genuinely finished; not a cancellation test.
                report(False, "stress:sigint_terminates",
                       "process finished before SIGINT was delivered")
            elif rc not in (130, -signal.SIGINT):
                report(False, "stress:sigint_terminates",
                       f"unexpected rc={rc} err={err[:500]!r}")
            else:
                report(True, "stress:sigint_terminates")
    finally:
        shutil.rmtree(stress, ignore_errors=True)


def test_random_tree_diff():
    seed_env = os.environ.get("FND_RANDOM_SEED")
    try:
        seed = int(seed_env) if seed_env is not None else 20241217
    except ValueError:
        seed = 20241217
    rng = random.Random(seed)
    root = tempfile.mkdtemp(prefix=f"fnd_rand_{seed}_")
    try:
        print(f"random differential seed={seed}")
        os.makedirs(os.path.join(root, ".git", "info"))
        dirs = ["."]
        fixed_dirs = ["src", "docs", "sub", "deep", "node_modules",
                      "build", "logs", ".hidden"]
        for d in fixed_dirs:
            os.makedirs(os.path.join(root, d), exist_ok=True)
            dirs.append(d)
        for i in range(14):
            parent = rng.choice(dirs)
            name = f"d{i}" if rng.random() > 0.2 else f".d{i}"
            rel = os.path.normpath(os.path.join(parent, name))
            os.makedirs(os.path.join(root, rel), exist_ok=True)
            dirs.append(rel)
        for i in range(140):
            parent = rng.choice(dirs)
            base = rng.choice(["file", "data", "note", "keep", "debug", "tmp"])
            ext = rng.choice([".c", ".txt", ".log", ".tmp", ".bak", ".js"])
            dot = "." if rng.random() < 0.15 else ""
            rel = os.path.join(parent, f"{dot}{base}_{i}{ext}")
            p = os.path.join(root, rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "wb") as f:
                f.write(b"x" * rng.randint(0, 50))

        root_patterns = rng.sample([
            "*.log\n", "!keep.log\n", "build/\n", "node_modules/\n",
            "**/tmp_*\n", "sub/*.txt\n", "/logs/\n", "!docs/*.c\n",
            "debug_*\n",
        ], k=5)
        with open(os.path.join(root, ".gitignore"), "w") as f:
            f.write("".join(root_patterns))
        with open(os.path.join(root, "src", ".gitignore"), "w") as f:
            f.write("*.tmp\n!keep.tmp\n")
        with open(os.path.join(root, "docs", ".ignore"), "w") as f:
            f.write("*.bak\n")
        with open(os.path.join(root, "sub", ".fdignore"), "w") as f:
            f.write("*.js\n")

        files_for_links = []
        for dp, _dns, fns in os.walk(root):
            if ".git" in dp.split(os.sep):
                continue
            for fn in fns:
                files_for_links.append(os.path.relpath(os.path.join(dp, fn), root))
                if len(files_for_links) >= 20:
                    break
            if len(files_for_links) >= 20:
                break
        target_dir = rng.choice([d for d in dirs if d != "."])
        os.symlink(target_dir, os.path.join(root, "link_dir"))
        if files_for_links:
            os.symlink(rng.choice(files_for_links), os.path.join(root, "link_file"))
        os.symlink("nowhere", os.path.join(root, "broken_link"))

        if FD:
            fd_queries = [
                [], ["-H"], ["-u"], ["-I"], ["-t", "f"], ["-t", "d"],
                ["-t", "l"], ["-e", "c"], ["-g", "*.txt"], ["-d", "2"],
                ["--no-require-git"], ["-a", "-t", "d"], ["-S", "+0b"],
            ]
            for i, q in enumerate(fd_queries):
                compare(f"random:{seed}:fd:{i}", [FD] + q, [FND, "--mode=fd"] + q, root)
        if FIND:
            find_queries = [
                [".", "-name", "*.c"],
                [".", "-type", "f"],
                [".", "-type", "d"],
                [".", "-maxdepth", "2"],
                [".", "-type", "f", "-size", "+0c"],
                [".", "-empty"],
                [".", "-mindepth", "2", "-name", "*.txt"],
                ["-L", ".", "-type", "f"],
                [".", "-type", "l"],
            ]
            for i, q in enumerate(find_queries):
                compare(f"random:{seed}:find:{i}", [FIND] + q, [FND] + q, root)
    finally:
        shutil.rmtree(root, ignore_errors=True)


def test_p2_features():
    root = tempfile.mkdtemp(prefix="fnd_p2_")
    try:
        os.makedirs(os.path.join(root, ".git"))
        for d in ["sub/deep", "build", "node_modules/x", "pdir/sub"]:
            os.makedirs(os.path.join(root, d), exist_ok=True)
        for rel, data in [
            ("a.txt", b""), ("b.c", b"xx"), ("sub/c.txt", b"x"),
            ("sub/deep/d.log", b"x"), ("build/x", b"x"),
            ("node_modules/x/y", b"x"), ("pdir/sub/f", b"x"),
            ("old.txt", b"x"),
        ]:
            with open(os.path.join(root, rel), "wb") as f:
                f.write(data)
        os.chmod(os.path.join(root, "a.txt"), 0o755)
        old = os.path.join(root, "old.txt")
        os.utime(old, (946684800, 946684800))  # 2000-01-01
        os.symlink("a.txt", os.path.join(root, "link"))
        os.symlink("sub", os.path.join(root, "linkdir"))

        if FD:
            fd_cases = [
                ("and", ["-g", "*", "--and", "*.txt", "."]),
                ("owner", ["--owner", f"{os.getuid()}", "."]),
                ("owner_neg", ["--owner", f"!{os.getuid()}", "."]),
                ("owner_group", ["--owner", f":{os.getgid()}", "."]),
                ("prune", ["--prune", "pdir", "."]),
                ("strip_always", ["--strip-cwd-prefix", ".", "-t", "f"]),
                ("strip_never", ["--strip-cwd-prefix=never", ".", "-t", "f"]),
                ("strip_auto", ["--strip-cwd-prefix=auto", ".", "-t", "f"]),
                ("newer_alias", ["--newer", "2020-01-01", "."]),
                ("older_alias", ["--older", "2020-01-01", "."]),
                ("changed_after_dur", ["--changed-after", "2weeks", "."]),
                ("changed_within_date", ["--changed-within", "2020-01-01", "."]),
            ]
            for name, args in fd_cases:
                compare(f"p2:fd:{name}", [FD] + args, [FND, "--mode=fd"] + args, root)
            compare("p2:fd:exec_x_plain",
                    [FD, "-t", "f", "a.txt", "-x", "echo"],
                    [FND, "--mode=fd", "-t", "f", "a.txt", "-x", "echo"], root)
            compare("p2:fd:exec_x_placeholder",
                    [FD, "-t", "f", "a.txt", "-x", "echo", "PRE", "{}", "POST"],
                    [FND, "--mode=fd", "-t", "f", "a.txt", "-x", "echo", "PRE", "{}", "POST"],
                    root)
            def toks(res):
                return sorted(res.stdout.split())
            r1 = run([FD, "-t", "f", ".", "-X", "echo", "PRE", "{}", "POST"], root)
            r2 = run([FND, "--mode=fd", "-t", "f", ".", "-X", "echo", "PRE", "{}", "POST"], root)
            report(r1.returncode == r2.returncode == 0 and toks(r1) == toks(r2),
                   "p2:fd:exec_X_placeholder",
                   f"fd={r1.stdout[:200]!r} fnd={r2.stdout[:200]!r}")
            r1 = run([FD, "-t", "f", ".", "--batch-size", "2", "-X", "echo"], root)
            r2 = run([FND, "--mode=fd", "-t", "f", ".", "--batch-size", "2", "-X", "echo"], root)
            report(r1.returncode == r2.returncode == 0 and
                   toks(r1) == toks(r2),
                   "p2:fd:exec_X_batch_size",
                   f"fd={r1.stdout[:200]!r} fnd={r2.stdout[:200]!r}")
            if os.path.isdir("/dev"):
                compare("p2:fd:one_file_system",
                        [FD, "--one-file-system", "-t", "d", "-d", "1", ".", "/dev"],
                        [FND, "--mode=fd", "--one-file-system", "-t", "d", "-d", "1", ".", "/dev"],
                        root)

        if FIND:
            ref = os.path.join(root, "b.c")
            for name, args in [
                ("newer", [".", "-maxdepth", "1", "-newer", ref]),
                ("newermt", [".", "-maxdepth", "1", "-newermt", "2020-01-01"]),
                ("samefile", [".", "-maxdepth", "1", "-samefile", ref]),
                ("prune", [".", "-maxdepth", "2", "-path", "./pdir",
                           "-prune", "-o", "-print"]),
                ("print0", [".", "-maxdepth", "1", "-name", "*.txt", "-print0"]),
            ]:
                if name == "print0":
                    compare(f"p2:find:{name}", [FIND] + args, [FND] + args,
                            root, nul=True)
                else:
                    compare(f"p2:find:{name}", [FIND] + args, [FND] + args, root)
            ino = os.stat(ref).st_ino
            compare("p2:find:links_inum",
                    [FIND, ref, "-links", "1", "-inum", str(ino)],
                    [FND, ref, "-links", "1", "-inum", str(ino)], root)
            compare("p2:find:printf",
                    [FIND, ".", "-maxdepth", "1",
                     "-printf", "%p|%f|%h|%P|%H|%s|%y|%Y|%m|%M|%u|%g|%U|%G|%i|%n|%d|%l\n"],
                    [FND, ".", "-maxdepth", "1",
                     "-printf", "%p|%f|%h|%P|%H|%s|%y|%Y|%m|%M|%u|%g|%U|%G|%i|%n|%d|%l\n"],
                    root)
            compare("p2:find:exec_semi",
                    [FIND, ".", "-maxdepth", "1", "-name", "a.txt",
                     "-exec", "echo", "PRE", "{}", "POST", ";"],
                    [FND, ".", "-maxdepth", "1", "-name", "a.txt",
                     "-exec", "echo", "PRE", "{}", "POST", ";"], root)
            r1 = run([FIND, ".", "-maxdepth", "1", "-name", "*.txt",
                      "-exec", "echo", "{}", "+"], root)
            r2 = run([FND, ".", "-maxdepth", "1", "-name", "*.txt",
                      "-exec", "echo", "{}", "+"], root)
            report(r1.returncode == r2.returncode == 0 and
                   sorted(r1.stdout.split()) == sorted(r2.stdout.split()),
                   "p2:find:exec_plus")
            compare("p2:find:execdir",
                    [FIND, "sub", "-maxdepth", "1", "-name", "c.txt",
                     "-execdir", "echo", "{}", ";"],
                    [FND, "sub", "-maxdepth", "1", "-name", "c.txt",
                     "-execdir", "echo", "{}", ";"], root)
            # -quit stops after first match: only output line count matters.
            r = run([FND, ".", "-name", "a.txt", "-print", "-quit"], root)
            report(r.returncode == 0 and r.stdout.splitlines() == [b"./a.txt"],
                   "p2:find:quit", f"rc={r.returncode} out={r.stdout[:200]!r}")
            # -ls: verify it emits a parseable listing line with expected fields.
            r = run([FND, ".", "-maxdepth", "1", "-name", "a.txt", "-ls"], root)
            line = r.stdout.decode("utf-8", "replace").strip()
            report(r.returncode == 0 and "./a.txt" in line and
                   "-rwxr-xr-x" in line and " sinan " in line or
                   (r.returncode == 0 and "./a.txt" in line and
                    "-rwxr-xr-x" in line),
                   "p2:find:ls", f"out={line!r}")
            # -files0-from
            list0 = os.path.join(root, "roots0")
            with open(list0, "wb") as f:
                f.write(b"a.txt\0sub\0")
            compare("p2:find:files0_from",
                    [FIND, "-files0-from", list0, "-type", "f", "-printf", "%p\n"],
                    [FND, "-files0-from", list0, "-type", "f", "-printf", "%p\n"],
                    root)
            if os.path.isdir("/dev"):
                compare("p2:find:xdev",
                        [FIND, "/dev", "-maxdepth", "2", "-xdev", "-type", "d"],
                        [FND, "/dev", "-maxdepth", "2", "-xdev", "-type", "d"],
                        root)
            # -delete: compare resulting tree against find on a copy.
            d1 = tempfile.mkdtemp(prefix="fnd_del1_")
            d2 = tempfile.mkdtemp(prefix="fnd_del2_")
            try:
                shutil.rmtree(d1); shutil.rmtree(d2)
                shutil.copytree(root, d1, symlinks=True)
                shutil.copytree(root, d2, symlinks=True)
                r1 = run([FIND, ".", "-name", "*.log", "-delete"], d1)
                r2 = run([FND, ".", "-name", "*.log", "-delete"], d2)
                def snap(base):
                    out = []
                    for dp, dns, fns in os.walk(base):
                        rel = os.path.relpath(dp, base)
                        out.append("D " + rel)
                        for fn in fns:
                            out.append("F " + os.path.join(rel, fn))
                    return sorted(out)
                report(r1.returncode == r2.returncode == 0 and
                       snap(d1) == snap(d2),
                       "p2:find:delete_files",
                       f"rc={r1.returncode}/{r2.returncode}")
            finally:
                shutil.rmtree(d1, ignore_errors=True)
                shutil.rmtree(d2, ignore_errors=True)
    finally:
        shutil.rmtree(root, ignore_errors=True)


def test_p3_features():
    root = tempfile.mkdtemp(prefix="fnd_p3_")
    try:
        os.makedirs(os.path.join(root, "d1", "d2"))
        os.makedirs(os.path.join(root, "d3"))
        for rel, data in [("a.txt", b"a"), ("d1/b.txt", b"bb"),
                          ("d1/e.txt", b"be"),
                          ("d1/d2/c.txt", b"ccc"), ("d3/d.txt", b"dddd"),
                          ("old", b"old")]:
            with open(os.path.join(root, rel), "wb") as f:
                f.write(data)
        oldt = time.time() - 3600
        os.utime(os.path.join(root, "old"), (oldt, oldt))
        newer = os.path.join(root, "newer")
        with open(newer, "wb") as f:
            f.write(b"new")
        os.utime(newer, None)

        if FIND:
            # Strict -depth: parent appears after children and matches find.
            r = run([FND, root, "-depth", "-printf", "%p\n"], "/")
            lines = r.stdout.decode().splitlines()
            idx_d1 = lines.index(os.path.join(root, "d1"))
            idx_d2 = lines.index(os.path.join(root, "d1", "d2"))
            idx_c = lines.index(os.path.join(root, "d1", "d2", "c.txt"))
            report(idx_d1 > idx_d2 > idx_c, "p3:depth_postorder",
                   f"lines={lines}")
            compare("p3:depth_empty",
                    [FIND, root, "-depth", "-empty"],
                    [FND, root, "-depth", "-empty"], "/")
            # fprint/fprint0/fprintf
            for kind, args in [("fprint", ["-fprint", "{out}"]),
                               ("fprint0", ["-fprint0", "{out}"]),
                               ("fprintf", ["-fprintf", "{out}", "%p|%y\n"])]:
                fa = os.path.join(root, f"find_{kind}.out")
                fb = os.path.join(root, f"fnd_{kind}.out")
                af = [a.replace("{out}", fa) for a in args]
                bf = [a.replace("{out}", fb) for a in args]
                ra = run([FIND, root, "-name", "*.txt"] + af, "/")
                rb = run([FND, root, "-name", "*.txt"] + bf, "/")
                da = open(fa, "rb").read() if os.path.exists(fa) else b""
                db = open(fb, "rb").read() if os.path.exists(fb) else b""
                report(ra.returncode == rb.returncode == 0 and
                       sorted(da.split(b"\0" if kind == "fprint0" else b"\n")) ==
                       sorted(db.split(b"\0" if kind == "fprint0" else b"\n")),
                       f"p3:{kind}", f"a={da[:200]!r} b={db[:200]!r} "
                                     f"ra={ra.returncode} rb={rb.returncode}")
            # -newerXY combinations
            for flag in ["-newermm", "-neweram", "-newercm"]:
                compare(f"p3:{flag}",
                        [FIND, root, flag, os.path.join(root, "old")],
                        [FND, root, flag, os.path.join(root, "old")], "/")
            compare("p3:newermt",
                    [FIND, root, "-newermt", "2000-01-01"],
                    [FND, root, "-newermt", "2000-01-01"], "/")

            # -execdir ... + groups per directory
            r = run([FND, root, "-name", "*.txt", "-execdir", "echo", "{}", "+"], "/")
            glines = [l for l in r.stdout.decode().splitlines() if l.strip()]
            ok = r.returncode == 0 and len(glines) == 4
            grouped = False
            for line in glines:
                toks = line.split()
                dirs = {os.path.dirname(os.path.abspath(
                    os.path.join(root, t[2:]) if t.startswith("./") else t)) for t in toks}
                ok = ok and len(dirs) == 1
                if len(toks) >= 2:
                    grouped = True
            ok = ok and grouped
            report(ok, "p3:execdir_plus_grouped", f"out={r.stdout!r}")
            # -ls simple line alignment with GNU find
            compare("p3:ls_simple",
                    [FIND, root, "-name", "a.txt", "-ls"],
                    [FND, root, "-name", "a.txt", "-ls"], "/",
                    env_a={"LC_ALL": "C", "TZ": "UTC"},
                    env_b={"LC_ALL": "C", "TZ": "UTC"})
            # -depth -delete leaves the same tree as find
            da = tempfile.mkdtemp(prefix="fnd_del_find_")
            db = tempfile.mkdtemp(prefix="fnd_del_fnd_")
            try:
                for d in (da, db):
                    os.makedirs(os.path.join(d, "x", "y"))
                    open(os.path.join(d, "x", "y", "f"), "wb").close()
                    open(os.path.join(d, "keep"), "wb").close()
                run([FIND, da, "-name", "f", "-delete"], "/")
                run([FND, db, "-name", "f", "-delete"], "/")
                la = sorted(os.path.relpath(os.path.join(dp, f), da)
                            for dp, dn, fn in os.walk(da) for f in fn + dn)
                lb = sorted(os.path.relpath(os.path.join(dp, f), db)
                            for dp, dn, fn in os.walk(db) for f in fn + dn)
                report(la == lb, "p3:delete_parity", f"a={la} b={lb}")
            finally:
                shutil.rmtree(da, ignore_errors=True)
                shutil.rmtree(db, ignore_errors=True)

        # fd extension options
        r = run([FND, "--mode=fd", "--format", "{}|{/}|{//}|{/.}", "-t", "f", ".", "."], root)
        report(r.returncode == 0 and
               b"./d1/d2/c.txt|c.txt|./d1/d2|c" in r.stdout,
               "p3:fd_format", f"out={r.stdout[:300]!r}")
        r = run([FND, "--mode=fd", "--list-details", "-t", "f", ".", root], root)
        report(r.returncode == 0 and b"a.txt" in r.stdout and b"-rw" in r.stdout,
               "p3:fd_list_details",
               f"rc={r.returncode} out={r.stdout[:300]!r} err={r.stderr[:500]!r}")
        r = run([FND, "--mode=fd", "--hyperlink=always", "-t", "f", ".", root], root)
        report(r.returncode == 0 and b"\x1b]8;;file://" in r.stdout and
               b"\x1b]8;;\x1b\\" in r.stdout,
               "p3:fd_hyperlink", f"out={r.stdout[:200]!r}")
        r = run([FND, "--mode=fd", "--strip-cwd-prefix=always", ".", root], root)
        report(r.returncode != 0 and b"cannot be used with" in r.stderr,
               "p3:fd_strip_conflict", f"rc={r.returncode} err={r.stderr!r}")

        # EPIPE: fd mode returns 1 without SIGPIPE, find mode uses SIGPIPE
        big = os.path.join(root, "bigpipe")
        os.makedirs(big)
        for i in range(12000):
            open(os.path.join(big, f"p{i:05d}"), "wb").close()
        for name, cmd in [("fd", [FND, "--mode=fd", ".", "bigpipe"]),
                          ("find", [FND, "bigpipe", "-type", "f"])]:
            p = subprocess.Popen(cmd, cwd=root, stdout=subprocess.PIPE,
                                 stderr=subprocess.DEVNULL)
            p.stdout.read(32)
            p.stdout.close()
            rc = p.wait(timeout=30)
            if name == "fd":
                report(rc == 1, "p3:epipe_fd", f"rc={rc}")
            else:
                report(rc == -signal.SIGPIPE, "p3:epipe_find_sigpipe",
                       f"rc={rc}")
    finally:
        shutil.rmtree(root, ignore_errors=True)


def main():
    global FD
    print(f"fnd: {FND}")
    print(f"fd: {FD or '(not found; use --fd PATH or FND_TEST_FD to enable fd differential tests)'}")
    if FD:
        if not (os.path.isfile(FD) and os.access(FD, os.X_OK)):
            if FD_EXPLICIT:
                report(False, "required:fd_executable",
                       f"fd missing or not executable: {FD}")
                print("\n0 passed, 1 failed")
                return 1
            print(f"note: fd reference disabled (not executable: {FD})",
                  flush=True)
            FD = None
        else:
            try:
                fv = subprocess.run([FD, "--version"], stdout=subprocess.PIPE,
                                    stderr=subprocess.PIPE, timeout=30)
            except Exception as e:
                if FD_EXPLICIT:
                    report(False, "required:fd_runs", f"{FD}: {e}")
                    print("\n0 passed, 1 failed")
                    return 1
                print(f"note: fd reference disabled ({FD}: {e})", flush=True)
                FD = None
            else:
                if fv.returncode != 0 or not (
                        b"fd " in fv.stdout or b"fdfind " in fv.stdout):
                    if FD_EXPLICIT:
                        report(False, "required:fd_runs",
                               f"rc={fv.returncode} out={fv.stdout[:200]!r} "
                               f"err={fv.stderr[:200]!r}")
                        print("\n0 passed, 1 failed")
                        return 1
                    print(f"note: fd reference disabled ({FD} --version failed)",
                          flush=True)
                    FD = None
    else:
        print("note: fd not found; skipping fd differential tests "
              "(use --fd PATH or FND_TEST_FD)", flush=True)
    root = tempfile.mkdtemp(prefix="fnd_it_")
    try:
        build_tree(root)
        make_large(root)

        if FD:
            fd_cases = [
                ("default", []),
                ("hidden", ["-H"]),
                ("unrestricted", ["-u"]),
                ("no_require_git", ["--no-require-git"]),
                ("no_ignore", ["-I"]),
                ("glob", ["-g", "*.c"]),
                ("ext", ["-e", "c"]),
                ("fixed", ["-F", "keep"]),
                ("exclude", ["-E", "*.txt"]),
                ("type_f", ["-t", "f"]),
                ("type_d", ["-t", "d"]),
                ("type_l", ["-t", "l"]),
                ("type_x", ["-t", "x"]),
                ("type_e", ["-t", "e"]),
                ("max_depth", ["-d", "1"]),
                ("min_depth", ["--min-depth", "2"]),
                ("full_path_regex", ["-p", "sub/.*c$"]),
                ("full_path_glob", ["-g", "-p", "**/*.c"]),
                ("absolute_dirs", ["-a", "-t", "d"]),
                ("size_pos", ["-S", "+0b"]),
                ("size_zero", ["-S", "0b"]),
                ("size_neg", ["-S", "-1b"]),
                ("ext_case", ["-s", "-e", "c"]),
                ("multi_roots", [".", "sub", "dir1"]),
                ("explicit_dot", [r"\.c$", "."]),
                ("regex_case", ["-i", "b"]),
                ("ignore_parent", ["--no-ignore-parent"]),
                ("root_trailing_slash", [r"\.c$", "sub/"]),
                ("root_dot_slash", [r"\.c$", "./sub/"]),
                ("absolute_full_path", ["-a", "-p", "sub/.*c$"]),
                ("shard", []),
            ]
            for name, args in fd_cases:
                env_b = {"FND_SHARD_CHUNK": "37"} if name == "shard" else None
                compare(f"fd:{name}", [FD] + args, [FND, "--mode=fd"] + args, root, env_b=env_b)
            # NUL-separated output
            compare("fd:print0", [FD, "-0"], [FND, "--mode=fd", "-0"], root, nul=True)
            compare("fd:print0_dirs", [FD, "-0", "-t", "d"],
                    [FND, "--mode=fd", "-0", "-t", "d"], root, nul=True)
        else:
            print("SKIP fd comparisons (fd not installed)")

        if FIND:
            find_cases = [
                ("name", [".", "-name", "*.c"]),
                ("iname", [".", "-iname", "*.c"]),
                ("type_f", [".", "-type", "f"]),
                ("type_d", [".", "-type", "d"]),
                ("type_l", [".", "-type", "l"]),
                ("type_p", [".", "-type", "p"]),
                ("maxdepth", [".", "-maxdepth", "2", "-name", "*.txt"]),
                ("mindepth", [".", "-mindepth", "2", "-name", "*.txt"]),
                ("size_gt", [".", "-type", "f", "-size", "+5c"]),
                ("size_lt", [".", "-type", "f", "-size", "-10c"]),
                ("size_eq", [".", "-type", "f", "-size", "5c"]),
                ("empty", [".", "-empty"]),
                ("perm_exact", [".", "-type", "f", "-perm", "644"]),
                ("perm_all", [".", "-type", "f", "-perm", "-u+x"]),
                ("perm_any", [".", "-type", "f", "-perm", "/111"]),
                ("perm_symbolic", [".", "-type", "f", "-perm", "u=rw"]),
                ("not", [".", "-name", "*.c", "-not", "-name", "B*"]),
                ("or", [".", "(", "-name", "*.c", "-o", "-name", "*.txt", ")"]),
                ("path", [".", "-path", "./sub/*"]),
                ("regex", [".", "-regex", ".*\\.c"]),
                ("mtime_old", [".", "-maxdepth", "1", "-type", "f", "-mtime", "+2"]),
                ("mtime_recent", [".", "-maxdepth", "1", "-type", "f", "-mtime", "-1"]),
                ("maxdepth0", [".", "-maxdepth", "0"]),
                ("follow", ["-L", ".", "-name", "*.c"]),
                ("follow_type_f", ["-L", ".", "-type", "f"]),
                ("multi_roots", ["sub", "dir1", "-name", "*.txt"]),
                ("root_file", ["a.c", "-name", "*.*"]),
            ]
            for name, args in find_cases:
                find_cmd = [FIND] + args
                # fnd uses the same find-style tokens; for -L we must keep it
                # before the root just like find.
                fnd_cmd = [FND] + args
                if args and args[0] == "-L":
                    fnd_cmd = [FND, "-L"] + args[1:]
                    find_cmd = [FIND, "-L"] + args[1:]
                compare(f"find:{name}", find_cmd, fnd_cmd, root)
            compare("find:print0",
                    [FIND, ".", "-type", "f", "-print0"],
                    [FND, ".", "-type", "f", "-print0"], root, nul=True)
        else:
            print("SKIP find comparisons (find not installed)")

        # max-results is deterministic even under threads
        r = run([FND, "--mode=fd", "--max-results", "5"], root)
        report(r.returncode == 0 and len(r.stdout.splitlines()) == 5,
               "max_results",
               f"rc={r.returncode} lines={len(r.stdout.splitlines())}")

        # Stats: pure name matching should never stat.
        r = run([FND, "--mode=fd", "-g", "*.c", "--stats"], root)
        st = stats_from(r.stderr.decode("utf-8", "replace"))
        report(st.get("statx_sync") == "0" and st.get("statx_uring_req") == "0",
               "stats:no_stat_on_name_match", f"stats={st}")
        report(all(k in st for k in ("phase_scan_ms", "phase_match_ms",
                                     "phase_statx_ms", "phase_output_ms",
                                     "utilization_pct")),
               "stats:phase_timing_fields", f"stats={st}")

        # JSON stats via environment variable (also works without --stats).
        r = run([FND, "--mode=fd", "-g", "*.c"], root, {"FND_STATS_JSON": "1"})
        err = r.stderr.decode("utf-8", "replace")
        jm = re.search(r"fnd stats-json: (\{.*\})", err)
        try:
            jstats = json.loads(jm.group(1)) if jm else None
        except Exception:
            jstats = None
        report(jstats is not None and jstats.get("threads") >= 1 and
               "phase_scan_ms" in jstats and "utilization_pct" in jstats,
               "stats:json_output", f"stderr={err[:300]!r}")
        r = run([FND, "--mode=fd", "-g", "*.c"], root, {"FND_DEBUG": "1"})
        err = r.stderr.decode("utf-8", "replace")
        report(r.returncode == 0 and "fnd debug: start" in err and
               "fnd debug: done" in err,
               "stats:debug_log", f"stderr={err[:300]!r}")

        # SIMD literal-prefilter path must match the scalar fallback exactly.
        r_simd = run([FND, "--mode=fd", "-g", "*.c", ".", "matrix"], root) if os.path.isdir(os.path.join(root, "matrix")) else None
        if r_simd is not None:
            r_scalar = run([FND, "--mode=fd", "-g", "*.c", ".", "matrix"], root,
                           {"FND_SIMD": "0"})
            report(out_lines(r_simd) == out_lines(r_scalar),
                   "simd:scalar_equivalence",
                   f"rc={r_simd.returncode}/{r_scalar.returncode}")
        r_rx = run([FND, "--mode=fd", "^src_.*\\.c$", "--stats"], root)
        r_rx0 = run([FND, "--mode=fd", "^src_.*\\.c$", "--stats"], root,
                    {"FND_SIMD": "0"})
        report(out_lines(r_rx) == out_lines(r_rx0),
               "simd:regex_prefilter_equivalence",
               f"rc={r_rx.returncode}/{r_rx0.returncode}")

        # Batched statx via io_uring and fallback produce identical output.
        r1 = run([FND, "--mode=fd", "-S", "+0b", "--stats"], root,
                 {"FND_URING_FORCE": "1"})
        r2 = run([FND, "--mode=fd", "-S", "+0b", "--stats"], root,
                 {"FND_NO_URING": "1", "FND_URING_FORCE": "1"})
        st1 = stats_from(r1.stderr.decode("utf-8", "replace"))
        st2 = stats_from(r2.stderr.decode("utf-8", "replace"))
        report(out_lines(r1) == out_lines(r2),
               "uring:fallback_equivalence",
               f"st1={st1} st2={st2}")
        if st2.get("statx_sync", "0") != "0" and "uring_available" not in st1:
            pass
        report(st2.get("statx_uring_req") == "0" and int(st2.get("statx_sync", "0")) > 0,
               "uring:disabled_uses_sync", f"stats={st2}")
        # If io_uring works in this environment, batching should be used.
        if int(st1.get("statx_uring_req", "0")) > 0:
            # Only symlink target checks use synchronous statx in this case.
            report(int(st1.get("statx_sync", "0")) <= 2,
                   "uring:batch_statx_mostly_batched", f"stats={st1}")
            # Small ring depth must split into multiple batches without
            # changing results.
            rd = run([FND, "--mode=fd", "-S", "+0b", "--stats"], root,
                     {"FND_URING_DEPTH": "8", "FND_URING_FORCE": "1"})
            std = stats_from(rd.stderr.decode("utf-8", "replace"))
            report(rd.returncode == 0 and out_lines(rd) == out_lines(r1) and
                   int(std.get("statx_uring_batches", "0")) > 1 and
                   std.get("statx_sync") == st1.get("statx_sync"),
                   "uring:depth_split",
                   f"stats={std}")
            # Invalid depth falls back to the default depth.
            ri = run([FND, "--mode=fd", "-S", "+0b"], root,
                     {"FND_URING_DEPTH": "bogus", "FND_URING_FORCE": "1"})
            report(ri.returncode == 0 and out_lines(ri) == out_lines(r1),
                   "uring:invalid_depth_env",
                   f"rc={ri.returncode}")

        # Sharding with small chunks should not drop or duplicate entries.
        if FD:
            compare("shard:tiny_chunk", [FD, "."], [FND, "--mode=fd", "."], root,
                    env_b={"FND_SHARD_CHUNK": "17"})
            compare("shard:find_mode", [FIND, ".", "-type", "f"],
                    [FND, ".", "-type", "f"], root,
                    env_b={"FND_SHARD_CHUNK": "17"})

        # CLI sanity
        r = run([FND, "--help"], root)
        report(r.returncode == 0 and b"Usage" in r.stdout, "cli:help")
        r = run([FND, "--version"], root)
        report(r.returncode == 0 and b"fnd" in r.stdout, "cli:version")
        r = run([FND, "--definitely-invalid"], root)
        report(r.returncode != 0, "cli:invalid_option")

        test_mode_and_find_fd_opts()
        test_edge_cases()
        test_color_alignment()
        test_long_paths()
        test_ignore_edges()
        test_concurrency_stress()
        test_random_tree_diff()
        test_p2_features()
        test_p3_features()
    finally:
        shutil.rmtree(root, ignore_errors=True)

    print(f"\n{passed} passed, {failed} failed")
    return 1 if failed else 0

if __name__ == "__main__":
    sys.exit(main())
