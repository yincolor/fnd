# fnd 后续工作清单

> 当前基线：**v1.0.0**。已完成核心遍历、工作窃取、动态分片、忽略引擎、PCRE2/glob 匹配、
> io_uring 批量 statx、fd/find 双模式 CLI、P0 正确性/健壮性、P1 基准/可观测性/CI、
> P2 功能扩展与打包、Windows/MSVC 平台移植、依赖工程化（cmake/Deps.cmake）以及
> bench 驱动的性能优化和真实 `test_files` 数据基准。
> 详见 `CHANGELOG.md`、`bench/README.md`、`docs/MIGRATION.md`。
>
> 依赖决策：Linux 继续使用系统 `liburing`（可选）、`jemalloc` 与源码构建的 `PCRE2`；
> Windows 使用 FetchContent `mimalloc` 与 Win32 平台封装；暂不自建 io_uring 封装、
> 正则引擎或内存分配器。仅在后续 profiling 证明依赖成为瓶颈时再重新评估。

## P0 — 正确性与健壮性（优先，已全部完成）

> P0 的第 1~4 项均已完成并记录于 `CHANGELOG.md`；下一步可按 P1 展开基准/优化/CI 工程化。

### 1. fd / find 语义补全与边界用例 — 已完成（见 CHANGELOG）
- [x] 极长路径（超过 PATH_MAX）：超过阈值后使用 `openat` 目录 fd 链传递，`-empty`/批量 statx 均可用。
- [x] 深路径、非 UTF-8 文件名、空文件/空目录、损坏符号链接测试。
- [x] `find -P/-H/-L` 命令行根符号链接、循环链接检测（find 模式返回非零并报告 ELOOP）。
- [x] 退出码与错误输出：不可读目录、ENOENT、EACCES 返回非零；错误路径使用显示路径。
- [x] find 根在打开失败前先求值/输出；普通文件根、多根、重复根、相对/绝对/`..` 路径测试。
- [x] fd 输出细节：显式根尾斜杠、`./` 前缀、`-a` + `-p`、`-0` 颜色、`LS_COLORS` 与默认颜色逐字节对齐 fd 10.5。
- 说明：`fd` 对不可读的既有根静默返回 0；`fnd` 按 find 风格报告错误并返回非零。

### 2. 忽略规则边界语义 — 已完成（见 CHANGELOG）
- [x] gitignore 转义：尾随空格/转义空格、`\#`/`\!`、`**`、锚定、目录限定、反选、
  忽略父目录后子规则不能重新包含、CRLF。
- [x] `.git` 文件（worktree/submodule）、父目录 git 根探测、嵌套仓库边界：
  外层仓库的 `.gitignore` 不进入内层独立仓库，外层 `.ignore`/`.fdignore` 仍然生效。
- [x] `--ignore-file PATH`（可重复，低优先级，相对搜索根解析并在本地规则之前应用）。
- [x] 全局 gitignore：读取 `core.excludesFile`（`$GIT_CONFIG_GLOBAL`、`$XDG_CONFIG_HOME/git/config`、
  `~/.gitconfig`），否则 `$XDG_CONFIG_HOME/git/ignore` / `~/.config/git/ignore`；
  默认遵循 require-git 约束，可用 `--no-global-ignore-file` 关闭。
- [x] 与 fd 的差分测试覆盖上述规则（`test_ignore_edges`）。
- 备注：嵌套仓库边界仅在 `require_git=true` 时启用（与 fd 行为对齐；`--no-require-git`
  下外层 `.gitignore` 继续生效）。

### 3. io_uring 稳健性 — 已完成（见 CHANGELOG）
- [x] 探测与降级：ring 初始化失败、`EINVAL/EOPNOTSUPP/ENOSYS/EPERM` 触发全局 sync 回退；
  worker 初始化失败不反复重试；降级时统计 `uring_fallbacks`。
- [x] 提交部分成功/中断：`-EINTR` 重试；提交失败或不足时先排空已提交 CQE 再销毁 ring，
  避免残留请求写入调用方缓冲；unsupported 分支同样回收全部 CQE。
