# fnd — 多线程目录遍历引擎

本仓库是多线程目录遍历引擎的 C 语言实现（当前版本 1.0.0；变更见 `CHANGELOG.md`）。
目标是在 Linux 上提供比 `fd` / `find` 更低系统调用开销、更优并行调度的目录遍历能力，同时保持
与两者良好的命令行兼容性。

许可证：AGPL-3.0（见 `LICENSE`，GNU Affero General Public License v3）。

## 依赖与构建

依赖：

- CMake >= 3.16、C11 编译器（已在 GCC 14 与 MSVC 2022 验证）
- Linux：
  - `liburing`（可选；默认检测到则启用 io_uring statx 批处理，否则使用同步回退）
  - `PCRE2`（默认通过 FetchContent 源码构建 `pcre2-8` 静态库；可用
    `-DFND_USE_SYSTEM_PCRE2=ON` 改用系统库）
  - `jemalloc`（链接 `libjemalloc`，接管全局分配器；自建 arena 为后续优化项）
  - `pthreads`
- Windows / MSVC：
  - Visual Studio 2022 17.5+（需要开启 `/std:c11` 与 `<stdatomic.h>` 原子操作支持；
    CMake 会在配置阶段检查，不支持则直接报错）
  - `PCRE2`（同样默认 FetchContent 源码构建）
  - `mimalloc`（默认 FetchContent 源码构建静态库并用于运行时分配；
    可用 `-DFND_USE_SYSTEM_MIMALLOC=ON` 改用系统库）
  - 线程、信号、进程、用户/组、目录批读取、重解析点（符号链接）等由 `src/plat/`
    下的 Win32 封装提供；不依赖 pthreads / liburing
  - 默认使用静态 MSVC CRT（`-DFND_MSVC_STATIC_CRT=OFF` 可关闭）

构建与测试（Linux）：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

构建（Windows / MSVC，x64）：

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
.\build\Release\fnd.exe --version
```

默认启用运行时分派的 SIMD 字面量预过滤（x86-64 AVX2，自动检测 CPU，自带标量回退）；
可用 `-DFND_SIMD=OFF` 编译关闭，或运行时用 `FND_SIMD=0` 强制标量路径做差分对比。

Sanitizer / TSan 构建：

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DFND_ASAN=ON
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure

cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DFND_TSAN=ON
cmake --build build-tsan -j
ctest --test-dir build-tsan --output-on-failure
```

测试覆盖：

- `tests/test_platform.c`：平台抽象层（路径/时间工具、文件与目录句柄、批量目录读取与
  `d_type`、stat/fstat/readlink/unlink/rmdir/getcwd、线程/条件变量/once、进程启动/退出码/
  chdir、信号安装、用户组回退、Windows UTF-8/UTF-16 路径与 errno 映射）。
- `tests/test_unit.c`、`tests/test_fuzz.c`：匹配、表达式、忽略规则、工作队列等单元测试与
  fuzz 冒烟。
- `tests/test_integration.py`：fd/find 兼容性与随机差分测试（颜色对拍使用固定
  `LS_COLORS` 调色板，避免不同 `fd` 版本默认颜色差异导致误报）。
- `tests/test_win_smoke.py`：Windows 端到端冒烟（含空格/中文路径、fd/find 模式、ignore、
  `-empty`/`-size`、`-files0-from`、`-delete`、`-exec`、符号链接权限不足时自动跳过）。

CI（`.github/workflows/ci.yml`）包含：
- Linux 矩阵：GCC/Clang、Debug/Release、io_uring 开/关、系统 PCRE2 与 FetchContent PCRE2，
  运行完整 ctest（含显式 `fd`/`fdfind` 对拍）；
- ASan/UBSan 与 TSan 构建测试；
- Windows MSVC 构建并运行 `platform` 与 `win_smoke` 测试。

## 使用方式

`fnd` 支持两种调用风格，**默认使用 find 模式**，通过 `--mode=fd|find` 显式指定
（`--mode fd` 形式也接受）。不再根据参数自动猜测模式，也不会在解析失败后回退到另一种
模式；选项与当前模式不匹配时会直接报参数错误（并提示应使用的 `--mode`）：

```bash
fnd [OPTIONS] [PATH]... EXPRESSION   # 默认 / --mode=find
fnd --mode=fd [OPTIONS] [PATTERN] [PATH]...
```

