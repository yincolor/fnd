# 从 fd / find 迁移到 fnd

`fnd` 默认使用 find 风格表达式模式，通过 `--mode=fd` 切换到 fd 风格模式
（`--mode=find` 可显式指定 find 模式）。不再根据参数自动猜模式，也不做自动回退；
模式不匹配的选项会直接报错并提示应使用的 `--mode`。

目标是在常用语义上兼容 `fd 10.5` 与 GNU `find`，同时保持多线程遍历性能。

## 模式选择

| 调用 | 语义 |
|---|---|
| `fnd [PATH]... EXPRESSION` | 默认 find 模式，GNU find 默认值（包含隐藏项、不读忽略文件、输出根自身） |
| `fnd --mode=find ...` | 显式 find 模式 |
| `fnd --mode=fd ...` | fd 兼容模式（忽略隐藏项/忽略文件、默认正则等） |

`--mode` 只接受 `fd` 或 `find`，不支持 `auto`；重复或非法取值报错。`--` 之后的
`--mode` 不作为选项解析。

## fd 选项对照

以下选项仅在 `--mode=fd` 下使用：

| fd 用法 | fnd 支持 | 说明 |
|---|---|---|
| `fd PATTERN [PATH]` | 是 | 默认智能大小写、忽略隐藏项/忽略文件 |
| `-H/-I/-u/-g/-F/-e/-E/-t/-d/--min-depth/-p/-a/-L/-i/-s/-0/-j/-c/-S` | 是 | 语义对齐 fd |
| `--changed-within/--changed-before` | 是 | 支持时长与绝对日期/`@epoch`；别名 `--newer/--changed-after`、`--older/--changed-older-than` |
| `--ignore-file`、`--no-ignore-parent`、`--no-require-git` | 是 | 另支持 `--no-global-ignore-file`；全局 gitignore/`core.excludesFile` 已支持 |
| `--owner USER[:GROUP]` | 是 | 支持名称/数字、`!` 排除、空侧匹配全部 |
| `--and PATTERN` | 是 | 可重复，遵循当前 regex/glob/fixed/full-path 模式 |
| `--prune` | 是 | 不进入匹配的目录 |
| `--one-file-system` | 是 | 不进入其他文件系统 |
| `--strip-cwd-prefix[=when]` | 是 | 支持 auto/always/never；`-0`/`-x`/`-X` 默认保留 `./` 与 fd 一致 |
| `-x/--exec`、`-X/--exec-batch`、`--batch-size` | 是 | 支持 `{}` 占位符、无占位符自动追加路径、`;` 终止模板 |
| `--format`、`--list-details`、`--hyperlink`/`--hyperlinks` | 是 | `--format` 支持 `{}`/`{/}`/`{//}`/`{/.}`；`--list-details` 为内部 ls -l 风格（不调用外部 ls，日期本地化格式可能与 fd 略异）；超链接默认 never，`auto` 随颜色启用 |
| `-x`/`-X` 输出顺序 | 非确定 | 与 fd 一样不保证并行执行顺序 |

find 模式可选启用部分 fd 能力（默认仍保持 GNU find 行为）：

| find 模式选项 | 说明 |
|---|---|
| `--no-hidden` | 排除隐藏项（默认包含） |
| `--ignore` / `--no-ignore` | 启用/禁用 `.gitignore` 等忽略规则（默认禁用） |
| `--ignore-file`、`--no-require-git`、`--no-ignore-parent`、`--no-global-ignore-file` | 忽略规则细项 |
| `--color=auto\|always\|never` | find 模式默认 `never` |
| `--format TEMPLATE`、`--list-details`、`--hyperlink[=WHEN]` | 仅作用于隐式默认打印；与显式 find 动作组合会报错 |
| `--max-results N` | 结果数上限 |
| `--batch-size N`、`--parallel-exec` | 并行化批量 `-exec ... +` / `-execdir ... +`（默认串行） |

错误/退出码约定：fd 模式与 fd 对齐——不可读的既有根目录与子目录被静默跳过，不输出错误、
返回 0；搜索根缺失或不是目录时按 fd 风格报告 `[fd error]: Search path ... is not a directory.`，
多个根中仅部分无效时继续遍历有效根并返回 0，无有效根时报告 `No valid search paths given.`
并返回 1。find 模式保持报告无法访问的根/目录并返回非零。
`--strip-cwd-prefix` 与显式 path 同时使用时与 fd 一样报参数冲突（退出码 2）。
管道关闭时 fd 模式返回 1 并立即停止（不因 SIGPIPE 终止），与 fd 风格对齐；find 模式保留
GNU find 的 SIGPIPE 行为（退出状态 141）。

