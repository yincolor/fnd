# fnd 基准与性能回归

`bench/bench.py` 生成可复现的合成目录树，对 `fnd` / `fd` / `find` 做结果数量与完整输出集合校验，
采集中位/min/p50/p95 耗时、fnd 内部 `--stats` 计数与可选系统指标。

## 常用命令

```bash
# 默认 workloads（single/breadth/deep/ignore；不自动包含 test-files）
python3 bench/bench.py --quick --fd /path/to/fd

# 只测手动指定的真实测试目录（不复制/解压，直接在该目录上测试）
python3 bench/bench.py --workloads test-files --test-files-dir /path/to/extracted_dir \
  --threads-list 1,2,4

# 未指定 --test-files-dir 时，即使请求 test-files 也会跳过并提示

# 固定参数刷新/检查基线（默认阈值 30%，绝对差值 <20ms 忽略噪声）
python3 bench/bench.py --files 5000 --runs 3 --threads-list 1,2,4 \
  --workloads single,breadth,deep,ignore,startup \
  --save-baseline bench/baseline_small.json --json-out /tmp/bench.json
python3 bench/bench.py --files 5000 --runs 3 --threads-list 1,2,4 \
  --workloads single,breadth,deep,ignore,startup \
  --check-baseline bench/baseline_small.json \
  --regression-threshold 0.30 --regression-min-ms 20

# 10 万文件 / 1 百万文件（1M 建议使用 ext4/NVMe 数据盘）
python3 bench/bench.py --files 100000 --threads-list 1,2,4,8
python3 bench/bench.py --slow --files 1000000 --threads-list 1,2,4 \
  --data-dir /mnt/nvme/fnd-bench

# 热缓存 + 冷缓存（无权限写 drop_caches 时降级为 fadvise DONTNEED）
python3 bench/bench.py --threads-list 1,2,4 --cache both

# 受控清缓存命令（例如具有 sudo 权限的环境）
python3 bench/bench.py --cache cold \
  --drop-caches-cmd 'sync; echo 3 | sudo tee /proc/sys/vm/drop_caches >/dev/null'

# 启动延迟 workload：空目录/单文件/maxdepth0/max-results1，含 j1/j4 与 FND_NO_URING=1
python3 bench/bench.py --workloads startup --runs 15 --threads-list 1,4

# 输出/I/O 场景：/dev/null、普通文件、pipe、慢消费者背压
python3 bench/bench.py --workloads io --sinks null,file,pipe,slow \
  --output-sink null --slow-sink-delay-ms 1

# 过滤/动作矩阵（fd + find 差分、完整输出集合校验）
python3 bench/bench.py --workloads filters --threads-list 1,4

# 系统指标（RSS、page faults、context switches、CPU/wall、采样最大 open fd）
python3 bench/bench.py --workloads filters --metrics --json-out /tmp/metrics.json

# strace/perf 调用计数（工具缺失或权限不足时打印 unavailable）
python3 bench/bench.py --quick --profile --workloads single
```

## 工作负载说明

- `single-dir`：`--files` 个文件的单目录，all / glob / size。
- `breadth-tree`：64 个目录 x 每目录 256 文件的宽树。
- `deep-tree`：64 层深树。
- `ignore-stress`：`.gitignore/.ignore` 与 `node_modules` 忽略场景。
- `test-files`：仅在传入 `--test-files-dir DIR` 时运行；直接使用指定目录（不自动解压，
  仓库不包含测试归档或测试目录），测 all、`-g '*.txt'`、`-S +0b` 三组；未指定目录则跳过并
  提示。
- `startup`：空目录、单文件、`--maxdepth 0`、`--max-results 1`，输出 min/p50/p95；
  在 summary 中给出 `fixed_startup(empty)` 与 `traversal_only(single-empty)` 增量，并对比
  `-j1/-j4` 与 `FND_NO_URING=1`（同时记录 fd/find 的启动参考）。