### 1. fd 兼容模式（`--mode=fd`）

传入 `--mode=fd` 后按 fd 风格解析：

```bash
fnd --mode=fd [OPTIONS] [PATTERN] [PATH]...
```

- `PATTERN` 默认为正则（PCRE2 JIT，智能大小写），匹配文件名；`-p/--full-path` 匹配完整路径
- `-g/--glob`：glob 模式；`-F/--fixed-strings`：字面量子串
- `-e/--extension`：按扩展名过滤（大小写不敏感，可重复）
- `-E/--exclude GLOB`：排除路径（目录会整棵剪枝）
- `-t/--type`：`f d l x e s p b c`
- `-d/--max-depth`、`--min-depth`
- `-H/--hidden`、`-I/--no-ignore`、`-u/--unrestricted`
- `-i/--ignore-case`、`-s/--case-sensitive`
- `-L/--follow`：跟随符号链接（按祖先目录链检测环，语义对齐 find）
- `-a/--absolute-path`、`-0/--print0`（显式 `-c always` 时 `-0` 仍保留颜色）
- `-j/--threads`（默认自动使用可用逻辑 CPU 数并受 CPU 亲和性掩码约束，显式值不超过可用 CPU 数）、`-c/--color auto|always|never`（颜色样式支持 `LS_COLORS`，默认与 fd 10.5 对齐）
- `-S/--size`：如 `+10k`、`-1M`、`0b`（`+` / `-` 为包含边界的 `>=` / `<=`，仅过滤非目录项，
  对齐 fd 语义）
- `--changed-within` / `--changed-before`：如 `10m`、`2h`、`1d`
- `--max-results`、`--no-require-git`、`--no-ignore-parent`、`--ignore-file PATH`、
  `--no-global-ignore-file`、`-q/--quiet`、`--stats`
- `-x/--exec`、`-X/--exec-batch`、`--batch-size`、`--one-file-system`、`--prune`、
  `--owner`、`--and`、`--strip-cwd-prefix`（显式传 PATH 时与其冲突并报错，对齐 fd）
- `--format TEMPLATE`：支持 `{}`、`{/}`、`{//}`、`{/.}`、`{{`/`}}` 转义（fd 10.5 语义）
- `-l/--list-details`：输出类 `ls -l` 的权限/链接数/属主/属组/大小/时间/路径（内部实现，
  不依赖外部 `ls`，日期格式按本地化 `strftime`）
- `--hyperlink[=auto|always|never]` / `--hyperlinks[=...]`：OSC 8 文件超链接，默认 never；
  `auto` 仅在启用颜色时输出
- `--changed-within/before` 支持时长（`2weeks`、`35min` 等）与绝对时间（`YYYY-MM-DD HH:MM:SS`、
  `@epoch`），并支持 `--changed-after/newer`、`--changed-older-than/older` 别名

fd 兼容细节：

- 默认忽略隐藏项，并遵守 `.gitignore`（git 仓库内，除非 `--no-require-git`）、`.ignore`、
  `.fdignore`、`.git/info/exclude`、父目录忽略文件、全局 gitignore 及 `--ignore-file`；
  `.git` 可以是目录或文件（worktree/submodule）；嵌套仓库内层忽略外层 `.gitignore`，
  但外层 `.ignore`/`.fdignore` 仍生效（`require_git=true` 时）
- 输出目录默认带尾部 `/`
- 隐式根 `.` 时输出不带 `./` 前缀；显式传入 `.` 或使用 `-0` 时保留 `./`（与 fd 10.5 一致）
- `--full-path` 匹配路径包含 `./` 前缀（隐式根时）或按显式根的显示路径，与 fd 一致
- 颜色转义逐字节对齐 fd 10.5，支持规则颜色、setuid/setgid/sticky/other-writable 及 `LS_COLORS`
- 遍历错误遵循各模式约定：find 模式把无法访问的根/目录报告到 stderr 并返回非零退出码；
  fd 模式静默跳过不可访问的既有根/子目录并返回 0。无效搜索根（缺失或非目录）在 fd 模式下
  按 fd 风格报告 `[fd error]: Search path ... is not a directory.`，无有效根时返回 1
- 路径超过 `PATH_MAX` 的深层目录通过目录 fd 链 `openat` 遍历，输出与条件匹配继续使用动态长路径字符串
- 管道关闭（EPIPE）：fd 模式忽略 SIGPIPE、立即停止遍历并返回 1；find 模式保留默认 SIGPIPE
  行为（由信号终止，shell 状态 141），与 GNU find 一致

