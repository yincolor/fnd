# CHANGELOG

## v1.0.0（Windows/MSVC 支持、依赖工程化与测试/CI 增强）

- **Windows/MSVC 平台移植**：新增 `src/plat/` 平台抽象层，提供 `fnd_handle`、可移植
  `struct fnd_stat`（替代直接依赖 Linux `statx`）、目录批读取、stat/fstat/readlink/unlink/
  rmdir、UTF-8/UTF-16 路径转换、长路径与重解析点（符号链接）解析、线程/条件变量/once、
  信号、进程启动/等待/停止、用户组查询等封装；新增 `wmain` UTF-8 参数转换与 Windows
  控制台/二进制模式初始化。核心遍历、表达式、忽略规则、输出、CLI 与 io_uring 批处理抽象
  全部切换到平台层，无 io_uring 时使用同步回退。
- **依赖与构建工程化**：新增 `cmake/Deps.cmake`，根 `CMakeLists.txt` 仅保留目标与安装逻辑。
  `PCRE2` 默认通过 `FetchContent` 源码静态构建（`-DFND_USE_SYSTEM_PCRE2=ON` 切换系统库）；
  Linux 保留 `jemalloc` 与可选 `liburing`；Windows 通过 `FetchContent` 构建静态 `mimalloc`，
  通过 `fnd_malloc`/`fnd_calloc`/`fnd_realloc`/`fnd_free` 显式调用以兼容静态 CRT；MSVC 强制
  检查 C11 `<stdatomic.h>` 支持（`/std:c11`，必要时 `/experimental:c11atomics`），默认静态
  CRT、`/utf-8`、`_WIN32_WINNT=0x0A00`；不支持的 MSVC 配置在 CMake 配置阶段直接报错。
  修复/移除 MSVC 不兼容写法（`__uint128_t`、`typeof`、`strptime`、`localtime_r`、
  `strtok_r`、`strcasecmp`、`ssize_t`、`memmem`、GNU SIMD 内建等）。
- **测试增强**：新增 `tests/test_platform.c`（路径/时间/平台 fs/线程/进程/信号/用户组及
  Windows UTF-8/16 与 errno 映射测试）与 `tests/test_win_smoke.py`（Windows 端到端冒烟，
  覆盖空格/中文路径、fd/find 模式、ignore、`-empty`/`-size`、`-files0-from`、`-delete`、
  `-exec`、权限不足时跳过符号链接）；`tests/CMakeLists.txt` 在 Windows 构建运行
  `platform`/`win_smoke`，POSIX 保留 `unit`/`fuzz`/`integration`；集成测试颜色对拍使用固定
  `LS_COLORS` 调色板，消除 `fd` 版本默认颜色差异。
- **CI/发布**：新增 `.github/workflows/ci.yml`（Linux GCC/Clang × Debug/Release × io_uring
  开/关 × 系统/FetchContent PCRE2、ASan/UBSan、TSan，以及 Windows MSVC 构建与 ctest）；
  `release.yml` 增加 Windows MSVC `Release x64` 构建任务，运行测试、打包
  `fnd-<version>-windows-x64.zip` 并在干净目录解压冒烟，随后与 Linux DEB/RPM 一起附加到
  GitHub Release。
- **文档与版本**：更新 `README.md`、`docs/fnd.1`、`docs/MIGRATION.md`、`TODO.md`；版本号升至
  **1.0.0**（CMake、`FND_VERSION`、man page、README 与 Release 工作流示例）。

## v0.5.0（fd 模式错误与退出码语义对齐）

- fd 模式遍历错误改为遵循 fd 约定：不可访问的既有根目录与子目录静默跳过，不输出 stderr、
  不计入错误，退出码保持 0；find 模式保持报告错误并返回非零。
- fd 模式搜索根按 fd 风格校验：缺失或非目录根输出
  `[fd error]: Search path "..." is not a directory.`；无有效根时再输出
  `[fd error]: No valid search paths given.` 并返回 1；多个根中仅部分无效时跳过无效根、
  继续遍历有效根并返回 0。
- 集成测试更新并新增与真实 fd 的差分用例：不可读根（rc=0、无 stderr）、不可读子目录、
  多个根中部分缺失。
- 文档同步：README 的 fd 兼容细节与测试说明、`docs/MIGRATION.md` 的错误/退出码约定、
  man page 的 EXIT STATUS。
- 版本号升至 0.5.0（CMake、`FND_VERSION`、man page、README 与 Release 工作流示例）。

