
#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
fd / fnd / find 查找命令性能对比脚本

用法:
    python3 bench_02.py --fd /usr/bin/fdfind --fnd /usr/bin/fnd --test-dir /path/to/testdir

说明:
    - 三项工具均在 --test-dir 目录下执行，命令以 "." 为查找起点。
    - 每条命令重复多轮，取最小值与平均值，避免文件系统缓存造成的偶然波动。
    - 脚本不会创建或修改任何测试文件，只在已有目录上做只读查找。
"""

import argparse
import os
import shlex
import shutil
import statistics
import subprocess
import sys
import time


# 六条待测命令：(工具名, 查找类型 file/dir, 命令模板)
# 模板中的 {tool} 会替换为实际可执行文件路径。
COMMANDS = [
    ("fd",   "文件", "{tool} . -tf | wc -l"),
    ("fd",   "目录", "{tool} . -td | wc -l"),
    ("fnd",  "文件", "{tool} . -type f | wc -l"),
    ("fnd",  "目录", "{tool} . -type d | wc -l"),
    ("find", "文件", "{tool} . -type f | wc -l"),
    ("find", "目录", "{tool} . -type d | wc -l"),
]


def run_once(cmd: str, cwd: str, tool_path: str):
    """执行一条命令一次，返回 (耗时秒, 计数或None, 错误信息或None)。"""
    start = time.perf_counter()
    try:
        proc = subprocess.run(
            cmd,
            shell=True,
            cwd=cwd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
    except Exception as exc:                       # 命令根本无法启动
        return None, None, f"{tool_path}: {exc}"

    elapsed = time.perf_counter() - start

    if proc.returncode != 0:
        err = proc.stderr.decode("utf-8", errors="ignore").strip()
        return elapsed, None, err or f"退出码 {proc.returncode}"

    out = proc.stdout.decode("utf-8", errors="ignore").strip()
    try:
        count = int(out.splitlines()[0]) if out else 0
    except ValueError:
        count = None
    return elapsed, count, None


def bench(tool_path: str, template: str, cwd: str, repeat: int, warmup: int):
    """对同一命令跑 warmup + repeat 轮，返回统计结果。"""
    cmd = template.format(tool=shlex.quote(tool_path))

    for _ in range(warmup):                        # 预热，抵消首次冷缓存
        run_once(cmd, cwd, tool_path)

    times, counts, err = [], [], None
    for _ in range(repeat):
        t, c, e = run_once(cmd, cwd, tool_path)
        if e is not None and t is None:            # 致命错误，直接返回
            return None, None, None, e
        if e is not None:
            err = e
            continue
        times.append(t)
        if c is not None:
            counts.append(c)

    if not times:
        return None, None, None, err or "无有效结果"

    return min(times), statistics.fmean(times), counts[0] if counts else None, None


def main():
    parser = argparse.ArgumentParser(
        description="对比 fd / fnd / find 三个查找命令的耗时。",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--fd", required=True, help="fd 可执行文件路径")
    parser.add_argument("--fnd", required=True, help="fnd 可执行文件路径")
    parser.add_argument("--test-dir", required=True, help="已准备好的测试目录路径")
    parser.add_argument("--repeat", type=int, default=3,
                        help="每条命令重复次数，默认 3")
    parser.add_argument("--warmup", type=int, default=1,
                        help="预热次数（不计入统计），默认 1")
    args = parser.parse_args()

    test_dir = os.path.abspath(os.path.expanduser(args.test_dir))
    if not os.path.isdir(test_dir):
        sys.exit(f"错误: 测试目录不存在或不是目录 -> {test_dir}")
    if args.repeat < 1:
        sys.exit("错误: --repeat 至少为 1")

    # find 使用系统自带（不要求用户传入）
    find_path = shutil.which("find") or "/usr/bin/find"

    tool_paths = {
        "fd":   os.path.abspath(os.path.expanduser(args.fd)),
        "fnd":  os.path.abspath(os.path.expanduser(args.fnd)),
        "find": find_path,
    }

    # 检查三个工具是否可用
    for name, path in tool_paths.items():
        if not (os.path.isfile(path) and os.access(path, os.X_OK)):
            sys.exit(f"错误: {name} 可执行文件不可用 -> {path}")

    print(f"测试目录 : {test_dir}")
    print(f"fd       : {tool_paths['fd']}")
    print(f"fnd      : {tool_paths['fnd']}")
    print(f"find     : {tool_paths['find']}")
    print(f"轮次     : warmup={args.warmup}, repeat={args.repeat}")
    print()

    head = f"{'工具':<6}{'类型':<6}{'结果数':>10}{'最快(ms)':>12}{'平均(ms)':>12}"
    print(head)
    print("-" * len(head))

    results = []                                   # (工具, 类型, 最小值, 平均值)
    errors = []

    for tool, kind, template in COMMANDS:
        t_min, t_avg, count, err = bench(
            tool_paths[tool], template, test_dir, args.repeat, args.warmup
        )
        if t_min is None:
            errors.append(f"{tool} {kind}: {err}")
            print(f"{tool:<6}{kind:<6}{'—':>10}{'失败':>12}{'—':>12}")
            continue

        results.append((tool, kind, t_min, t_avg))
        cnt = "—" if count is None else str(count)
        print(f"{tool:<6}{kind:<6}{cnt:>10}{t_min*1000:>12.1f}{t_avg*1000:>12.1f}")

    print()

    # 分类小结：文件 / 目录 各自最快
    for kind in ("文件", "目录"):
        same = [r for r in results if r[1] == kind]
        if not same:
            continue
        best = min(same, key=lambda r: r[2])
        mark = f"=> {best[0]} 用时最短（{best[2]*1000:.1f} ms）"
        print(f"[{kind}] {mark}")

    # 总体小结：六个结果里最快的一条
    if results:
        overall = min(results, key=lambda r: r[2])
        print(f"[总体] 最快条目: {overall[0]} 查找{overall[1]}，"
              f"{overall[2]*1000:.1f} ms")

    if errors:
        print()
        print("以下命令执行异常：")
        for e in errors:
            print("  - " + e)


if __name__ == "__main__":
    main()