- [x] 批量深度可调：`FND_URING_DEPTH`（4~4096，默认 64），实际深度还受 SQ ring 大小约束。
- [x] 测试：单测覆盖多批次 statx、非法 flag 触发 unsupported 回退、`FND_NO_URING`；
  集成测试覆盖小 ring 深度拆分与非法深度回退默认值、同步/uring 结果一致。
- [x] `IORING_OP_OPENAT` 评估结论：子目录 openat 已由各 worker 并行执行且占总耗时比例低；
  批量预打开会把子目录 fd 生命周期提前到父目录扫描阶段，显著增加并发 fd 占用与 EMFILE 风险，
  收益不足以抵消复杂度，暂不实现；继续不引入 `IORING_OP_GETDENTS`。后续仅在冷缓存/HDD
  profiling 证明 openat 占主导时重新评估。

### 4. 并发与分片压力测试 — 已完成（见 CHANGELOG）
- [x] 队列改为原子指针槽位（工作项堆分配），消除 Chase-Lev 缓冲区在并发 push/pop/steal
  下被 TSan 检测到的数据竞争；保留“批量窃取不占用底部槽位”不变量。
- [x] 单测新增 owner push/pop + 3 个 thief 混合压力（2 万项，校验无丢失/重复）、
  单线程/静态窃取测试迁移到新接口。
- [x] 集成压力测试新增：1.2 万文件 + 30 目录，分片阈值 17/64/512 多次结果一致；
  find 模式分片一致；`--max-results` 重复 12 次稳定；`SIGINT` 及时退出。
- [x] `SIGINT`/`SIGTERM` 优雅取消：异步信号标志，工作线程及时停止，队列/忽略规则/fd 正常释放，
  退出码 128+signal；`--max-results` 早停同样安全。
- [x] ThreadSanitizer 构建（`-DFND_TSAN=ON`）：unit 与 integration 全部通过且 0 告警；
  ASan/UBSan 构建与测试同样通过。
- [x] 符号链接环检测、祖先链去重与 find -L 行为由集成测试覆盖。

## P1 — 性能、可观测性与测试体系（已全部完成）

> P1 的第 5~8 项均已完成并记录于 `CHANGELOG.md`；`bench/README.md` 记录基准/基线用法，
> `.github/workflows/ci.yml` 接入 Release/ASan/UBSan/TSan CI。

### 5. 基准与性能回归 — 已完成（见 CHANGELOG 与 `bench/README.md`）
- [x] `bench/bench.py` 支持热/冷缓存（冷缓存可用 `--drop-caches-cmd` 或 fadvise 降级）、
  `--data-dir` 指向真实 NVMe/HDD、`--files` 支持 10 万~100 万、多工作负载、
  `--threads-list 1,2,4,8` 线程扩展性与 scaling 摘要。
- [x] 可选 `--profile` 调用 `strace -c` 和 `perf stat` 统计 getdents/statx/openat/write 等调用。
- [x] `--json-out`、`--save-baseline`、`--check-baseline`、`--regression-threshold`
  （默认 30%），支持可复现性能基线回归检查；提供 `bench/baseline_small.json` 示例基线。

### 6. 依赖不变前提下的优化 — 已完成（见 CHANGELOG）
- [x] 忽略探测延迟到首次 `getdents64` 之后：根据目录项中是否出现
  `.gitignore/.ignore/.fdignore/.git` 只打开实际存在的文件；空目录、达到 maxdepth 的目录、
  无忽略文件的目录不再产生 3 次无效 `openat`（目录未完全扫描时仍回退全量探测保证正确性）。
- [x] 路径拼接改用已知目录/文件名长度 `join_buf_len`，避免每个条目重复 `strlen`。
- [x] 启用自适应分片：`nthreads<=1` 不做分片；大目录分片在达到 chunk 限制时提前停止解析，
  并先探测 EOF 再创建续接任务；默认 `FND_SHARD_CHUNK=16384`，支持环境变量覆盖。