## v0.4.2（内存安全问题修复与预防指南）

- 修复 `record_hlink` 对 `snprintf` 返回值的误用：长路径配合 OSC-8 超链接时发生栈缓冲区
  越界读；截断场景改用堆缓冲区输出完整 URL。
- 修复 fd 模式 `-S/--size` 符号链接判定中的 stack-use-after-scope：将 `struct statx tstx`
  提升到有效作用域，避免悬空栈指针。
- 修复 `-depth` 延迟求值在 `--max-results`、`-quit` 或信号提前停止时的路径字符串泄漏。
- 修复 `parse_duration_seconds` 累加有符号溢出，以及 `-printf` 宽度解析整数溢出和超大宽度
  输出膨胀；非法时长现在返回参数错误。
- 修复 find 模式 `-mmin` 单位判断错误（按分钟而非天计算）。
- 新增 `docs/memory-safety-guide.md`：整理内存安全编码规范、sanitizer/静态分析/Valgrind
  流程、测试矩阵、CI 门禁、性能基线与本次案例复盘；安装文档同步收录。
- 验证：Release、ASan/UBSan、clang ASan（use-after-scope）与 TSan CTest 全部通过，TSan
  0 告警；`bench/bench.py --quick --check-baseline` 无性能回退，`bench/bench_02.py` 仍快于 fd。
- 版本号升至 0.4.2（CMake、`FND_VERSION`、man page 与 README）。

## v0.4.1（构建警告与并行 -fprint 竞态修复）

- 修复 `expr.c` 输出缓冲 `fb_reserve`/`fb_append` 长度溢出保护，消除 GCC `-O3 +
  _FORTIFY_SOURCE` 下 `-Wstringop-overflow` 编译警告；`test_unit.c` 检查 `system()`
  返回值，消除 `warn_unused_result` 警告。
- 修复多线程 `-fprint`/`-fprint0` 并发写同一文件时路径与换行/终止符交错导致输出损坏：
  路径与终止符合并为单次 emit，并为文件动作增加互斥锁保护完整写入。
- 版本号升至 0.4.1（CMake、`FND_VERSION`、man page 与 README）。

## v0.4.0（默认线程性能修复与 Release 打包流程补全）

- **默认线程数改为可用逻辑 CPU 数**：`traverse.c` 自动线程数从 `physical_cores()` 改为
  `available_cpus()`（受 `sched_getaffinity` CPU 掩码约束），充分利用 SMT/超线程；显式
  `-j/--threads` 仍可覆盖，且继续封顶到可用 CPU 数。实测 6C12T 环境查找 87 万文件从约
  650ms 降至约 470ms，快于 fd 约 18%。README、man page 与字段注释已同步。
- **Release 工作流支持手动触发**：`.github/workflows/release.yml` 新增 `workflow_dispatch`
  输入 `tag`，可对已存在 tag（如 `v0.4.0`）手动运行并生成 DEB/RPM，上传 artifact 并附加到
  GitHub Release；推送 `v*` tag 的自动触发方式保持不变，并显式 checkout 指定 tag。
- 新增 `bench/bench_02.py`：对比 fd / fnd / find 在真实目录树上的文件与目录查找速度，
  输出结果数量、最快耗时与平均耗时。
- 版本号升至 0.4.0（CMake、`FND_VERSION`、man page 与 README）；`.gitignore` 忽略
  `.venv/` 与 `tmp/`。

## v0.3.0（CLI 模式破坏性修复与 find 模式吸收 fd 能力）

### 破坏性变更
- **模式选择改为显式且默认 find**：`fnd` 不再通过扫描参数判断 fd/find 风格，默认一律按
  find 表达式模式解析；新增 `--mode=fd|find`（支持 `--mode fd`），不支持 `auto`，重复/非法
  模式值直接报错。`--` 之后的 `--mode` 按普通参数处理。
- **错误立即暴露**：find 模式遇到 fd 专属短/长选项报错并提示 `--mode=fd`；fd 模式遇到
  find 风格选项报错并提示 `--mode=find`；不再有任何自动回退。
- find 模式默认颜色改为 `never`，与 GNU find 输出风格一致；fd 模式仍默认 `auto`。
- 版本号升至 0.3.0（CMake 与 `FND_VERSION`）；README、MIGRATION、man page、completion
  与测试/基准全部改为显式模式调用。