### 2. find 兼容模式（默认，或 `--mode=find`）

默认即 find 模式；也可用 `--mode=find` 显式指定。保持 GNU find 默认语义：包含隐藏项、
不读取忽略文件，并输出起始根自身：

```bash
fnd [OPTIONS] [PATH]... EXPRESSION
fnd --mode=find [OPTIONS] [PATH]... EXPRESSION
```

支持的谓词：

- `-name`、`-iname`、`-path`、`-ipath`
- `-type f|d|l|p|s|b|c`（支持逗号列表）
- `-size`（find 语法 `[+-]N[cwbkMG]`，默认 512 字节块，按 find 的向上取整规则）
- `-mtime`、`-mmin`、`-perm`（八进制及 `u+x` 等常见符号模式）、`-empty`
- `-not` / `!`、`-a` / `-and`、`-o` / `-or`、括号分组
- `-maxdepth`、`-mindepth`、`-regex` / `-iregex`（PCRE2）
- `-L`（跟随全部符号链接）、`-H`（仅跟随命令行根符号链接）、`-P`
- `-newer FILE`、`-newermt DATE` 及 `-newerXY`（X/Y 为 `a/c/m/B/t` 中适用组合，
  参考时间字段支持 atime/ctime/mtime/birth time）
- `-links`、`-inum`、`-samefile`、`-xdev`/`-mount`、`-files0-from`
- `-empty`、`-perm`、`-mtime`、`-mmin`、`-owner`/`-group` 等属性谓词
- `-print`、`-print0`、`-printf`、`-ls`、`-delete`、`-quit`
- `-fprint FILE`、`-fprint0 FILE`、`-fprintf FILE FMT`
- `-exec ... ;|+`、`-execdir ... ;|+`（`+` 按目录合并批处理）
- `-depth`：严格后序求值；目录条目及根目录延迟到所有子项处理完成后按深度降序求值，
  与 GNU find 的 `-depth -empty` / `-depth -delete` 语义一致
- `-prune`（`-depth` 下按 GNU find 语义不剪枝）

find 模式可选启用 fd 风格能力（默认保持 GNU find 输出/执行语义，不改变原有短选项含义）：

- `--no-hidden`：排除隐藏项；`--ignore` / `--no-ignore`：启用或禁用忽略规则
  （配合已有的 `--ignore-file`、`--no-require-git`、`--no-ignore-parent`、
  `--no-global-ignore-file`）
- `--color=auto|always|never`：find 模式默认 `never`；`--hyperlink[=WHEN]` 默认 `never`
- `--format TEMPLATE`、`--list-details`：仅作用于隐式默认打印；与 `-print`/`-printf`/
  `-ls`/`-fprint*` 等显式 find 动作组合时直接报错
- `--max-results N`、`--batch-size N`、`--parallel-exec`：`--parallel-exec` 仅并行化
  批量 `-exec ... +` / `-execdir ... +`（配合 `--batch-size` 分成多个批次），默认仍串行

示例：

```bash
fnd -name '*.c' -not -name 'test_*'
fnd \( -name '*.c' -o -name '*.h' \) -type f -size +1k
fnd -L -type f /tmp/project
fnd . -name '*.log' -fprintf /tmp/logs.txt '%p %s\n'
fnd . -depth -empty -delete
fnd . -name '*.c' -execdir grep -l TODO {} +
fnd --ignore --no-hidden . -name '*.c'
fnd . -name '*.c' -exec echo {} + --batch-size 32 --parallel-exec
```

## 架构与实现对应关系