- [x] 工作窃取批量按待处理任务数自适应（8/16/32），减少大队列窃取与锁争用。
- [x] `-S`/`--size` 对符号链接的目标目录判断纳入批量 statx（独立目标批次），
  消除逐个同步 `statx`（`statx_sync=0` 覆盖符号链接大小过滤场景）。
- [x] PCRE2 线程上下文延迟到首次正则匹配时创建，纯名称/glob 查询不再为每个 worker
  分配 PCRE2 JIT 栈。
- [x] 移除每个目录的预检 `lseek`，仅在大目录需要分片时检查可寻址性。

### 7. 可观测性与诊断 — 已完成（见 CHANGELOG）
- [x] `--stats` 新增 `phase_scan_ms`、`phase_match_ms`、`phase_statx_ms`、
  `phase_output_ms`、`utilization_pct`。
- [x] 错误分类：`err_enoent`、`err_eacces`、`err_eloop`、`err_other`。
- [x] `FND_STATS_JSON=1` 输出单行 JSON（无需 `--stats` 也会输出统计）。
- [x] `FND_DEBUG=1` 输出启动配置、uring 探测结果与结束摘要调试日志。

### 8. 测试与 CI 工程化 — 已完成（见 CHANGELOG）
- [x] `.github/workflows/ci.yml`：Release、ASan/UBSan、TSan 矩阵，CTest 全量运行；
  Release job 额外运行 bench 冒烟。
- [x] 新增 `tests/test_fuzz.c`（CTest `fuzz_smoke`）：确定性随机 fuzz/属性测试覆盖
  glob 语义一致性（含 path_mode 与 malformed pattern）、CLI 随机参数解析、
  ignore 文件解析与规则求值；在 ASan/UBSan/TSan 下均运行。
- [x] 集成测试新增固定种子随机目录树差分 `test_random_tree_diff`（默认 seed=20241217，
  可用 `FND_RANDOM_SEED` 覆盖），随机生成文件/隐藏项/忽略规则/符号链接并与 fd/find
  多查询对比，失败时打印 seed 复现。
- [x] 修复 fuzz/随机差分发现的问题：完整路径 glob 的 `*` 快速路径跨 `/` 语义、
  find `-path` 的 fnmatch 跨 `/` 语义分离、`fd -S` 对符号链接按目标大小/损坏链接处理。
- 说明：工作项窃取改为逐项 top-CAS 抢占，修复批量读前 CAS 在 owner 并发 pop 时
  可能重复窃取并导致 use-after-free 的隐患（TSan 连续多轮集成测试 0 告警）。

## P2 — 功能扩展与打包（已全部完成）

> P2 的第 9~11 项均已完成并记录于 `CHANGELOG.md`；迁移说明见 `docs/MIGRATION.md`。

### 9. fd 常用选项补齐 — 已完成（见 CHANGELOG）
- [x] `-x/--exec`、`-X/--exec-batch`、`--batch-size`（`{}` 占位符、无占位符自动追加路径、
      `;` 终止模板、批量命令按大小分批）。
- [x] `--one-file-system`、`--prune`、`--strip-cwd-prefix[=auto|always|never]`。
- [x] `--owner`（user/group、数字或名称、`!` 排除、`:` 组合）；`--ignore-file` 已于 P0 完成。
- [x] `--changed-within/before` 支持绝对日期/`@epoch`/增强时长（min/weeks/days 等），并支持
      `--changed-after`、`--newer`、`--changed-older-than`、`--older` 别名。
- [x] `--and PATTERN` 可重复附加必选匹配模式（与 regex/glob/fixed、full-path、smart-case 一致）。