## find 谓词/动作对照

| find 用法 | fnd 支持 | 说明 |
|---|---|---|
| `-name/-iname/-path/-ipath/-type/-size/-mtime/-mmin/-perm/-empty` | 是 | 与 GNU find 对比测试 |
| `-newer FILE`、`-newermt DATE`、`-newerXY` | 是 | `-newermt` 支持 `YYYY-MM-DD[ HH:MM[:SS]]` 与 `@epoch`；`-newerXY` 支持候选 X∈{a,c,m}、参考 Y∈{a,c,m,B,t} |
| `-links N`、`-inum N`、`-samefile FILE` | 是 | 支持 `+N/-N/N` 比较（`-samefile` 为精确 dev+ino） |
| `-xdev` / `-mount` | 是 | 不进入其他文件系统 |
| `-prune` | 是 | 配合 `-o`/`-print` 使用；带副作用的表达式保持源顺序 |
| `-print`、`-print0`、`-printf FMT` | 是 | `-printf` 支持常用 `%p %f %h %P %H %s %y %Y %m %M %u %g %U %G %i %n %d %l %b %k %t %T... %A... %C...` 与转义 |
| `-ls` | 是 | 输出 inode/blocks/权限/链接/用户/组/大小/时间/路径；常见 LC_ALL=C/TZ=UTC 固定宽度与 GNU find 对齐，其他 locale 的月份/日期宽度可能略异 |
| `-delete` | 是 | 文件/符号链接立即删除；匹配目录在遍历结束后按深度降序 `rmdir`（近似 `-depth` 语义） |
| `-quit` | 是 | 立即停止后续遍历/动作，退出码 0（除非已有错误） |
| `-exec ... ;`、`-exec ... +` | 是 | `{}` 可出现在参数内；`+` 批量在遍历结束时执行 |
| `-execdir ... ;`、`-execdir ... +` | 是 | 在条目所在目录以 `./basename` 执行；`+` 按目录合并为批处理（同一目录的参数合并到一次调用，受 batch 大小/目录分组约束） |
| `-depth` | 是 | 严格后序：文件/子目录先求值，目录（含根目录）延迟到所有子项完成后按深度降序求值；`-empty`、`-delete` 与 GNU find 对齐（`-prune` 在 `-depth` 下不剪枝） |
| `-files0-from FILE|-` | 是 | 读取 NUL 分隔的根路径；支持 stdin |
| `-delete` 的起始根 `.` / `/` | 保护 | 不会尝试删除 `.` 或 `/` 自身 |
| `-fprint FILE`、`-fprint0 FILE`、`-fprintf FILE FMT` | 是 | 追加写入目标文件（`O_APPEND`）；并行输出按各自写入顺序追加，不保证跨线程全局排序 |
| `-exec ... ;|+`、`-execdir ... ;|+`、`-fprint*` 失败退出码 | 是 | 动作失败作为谓词为假，不改变 fnd 自身退出码（与 GNU find `-exec false` 返回 0 一致） |

已知限制：严格后序 `-depth` 为延迟目录求值，需要保存待求值目录的路径/stat 信息，极大目录树
会使用额外内存（远小于文件内容）；`-list-details` 是内部实现而非 exec `ls`，精确空格/本地化
日期格式与 fd 依赖外部 `ls` 的输出不保证逐字节一致。

## 行为与性能提示

- 输出顺序：多线程遍历不保证顺序；脚本需要确定顺序时请自行排序。
- 错误/退出码：find 模式遍历或用法错误返回非零；fd 模式不可访问的根/目录静默跳过不改变
  退出码（无效搜索根且无有效根时返回 1）。`find -exec` 非零退出状态按 find 语义作为谓词真假，
  不影响 fnd 自身退出码。
- `--stats` 提供扫描/匹配/statx/输出阶段耗时、io_uring 回退计数、线程利用率与错误分类。
- 冷/热缓存、线程扩展性与基线回归检查见 `bench/README.md`。
- 平台支持：Linux 使用 `getdents64`/`statx` 与可选 liburing，无 io_uring 权限/旧内核/容器中
  自动降级同步 statx（`FND_NO_URING=1` 可强制）；Windows 通过 MSVC 构建，使用 Win32 原生
  文件/目录/线程/信号/进程/用户组封装，支持 UTF-8/UTF-16 路径、长路径与重解析点（符号链接），
  不依赖 pthreads/liburing，io_uring 相关环境变量仅在 Linux 生效。
- P3 性能测试结果与已知瓶颈（tmpfs 单目录 getdents 串行下限、无 sudo/NVMe/strace 环境的
  验证边界）见 `README.md` 与 `bench/README.md`。