- `io`：长文件名、非 UTF-8 文件名场景，覆盖 `-0`、`-c always`，可配合 `--sinks`
  扫描 `/dev/null`、普通文件、pipe 与慢消费者背压。
- `filters`：fd 选项与 find 谓词/动作矩阵，进行 fd/find 完整输出集合差分与计时。

## 校验与回归门禁

- 结果校验除数量外，默认对完整输出排序后做集合哈希/内容差分（`--no-verify-output` 可关闭，
  `--max-compare N` 控制超过多少行后跳过完整比较，默认 2,000,000）。
  fd 参考会规范化已知差异：fd 输出对目录追加 `/`、对非 UTF-8 文件名做 lossy UTF-8 替换；
  find 参考会对比尾斜杠差异；`-exec ... +` 因批量输出顺序不保证只比较数量。
- `--check-baseline` 校验环境元信息（files/threads/cache/platform/fstype）；不匹配时默认失败，
  可用 `--allow-env-mismatch` 忽略。计时使用预热 + 多轮中位数，`runs>=5` 时过滤
  >3x 中位数的异常值，并保留 `min_ms/p50_ms/p95_ms/median_ms`。
- `--metrics` 通过 `fork/exec/wait4` 获取子进程 rusage（`maxrss_kb`、page faults、
  context switches、`cpu_ms`、`cpu_wall_ratio`），并通过 `/proc/<pid>/fd` 采样
  `max_open_fds`（短进程可能低估）。
- `-j/--threads` 超过可用 CPU 数时 fnd 会封顶到可用 CPU，避免 4 vCPU 机器上的超订回退；
  实际 worker 数可看 `--stats` 的 `threads=`。可用 `FND_SIMD=0` 对比标量回退与默认
  运行时 SIMD 预过滤路径（输出应完全一致）。
- 参考 `fd` 通过 `--fd PATH` 指定可执行文件路径（推荐传入固定版本的 fd 10.5；仓库不再
  捆带二进制）。未传 `--fd` 时自动在 PATH 中查找 `fd`/`fdfind`/`fd-find`；仍找不到则打印
  提示并禁用 fd 对照，只运行 fnd（以及系统 `find`）。显式 `--fd PATH` 不存在、不可执行或
  启动失败会直接使基准失败。GNU `find` 使用系统自带（PATH 中检测到可用 GNU findutils
  才纳入对照）；系统没有 GNU find 时自动禁用 find 对照并打印提示，不影响 fnd/fd 测试。

## 环境与矩阵说明

- 基线文件包含主机、平台、挂载点、数据集参数与每个 `(workload, label, tool, threads,
  cache, sink)` 的统计；不同机器/数据集参数/文件系统之间不可直接比较，应在目标机器上用
  相同参数重新生成。
- `bench/baseline_small.json` 是本项目环境用 `--files 5000 --runs 3 --threads-list 1,2,4
  --workloads single,breadth,deep,ignore,startup` 生成的示例基线（tmpfs 热缓存）。
- `--data-dir` 会复用已有数据集（每个子目录缺失时按需补齐），适合 NVMe/HDD 测试。
- 存储矩阵建议分别测试：tmpfs（热）、ext4/overlay（热/冷）、真实 NVMe/HDD（热/冷）。
  无 `drop_caches` 权限时冷缓存降级为 `fadvise DONTNEED`，不能保证回收 dentry 缓存。
- `--profile` 使用 `strace -f -c -e trace=openat,getdents64,statx,write,io_uring_enter,io_uring_setup`
  和 `perf stat`；工具不可用时不会使基准失败。
- CI 的 PR/push 只跑轻量 smoke（`single,ignore,startup,io`，1000 文件/1 轮）与打包/安装/
  completion 检查；夜间任务（schedule/workflow_dispatch）额外运行基线观测、随机种子与
  ASan/TSan 长时压力。真实 `test-files` 目录测试需在本机手动指定 `--test-files-dir`。