### find 模式 opt-in fd 能力
- 忽略/隐藏：`--no-hidden`、`--ignore`、`--no-ignore`（配合既有 `--ignore-file`、
  `--no-require-git`、`--no-ignore-parent`、`--no-global-ignore-file`）。
- 输出：`--color=auto|always|never`（默认 never）、`--hyperlink[=WHEN]`、`--format TEMPLATE`、
  `--list-details`；后两者仅作用于隐式默认打印，与 `-print`/`-printf`/`-ls`/`-fprint*`
  等显式 find 动作组合时报错。
- 控制：`--max-results N`、`--batch-size N`、`--parallel-exec`（仅并行化批量
  `-exec ... +` / `-execdir ... +`，默认仍串行）。
- 解耦 `traverse.c` 中输出功能对 `find_mode` 的硬编码门控；find 默认包含隐藏项、不读忽略
  文件、输出根自身、`-P/-H/-L` 与动作语义保持不变。

### 测试与基准
- 集成测试显式区分 `--mode=fd` / `--mode=find`，新增 `test_mode_and_find_fd_opts` 覆盖
  默认 find、显式模式、冲突选项报错、非法/重复 `--mode`，以及 find 模式忽略/隐藏/颜色/
  格式/超链接/max-results/并行批处理。
- `bench/bench.py` 不再通过参数猜测模式：fd 风格行显式传 `--mode=fd`，find 风格行传
  `--mode=find`，启动 workload 显式使用 fd 模式。
- **移除仓库内捆带的 fd 二进制 `bench/fd/`**，避免远程仓库占用 4MB+ 空间：
  `bench/bench.py` 通过 `--fd PATH` 指定参考 fd（未指定时查 PATH，找不到则禁用 fd 对照并
  提示）；`tests/test_integration.py` 支持 `--fd PATH` / 环境变量 `FND_TEST_FD`（未指定时
  查 PATH，找不到则跳过 fd 差分测试并提示），`tests/CMakeLists.txt` 新增 `FND_TEST_FD`
  配置项透传 `--fd`。显式指定但不可执行/启动失败仍直接失败。
- 新增 `.gitignore` 忽略 `build*/`、`dist/`、`*.deb`、`*.rpm`、`bench/fd/` 等本地产物。
- 新增 `.github/workflows/release.yml`：推送 `v*` 版本 tag 时校验 tag 与项目版本一致、
  构建并测试，使用 CPack 生成 DEB/RPM 并上传到对应 GitHub Release。


## 调度唤醒与 SIMD 字面量预过滤优化（未发布，版本号保持 0.2.0）

- **调度器唤醒路径削减**：`src/traverse.c` 移除 `ctx_submit`/`ctx_item_done` 对全局
  `wake_lock` 的无条件加锁与 `pthread_cond_broadcast`；改为原子 `wake_gen` +
  `sleepers` 计数，只在有 worker 休眠时 `pthread_cond_signal`，任务计数归零或停止时
  才 `broadcast` 唤醒全部退出。helper 线程创建移出锁外，减少深树/高并发任务提交时的
  锁竞争与惊群。
- **避免 CPU 超订**：worker 数上限封顶为可用 CPU 数（`sched_getaffinity`，回退
  `_SC_NPROCESSORS_ONLN`），显式 `-j` 超过可用 CPU 时不再创建多余线程，消除 4 vCPU
  环境下 `-j8` 在小目录、深树和 `-I` 忽略压力场景的回退；`--stats` 的 `threads` 报告
  实际 worker 数。
- **低风险 SIMD 字面量预过滤**：新增 `src/fastscan.c`/`src/fastscan.h`：
  - 区分大小写子串使用平台 `memchr`/`memmem`（glibc 内部 SIMD）；
  - ASCII 大小写不敏感子串/比较提供运行时 AVX2 dispatch（`__builtin_cpu_supports("avx2")`
    + `target("avx2")`），保留标量 fallback；不使用 `-march=native`，不引入新依赖；
  - CMake 新增 `FND_SIMD` 选项（默认 ON），运行时可用 `FND_SIMD=0` 强制标量路径；
  - `FND_DEBUG=1` 启动日志增加 `simd=avx2|scalar`。
- **正则与 glob/fixed 集成**：`regex.c` 从模式保守提取“必须包含”的字面量前缀（遇到顶层
  分支、可选/重复量词、字符类、转义类或非 ASCII 大小写模式时放弃），匹配前先做字面量
  过滤；未命中时跳过 PCRE2 调用及线程 match context 的首次延迟分配。glob 的
  exact/prefix/suffix/contains、`expr.c` 的 fixed 与扩展名集合大小写不敏感路径改用
  `fastscan`，单字节 suffix 等保留标量快路。