| 设计文档章节 | 实现位置 | 说明 |
|---|---|---|
| 批量 `getdents64` + 自适应缓冲 | `src/traverse.c` | 每线程目录项缓冲按需从 8 KiB 起步、大目录增长到 512 KiB，延迟分配；直接解析 `linux_dirent64`；超长路径切换目录 fd 链 |
| `d_type` 优先 | `src/traverse.c` | `DT_UNKNOWN` 时才回退 `statx`；纯名称匹配不触发 stat |
| 工作窃取 | `src/queue.c`、`src/traverse.c` | 每线程 Chase-Lev 双端队列（原子指针槽位 + 堆分配工作项），本地 LIFO、按任务量自适应批量（8/16/32）从队首窃取；保留底部槽位以保证并发 pop/steal 安全 |
| 任务调度与结束检测 | `src/traverse.c` | 原子 `outstanding` 任务计数 + `wake_gen`/`sleepers` 条件变量精确唤醒（仅在休眠时 signal、归零/停止时 broadcast，替代每任务加锁广播与 100 µs 轮询）；worker 0 在调用线程运行、helper 线程按需延迟创建，worker 数封顶可用 CPU；支持 `--max-results` 与 `SIGINT/SIGTERM` 优雅取消并释放队列/忽略规则/fd，返回 `128+signal` |
| 大目录批次流水线 | `src/traverse.c` | 单线程顺序 `getdents64` 扫描（避免同一目录并行 getdents 的目录锁竞争），将条目按 `FND_SHARD_CHUNK` 上限（内部上限 4096 项/批）复制为 batch 任务分发给其他 worker 并行匹配/statx/输出；小目录保持内联路径，不增加复制开销 |
| 忽略规则与剪枝 | `src/ignore.c` | 分层规则集（引用计数共享父链），支持 `!` 反选、锚定、目录限定、`**`、嵌套覆盖；目录忽略即整棵剪枝；`.gitignore` 默认要求 git 仓库 |
| 匹配引擎 | `src/fastscan.c`、`src/glob.c`、`src/regex.c`、`src/expr.c` | 扩展名集合快路；glob 编译为 EXACT/PREFIX/SUFFIX/CONTAINS 快路，复杂模式走通用匹配器；字面量匹配走 `memchr`/`memmem` 与运行时 AVX2 大小写不敏感快路（标量 fallback）；正则使用 PCRE2 JIT，并在安全时用保守提取的必须字面量做预过滤；表达式 AND 子节点按代价排序短路 |
| 属性条件与批量 statx | `src/expr.c`、`src/uring.c` | 当条件需要属性时，对一批 `getdents64` 结果批量提交 `IORING_OP_STATX`；每线程独立 ring（默认深度 64，可用 `FND_URING_DEPTH` 调整 4~4096）；启动探测，`EINVAL/EOPNOTSUPP/EPERM/ENOSYS` 无损降级同步 `statx`，失败时排空已提交 CQE 后销毁 ring；`FND_NO_URING=1` 强制同步路径 |
| 输出管线 | `src/output.c` | 每线程延迟分配 256 KiB 缓冲，批量加锁 `write(2)`；支持 `-0`、fd 颜色/`LS_COLORS`、`--format`、`--list-details`、OSC 8 超链接；写失败 EPIPE 立即置停止标志 |
| 资源与分配 | `CMakeLists.txt`、`cmake/Deps.cmake`、`src/util.c` | Linux 链接 jemalloc，Windows 使用 FetchContent 构建的 mimalloc（通过 `fnd_malloc`/`fnd_free` 封装调用）；工作队列/路径/输出缓冲延迟分配并按需增长，减少空目录与小目录启动成本；统计计数线程本地累加后汇总 |
| 诊断统计 | `src/traverse.c` | `--stats` 或 `FND_STATS=1` 输出 getdents/statx/uring/剪枝/阶段耗时/线程利用率到 stderr |

### 与设计草案的工程取舍

- **单大目录并行**：实测 tmpfs 上多线程对同一目录并发 `getdents64` 会因目录锁竞争退化，
  因此采用“单扫描者 + batch worker 流水线”：扫描线程只负责顺序读取并复制批次，匹配/statx/
  输出在多个 worker 并行；5 万文件 all 场景仍有固定扫描串行下限，但消除了重复扫描与
  任务发布延迟，且小目录走内联路径避免回退。
- **符号链接环检测**：按祖先目录 `(dev, ino)` 链检测，与 `find -L` 一致（不同路径指向同一目录
  会分别遍历）；不使用全局去重表，避免偏离 find 语义。
- **正则引擎**：当前统一使用 PCRE2 JIT（find 风格的 `-regex` 会包装为整串匹配）；设计中的自建
  Thompson NFA/DFA 线性时间后端列为暂缓项（P3-16）。
- **依赖策略**：`PCRE2` 默认通过 FetchContent 源码静态构建（可切换系统库）；Linux 使用系统
  `liburing`（可选，自动同步回退）与 `jemalloc`；Windows 使用 FetchContent 构建的静态
  `mimalloc` 与 Win32 平台封装；自建分配器/arena、自建 DFA 正则后端、IO 压力背压列入暂缓项。
