#!/usr/bin/env python3
"""
Benchmark harness for fnd vs fd vs find.

Features:
  * synthetic datasets: single huge dir, wide breadth tree, deep tree, ignore stress,
    startup latency, output/I/O shapes, filter/action matrix, real test-files archive
  * hot/cold cache modes (cold can use --drop-caches-cmd or best-effort fadvise)
  * thread scaling via --threads-list 1,2,4,8 (min/p50/p95 timing statistics)
  * output sink modes: /dev/null, regular file, pipe, slow consumer backpressure
  * optional system metrics (RSS, page faults, context switches, CPU/wall, max fd)
  * optional strace/perf profiling
  * full output set verification (sorted hash/content diff) in addition to counts
  * JSON result output and baseline save/check with environment and regression checks
"""
import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_FND = os.path.join(ROOT, "build", "fnd")
META_NAME = ".fnd_bench_meta.json"
RESULTS = []
META = {}
MISMATCHES = []

_warned_cache = False


def which(name):
    for cand in ([name, name + "find", name + "-find"] if name == "fd" else [name]):
        p = shutil.which(cand)
        if p:
            return p
    return None


def touch(path, data=b"x"):
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
    if data:
        os.write(fd, data)
    os.close(fd)


def make_single(root, n):
    d = os.path.join(root, "single")
    os.makedirs(d, exist_ok=True)
    for i in range(n):
        ext = ".c" if i % 3 == 0 else (".txt" if i % 3 == 1 else ".log")
        touch(os.path.join(d, f"file_{i:07d}{ext}"))


def make_breadth(root, dirs, files_per_dir):
    base = os.path.join(root, "breadth")
    for d in range(dirs):
        p = os.path.join(base, f"d{d:03d}")
        os.makedirs(p, exist_ok=True)
        for f in range(files_per_dir):
            touch(os.path.join(p, f"f{f:04d}.dat"))
        sub = os.path.join(p, "sub")
        os.makedirs(sub, exist_ok=True)
        touch(os.path.join(sub, "x.c"))


def make_deep(root, depth=64):
    cur = os.path.join(root, "deep")
    for level in range(depth):
        os.makedirs(cur, exist_ok=True)
        for i in range(10):
            if i == 0 and level + 1 < depth:
                continue
            touch(os.path.join(cur, f"f{level}_{i}.txt"))
        for i in range(10):
            d = os.path.join(cur, f"d{i}")
            os.makedirs(d, exist_ok=True)
            if i == 0:
                cur = d
            else:
                touch(os.path.join(d, f"leaf{level}_{i}.txt"))


def make_ignore(root, n):
    base = os.path.join(root, "ignore_repo")
    os.makedirs(os.path.join(base, ".git", "info"), exist_ok=True)
    os.makedirs(os.path.join(base, "node_modules", "pkg"), exist_ok=True)
    with open(os.path.join(base, ".gitignore"), "w") as f:
        f.write("node_modules/\n*.log\n")
    for i in range(500):
        touch(os.path.join(base, f"src_{i}.c"))
    for i in range(n):
        sub = os.path.join(base, "node_modules", "pkg", f"m{i % 20}")
        os.makedirs(sub, exist_ok=True)
        touch(os.path.join(sub, f"ignored_{i}.js"))
    for i in range(100):
        touch(os.path.join(base, f"debug_{i}.log"))


def make_startup(root):
    base = os.path.join(root, "startup")
    empty = os.path.join(base, "empty")
    one = os.path.join(base, "one")
    os.makedirs(empty, exist_ok=True)
    os.makedirs(one, exist_ok=True)
    touch(os.path.join(one, "file.txt"))