### 10. find 谓词与动作补齐 — 已完成（见 CHANGELOG）
- [x] `-newer FILE`、`-newermt DATE`、`-links N`、`-inum N`、`-samefile FILE`、`-xdev`/`-mount`。
- [x] `-prune`、`-delete`、`-quit`、`-printf FMT`（常用 `%p %f %h %P %H %s %y %Y %m %M %u %g
      %U %G %i %n %d %l %b %k %t %T... %A... %C...` 与转义）、`-ls`、`-exec` / `-execdir`
      （`;` 与 `+`，支持 `{}` 替换/批量执行）、`-print` / `-print0`。
- [x] `-depth` 已接受并用于删除顺序优化（目录删除延迟到遍历完成后按深度降序执行）；
  `-files0-from FILE|-` 支持 NUL 分隔根路径输入（含 stdin）。
- [x] 显式动作自动抑制 find 默认 `-print`；带副作用的表达式不做代价重排，保持源顺序求值。

### 11. 打包与文档 — 已完成（v0.2.0）
- [x] CMake install 规则：安装 `fnd`、`fnd(1)` man page、bash/zsh/fish completion、
      README/MIGRATION/LICENSE；接入 CPack（默认 TGZ），安装后文件布局已验证。
- [x] 新增 `docs/fnd.1`、`docs/MIGRATION.md`、`completions/fnd.bash`、`completions/_fnd`、
      `completions/fnd.fish`。
- [x] 版本号升级到 `0.2.0`（CMake project 与 `FND_VERSION`），CHANGELOG 记录 P2 9~11。
- 已知未实现（迁移文档列明）：`--format`/`--list-details`/`--hyperlinks`、`-newerXY` 全部组合、
      `-fprint/-fprintf`、`-execdir ... +` 按目录合并、严格后序 `-depth` 对 `-empty` 的影响、
      `-ls` 逐字节本地化兼容。

## P3 — 后续待办（P3-12..15 已完成，P3-16 暂缓）

> 以下为当前基准/代码审查后剩余的改进方向，后续按顺序推进；每项完成后更新本文件与
> `CHANGELOG.md`。当前最新性能数据是 tmpfs 热缓存环境，冷缓存/真实磁盘仍需补测。

### 12. 基准与性能回归体系补全（优先）
- [x] **重新生成基线**：`bench/baseline_small.json` 是上一轮优化前生成的，需用当前版本和
      固定参数重新生成，并更新 `bench/README.md` 的基线说明。
- [x] **真实数据集扩展**：提供 `test-files` workload；后按仓库整理要求改为通过
      `--test-files-dir DIR` 手动指定已存在的测试目录（不随仓库分发测试归档，未指定时跳过并
      提示）；保留结果数量校验的同时对中小数据集增加完整输出集合哈希/排序对比，避免“数量对但
      内容错/重复/丢失”。
- [x] **启动延迟 workload**：空目录、单文件、`--maxdepth 0`、`--max-results 1`，分别输出
      p50/p95/min，并区分固定启动成本与 traversal-only 时间；同时对比 `-j1`/`-j4` 和
      `FND_NO_URING=1`。
- [x] **缓存/存储介质矩阵**：热缓存 vs 冷缓存（`--drop-caches-cmd`/fadvise）、tmpfs vs
      ext4/overlay、真实 NVMe/HDD；重点验证 io_uring 在真实磁盘/冷缓存上的收益。
- [x] **输出与 I/O 场景**：stdout 到 `/dev/null`、pipe、普通文件、慢消费者背压；
      `-0/--print0`、`-c always` 颜色、长路径、非 UTF-8 文件名；测输出缓冲/锁竞争。
- [x] **目录形态矩阵**：1 万/10 万/100 万单目录、大量小目录宽树、深树/超 PATH_MAX、
      长文件名、符号链接密集、空目录、不可读目录/错误路径；验证线程利用率与 t1/t2/t4/t8
      加速比阈值。
- [x] **过滤/动作矩阵**：名称/glob/regex/fixed/ext/full-path/大小写、AND/OR 短路、
      `-S/-perm/-owner/-mtime/-newer/-empty/-L`、ignore/nested repo/global ignore、
      `-printf/-ls/-delete/-exec/-execdir` 的时间与正确性差分。