- **io_uring openat 评估**：子目录 `openat` 已按 worker 并行且开销占比低；批量预打开会提前占用
  大量 fd 并增加 EMFILE 风险，当前不实现批量 openat，也不使用 `IORING_OP_GETDENTS`。
- **P1/P3 性能优化**：忽略文件按目录项按需探测并延迟到首次出现目录项时准备（空目录不探测祖先）；
  路径拼接复用长度；正则线程上下文延迟初始化并增加安全字面量预过滤；`-S` 符号链接按目标
  大小/目标类型批量 statx；完整路径 glob 保留 `*` 不跨 `/` 语义而 find `-path` 保持 fnmatch
  语义；`FND_SHARD_CHUNK` 用于大目录 batch 粒度/阈值；工作窃取按任务量自适应批量并按单项
  top-CAS 安全抢占；调度唤醒仅在休眠时 signal/归零时 broadcast，worker 数不超过可用 CPU。
- **兼容性优先级**：默认 find 模式、以 GNU find 语义为优先，fd 选项作为显式 `--mode=fd` 或 find 模式 opt-in 选项补充；find 模式保留默认 SIGPIPE，
  fd 模式将 EPIPE 转为立即停止并返回 1。
- **后续路线图**：见 `TODO.md`；P3-16（自建依赖方向）继续暂缓。

## 测试与基准

测试：

```bash
ctest --test-dir build --output-on-failure
```

- `tests/test_unit.c`：glob、PCRE2、正则字面量预过滤、fastscan SIMD/标量差分、表达式、忽略规则、
  无锁队列单线程与多线程窃取测试，以及路径工具测试
- `tests/test_integration.py`：自动生成目录树，与命令行 `--fd PATH`（或环境变量 `FND_TEST_FD`；
  未指定时从 PATH 查找 `fd`/`fdfind`）指定的 fd、系统 `find` 做结果集对比；显式指定的 fd
  缺失、不可执行或运行失败直接失败，未找到 fd 时跳过 fd 差分测试并打印提示；
  覆盖隐藏/忽略/反选/锚定/目录限定、fd 与 find 两套 CLI 语义、`-0`、`-L` 环检测、
  分片、io_uring 与同步回退一致性、纯名称匹配零 stat、max-results、错误选项，
  以及 `FND_SIMD=0` 与默认 SIMD 的 glob/regex 输出等价、非 UTF-8、超 PATH_MAX 长路径、不可读根/目录在 fd 与 find 模式下的错误与退出码语义、`-P/-H/-L` 根符号链接、
  颜色/LS_COLORS 逐字节对齐、忽略规则边界/嵌套仓库/全局忽略、分片与并发压力、
  `--max-results` 与 `SIGINT` 取消、固定随机种子目录树差分、随机 fuzz/属性冒烟等测试

基准详见 `bench/README.md`（使用 `--fd PATH` 指定 fd 参考可执行文件，仓库不携带 fd 二进制；包含基线刷新、手动 `--test-files-dir` 测试目录、启动延迟、冷/热缓存、I/O 背压、
过滤/动作矩阵、系统指标与回归门禁用法）：

```bash
python3 bench/bench.py --quick --fd /path/to/fd
python3 bench/bench.py --threads-list 1,2,4,8 --files 100000
python3 bench/bench.py --workloads test-files --test-files-dir /path/to/extracted_dir
python3 bench/bench.py --workloads startup --runs 15 --threads-list 1,4
python3 bench/bench.py --workloads io --sinks null,file,pipe,slow
python3 bench/bench.py --workloads filters --threads-list 1,4 --metrics
python3 bench/bench.py --threads-list 1,2,4 --cache both
python3 bench/bench.py --data-dir /mnt/nvme/fnd-bench --threads-list 1,2,4,8
python3 bench/bench.py --files 5000 --runs 3 --threads-list 1,2,4 \
  --workloads single,breadth,deep,ignore,startup \
  --save-baseline bench/baseline_small.json
python3 bench/bench.py --files 5000 --runs 3 --threads-list 1,2,4 \
  --workloads single,breadth,deep,ignore,startup \
  --check-baseline bench/baseline_small.json --regression-threshold 0.30
```