- **测试**：`test_unit.c` 增加 fastscan 跨长度/对齐/大小写/非 ASCII 差分测试及正则
  预过滤安全边界（alternation、量词、转义）测试；`test_integration.py` 增加默认 SIMD
  与 `FND_SIMD=0` 的 glob/regex 输出等价校验。

## 仓库整理与测试基准调整（未发布，版本号保持 0.2.0）

- 测试与基准固定使用仓库内 `bench/fd/fd-v10.5.2-x86_64-unknown-linux-gnu/fd`：
  `tests/test_integration.py` 移除系统 `fd`/`fdfind` 回退和缺失时的静默跳过，仓库内 fd 缺失、
  不可执行或启动失败直接判测试失败；`bench/bench.py` 默认同样强制仓库内 fd，运行失败即失败；
  `--fd PATH` 仅保留为手工调试覆盖。
- `test_files.tar.xz` 不再随仓库分发并已删除；`bench/bench.py` 改为 `--test-files-dir DIR`
  手动指定已存在的测试目录，不指定时跳过 `test-files` workload 并提示（显式请求也跳过），
  `--test-files-archive` 与自动发现/解压逻辑已移除；CI nightly 不再依赖仓库内归档。
- `.gitignore` 精简为 fnd 项目规则：忽略 `build/`、`build-*/`、CMake 生成文件、Python
  缓存、`tests/test_files.tar.xz` / `tests/test_files/`、`.fnd_bench_meta.json`、`dist/`、
  `*.deb`/`*.rpm` 等本地构建与打包产物；保留 `bench/fd/` 测试依赖。
- 同步更新 README、bench/README、TODO 与 CI 依赖列表（不再安装系统 `fd-find`）；DEB/RPM
  仍可本地通过 CPack 生成，作为本地或 GitHub Releases 附件而不提交到仓库。
- GNU `find` 允许使用系统自带版本；`bench/bench.py` 检测 PATH 中是否存在可运行的 GNU
  findutils，缺失或非 GNU 时自动禁用 find 对照并提示，fnd/fd 基准继续运行。

## P3 后续改进（未发布，版本号保持 0.2.0）

### P3-12 基准与回归体系
- `bench/bench.py` 增加启动延迟 workload（空目录/单文件/maxdepth0/max-results1，min/p50/p95，
  j1/j4 与 `FND_NO_URING=1`，固定启动成本 vs traversal-only 增量）、I/O sink 扫描
  （null/file/pipe/slow 背压）、过滤/动作矩阵、系统指标（fork/exec/wait4 rusage + 采样 open fd）、
  完整输出集合排序哈希/差分校验（默认全量，可通过阈值配置）、`--metrics`/`--sinks`/`--profile`。
- `--check-baseline` 增加环境元信息校验（默认失败，可 `--allow-env-mismatch`）、最小绝对差值、
  多样本中位数与异常值过滤；CI 增加 PR 轻量冒烟与 nightly 真实 `test-files`/基线观测/随机种子/
  sanitizer 压力任务；`bench/baseline_small.json` 按固定参数刷新。
- `bench/README.md` 补全 `test-files` 测试目录用法（后改为 `--test-files-dir`）、输出集合校验、启动/缓存/输出/过滤矩阵、
  回归门限与本机环境限制说明。

### P3-13 性能优化
- 定位单大目录 t4 回退：tmpfs 同目录并发 `getdents64` 目录锁竞争 + 预分片重复扫描 + 100µs
  轮询唤醒。改为单扫描者顺序读取 + 复制 batch 分发给 worker 并行匹配/statx/输出；小目录走
  内联路径；移除预分片/续接重复扫描。
- worker 0 在调用线程运行，helper 线程首次有额外任务时按需创建；空闲等待改为条件变量精确
  唤醒（任务完成/提交广播），消除空目录 `-j4` 线程创建成本与轮询。
- 延迟/按需分配：工作队列、out_buf、fs/disp 路径缓冲、dent buffer（8 KiB 起步按需增长至
  512 KiB）与 dents 数组；ignore 根的祖先/全局探测延迟到首次出现目录项；空目录不再触发。