def make_io(root):
    base = os.path.join(root, "io")
    long_dir = os.path.join(base, "long")
    misc = os.path.join(base, "misc")
    os.makedirs(long_dir, exist_ok=True)
    os.makedirs(misc, exist_ok=True)
    longpart = "l" * 180
    for i in range(300):
        touch(os.path.join(long_dir, f"{longpart}_{i:04d}.txt"))
    for i in range(500):
        touch(os.path.join(misc, f"m{i:04d}.dat"))
    # Non-UTF-8 names (bytes paths).
    misc_b = os.fsencode(misc)
    for i in range(50):
        p = misc_b + b"/bad_\xff_name_%03d.txt" % i
        fd = os.open(p, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
        os.write(fd, b"x")
        os.close(fd)


def make_matrix(root):
    base = os.path.join(root, "matrix")
    os.makedirs(os.path.join(base, ".git", "info"), exist_ok=True)
    for d in ["sub", "sub/deep", "other", ".hidden", "empty_dir", "nested"]:
        os.makedirs(os.path.join(base, d), exist_ok=True)
    with open(os.path.join(base, ".gitignore"), "w") as f:
        f.write("*.log\n!keep.log\nlogs/\n")
    with open(os.path.join(base, ".ignore"), "w") as f:
        f.write("other/\n")
    with open(os.path.join(base, "nested", ".gitignore"), "w") as f:
        f.write("*.tmp\n")
    for i in range(120):
        d = os.path.join(base, "sub" if i % 3 else "other")
        os.makedirs(d, exist_ok=True)
        touch(os.path.join(d, f"src_{i:03d}.{'c' if i % 2 == 0 else 'txt'}"),
              b"x" * ((i % 7) * 300 + 1))
    for name, data in [("keep.log", b"x"), ("drop.log", b"x"),
                       ("old.txt", b"old"), ("a.TXT", b"12345"),
                       ("empty.txt", b""), (".hidden/h.txt", b"x"),
                       ("sub/deep/d.txt", b"x"), ("sub/x.tmp", b"x"),
                       ("nested/n.txt", b"x"), ("exec.sh", b"#!/bin/sh\n")]:
        p = os.path.join(base, name)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
    os.chmod(os.path.join(base, "exec.sh"), 0o755)
    old = os.path.join(base, "old.txt")
    t = 946684800  # 2000-01-01
    os.utime(old, (t, t))
    os.symlink("a.TXT", os.path.join(base, "linkfile"))
    os.symlink("sub", os.path.join(base, "linkdir"))
    os.symlink("nowhere", os.path.join(base, "broken"))


def find_mount(data):
    try:
        target_dev = os.stat(data).st_dev
        best = None
        with open("/proc/mounts", "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                parts = line.split()
                if len(parts) < 3:
                    continue
                mp = parts[1].replace("\\040", " ")
                try:
                    if os.stat(mp).st_dev == target_dev:
                        if best is None or len(mp) > len(best[0]):
                            best = (mp, parts[2], parts[0])
                except OSError:
                    continue
        if best:
            return {"mount": best[0], "fstype": best[1], "device": best[2]}
    except OSError:
        pass
    return {}


def dataset_meta(data, args):
    m = {
        "path": data,
        "files_arg": args.files,
        "runs": args.runs,
        "threads": args.threads,
        "threads_list": args.threads_list,
        "cache": args.cache,
        "host": socket.gethostname(),
        "platform": platform.platform(),
        "python": platform.python_version(),
        "mount": find_mount(data),
    }
    return m


def evict_cache_fadvise(data):
    """Best-effort cold cache without root: fadvise(DONTNEED) on files."""
    try:
        for dirpath, _dirnames, filenames in os.walk(data):
            for name in filenames:
                p = os.path.join(dirpath, name)
                if p.endswith(META_NAME):
                    continue
                try:
                    fd = os.open(p, os.O_RDONLY)
                    try:
                        os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
                    finally:
                        os.close(fd)
                except OSError:
                    pass
    except OSError:
        pass


def drop_cache(data, cmd):
    global _warned_cache
    if cmd:
        subprocess.run(cmd, shell=True, stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL)
        return
    try:
        with open("/proc/sys/vm/drop_caches", "w") as f:
            f.write("3\n")
        return
    except OSError:
        pass
    if not _warned_cache:
        print("  note: cannot write /proc/sys/vm/drop_caches; using fadvise "
              "DONTNEED (page cache for file data, dentries may stay warm)",
              flush=True)
        _warned_cache = True
    evict_cache_fadvise(data)


def percentile(vals, p):
    s = sorted(vals)
    if not s:
        return 0.0
    k = (len(s) - 1) * p
    f = int(k)
    c = min(f + 1, len(s) - 1)
    return s[f] + (s[c] - s[f]) * (k - f)


def summarize_times(times):
    if not times:
        return {"min_ms": 0.0, "p50_ms": 0.0, "p95_ms": 0.0, "median_ms": 0.0}
    # Treat a single huge outlier (>3x median) as noise when enough samples
    # are available; keep all raw counts out of the JSON.
    med = statistics.median(times)
    if len(times) >= 5 and med > 0:
        filtered = [t for t in times if t <= med * 3.0]
        if len(filtered) >= 3 and len(filtered) != len(times):
            times = filtered
    return {
        "min_ms": round(min(times), 3),
        "p50_ms": round(statistics.median(times), 3),
        "p95_ms": round(percentile(times, 0.95), 3),
        "median_ms": round(statistics.median(times), 3),
    }


def run_with_sink(cmd, cwd, env, sink, timeout=120, slow_delay_ms=1.0,
                  slow_chunk=4096):
    if sink in ("null", "file"):
        target = subprocess.DEVNULL
        fp = None
        if sink == "file":
            fp = tempfile.NamedTemporaryFile(prefix="fnd_bench_out_",
                                             delete=False)
            target = fp
        try:
            r = subprocess.run(cmd, cwd=cwd, env=env, stdout=target,
                               stderr=subprocess.DEVNULL, timeout=timeout)
        finally:
            if fp is not None:
                fp.close()
                try:
                    os.unlink(fp.name)
                except OSError:
                    pass
        if r.returncode != 0:
            raise RuntimeError(f"command failed: {' '.join(cmd)}")
        return
    # pipe / slow: drain while the process is running.
    p = subprocess.Popen(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE,
                         stderr=subprocess.DEVNULL)
    chunk = 65536 if sink == "pipe" else slow_chunk
    try:
        while True:
            data = p.stdout.read(chunk)
            if not data:
                break
            if sink == "slow":
                time.sleep(slow_delay_ms / 1000.0)
        rc = p.wait(timeout=timeout)
    except Exception:
        p.kill()
        p.wait()
        raise
    finally:
        if p.stdout:
            p.stdout.close()
    if rc != 0:
        raise RuntimeError(f"command failed: {' '.join(cmd)}")


def timed(cmd, cwd, env=None, runs=5, before_run=None, sink="null",
          slow_delay_ms=1.0, slow_chunk=4096):
    e = os.environ.copy()
    if env:
        e.update(env)
    if before_run is None:
        run_with_sink(cmd, cwd, e, sink, slow_delay_ms=slow_delay_ms,
                      slow_chunk=slow_chunk)
    times = []
    for _ in range(runs):
        if before_run is not None:
            before_run()
        t0 = time.perf_counter_ns()
        run_with_sink(cmd, cwd, e, sink, slow_delay_ms=slow_delay_ms,
                      slow_chunk=slow_chunk)
        t1 = time.perf_counter_ns()
        times.append((t1 - t0) / 1e6)
    return summarize_times(times)


def collect_metrics(cmd, cwd, env=None, timeout=120):
    """Run once via fork/exec/wait4 to collect rusage and sampled max fd."""
    e = os.environ.copy()
    if env:
        e.update(env)
    t0 = time.perf_counter_ns()
    pid = os.fork()
    if pid == 0:
        try:
            os.chdir(cwd)
            dn = os.open(os.devnull, os.O_WRONLY)
            os.dup2(dn, 1)
            os.dup2(dn, 2)
            if dn > 2:
                os.close(dn)
            os.execvpe(cmd[0], cmd, e)
        except Exception:
            os._exit(127)
    peak_fds = [0]
    stop = threading.Event()

    def sampler():
        p = f"/proc/{pid}/fd"
        while not stop.is_set():
            try:
                n = len(os.listdir(p))
                if n > peak_fds[0]:
                    peak_fds[0] = n
            except OSError:
                break
            time.sleep(0.001)

    th = threading.Thread(target=sampler, daemon=True)
    th.start()
    _pid, status, ru = os.wait4(pid, 0)
    stop.set()
    th.join(0.2)
    t1 = time.perf_counter_ns()
    rc = os.waitstatus_to_exitcode(status)
    if rc != 0:
        raise RuntimeError(f"metrics command failed: {' '.join(cmd)} rc={rc}")
    wall_ms = (t1 - t0) / 1e6
    cpu_ms = (ru.ru_utime + ru.ru_stime) * 1000.0
    return {
        "maxrss_kb": int(ru.ru_maxrss),
        "page_faults_minor": int(ru.ru_minflt),
        "page_faults_major": int(ru.ru_majflt),
        "ctx_switches_voluntary": int(ru.ru_nvcsw),
        "ctx_switches_involuntary": int(ru.ru_nivcsw),
        "cpu_ms": round(cpu_ms, 3),
        "cpu_wall_ratio": round(cpu_ms / wall_ms, 3) if wall_ms > 0 else 0.0,
        "max_open_fds": int(peak_fds[0]),
    }


def count_output(cmd, cwd, env=None):
    e = os.environ.copy()
    if env:
        e.update(env)
    r = subprocess.run(cmd, cwd=cwd, env=e, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, timeout=120)
    return len(r.stdout.splitlines()), r.stdout


def split_output(raw, nul=False, strip_dir_slash=False, lossy_utf8=False):
    if nul:
        lines = [x for x in raw.split(b"\0") if x != b""]
    else:
        lines = raw.splitlines()
    if lossy_utf8:
        lines = [x.decode("utf-8", "replace").encode("utf-8") for x in lines]
    if strip_dir_slash:
        lines = [x[:-1] if len(x) > 1 and x.endswith(b"/") else x for x in lines]
    return lines


def output_hash(lines):
    h = hashlib.sha256()
    for line in sorted(lines):
        h.update(line)
        h.update(b"\0")
    return h.hexdigest()


def verify_outputs(label, ref_tool, ref_raw, fnd_raw, nul=False, limit=2000000,
                   strip_dir_slash=False, lossy_utf8=False):
    ref_lines = split_output(ref_raw, nul, strip_dir_slash, lossy_utf8)
    fnd_lines = split_output(fnd_raw, nul, strip_dir_slash, lossy_utf8)
    if len(ref_lines) > limit or len(fnd_lines) > limit:
        print(f"  note {label}: skipping full output compare (count>{limit})")
        return True
    if len(ref_lines) != len(fnd_lines):
        msg = (f"  MISMATCH {label}: count {ref_tool}={len(ref_lines)} "
               f"fnd={len(fnd_lines)}")
        print(msg, flush=True)
        MISMATCHES.append(msg)
        return False
    h1 = output_hash(ref_lines)
    h2 = output_hash(fnd_lines)
    if h1 != h2:
        s1 = set(ref_lines)
        s2 = set(fnd_lines)
        missing = sorted(s1 - s2)[:5]
        extra = sorted(s2 - s1)[:5]
        msg = (f"  MISMATCH {label}: output set differs vs {ref_tool} "
               f"(hash {h1[:12]} != {h2[:12]}, missing={missing}, extra={extra})")
        print(msg, flush=True)
        MISMATCHES.append(msg)
        return False
    return True


def parse_fnd_stats(stderr_text):
    m = re.search(r"fnd stats: (.*)", stderr_text)
    if not m:
        return {}
    out = {}
    for part in m.group(1).split():
        if "=" in part:
            k, v = part.split("=", 1)
            out[k] = v
    return out


def run_fnd_stats(cmd, cwd, env=None):
    e = os.environ.copy()
    if env:
        e.update(env)
    e["FND_STATS"] = "1"
    r = subprocess.run(cmd, cwd=cwd, env=e, stdout=subprocess.DEVNULL,
                       stderr=subprocess.PIPE, timeout=120)
    return parse_fnd_stats(r.stderr.decode("utf-8", "replace"))


def parse_strace_counts(text):
    counts = {}
    for line in text.splitlines():
        toks = line.split()
        if len(toks) < 5:
            continue
        syscall = toks[-1]
        if not re.match(r"^[a-z_0-9]+$", syscall):
            continue
        if syscall in ("total", "syscall"):
            continue
        try:
            if len(toks) >= 6:
                calls = int(toks[-3])
            else:
                calls = int(toks[-2])
        except ValueError:
            continue
        counts[syscall] = calls
    return counts


def profile_syscalls(cmd, cwd):
    strace = which("strace")
    if not strace:
        return None
    trace = "openat,getdents64,statx,write,io_uring_enter,io_uring_setup"
    try:
        r = subprocess.run([strace, "-f", "-c", "-e", f"trace={trace}"] + cmd,
                           cwd=cwd, stdout=subprocess.DEVNULL,
                           stderr=subprocess.PIPE, timeout=120)
    except Exception:
        return None
    text = r.stderr.decode("utf-8", "replace")
    if "strace:" in text and "summary" not in text and "calls" not in text:
        return None
    return parse_strace_counts(text)


def profile_perf(cmd, cwd):
    perf = which("perf")
    if not perf:
        return None
    events = "task-clock,context-switches,cpu-migrations,page-faults,cycles,instructions"
    try:
        r = subprocess.run([perf, "stat", "-e", events, "--"] + cmd,
                           cwd=cwd, stdout=subprocess.DEVNULL,
                           stderr=subprocess.PIPE, timeout=120)
    except Exception:
        return None
    text = r.stderr.decode("utf-8", "replace")
    out = {}
    for line in text.splitlines():
        m = re.match(r"\s*([\d,.]+)\s+([A-Za-z0-9_.-]+)", line)
        if m:
            key = m.group(2).split(".")[0]
            out[key] = m.group(1)
    return out or None


def cache_name_list(cache_arg):
    if cache_arg == "both":
        return ["hot", "cold"]
    return [cache_arg]


def record_result(entry):
    RESULTS.append(entry)


def run_workload(name, dataset_root, specs, args, fnd, fd, find, threads_list,
                 cache_modes, sinks=None):
    if sinks is None:
        sinks = [args.output_sink]
    for cache_mode in cache_modes:
        for sink in sinks:
            print(f"\n== {name} (cache={cache_mode}, sink={sink}) ==", flush=True)
            before_run = None
            if cache_mode == "cold":
                before_run = lambda: drop_cache(dataset_root, args.drop_caches_cmd)
            for spec in specs:
                if len(spec) == 4:
                    label, args_fd, args_fnd, args_find = spec
                    verify = True
                else:
                    label, args_fd, args_fnd, args_find, verify = spec[:5]
                if name == "filters" and args_fd is not None:
                    # fd-mode semantics (ignore/hidden/full-path) differ from
                    # find; fd is the reference for these rows.
                    args_find = None
                nul = "-0" in (args_fnd or []) or "--print0" in (args_fnd or [])
                fnd_mode = "fd" if args_fd is not None else "find"
                fnd_args = ["--mode=" + fnd_mode]
                counts = {}
                outputs = {}
                if fd and verify and args_fd is not None:
                    counts["fd"], outputs["fd"] = count_output(
                        [fd, "-j", str(threads_list[0])] + args_fd, dataset_root)
                counts["fnd"], outputs["fnd"] = count_output(
                    [fnd] + fnd_args + ["-j", str(threads_list[0])] + args_fnd,
                    dataset_root)
                if find and args_find is not None:
                    counts["find"], outputs["find"] = count_output(
                        [find] + args_find, dataset_root)
                if args.verify_output and verify:
                    # fd/fnd in fd mode append "/" to dirs while fd's lossy
                    # UTF-8 output replaces invalid bytes; normalize only the
                    # reference-specific differences.
                    find_mode = fnd_mode == "find"
                    if fd and args_fd is not None and "fd" in counts:
                        verify_outputs(f"{label} vs fd", "fd", outputs["fd"],
                                       outputs["fnd"], nul=nul,
                                       limit=args.max_compare,
                                       lossy_utf8=True)
                    if find and args_find is not None and "find" in counts:
                        verify_outputs(f"{label} vs find", "find",
                                       outputs["find"], outputs["fnd"],
                                       nul=nul, limit=args.max_compare,
                                       strip_dir_slash=not find_mode)
                elif args.verify_output:
                    if fd and args_fd is not None and counts.get("fd") is not None and \
                            counts["fd"] != counts["fnd"]:
                        print(f"  WARNING {label}: count mismatch "
                              f"fd={counts['fd']} fnd={counts['fnd']}")
                    if find and args_find is not None and \
                            counts.get("find") is not None and \
                            counts["find"] != counts["fnd"]:
                        print(f"  WARNING {label}: count mismatch "
                              f"find={counts['find']} fnd={counts['fnd']}")
                for threads in threads_list:
                    results = {}
                    if fd and verify and args_fd is not None:
                        results["fd"] = timed(
                            [fd, "-j", str(threads)] + args_fd, dataset_root,
                            runs=args.runs, before_run=before_run, sink=sink,
                            slow_delay_ms=args.slow_sink_delay_ms,
                            slow_chunk=args.slow_sink_chunk)
                    results["fnd"] = timed(
                        [fnd] + fnd_args + ["-j", str(threads)] + args_fnd,
                        dataset_root,
                        runs=args.runs, before_run=before_run, sink=sink,
                        slow_delay_ms=args.slow_sink_delay_ms,
                        slow_chunk=args.slow_sink_chunk)
                    if find and args_find is not None:
                        results["find"] = timed(
                            [find] + args_find, dataset_root,
                            runs=args.runs, before_run=before_run, sink=sink,
                            slow_delay_ms=args.slow_sink_delay_ms,
                            slow_chunk=args.slow_sink_chunk)
                    fnd_cmd_stats = [fnd] + fnd_args + ["-j", str(threads)] + args_fnd
                    st = run_fnd_stats(fnd_cmd_stats, dataset_root)
                    metrics = None
                    if args.metrics:
                        metrics = collect_metrics(fnd_cmd_stats, dataset_root)
                    msg = f"  {label:18s} t={threads:<2d}"
                    for tool in ("fnd", "fd", "find"):
                        if tool in results:
                            r = results[tool]
                            msg += (f" {tool}={r['p50_ms']:8.2f}ms"
                                    f"(p95={r['p95_ms']:.2f})")
                    if "fd" in results and results["fnd"]["p50_ms"] > 0:
                        msg += (f"  speedup_vs_fd="
                                f"{results['fd']['p50_ms'] / results['fnd']['p50_ms']:.2f}x")
                    msg += (f"  fnd[getdents={st.get('getdents', '?')} "
                            f"statx_sync={st.get('statx_sync', '?')} "
                            f"uring_req={st.get('statx_uring_req', '?')} "
                            f"pruned_dirs={st.get('pruned_dirs', '?')}]")
                    print(msg, flush=True)
                    for tool, stats in results.items():
                        entry = {
                            "dataset": os.path.basename(dataset_root),
                            "workload": name,
                            "label": label,
                            "threads": threads,
                            "cache": cache_mode,
                            "sink": sink,
                            "tool": tool,
                            "count": counts.get(tool),
                            **stats,
                        }
                        if tool == "fnd":
                            entry["fnd_stats"] = st
                            if metrics is not None:
                                entry["metrics"] = metrics
                        record_result(entry)
                    if args.profile:
                        sys_cmd = ([fnd] + fnd_args + ["-j", str(threads)] + args_fnd)
                        sc = profile_syscalls(sys_cmd, dataset_root)
                        if sc is not None:
                            print("    strace fnd: " +
                                  " ".join(f"{k}={v}" for k, v in sorted(sc.items())),
                                  flush=True)
                        else:
                            print("    strace: unavailable or failed", flush=True)
                        pf = profile_perf(sys_cmd, dataset_root)
                        if pf:
                            print("    perf fnd: " +
                                  " ".join(f"{k}={v}" for k, v in sorted(pf.items())),
                                  flush=True)
                        else:
                            print("    perf: unavailable or failed", flush=True)
                if len(threads_list) > 1:
                    parts = []
                    for t in threads_list:
                        entries = [r for r in RESULTS
                                   if r["workload"] == name and r["label"] == label
                                   and r["cache"] == cache_mode and r["tool"] == "fnd"
                                   and r["threads"] == t and r.get("sink", "null") == sink]
                        if entries:
                            parts.append(f"t{t}={entries[-1]['p50_ms']:.2f}ms")
                    print(f"    scaling {label}: " + " ".join(parts), flush=True)


def run_startup_workload(data, args, fnd, fd, find, threads_list, cache_modes):
    root = os.path.join(data, "startup")
    make_startup(data)
    scenarios = [
        ("empty", [".", "empty"], ["empty", "-maxdepth", "0"]),
        ("single-file", ["-t", "f", ".", "one"],
         ["one", "-maxdepth", "1", "-type", "f"]),
        ("maxdepth0", ["-d", "0", ".", "empty"], None),
        ("max-results1", ["--max-results", "1", ".", "one"], None),
    ]
    for cache_mode in cache_modes:
        print(f"\n== startup (cache={cache_mode}) ==", flush=True)
        before_run = None
        if cache_mode == "cold":
            before_run = lambda: drop_cache(root, args.drop_caches_cmd)
        for label, fargs, find_args in scenarios:
            for uring_on in (True, False):
                env = {} if uring_on else {"FND_NO_URING": "1"}
                suffix = "" if uring_on else " no_uring"
                for threads in threads_list:
                    cmd = [fnd, "--mode=fd", "-j", str(threads)] + fargs
                    st = timed(cmd, root, env=env, runs=args.runs,
                               before_run=before_run, sink=args.output_sink,
                               slow_delay_ms=args.slow_sink_delay_ms,
                               slow_chunk=args.slow_sink_chunk)
                    fst = run_fnd_stats(cmd, root, env=env)
                    metrics = collect_metrics(cmd, root, env=env) if args.metrics else None
                    cnt, _raw = count_output(cmd, root, env=env)
                    entry = {
                        "dataset": "startup",
                        "workload": "startup",
                        "label": f"{label}{suffix}",
                        "threads": threads,
                        "cache": cache_mode,
                        "sink": args.output_sink,
                        "tool": "fnd",
                        "count": cnt,
                        "uring": 1 if uring_on else 0,
                        "scenario": label,
                        **st,
                        "fnd_stats": fst,
                    }
                    if metrics is not None:
                        entry["metrics"] = metrics
                    record_result(entry)
                    print(f"  {label+suffix:20s} t={threads:<2d} "
                          f"min={st['min_ms']:.2f} p50={st['p50_ms']:.2f} "
                          f"p95={st['p95_ms']:.2f}ms", flush=True)
                    if fd and label in ("empty", "maxdepth0"):
                        fst2 = timed([fd, "-j", str(threads)] + fargs, root,
                                     runs=args.runs, before_run=before_run,
                                     sink=args.output_sink,
                                     slow_delay_ms=args.slow_sink_delay_ms,
                                     slow_chunk=args.slow_sink_chunk)
                        record_result({
                            "dataset": "startup", "workload": "startup",
                            "label": f"{label}{suffix}", "threads": threads,
                            "cache": cache_mode, "sink": args.output_sink,
                            "tool": "fd", "count": None, **fst2,
                        })
                    if find and find_args and label in ("empty", "single-file"):
                        fst3 = timed([find] + find_args, root,
                                     runs=args.runs, before_run=before_run,
                                     sink=args.output_sink,
                                     slow_delay_ms=args.slow_sink_delay_ms,
                                     slow_chunk=args.slow_sink_chunk)
                        record_result({
                            "dataset": "startup", "workload": "startup",
                            "label": f"{label}{suffix}", "threads": threads,
                            "cache": cache_mode, "sink": args.output_sink,
                            "tool": "find", "count": None, **fst3,
                        })
        # Report fixed startup (empty) vs traversal-only delta.
        for uring_on in (True, False):
            suffix = "" if uring_on else " no_uring"
            for threads in threads_list:
                def get_p50(lbl):
                    arr = [r for r in RESULTS
                           if r["workload"] == "startup" and r["tool"] == "fnd"
                           and r["label"] == f"{lbl}{suffix}"
                           and r["threads"] == threads
                           and r["cache"] == cache_mode
                           and r.get("sink", "null") == args.output_sink]
                    return arr[-1]["p50_ms"] if arr else None
                e = get_p50("empty")
                s = get_p50("single-file")
                if e is not None and s is not None:
                    print(f"  summary t={threads}{suffix}: "
                          f"fixed_startup(empty)={e:.2f}ms "
                          f"traversal_only(single-empty)="
                          f"{max(s - e, 0.0):.2f}ms", flush=True)


def sink_list(args):
    if args.sinks:
        out = [s.strip() for s in args.sinks.split(",") if s.strip()]
        valid = {"null", "file", "pipe", "slow"}
        if not out or any(s not in valid for s in out):
            print(f"invalid --sinks; choose from {sorted(valid)}",
                  file=sys.stderr)
            sys.exit(2)
        return out
    return [args.output_sink]


def load_baseline(path):
    with open(path, "r", encoding="utf-8") as f:
        return json.load(f)


def result_key(r):
    return (r.get("workload"), r.get("label"), r.get("tool"),
            str(r.get("threads")), r.get("cache"),
            r.get("sink") or "null")


def env_mismatches(base_meta, cur_meta):
    diffs = []
    for key in ("files_arg", "threads_list", "threads", "cache", "platform"):
        b = base_meta.get(key)
        c = cur_meta.get(key)
        if b != c:
            diffs.append(f"{key}: baseline={b!r} current={c!r}")
    bf = (base_meta.get("mount") or {}).get("fstype")
    cf = (cur_meta.get("mount") or {}).get("fstype")
    if bf != cf:
        diffs.append(f"mount.fstype: baseline={bf!r} current={cf!r}")
    return diffs


def check_baseline(path, threshold, all_tools=False, min_abs_ms=20.0,
                   allow_env_mismatch=False):
    base = load_baseline(path)
    cur_meta = META
    meta_diffs = env_mismatches(base.get("meta", {}), cur_meta)
    if meta_diffs:
        print("baseline environment mismatch:")
        for d in meta_diffs:
            print(f"  {d}")
        if not allow_env_mismatch:
            print("  (use --allow-env-mismatch to ignore environment differences)")
            return False
    base_results = {result_key(r): r for r in base.get("results", [])}
    cur_results = {result_key(r): r for r in RESULTS}
    regressions = []
    checked = 0
    for key, cur in cur_results.items():
        if not all_tools and cur.get("tool") != "fnd":
            continue
        old = base_results.get(key)
        if not old:
            continue
        checked += 1
        old_ms = float(old.get("p50_ms", old.get("median_ms", 0)))
        cur_ms = float(cur.get("p50_ms", cur.get("median_ms", 0)))
        if old_ms <= 0:
            continue
        limit = old_ms * (1.0 + threshold)
        if cur_ms > limit and (cur_ms - old_ms) >= min_abs_ms:
            regressions.append((key, old_ms, cur_ms, cur_ms / old_ms - 1.0))
    print(f"\nbaseline check: {path} checked={checked} "
          f"threshold={threshold * 100:.0f}% min_abs_ms={min_abs_ms:.1f} "
          f"regressions={len(regressions)}")
    for key, old_ms, cur_ms, delta in regressions:
        print(f"  REGRESSION {key}: baseline={old_ms:.2f}ms "
              f"current={cur_ms:.2f}ms (+{delta * 100:.1f}%)")
    return len(regressions) == 0 and checked > 0


def write_json(path, data):
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=2, sort_keys=True)
        f.write("\n")


def ensure_dataset(data, name, args):
    """Create a dataset subset if missing (independent of global meta)."""
    path = os.path.join(data, name)
    if name == "single" and not os.path.isdir(path):
        make_single(data, args.files)
    elif name == "breadth" and not os.path.isdir(path):
        make_breadth(data, 64, 256)
    elif name == "deep" and not os.path.isdir(path):
        make_deep(data, 64)
    elif name == "ignore" and not os.path.isdir(os.path.join(data, "ignore_repo")):
        make_ignore(data, max(args.files // 2, 1000))
    elif name == "startup" and not os.path.isdir(path):
        make_startup(data)
    elif name == "io" and not os.path.isdir(path):
        make_io(data)
    elif name == "matrix" and not os.path.isdir(path):
        make_matrix(data)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fnd", default=DEFAULT_FND)
    ap.add_argument("--fd", default=None,
                    help="path to the reference fd executable (e.g. a pinned "
                         "fd 10.5 binary). If omitted, fd/fdfind is searched "
                         "in PATH; if not found, fd reference runs/comparisons "
                         "are disabled")
    ap.add_argument("--data-dir", default=None,
                    help="use/generate datasets under this directory "
                         "(e.g. a real NVMe/HDD mount)")
    ap.add_argument("--files", type=int, default=20000,
                    help="files for single-dir and ignore-stress datasets")
    ap.add_argument("--runs", type=int, default=5)
    ap.add_argument("--threads", type=int, default=os.cpu_count() or 1)
    ap.add_argument("--threads-list", default=None,
                    help="comma-separated thread counts for scaling, e.g. 1,2,4,8")
    ap.add_argument("--cache", choices=["hot", "cold", "both"], default="hot")
    ap.add_argument("--drop-caches-cmd", default=None,
                    help="command to drop caches before each cold run")
    ap.add_argument("--workloads", default=None,
                    help="comma-separated subset of "
                         "single,breadth,deep,ignore,test-files,startup,io,filters "
                         "(default: single,breadth,deep,ignore)")
    ap.add_argument("--test-files-dir", default=None,
                    help="existing directory for the test-files workload; if "
                         "omitted, test-files is skipped with a note")
    ap.add_argument("--output-sink", choices=["null", "file", "pipe", "slow"],
                    default="null",
                    help="stdout sink during timing runs (default: null)")
    ap.add_argument("--sinks", default=None,
                    help="comma-separated sinks to sweep for the io workload "
                         "(e.g. null,file,pipe,slow)")
    ap.add_argument("--slow-sink-delay-ms", type=float, default=1.0,
                    help="sleep per chunk for --output-sink slow")
    ap.add_argument("--slow-sink-chunk", type=int, default=4096,
                    help="read chunk size for --output-sink slow")
    ap.add_argument("--metrics", action="store_true",
                    help="collect max RSS, page faults, context switches, "
                         "CPU/wall and sampled max open fds for fnd")
    ap.add_argument("--no-verify-output", dest="verify_output",
                    action="store_false", default=True,
                    help="disable full sorted output comparison")
    ap.add_argument("--max-compare", type=int, default=2000000,
                    help="skip full output compare when result count exceeds this")
    ap.add_argument("--profile", action="store_true",
                    help="run strace -c and perf stat once per workload/tool")
    ap.add_argument("--json-out", default=None)
    ap.add_argument("--save-baseline", default=None,
                    help="write results JSON as a performance baseline")
    ap.add_argument("--check-baseline", default=None,
                    help="compare current results against baseline JSON")
    ap.add_argument("--regression-threshold", type=float, default=0.30,
                    help="allowed slowdown vs baseline before failing (default 0.30)")
    ap.add_argument("--check-all-tools", action="store_true",
                    help="also check reference fd/find timings against baseline")
    ap.add_argument("--regression-min-ms", type=float, default=20.0,
                    help="ignore slowdowns smaller than this absolute ms delta (default 20)")
    ap.add_argument("--allow-env-mismatch", action="store_true",
                    help="ignore baseline/current environment metadata mismatch")
    ap.add_argument("--quick", action="store_true",
                    help="smaller datasets (20000 files, 3 runs)")
    ap.add_argument("--slow", action="store_true",
                    help="allow very large datasets (e.g. --files 1000000); "
                         "only affects documentation/confirmation, no dataset cap")
    args = ap.parse_args()
    if args.quick:
        args.files = min(args.files, 20000)
        args.runs = min(args.runs, 3)
    if args.files < 1 or args.runs < 1:
        print("files and runs must be >= 1", file=sys.stderr)
        return 2
    if args.threads_list:
        try:
            threads_list = sorted({int(x) for x in args.threads_list.split(",")
                                   if x.strip()})
        except ValueError:
            print("invalid --threads-list", file=sys.stderr)
            return 2
        if not threads_list or any(t < 1 for t in threads_list):
            print("invalid --threads-list", file=sys.stderr)
            return 2
    else:
        threads_list = [max(1, args.threads)]
    if args.workloads is None:
        workloads = ["single", "breadth", "deep", "ignore"]
    else:
        workloads = [w.strip() for w in args.workloads.split(",") if w.strip()]
    valid_workloads = {"single", "breadth", "deep", "ignore", "test-files",
                       "startup", "io", "filters"}
    if any(w not in valid_workloads for w in workloads):
        print(f"invalid --workloads; choose from {sorted(valid_workloads)}",
              file=sys.stderr)
        return 2
    test_files_dir = None
    if "test-files" in workloads:
        if not args.test_files_dir:
            print("note: test-files workload skipped (use --test-files-dir DIR)",
                  flush=True)
            workloads = [w for w in workloads if w != "test-files"]
        else:
            if not os.path.isdir(args.test_files_dir):
                print(f"test-files directory not found: {args.test_files_dir}",
                      file=sys.stderr)
                return 2
            test_files_dir = os.path.abspath(args.test_files_dir)
    if not workloads:
        print("no workloads selected; exiting", flush=True)
        return 0
    cache_modes = cache_name_list(args.cache)

    if not os.path.exists(args.fnd):
        print(f"fnd binary not found: {args.fnd}", file=sys.stderr)
        return 2
    fd = args.fd
    fd_explicit = fd is not None
    if not fd:
        fd = which("fd")
        if not fd:
            print("note: fd reference disabled (no fd/fdfind in PATH; "
                  "use --fd PATH)", flush=True)
    else:
        if not (os.path.isfile(fd) and os.access(fd, os.X_OK)):
            print(f"fd binary not found or not executable: {fd}",
                  file=sys.stderr)
            return 2
    if fd:
        try:
            fdv = subprocess.run([fd, "--version"], stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, timeout=30)
        except Exception as e:
            if fd_explicit:
                print(f"fd binary failed to run: {fd}: {e}", file=sys.stderr)
                return 2
            print(f"note: fd reference disabled ({fd}: {e})", flush=True)
            fd = None
        else:
            if fdv.returncode != 0 or b"fd " not in fdv.stdout:
                if fd_explicit:
                    print(f"fd --version failed (rc={fdv.returncode}): {fd}",
                          file=sys.stderr)
                    return 2
                print(f"note: fd reference disabled "
                      f"({fd} --version failed: rc={fdv.returncode})",
                      flush=True)
                fd = None
    find = which("find")
    find_version = None
    if find:
        try:
            fv = subprocess.run([find, "--version"], stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, timeout=30)
            fout = fv.stdout.decode("utf-8", "replace")
            if fv.returncode == 0 and ("GNU findutils" in fout or
                                       "GNU find" in fout):
                find_version = fout.splitlines()[0] if fout.splitlines() else ""
            else:
                print("note: system find is not GNU find; find reference disabled",
                      flush=True)
                find = None
        except Exception as e:
            print(f"note: system find failed to run ({e}); find reference disabled",
                  flush=True)
            find = None
    else:
        print("note: GNU find not found in PATH; find reference disabled",
              flush=True)
    print(f"fnd={args.fnd} fd={fd} find={find or 'disabled'} "
          f"threads={threads_list} runs={args.runs} cache={cache_modes} "
          f"sink={args.output_sink}", flush=True)

    tmp_created = False
    if args.data_dir:
        data = os.path.abspath(args.data_dir)
        os.makedirs(data, exist_ok=True)
    else:
        import tempfile as _tempfile
        data = _tempfile.mkdtemp(prefix="fnd_bench_")
        tmp_created = True

    try:
        meta_path = os.path.join(data, META_NAME)
        with open(meta_path, "w", encoding="utf-8") as f:
            json.dump({"files": args.files}, f)
        for w in workloads:
            if w == "test-files":
                continue
            if w == "filters":
                ensure_dataset(data, "matrix", args)
            elif w == "startup":
                ensure_dataset(data, "startup", args)
            else:
                ensure_dataset(data, w, args)
        META.update(dataset_meta(data, args))
        if tmp_created:
            META["path"] = "synthetic"
        META["test_files_dir"] = test_files_dir if "test-files" in workloads else None
        META["generation"] = {"files": args.files}
        META["fnd_version"] = subprocess.run(
            [args.fnd, "--version"], stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL).stdout.decode("utf-8", "replace").strip()
        if fd:
            META["fd_version"] = subprocess.run(
                [fd, "--version"], stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL).stdout.decode("utf-8", "replace").strip()
        if find and find_version:
            META["find_version"] = find_version

        if "single" in workloads:
            run_workload("single-dir", data, [
                ("all", [".", "single"], [".", "single"],
                 ["single", "-mindepth", "1"]),
                ("pattern *.c", ["-g", "*.c", "single"],
                 ["-g", "*.c", "single"],
                 ["single", "-mindepth", "1", "-name", "*.c"]),
                ("size +0b", ["-S", "+0b", ".", "single"],
                 ["-S", "+0b", ".", "single"],
                 ["single", "-mindepth", "1", "-type", "f", "-size", "-100G"]),
            ], args, args.fnd, fd, find, threads_list, cache_modes)

        if "breadth" in workloads:
            run_workload("breadth-tree", data, [
                ("all", [".", "breadth"], [".", "breadth"],
                 ["breadth", "-mindepth", "1"]),
                ("glob *.dat", ["-g", "*.dat", "breadth"],
                 ["-g", "*.dat", "breadth"],
                 ["breadth", "-mindepth", "1", "-name", "*.dat"]),
            ], args, args.fnd, fd, find, threads_list, cache_modes)

        if "deep" in workloads:
            run_workload("deep-tree", data, [
                ("all", [".", "deep"], [".", "deep"],
                 ["deep", "-mindepth", "1"]),
            ], args, args.fnd, fd, find, threads_list, cache_modes)

        if "ignore" in workloads:
            run_workload("ignore-stress", data, [
                ("all", [".", "ignore_repo"], [".", "ignore_repo"], None),
                ("no-ignore -I", ["-I", ".", "ignore_repo"],
                 ["-I", ".", "ignore_repo"], None),
            ], args, args.fnd, fd, find, threads_list, cache_modes)

        if "test-files" in workloads:
            run_workload("test-files", test_files_dir, [
                ("all", [".", "."], [".", "."], [".", "-mindepth", "1"]),
                ("name *.txt", ["-g", "*.txt", "."],
                 ["-g", "*.txt", "."],
                 [".", "-mindepth", "1", "-name", "*.txt"]),
                ("size +0b", ["-S", "+0b", ".", "."],
                 ["-S", "+0b", ".", "."],
                 [".", "-mindepth", "1", "-type", "f", "-size", "-100G"]),
            ], args, args.fnd, fd, find, threads_list, cache_modes)

        if "startup" in workloads:
            run_startup_workload(data, args, args.fnd, fd, find, threads_list,
                                 cache_modes)

        if "io" in workloads:
            run_workload("io", data, [
                ("all", [".", "io"], [".", "io"], ["io", "-mindepth", "1"]),
                ("print0", ["-0", ".", "io"], ["-0", ".", "io"], None),
                ("color", ["-c", "always", ".", "io"],
                 ["-c", "always", ".", "io"], None),
            ], args, args.fnd, fd, find, threads_list, cache_modes,
                sinks=sink_list(args))

        if "filters" in workloads:
            uid = str(os.getuid())
            run_workload("filters", data, [
                ("glob txt", ["-g", "*.txt", "matrix"],
                 ["-g", "*.txt", "matrix"],
                 ["matrix", "-mindepth", "1", "-name", "*.txt"]),
                ("regex src", ["^src_.*\\.c$", "matrix"],
                 ["^src_.*\\.c$", "matrix"],
                 ["matrix", "-mindepth", "1", "-name", "src_*.c"]),
                ("fixed keep", ["-F", "keep", "matrix"],
                 ["-F", "keep", "matrix"], None),
                ("ext c", ["-e", "c", ".", "matrix"],
                 ["-e", "c", ".", "matrix"], None),
                ("full-path", ["-p", "sub/.*", "matrix"],
                 ["-p", "sub/.*", "matrix"], None),
                ("case-insens", ["-i", "-g", "*.txt", "matrix"],
                 ["-i", "-g", "*.txt", "matrix"], None),
                ("and", ["-g", "*", "--and", "*.txt", "matrix"],
                 ["-g", "*", "--and", "*.txt", "matrix"], None),
                ("size", ["-S", "+1k", ".", "matrix"],
                 ["-S", "+1k", ".", "matrix"], None),
                ("owner", ["--owner", uid, ".", "matrix"],
                 ["--owner", uid, ".", "matrix"], None),
                ("changed", ["--changed-within", "10years", ".", "matrix"],
                 ["--changed-within", "10years", ".", "matrix"], None),
                ("type dir", ["-t", "d", "-d", "2", ".", "matrix"],
                 ["-t", "d", "-d", "2", ".", "matrix"], None),
                ("type link", ["-t", "l", ".", "matrix"],
                 ["-t", "l", ".", "matrix"], None),
                ("type link -L", ["-L", "-t", "l", ".", "matrix"],
                 ["-L", "-t", "l", ".", "matrix"], None),
                ("ignore", [".", "matrix"], [".", "matrix"], None),
                ("no-ignore", ["-I", ".", "matrix"],
                 ["-I", ".", "matrix"], None),
                ("find-name", None,
                 ["matrix", "-mindepth", "1", "-name", "*.txt"],
                 ["matrix", "-mindepth", "1", "-name", "*.txt"]),
                ("find-path", None,
                 ["matrix", "-mindepth", "1", "-path", "*sub*"],
                 ["matrix", "-mindepth", "1", "-path", "*sub*"]),
                ("find-size", None,
                 ["matrix", "-mindepth", "1", "-type", "f", "-size", "+1k"],
                 ["matrix", "-mindepth", "1", "-type", "f", "-size", "+1k"]),
                ("find-perm", None,
                 ["matrix", "-mindepth", "1", "-perm", "-u+x"],
                 ["matrix", "-mindepth", "1", "-perm", "-u+x"]),
                ("find-empty", None,
                 ["matrix", "-mindepth", "1", "-empty"],
                 ["matrix", "-mindepth", "1", "-empty"]),
                ("find-newer", None,
                 ["matrix", "-mindepth", "1", "-newer", "matrix/old.txt"],
                 ["matrix", "-mindepth", "1", "-newer", "matrix/old.txt"]),
                ("find-printf", None,
                 ["matrix", "-mindepth", "1", "-name", "*.txt",
                  "-printf", "%p|%f|%s|%y\\n"],
                 ["matrix", "-mindepth", "1", "-name", "*.txt",
                  "-printf", "%p|%f|%s|%y\\n"]),
                ("find-fprintf", None,
                 ["matrix", "-mindepth", "1", "-name", "*.txt",
                  "-fprintf", "/dev/null", "%p\\n"],
                 ["matrix", "-mindepth", "1", "-name", "*.txt",
                  "-fprintf", "/dev/null", "%p\\n"]),
                ("find-fprint0", None,
                 ["matrix", "-mindepth", "1", "-name", "*.txt",
                  "-fprint0", "/dev/null"],
                 ["matrix", "-mindepth", "1", "-name", "*.txt",
                  "-fprint0", "/dev/null"]),
                ("find-newermm", None,
                 ["matrix", "-mindepth", "1", "-newermm", "matrix/old.txt"],
                 ["matrix", "-mindepth", "1", "-newermm", "matrix/old.txt"]),
                ("regex-complex", ["^src_[0-9]{3}\\.(c|txt)$", "matrix"],
                 ["^src_[0-9]{3}\\.(c|txt)$", "matrix"], None),
                ("find-ls", None,
                 ["matrix", "-mindepth", "1", "-name", "*.txt", "-ls"],
                 ["matrix", "-mindepth", "1", "-name", "*.txt", "-ls"], False),
                ("find-exec ;", None,
                 ["matrix", "-mindepth", "1", "-name", "src_000.c",
                  "-exec", "echo", "{}", ";"],
                 ["matrix", "-mindepth", "1", "-name", "src_000.c",
                  "-exec", "echo", "{}", ";"]),
                ("find-exec +", None,
                 ["matrix", "-mindepth", "1", "-name", "src_*.c",
                  "-exec", "echo", "{}", "+"],
                 ["matrix", "-mindepth", "1", "-name", "src_*.c",
                  "-exec", "echo", "{}", "+"], False),
                ("find-execdir", None,
                 ["matrix", "-mindepth", "1", "-name", "src_000.c",
                  "-execdir", "echo", "{}", ";"],
                 ["matrix", "-mindepth", "1", "-name", "src_000.c",
                  "-execdir", "echo", "{}", ";"]),
            ], args, args.fnd, fd, find, threads_list, cache_modes)

        payload = {"meta": META, "results": RESULTS}
        if args.json_out:
            write_json(args.json_out, payload)
            print(f"wrote results: {args.json_out}")
        if args.save_baseline:
            write_json(args.save_baseline, payload)
            print(f"wrote baseline: {args.save_baseline}")
        rc = 0
        if MISMATCHES:
            print(f"\noutput verification failed: {len(MISMATCHES)} mismatch(es)")
            rc = 1
        if args.check_baseline:
            if not check_baseline(args.check_baseline, args.regression_threshold,
                                  args.check_all_tools, args.regression_min_ms,
                                  args.allow_env_mismatch):
                rc = 1
        return rc
    finally:
        if tmp_created:
            shutil.rmtree(data, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