基准脚本校验 fnd 与 fd/find 的结果数量及完整输出集合（排序哈希/集合差分），测试数据集覆盖
单目录、宽树、深树、忽略压力、启动延迟、I/O sink、过滤/动作矩阵，以及手动指定的真实测试目录；
记录 min/p50/p95 耗时、内部阶段统计、可选 rusage/RSS/page faults/context switches/CPU-wall/
最大 open fd，以及 `strace/perf` 可用时的调用计数。冷缓存无 `drop_caches` 权限时降级为
`fadvise(DONTNEED)`，不保证回收 dentry；存储介质矩阵需在目标机器用相同参数单独生成基线。

本机（4 vCPU VM、tmpfs 热缓存）5 万文件单目录 all 场景的 P3 优化前后对比（`bench` 多次中位数）：
优化前 t1≈18.6ms / t4≈23.1ms（t4 慢于 t1）；优化后 t1≈20–22ms、t2≈17ms、t4≈19ms，
消除了 t4 回退并让 t2/t4 在无缓存抖动的多轮测试中稳定快于 t1，同时空目录 `-j4` 不再创建
helper 线程（与 `-j1` 接近，约 4–5ms，主要剩余成本是动态库加载/启动）。单大目录受 tmpfs
上 `getdents64` 单目录串行下限影响，t4 无法线性加速；真实 NVMe/HDD 与冷缓存数据需在目标
存储上按 `bench/README.md` 复测（当前环境无 sudo/drop_caches、无 NVMe，且未安装 strace/perf）。

## 安装与打包

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
DESTDIR=/tmp/fnd-stage cmake --install build --prefix /usr

# 生成 TGZ/DEB/RPM（RPM 需要 rpmbuild/rpm）
cd build
cpack -G DEB
cpack -G RPM
```

安装文件：`/usr/bin/fnd`、`/usr/share/man/man1/fnd.1`、bash completion
`/usr/share/bash-completion/completions/fnd`、zsh `_fnd`
(`/usr/share/zsh/site-functions`)、fish `/usr/share/fish/vendor_completions.d/fnd.fish`、
文档 `/usr/share/doc/fnd/{README.md,MIGRATION.md,memory-safety-guide.md,LICENSE,bench/README.md}`。
DEB 通过 `dpkg-shlibdeps` 生成动态库依赖（`libc6`、`libjemalloc2`、`liburing2` 等；
默认 PCRE2 为源码静态构建，不产生运行时 `libpcre2-8-0` 依赖）；RPM 声明
`liburing`/`pcre2`/`jemalloc` 及自动 ELF 依赖（使用 `-DFND_USE_SYSTEM_PCRE2=ON` 时会
实际依赖系统 `libpcre2-8-0`）。

`dist/` 与 `*.deb`/`*.rpm` 已加入 `.gitignore`，属于本地构建产物或 GitHub Releases 附件，
不随源码仓库提交。CPack 流程已在 0.2.0 验证过（`dist/fnd_0.2.0_amd64.deb`、
`dist/fnd-0.2.0-1.x86_64.rpm`）；1.0.0 可按同样方式生成并用 `dpkg-deb -c` / `rpm -qpl`
核对文件清单与 staging 安装一致。

GitHub Release 自动打包由 `.github/workflows/release.yml` 处理：推送版本 tag（例如
`v1.0.0`）时，工作流会校验 tag 与 CMakeLists.txt 中的项目版本一致，编译并运行测试，
再通过 CPack 生成 DEB/RPM 附加到该 tag 的 GitHub Release：

```bash
git tag v1.0.0
git push origin v1.0.0
```

也可以为已存在的 tag 手动触发打包（适合 tag 先于工作流推送、或需要重新生成产物的情况）：
在 GitHub Actions 页面选择 `Release` 工作流点击 `Run workflow` 并填写 tag（如 `v1.0.0`），
或使用 GitHub CLI：

```bash
gh workflow run release.yml -f tag=v1.0.0
```

工作流会 checkout 指定 tag、校验 CMake 项目版本，先在 `windows-latest` 上用 MSVC 构建
`fnd.exe` 并打包为 `fnd-<version>-windows-x64.zip`，随后在 Ubuntu 上重新构建/测试并生成
DEB/RPM，最后将这些产物一起上传为工作流 artifact 并附加到该 tag 对应的 GitHub Release。