- out_buf 增大到 256 KiB 减少锁/写次数；EPIPE 立即置停止标志。
- 新增 filters 行的复杂 regex/fprintf/fprint0/newerXY 用例及基线刷新；单大目录在 tmpfs
  getdents 串行下限下从 t4≈23.1ms 改善到 t2/t4≈17–19ms、t1≈20–22ms，且小目录不回退。

### P3-14 正确性与兼容性
- `-depth` 改为严格后序：目录/根延迟求值并按深度降序处理，`-depth -empty`、`-depth -delete`
  与 GNU find 对齐；`-prune` 在 `-depth` 下不剪枝。
- find 动作：`-execdir ... +` 按目录分组批处理；新增 `-fprint`/`-fprint0`/`-fprintf`；
  `-newerXY` 全组合（候选 a/c/m，参考 a/c/m/B/t）；`-ls` 固定宽度对齐 GNU find 常见输出。
- EPIPE/SIGPIPE：find 模式保留默认 SIGPIPE（状态 141），fd 模式忽略 SIGPIPE 并在检测 EPIPE
  后立即停止遍历、返回 1；信号中断时 exec 子进程收到 SIGTERM；新增对应集成测试。
- `--list-details` 使用 `getpwuid_r`/`getgrgid_r`，消除多线程并发输出时的 TSan 竞态告警。
- fd 选项：`--format`（`{}`/`{/}`/`{//}`/`{/.}` 与转义）、`-l/--list-details`（内部 ls -l
  风格）、`--hyperlink`/`--hyperlinks`（auto/always/never，OSC 8）；`--strip-cwd-prefix`
  与显式 path 冲突时与 fd 一样报参数错误。
- 集成测试新增严格 depth/empty/delete、fprint*、newerXY、execdir+ 分组、ls 对齐、fd 扩展
  选项、strip 冲突、EPIPE/SIGPIPE 等 P3 用例。

### P3-15 工程化、打包与文档
- CMake 增加 CPack DEB/RPM 配置：DEB shlibdeps 依赖、RPM 依赖/许可/架构自动检测，安装
  bench README；实际构建并解包验证 `dist/fnd_0.2.0_amd64.deb` 与
  `dist/fnd-0.2.0-1.x86_64.rpm`。
- CI 增加 package job（DEB/RPM 产物检查、staging 安装、bash/zsh/fish completion 语法检查）、
  PR 基准冒烟扩展（startup/io）与 nightly sanitizer/随机种子/基线观测任务。
- 同步更新 README、docs/MIGRATION.md、docs/fnd.1、completions 与 TODO 执行说明。

## v0.2.0（P2 功能扩展与打包）

### 阶段 P0-1：fd / find 语义补全与边界用例（已完成）
- 超长路径（> PATH_MAX）支持：超过 3500 字节阈值后通过父目录 fd + `openat` 传递子目录 fd，
  遍历、`-empty`、批量 statx 均可处理深层路径；该类目录禁用动态分片以避免 fd 续接问题。
- `find` 模式根求值提前到打开目录之前，不可读根仍会输出根自身并报告错误；
  符号链接环在 `find` 模式报告 `ELOOP` 并返回非零，`fd` 模式保持静默跳过。
- 遍历错误会使进程返回非零退出码；错误信息改用显示路径（如 `./unread`）。
- 颜色输出逐字节对齐 `fd 10.5`：目录前缀着色、basename 类型着色、尾斜杠单独着色、
  setuid/setgid/sticky/other-writable 样式、默认样式与 `LS_COLORS` 解析/规范化。
- `-0` 与显式 `-c always` 组合保留颜色（与 fd 一致）。
- 集成测试新增：P0 边界用例、不可读/缺失根退出码、根符号链接 `-P/-H/-L`、循环链接、
  多根/重复根/相对/绝对/`..`、普通文件根、非 UTF-8 名称、颜色/LS_COLORS、
  超 PATH_MAX 长路径与长路径 `-empty`/`-S` 批量 statx。

### 阶段 P0-2：忽略规则边界语义（已完成）
- 忽略规则增加来源标记（local git / global git / 非 git），嵌套 git 仓库边界处跳过
  外层仓库的 `.gitignore`/`.git/info/exclude`，但保留外层 `.ignore`/`.fdignore`、
  `--ignore-file` 与全局 gitignore；嵌套边界仅在 `require_git=true` 生效。