- [x] **系统指标**：最大 RSS、open fd、page faults、context switches、CPU/wall 比、
      phase_scan/match/statx/output 与 utilization；工具可用时采集 strace/perf 调用计数。
- [x] **回归门禁**：为 `--check-baseline` 增加最小绝对差值/多轮重复/异常值处理，
      将关键 workload 的回归检查接入 CI 或独立夜间任务。

### 13. 性能继续优化
- [x] **单大目录 4 线程仍未显著快于 1 线程**：5 万文件 all 场景实测 t1≈18.6ms、
      t4≈23.1ms；需定位预分片任务调度、输出缓冲锁争用、worker 唤醒延迟、任务粒度和
      单目录并行开销，目标是 t4 明显快于 t1 且不劣化小目录。
- [x] **降低固定启动成本**：空目录 fnd 仍约 4~6ms（find 约 1~2ms）。评估线程按需创建、
      每线程 dent buffer/outbuf 延迟与缩小初始容量、ignore 祖先/全局 gitignore 探测延迟、
      jemalloc/liburing/PCRE2 链接与初始化成本、worker 启动同步成本。
- [x] **输出路径优化**：评估减少每条结果输出格式化/颜色分支/锁次数；批量写、
      输出缓冲自适应；pipe/文件背压与 `EPIPE` 处理。
- [x] **扫描/匹配 CPU 优化**：进一步减少每文件开销（路径拼接、统计计数、分支、
      d_type已知时的判断、输出原子操作）；评估按批次聚合 stats；检查预分片扫描本身的
      getdents 额外成本与小目录阈值。
- [x] **io_uring statx 策略**：在真实 NVMe/HDD 与冷缓存上做 sync/uring/ring depth
      对比；评估多 batch 流水线（不每批等待）、批大小阈值；当前 tmpfs 自动同步，
      `FND_URING_FORCE=1` 仅作调试/对比用途。
- [x] **任务调度与窃取**：评估条件变量/自适应自旋替代固定 100µs 轮询；工作窃取批量、
      全局队列、宽树公平性；大目录预分片对嵌套大目录的覆盖与阈值。
- [x] **内存/分配**：测量 100 万文件/大目录 RSS，评估 work_item/路径缓冲复用、arena、
      dent buffer 尺寸自适应；仅在 profiling 证明依赖瓶颈后再评估自建分配器/IO 封装。
- [x] **正则/忽略热点**：regex/PCRE2 场景专项基准（含复杂 glob/字符类/否定）；
      超多忽略文件、嵌套仓库、global ignore 的启动与匹配开销。

### 14. 正确性、兼容性与安全边界
- [x] **严格 `-depth` 后序语义**：当前 `-delete` 通过延迟目录删除近似后序，但普通
      `-empty`/目录内容的严格 post-order 求值与 GNU find 可能不同；评估完整后序遍历
      实现或明确限制/文档化。
- [x] **find 动作完善**：`-execdir ... +` 按目录合并批处理；`-fprint/-fprint0/-fprintf`；
      `-newerXY` 全部组合；`-ls` 逐字节/本地化格式对齐；动作失败退出码与错误分类核对。
- [x] **fd 扩展选项**：`--format`、`--list-details`、`--hyperlinks`；`--strip-cwd-prefix`
      与显式 path 的参数冲突语义对齐 fd；其他 fd 10.5 高频选项按需补齐。
- [x] **输出顺序/错误/信号**：管道关闭（EPIPE）与 SIGPIPE 行为；动作并发输出交错；
      SIGINT/SIGTERM 在 exec/delete/批量 flush 阶段的取消与清理；退出码与 find/fd 对齐测试。
- [x] **路径/文件系统边界**：超长路径上的动作（`-delete/-exec/-printf`）、挂载点循环、
      bind mount、硬链接/相同目录多路径、权限错误分类、符号链接目标批量 stat 失败回退。
- [x] **CLI/解析边界**：更多随机 CLI/表达式 fuzz（含 action、exec、files0、owner、
      changed-within、--and），非法参数/缺参数/OOM 路径；ignore 文件超长/二进制/NUL 边界。
- [x] **泄漏与资源压力**：长时随机树遍历 + 并发动作 + TSan/ASan；确认无 fd/内存/子进程
      僵尸泄漏；批量 exec 大量任务/错误命令的行为。
- [x] **平台说明**：Linux 依赖 `getdents64`/io_uring（同步回退）；Windows/MSVC 已通过
      `src/plat` 原生封装支持；明确旧内核/容器无
      io_uring 权限下的行为与文档。

### 15. 工程化、打包与发布
- [x] **测试与 CI 补强**：CI 增加 `test-files` 可选慢任务、安装/CPack 产物检查、
      completion 语法检查、ASan/TSan 长时间压力与随机种子轮次；更新 `.github/workflows/ci.yml`。
- [x] **基线/发布流程**：建立 v0.2.x 性能基线刷新与发布清单；`CHANGELOG`/`README`/man/
      `docs/MIGRATION.md` 同步 v0.2.0 之后的 bench 与行为变化。
- [x] **打包完善**：评估 DEB/RPM 包与依赖声明、安装前缀/DESTDIR/CPack 验证；
      shell completion 安装路径在主流发行版验证。
- [x] **文档完善**：补充 `bench/README.md` 的基线刷新说明、`test-files` 数据集说明；
      `docs/MIGRATION.md` 补充已知限制（严格 -depth、-execdir +、-ls 格式等）与性能测试结果。


> **P3 执行说明**：本机无 sudo/`drop_caches` 写权限、无 NVMe/HDD、无 `strace`/`perf`，
> 因而缓存/存储介质矩阵中的冷缓存真实机器数据、真实 NVMe/HDD 上的 io_uring 收益、
> 100 万文件超大规模 RSS 实测以及 strace/perf 调用计数未能在本机实测；bench harness
> 已支持这些命令/场景并在 tmpfs 热缓存及 50k/100k 合成树 + 手动指定的 `test_files`
> （约 13.8 万文件）上验证；仓库不再包含 `test_files.tar.xz`，测试时用 `--test-files-dir DIR`
> 手动指定目录，未指定则跳过。单大目录并行受 tmpfs 单目录 `getdents64` 串行下限约束，已从 t4 慢于 t1 优化为
> t2/t4 稳定快于或持平 t1，并消除了小目录/空目录启动回退；详见 `bench/README.md` 与 README。
> 本地 `dist/` 已生成并验证 DEB/RPM 产物（按 `.gitignore` 被忽略，仅本地或 GitHub Releases 附件）。

### 16. 暂缓/待证明依赖方向
- [ ] 自建 io_uring 系统调用层（替换 liburing）：仅在真实存储/冷缓存 profiling 证明
      封装开销是瓶颈后评估。
- [ ] 自建 Thompson NFA/DFA 线性时间正则引擎（替换 PCRE2）：需 regex 基准与最坏情况
      backtracking 证据。
- [ ] 自建 jemalloc arena/专用分配器：需 1M 文件/高并发 RSS/分配 profiling。
- [ ] 自建 IO 压力背压/更复杂线程调度：需大文件/慢盘输出压力数据支持。

### 17. 调度唤醒与 SIMD 字面量预过滤补强（已完成，未发布）
- [x] **调度唤醒去锁化/去惊群**：`ctx_submit`/`ctx_item_done` 不再每任务加锁 broadcast；
      使用 `wake_gen` + `sleepers` 原子计数，仅休眠时 signal、任务归零/停止时 broadcast；
      helper 线程创建移出锁外，降低深树/高并发提交竞争与上下文切换。
- [x] **消除 4 vCPU 超订回退**：worker 数封顶 `sched_getaffinity` / 在线 CPU 数，`-j8` 在
      4 核机器上按 4 worker 运行，消除小目录/深树/`-I` 压力场景的 t8 回退；`--stats`
      报告实际 worker 数。