- 支持嵌套仓库根探测（`fstatat(".git")`，含 `.git` 为文件的 worktree/submodule）。
- 新增 `--ignore-file PATH`（可重复、低优先级、相对搜索根解析）。
- 新增全局 gitignore 支持：解析 `core.excludesFile`（`GIT_CONFIG_GLOBAL`、
  `XDG_CONFIG_HOME/git/config`、`~/.gitconfig`），默认文件为
  `$XDG_CONFIG_HOME/git/ignore` 或 `~/.config/git/ignore`；新增
  `--no-global-ignore-file` 开关。
- 差分测试覆盖转义/锚定/目录限定/反选/CRLF/嵌套仓库/worktree/自定义与全局忽略。

### 阶段 P0-3：io_uring 稳健性（已完成）
- 探测与降级覆盖 ring 初始化失败、`EINVAL/EOPNOTSUPP/ENOSYS/EPERM`；worker 初始化失败只
  尝试一次，后续批次直接走同步回退；降级统计 `uring_fallbacks`。
- 提交失败/部分提交时先回收已提交 CQE，再销毁 ring，避免内核残留请求写入调用方缓冲；
  unsupported 错误同样回收同一批全部 CQE 后返回回退。
- 新增 `FND_URING_DEPTH`（4~4096，默认 64）并依据 SQ ring 实际大小调整 chunk。
- 单测新增 io_uring 多批次 statx 与同步结果对比、非法 flag 触发 unsupported 回退、
  `FND_NO_URING` 禁用路径；集成测试新增小 ring 深度拆分与非法深度回退默认值。
- 评估 `IORING_OP_OPENAT` 批量打开：收益有限且提高 fd 生命周期与 EMFILE 风险，暂不实现；
  继续保持不依赖 `IORING_OP_GETDENTS`。

### 阶段 P0-4：并发、分片压力与取消（已完成）
- 工作窃取队列改为原子指针槽位并且工作项堆分配：消除并发 push/pop/steal 时缓冲区
  plain 访问导致的数据竞争（TSan 实测 0 告警），保持批量窃取安全不变量。
- 队列单测新增 owner push/pop 与 3 个 thief 并发混合压力（2 万项，检查无丢失/重复）。
- 实现 `SIGINT`/`SIGTERM` 优雅取消：信号置位后 worker/提交/分片续接均及时停止，
  退出时释放队列、任务、忽略规则、目录 fd，退出码为 128+signal。
- 集成压力测试新增：1.2 万文件 + 30 子目录在分片阈值 17/64/512 下结果一致、
  find 模式分片一致、`--max-results` 重复稳定、`SIGINT` 及时终止。
- 新增 CMake `FND_TSAN` 选项；Release、ASan/UBSan、TSan 三种构建的 CTest 全部通过。
- find 模式现在也支持把 `-j/--threads`、`--hidden`、`--stats`、`--color`、
  `--no-require-git`、`--no-ignore-parent`、`--ignore-file`、`--no-global-ignore-file`
  等全局选项写在根路径之前。

### 阶段 P1-5：基准与性能回归（已完成）
- `bench/bench.py` 重构：新增冷/热缓存模式（`--cache hot|cold|both`、`--drop-caches-cmd`、
  fadvise 降级）、`--threads-list` 线程扩展性、`--workloads` 子集、`--json-out`、
  `--save-baseline`/`--check-baseline`/`--regression-threshold`、可选 `strace -c`/`perf stat`
  调用计数分析；记录主机/挂载点/数据集元数据，支持 `--data-dir` 指向真实 NVMe/HDD。
- `--check-baseline` 默认只检查 `fnd`（可用 `--check-all-tools` 包含 fd/find），并支持
  `--regression-min-ms`（默认 20ms）忽略微小绝对耗时波动。
- 新增 `bench/README.md` 与示例基线 `bench/baseline_small.json`（固定参数可复现检查）。

### 阶段 P1-6：依赖不变前提下的优化（已完成）
- 忽略文件探测移到首次 `getdents64` 之后：按目录项中实际出现的 `.gitignore/.ignore/.fdignore/.git`
  决定 `openat`/`fstatat`；空目录、maxdepth 叶子目录、无忽略文件目录不再产生无效打开；
  未完整扫描的大目录回退全量探测以保证正确性。
- 路径拼接 `join_buf_len` 复用已知长度，消除每条目对目录路径的重复 `strlen`。
- 分片优化：`nthreads<=1` 禁用分片；默认 `FND_SHARD_CHUNK` 提升到 16384；达到 chunk 限制时
  提前停止解析并探测 EOF，避免空的续接任务和无谓遍历；仅在需要分片时检查目录可寻址性。