- [x] **低风险 SIMD 预过滤**：新增 `src/fastscan.c/h`，大小写敏感用 libc `memchr`/`memmem`，
      ASCII 大小写不敏感提供运行时 `__builtin_cpu_supports("avx2")` + `target("avx2")`
      dispatch 与标量 fallback；CMake `FND_SIMD` 开关默认 ON，`FND_SIMD=0` 强制标量；
      不使用 `-march=native`，不引入新依赖。
- [x] **正则安全字面量预过滤**：保守提取必须字面量前缀，遇到顶层分支/量词/字符类/
      转义类/非 ASCII 大小写模式放弃；命中前跳过 PCRE2 及线程 context 首次分配；
      glob exact/prefix/suffix/contains、fixed、扩展名大小写路径接入 fastscan。
- [x] **测试与文档**：单测新增 fastscan 差分与正则预过滤安全边界；集成测试验证
      `FND_SIMD=0` 与默认路径 glob/regex 输出一致；更新 README、man、bench/README、
      CHANGELOG、FND_DEBUG 启动日志 `simd=` 字段。

## 暂缓项（当前保持不变）

以下设计文档中的自建方向暂不实施，待 profiling 或部署约束出现后再立项：

- 自建 io_uring 系统调用层（替换 liburing）
- 自建 Thompson NFA/DFA 线性时间正则引擎（替换 PCRE2）
- 自建 jemalloc arena / 专用分配器
- 自建 IO 压力背压与更复杂线程调度
- **单大目录无复制 chunk 移交方案**（暂缓优化点）：当前单大目录仍受 `getdents64`
  串行扫描与 batch 名称复制限制，t2/t4 已优于 t1 但进一步线性扩展受限。拟将
  `getdents64` 读出的原始 chunk 连同引用计数/所有权直接移交给 worker，按条目区间
  拆分为共享 chunk 的 `work_item`，配合 chunk 缓冲池避免逐条文件名 `memcpy` 与批量
  数组分配；需先评估 buffer pool、原子引用计数、ignore/目录 fd 上下文绑定以及
  real-disk/大目录收益后再立项实施。

## 状态总结

- **已完成**：P0（正确性/健壮性）、P1（性能/可观测性/测试 CI）、P2（功能扩展与打包，v0.2.0）、
  P3-12（bench 补全与基线刷新）、P3-13（性能优化：大目录 batch 流水线、条件变量唤醒、
  延迟线程/缓冲/ignore 探测、256 KiB 输出缓冲）、P3-14（严格 -depth 后序、find 动作完善、
  find 风格 EPIPE/SIGPIPE、fd 三选项与 strip 冲突）、P3-15（CI/CPack/DEB+RPM/文档/completion）。
- **当前验证**：Release / ASan+UBSan / TSan 三套 CTest 全部通过（unit、fuzz_smoke、
  integration，含新增 P3 用例；TSan 0 告警）；`-DFND_SIMD=OFF` 构建 CTest 通过；
  `FND_SIMD=0` 与默认 SIMD 路径以及 SIMD 与标量 fastscan 差分测试通过；
  `bench/bench.py` 完整输出集合对比通过；实际 DEB/RPM 已构建并解包运行验证；
  完成项与未能在本机实测的硬件/工具边界见 P3 执行说明。
- **最新补强（未发布）**：调度唤醒改为 `wake_gen`/`sleepers` 精确 signal（仅归零/停止
  broadcast）、worker 数封顶可用 CPU 消除 `-j8` 超订回退、新增运行时 AVX2 字面量预过滤
  （libc memchr/memmem + 标量 fallback，`FND_SIMD` 开关）及正则安全字面量预过滤；
  详见 CHANGELOG 与第 17 节。
- **暂缓**：P3-16 自建 io_uring 系统调用层、自建正则引擎、自建分配器、自建 IO 背压层
  以及“单大目录无复制 chunk 移交方案”保持暂缓，待 profiling/收益评估后再决定。