- 窃取批量根据 outstanding 任务量自适应为 8/16/32（`STEAL_MAX=32`）。
- `-S` 符号链接按目标 stat 结果过滤（目录/损坏链接不匹配，使用目标大小），目标探测纳入
  独立批量 statx 批次，消除逐条同步 statx。
- PCRE2 线程上下文（match data / match context / JIT stack）改为首次正则匹配时延迟创建。

### 阶段 P1-7：可观测性与诊断（已完成）
- `--stats` 新增阶段耗时 `phase_scan_ms`、`phase_match_ms`、`phase_statx_ms`、
  `phase_output_ms`，以及线程利用率 `utilization_pct`（基于各 worker 活跃时间与总 wall time）。
- 错误分类统计：`err_enoent`（含 ENOTDIR）、`err_eacces`（含 EPERM）、`err_eloop`、`err_other`，
  保留原 `errors` 总数。
- 新增环境变量 `FND_STATS_JSON=1`：输出合法单行 JSON 统计（不设置 `--stats` 也会输出）。
- 新增环境变量 `FND_DEBUG=1`：输出线程/根/分片配置、io_uring 探测结果与结束摘要。
- 集成测试覆盖阶段字段、JSON 输出、调试日志与错误分类。

### 阶段 P1-8：测试与 CI 工程化（已完成）
- 新增 GitHub Actions CI（`.github/workflows/ci.yml`）：Ubuntu 上 Release、ASan/UBSan、
  TSan 三套矩阵，运行 CTest 全部测试（unit/fuzz_smoke/integration）；Release job 运行基准冒烟。
- 新增 `tests/test_fuzz.c`（CTest `fuzz_smoke`）：
  * glob 随机属性测试：验证 `glob_match`/`glob_match_n`/`glob_match_raw` 一致性、
    字面量自匹配、malformed pattern 不崩溃；
  * CLI 随机参数序列解析（成功/失败/help 返回码与释放路径，ASan 下查泄漏）；
  * ignore 文件随机字节解析、掩码探测与规则匹配求值。
- 集成测试新增 `test_random_tree_diff()`：固定随机种子（默认 20241217，可用
  `FND_RANDOM_SEED` 覆盖）生成随机目录树/隐藏项/忽略文件/符号链接，与 fd/find 做
  多组查询差分；失败日志包含 seed 便于复现。
- fuzz/随机差分发现并修复：
  * `glob_init` 快速路径（`*suffix`/`prefix*`/`*contains*`）在 full-path/path_mode 下
    忽略 `/` 语义：path_mode 下统一走通用匹配器，并补充回归单测；
  * 区分 fd full-path glob（`*` 不跨 `/`）与 find `-path`（fnmatch `*` 可跨 `/`）；
  * fd `-S` 对符号链接按目标 stat 结果判断：目录/损坏链接不匹配，并采用目标大小。
- 修复工作窃取批量窃取的并发竞态：批量读前 CAS 时 owner 可从底部 pop 中间槽位导致重复
  窃取/UAF；改为逐项 top-CAS 抢占（仍保留批量窃取接口与自适应批量上限），
  TSan 连续多轮集成测试 0 告警。
- 验证：Release / ASan+UBSan / TSan 三种构建 CTest 3/3 通过（unit、fuzz_smoke、integration）；
  TSan 集成测试连续 5 轮 0 告警。

### 阶段 P2-9：fd 常用选项补齐（已完成）
- 新增 `-x/--exec`、`-X/--exec-batch`、`--batch-size`：支持 `{}` 占位符、无占位符自动追加路径、
  `;` 终止模板、`--exec-batch` 按批大小拆分；命令通过 `posix_spawnp` 执行并等待退出状态。
- 新增 `--one-file-system`（按根设备跳过跨文件系统子目录）、`--prune`（不进入匹配目录）、
  `--strip-cwd-prefix[=auto|always|never]`；`-x/-X/-0` 默认保留 `./` 与 fd 一致。
- 新增 `--owner USER[:GROUP]`（名称/数字、`!` 排除、空侧匹配全部）。
- 新增 `--and PATTERN` 可重复附加匹配条件。
- `--changed-within/before` 支持绝对日期、`@epoch` 与单词时长（min/weeks/days 等），并增加
  `--changed-after`/`--newer`、`--changed-older-than`/`--older` 别名。

### 阶段 P2-10：find 谓词与动作补齐（已完成）
- 新增谓词：`-newer FILE`、`-newermt DATE`、`-links N`、`-inum N`、`-samefile FILE`、
  `-xdev`/`-mount`（跨文件系统剪枝）、`-prune`、`-depth`、`-files0-from FILE|-`。
- 新增动作：`-print`、`-print0`、`-printf FMT`（常用格式符与转义）、`-ls`、`-delete`
  （文件/链接立即删除，目录延迟到遍历结束按深度降序 rmdir）、`-quit`、
  `-exec`/`-execdir`（`;` 与 `+`、`{}` 替换、`-execdir` 切换目录）。
- find 表达式出现显式动作时抑制默认 `-print`；包含副作用谓词时保持源顺序不按代价重排。
- 集成测试新增 P2 特性差分：fd exec/批处理/owner/and/prune/strip/one-file-system/时间别名，
  find 新谓词、printf、exec/execdir、quit、files0-from、xdev、delete 结果对比。

### 阶段 P2-11：打包与文档（已完成，发布 v0.2.0）
- 版本号升级为 0.2.0（CMake project 与 `FND_VERSION`）。
- 新增 `docs/fnd.1` man page、`docs/MIGRATION.md` 迁移指南（fd/find 选项对照、已知差异与限制）。
- 新增 bash/zsh/fish completion：`completions/fnd.bash`、`completions/_fnd`、`completions/fnd.fish`。
- CMake 安装规则使用 GNUInstallDirs：安装二进制、man1、completion 与文档；接入 CPack（TGZ）。
- 更新 `--help` 覆盖 P2 新增选项与 find 谓词/动作。
- 最终验证：Release / ASan+UBSan / TSan 三套构建 CTest 全部通过（unit、fuzz_smoke、integration，
  integration 含 P2 特性差分测试与随机目录树差分），`cmake --install` 布局验证通过。

### bench 驱动优化（v0.2.x，真实 test-files 数据接入）
- **单大目录并行修复**：首个 getdents 批次之后预先扫描剩余目录项，按 `FND_SHARD_CHUNK`
  切分为 fixed shard 任务并提前入队，多个 worker 可立即窃取剩余分片并行处理；
  保留非 root / 小目录的原有 continuation 路径，修复了完成后验证分片结果无丢失/重复。
  默认 `FND_SHARD_CHUNK=16384`，单线程仍不分片。
- **io_uring 探测延迟**：`uring_global_init` 不再建立 ring，仅记录配置；首次需要 statx 批处理时
  通过原子探针状态执行一次探测。纯名称/glob 查询不再支付 io_uring 初始化开销。
- **tmpfs 自动同步 statx**：`batch_statx_names` 对 TMPFS/RAMFS 默认使用同步 statx，避免热缓存
  小文件批量 statx 的 SQE/CQE 开销；`FND_URING_FORCE=1` 可强制走 io_uring，
  `FND_NO_URING=1` 继续强制同步。
- **热路径削减**：阶段计时仅在 `--stats`/`FND_STATS_JSON=1` 时启用（不再每条目两次
  `clock_gettime`）；`--max-results` 未设置时不做原子结果计数；处理循环每 64 条目才检查
  stop/signal；目录项解析用长度/首字符快速判断 `.`/`..` 和忽略文件名，忽略关闭时完全跳过；
  每线程目录缓冲首次实际遍历目录时才分配；worker 空闲轮询间隔由 500µs 降到 100µs。
- **bench 接入真实测试数据**：当时 `bench/bench.py` 自动发现并解压 `tests/test_files.tar.xz`
  （约 13.8 万文件、6.9 万目录）为 `test-files` workload，测全量/名称/size；后续仓库整理已移除
  归档并改为 `--test-files-dir DIR` 手动指定目录。
  更新 `bench/README.md` 说明。
- 验证：Release / ASan+UBSan / TSan CTest 全部通过（TSan 0 告警）；test-files 基准结果数量
  与参考工具一致（size 对比使用 `find -type f` 对齐 fd `-S +0b` 语义）。

### 收尾记录（待办已归档）
- 当前基准结论与剩余工作已整理到 `TODO.md`（P3-12~P3-16）：优先刷新性能基线与补全
  冷缓存/真实磁盘/启动延迟/输出压力/完整结果集校验，随后继续优化单大目录并行度、
  固定启动成本与 statx 策略，再按需补齐兼容性与打包。
- 未改变现有功能与测试状态；v0.2.0 验证结果仍为 Release/ASan/TSan CTest 全部通过。
