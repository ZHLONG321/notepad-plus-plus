# Notepad++ Git 工作区与 IntelliJ 交互对照

## 语言格式设置与多文件 Diff 标题（83f14132）

Sol 在私有非输入桌面使用独立设置目录和合成仓库运行项目便携版。程序正常退出。复现脚本为 `tmp/01a27884-f59c-7133-85ae-ca868d356f25/sol_theme_and_diff_titles.py`，同一目录下的 `sol-style-diff-83f14132-9ce4a45a/` 保存了 `evidence.json` 和截图。

| 操作 | 实测结果 |
| --- | --- |
| 从 Git 工作区和 Diff 标签打开语言格式设置，预览 Solarized-light，取消 | 两个入口均打开原生窗口。提交说明和搜索框的光标颜色、Diff 双栏的光标、背景和关键字颜色随预览变化。取消后采样值恢复，隔离的样式文件未改变。 |
| 初始选中 C.py，用工具栏前后文件箭头切到 A.cpp 再返回，用 Alt+Shift+← 和 Alt+Shift+→ 重复 | 五个状态下，原生标签和窗口标题都与正文识别出的文件名一致，始终有六个标签。 |

## 工作区自动刷新（a7a9df7e）

Sol 在私有非输入桌面运行项目便携版和合成仓库。复现脚本为 `tmp/01a27884-f59c-7133-85ae-ca868d356f25/sol_workspace_refresh_ui.py`。同一目录下的 A、B、C 分别指 `sol-app-refresh-a7a9df7e-91d4db24`、`sol-app-refresh-a7a9df7e-525ab8e1` 和 `sol-app-refresh-a7a9df7e-e8fbc915` 中的 `refresh-evidence.json`。三次程序退出码均为 0。

| 用例 | 实测结果 | 证据 |
| --- | --- | --- |
| 外部修改、还原、新建未跟踪文件、暂存、提交 | Changes 分别在 1.17、2.98、3.44、1.66、3.28 秒后更新。提交后 Log 显示新提交。 | A |
| 双仓库页只修改第二个仓库 | 仅第二个仓库运行 status，1.89 秒后界面更新。 | B |
| 普通标签激活期间外部写入及 Ctrl+S，另一个窗口取得焦点 | 暂停时没有 status。切回 Git 标签约 225 毫秒、切回主窗口约 186 毫秒后完成状态查询。 | A、B |
| 右键菜单、分支弹窗、鼠标捕获期间修改文件 | 交互期间保留列表，解除后 107～202 毫秒更新。忽略目录写入时菜单、选中状态和 Log 保持不变。 | B、C |
| 稳定空闲与持续写入忽略目录 | 启动补查完成后 6.3 秒没有 status。前台 8.72 秒写入 4,800 次，13.05 秒采样期间 4 次 status 各耗时 39～49 毫秒，Changes 和 Log 内容不变。 | B、C |

持续写入测试中主程序累计 CPU 时间为 15.6 毫秒，不含 Git 子进程。采样私有内存峰值 11.13 MiB，工作集峰值 26.25 MiB。41 次主窗口空消息往返的第 95 百分位为 0.33 毫秒，最大 1.22 毫秒。空消息只测主窗口响应。首轮空闲计入了启动补查，失焦和多仓库模拟未成功，表中对应结论取自修正后的 B。最小化和分栏非当前页面未单独实测。

## 原生标签和编辑器（1c09f311）

Sol 用独立的非输入桌面、隔离配置和合成仓库运行 `sol_interactions_batch.py`。三次运行使用同一个便携版程序，退出码均为 0。证据在 `tmp/01a27884-f59c-7133-85ae-ca868d356f25/` 下，A、B、C 分别指 `sol-interactions-1c09f311-f9f74d71`、`sol-interactions-1c09f311-a9c4d0c8`、`sol-interactions-1c09f311-904820a8` 中的 `evidence.json`。

| 用例 | 实测结果 | 证据 |
| --- | --- | --- |
| 点击左上角分支标题、快速双击、点击弹窗内外和 Esc | 首轮连续开关中一次等待打开超时。复测连续三次开关通过，按下收起，松开不重弹。窗口标题栏、工作区空白和其他控件都能关闭。搜索框内点击保持打开，Esc 先清空搜索再关闭。 | A、B |
| 右键 Git、Diff 和普通文件标签 | 前两者均启用打开目录与命令行，禁用另存为、删除和重命名。普通文件恢复可用。只读菜单状态，未启动外部程序。 | A |
| 历史比较、工作副本、统一 Diff、逐行选择与三栏合并 | C++、Python 和 Java 对应视图的语言、抽查的关键字、字符串、数字、注释和光标与普通文件一致。提交说明和三种搜索框的光标颜色、线形、宽度 3 和周期 450 毫秒也一致。不同语言使用各自的标签。 | A |
| 双栏滚轮和滚动条、关闭和重新开启同步 | 左右栏各上下滚动、拖动滚动条、重新开启同步后六组对应行位置差均为 0。关闭同步时另一侧首行未变。截图可见连线随滚动移动。没有测量逐帧延迟。 | A |
| 普通文件与合并结果 | 普通文件编辑、保存、撤销再保存通过。Java 合并中间栏编辑后取消重开，草稿恢复初始文本，冲突索引未变。 | A |
| 逐行选择 | 前两次未命中预期操作。修正定位后，整块与单行切换均改变对应标记，取消并重开恢复初始选择，暂存区未变。 | A、B、C |

## 文件右键菜单（dcedd2ab）

Sol 在非输入桌面用合成仓库验证了以下 14 项。三次程序退出码均为 0。表中 A、B、C 分别对应项目临时目录中的 `sol-file-menu-dcedd2ab-f7fc3c58`、`sol-file-menu-dcedd2ab-91cea964`、`sol-file-menu-dcedd2ab-ea8b4ed8`，各有 `evidence.json` 和截图。

| 编号 | 操作 | 实测 | 证据 |
| --- | --- | --- | --- |
| FM-01 | Changes 右键另一行，再多选后右键已选行，取消删除 | 首次确认框指向新文件，第二次显示两项，取消后文件内容不变。点击能展开复制路径菜单。 | A、B |
| FM-02 | 键盘展开 Git 和 Add to .gitignore，再按 Esc | 逐层返回，焦点回到 Changes。 | B |
| FM-03 | 同时使用跟随选择的 Diff 和独立 Diff，在 Diff 展开复制路径菜单 | 两个标签分别保留，菜单有四项。 | A |
| FM-04 | 日志文件开启内嵌预览 | 两版内容符合所选文件，不增加标签。 | C |
| FM-05 | Annotate 后切换普通文件，再切回并关闭批注 | 批注只显示在对应文件。 | A |
| FM-06 | Compare with Revision 选择提交 | 显示所选版本与本地文件。 | A |
| FM-07 | Compare with Branch or Tag 选 incoming | 显示所选分支与本地文件。 | A |
| FM-08 | 日志文件执行 Compare Before with Local 和 History Up to Here | 对比使用变更前版本，历史从指定提交向前显示。 | A |
| FM-09 | Changes 执行 Show History | 显示对应文件的历史。 | A |
| FM-10 | 写入本地排除规则 | 目标规则进入本仓库的 info/exclude。 | A |
| FM-11 | 写入项目忽略规则 | 目标规则进入 .gitignore。 | A |
| FM-12 | Add to VCS | 指定文件进入暂存区。 | A |
| FM-13 | Remove from Repository | 索引项移除，文件仍在磁盘。 | A |
| FM-14 | 两个仓库多选同名文件并加入本地排除 | 各自的 info/exclude 有新规则，两个 .gitignore 和文件内容不变。 | B |

复制到剪贴板、启动资源管理器和确认实际删除未执行。

### 子菜单悬停（dcedd2ab）

Sol 在非输入桌面验证 Changes 的 Git、Copy Path/Reference、Git 下的 Add to .gitignore 和 Diff 的 Copy Path/Reference。测试没有移动系统指针或点击菜单项。逐次记录和截图见项目临时目录 `sol-file-hover-dcedd2ab-e1adb973`。

| 编号 | 模拟输入 | 实测 |
| --- | --- | --- |
| FM-H01 | 移入后手动发送计时消息 | 12 次均展开目标菜单，内容和位置符合预期。 |
| FM-H02 | 连续移动到不同菜单项，再手动发送计时消息 | 6 次展开最后一项对应的子菜单，3 次停在普通命令上均未展开。 |
| FM-H03 | 未移入就手动发送计时消息 | 9 次均未展开。 |
| FM-H04 | 移入后提前离开 | 手动发送计时消息 9 次、等待系统计时 3 次，均未展开。 |
| FM-H05 | 只发送移动消息，等待 360 毫秒 | 12 次均未展开。真实指针没有进入窗口，无法验证实际停留 180 毫秒后的自动展开。 |

54 次试验均保持原焦点。手动发送计时消息能验证菜单收到消息后的处理逻辑，不能验证系统投递时间。

### 子菜单的系统计时验证

Sol 在独立非输入桌面使用临时窗口，直接编译项目 `GitControls.h` 中的 Menu 和 Rows，简化外观、缩放及快捷键依赖。以下 20 次都由 Windows 计时，没有手动发送 WM_TIMER。通过消息记录、子菜单可见行数和焦点判断结果，未操作真实指针。正式便携版只校验了文件哈希。

| 编号 | 条件 | 4 次试验的结果 |
| --- | --- | --- |
| FM-H06 | 正常投递系统产生的离开消息 | 移入后立即收到离开消息，计时取消，子菜单未展开。 |
| FM-H07 | 只在测试消息循环中过滤系统产生的离开消息 | 移入后 183.1–185.9 毫秒收到系统计时消息，目标子菜单展开。 |
| FM-H08 | 同上，另行提前发送离开消息 | 计时取消，子菜单未展开。 |
| FM-H09 | 同上，快速换到另一个子菜单项 | 从最后一次移入算起 184.0–198.9 毫秒后，只展开最后一项。 |
| FM-H10 | 同上，快速换到普通命令 | 计时取消，子菜单未展开。 |

焦点始终留在父菜单。项目临时目录 `sol-natural-hover-dcedd2ab-bacedbb5` 的 `messages.tsv` 记录逐条消息，`evidence.json` 记录各次耗时和窗口状态。

## 日常操作缺陷测试（7122b687）

Sol 在隔离桌面上用模拟窗口输入操作便携版和临时仓库。以下九组均通过，程序正常退出。EX-D02 按实际行号、显示位置和边栏宽度定位，覆盖基线记录中未能区分行和块的点击。鼠标操作通过隔离桌面窗口消息模拟。取消用例覆盖提交前的 Fixup Commit 确认框，未中断正在执行的 Git 提交。

| 编号 | 操作及预期 | 实测 | 复跑模式 | 证据目录 |
| --- | --- | --- | --- | --- |
| EX-L01 | 在 12,000 条提交中向下跨页，立即连续搜索 `Series` 和 `RareMarker`。保持翻页顺序，最后一次搜索生效。 | 跨页顺序正确，最终显示 `Series 11964`。 | `log-page-race` | `sol_expl-log-page-race-search-graph-1669f2ce7a` |
| EX-L02 | 取消 Paths 的未确认编辑，刷新另一个进程新增的提交。在关联工作树中搜索并取消跳转，再切回主工作树。两页的筛选应相互独立。 | 主工作树保留路径筛选，能选择新增提交。关联工作树保留文本搜索，Esc 后焦点回到该页日志。 | `log-path-tabs` | `sol_expl-log-path-tabs-log-filters-1f5ec39782` |
| EX-M01 | 在三个仓库的同名分支中检出 `web` 的 `shared-target`。跳到源文件，编辑保存，再撤销保存。全程只应变更 `web`。 | 只有 `web` 切到目标提交。两次磁盘核对均只有 `web/a.txt` 发生对应变化，项目映射未变。 | `multi-ownership` | `sol_expl-multi-ownership-multi-repo-32be77a364` |
| EX-D01 | 在统一 Diff 用右键排除 `extra` 行。切换到双栏再切回统一视图并提交，保留未选内容。 | 只有该行被排除并留在工作区。另行暂存的 `z.txt` 未被提交。 | `diff-unified` | `sol_expl-diff-unified-workflows-7ca0f76dc0` |
| EX-D02 | 悬停点击统一 Diff 边栏的单行框，再点另一处的整块框。切换视图并提交，核对两种选择的范围。 | 单行框仅排除 `extra`，整块框同时排除对应的新旧行。实际提交、工作文件和暂存区与选择一致。 | `diff-gutter` | `sol_expl-diff-gutter-workflows-931d7ce53d` |
| EX-S01 | 将三个文件搁置，打开 Unshelve 后取消，重复一次。文件和补丁应保持不变。 | 两次均回到同一搁置列表。三个文件、HEAD、暂存区和搁置补丁摘要未变。 | `shelf-cancel` | `sol_expl-shelf-cancel-workflows-d055dfad57` |
| EX-D03 | 同一 Diff 在 a.txt 和已暂存的 z.txt 之间快速往返，保留未保存编辑和排除的改动块。 | 切回 a.txt 后编辑和焦点保留。保存、撤销再保存恢复文件内容，排除标记仍属于最后一块。HEAD 和暂存区不变。 | `diff-chain` | `sol_more-diff-chain-workflows-d1de5d9f22` |
| EX-D04 | 双栏中反复折叠和点击展开，滚轮滚动并拖动滚动条。切换到统一视图，展开并排除一行，再往返切换。 | 双栏对应区间能一起展开和滚动，拖动结束后释放鼠标捕获。折叠设置和单行排除标记保留，工作文件、HEAD 和暂存区不变。 | `diff-fold-gestures` | `sol_more-diff-fold-gestures-diff-paint-d89803f343` |
| EX-C01 | 修改 Fixup Commit 确认框内的说明，分别用鼠标取消和 Esc 退出，随后普通提交。 | 两次取消后 HEAD、暂存区、五个文件和提交草稿未变。普通提交仅包含 a.txt，z.txt 保持单独暂存。 | `commit-cancel` | `sol_more-commit-cancel-workflows-38edb966d8` |

EX-D03、EX-D04 和 EX-C01 使用下方命令中的 `sol_more.py` 入口代替 `sol_explore.py`，模式按表中对应列填写。

在项目的 [`tmp/01a27884-f59c-7133-85ae-ca868d356f25/`](../../../tmp/01a27884-f59c-7133-85ae-ca868d356f25/) 下按表中目录查看 `evidence.json`。在该临时目录中复跑时，把命令中的 `diff-gutter` 替换为所需的复跑模式。

```text
uv run --offline --no-project --python 3.12 python -B sol_explore.py diff-gutter 7122b687e8ce1895b3ee4e86c771ff5226036fd758515d95d515c88f995c18b8
```

## 双栏 Diff 滚动与分支菜单（7122b687）

Sol 在同一隔离桌面比较构建 `3986d4e7` 和 `7122b687`。新版三个用例中程序和脚本的退出码均为 0。滚动样例左右各有 1,151 行和 1,263 行。计时从发送滚轮消息到两栏位置稳定、没有待绘制区域，单位为毫秒。这一测量包含窗口消息和采样开销，不能当作显示器帧率。

| 用例 | 操作 | 3986d4e7 | 7122b687 |
| --- | --- | --- | --- |
| BR-03 | 在 Log 分支树右键未选中的 `incoming`，等查询完成再按 ↓ 和 Esc | 菜单自动消失 | 菜单保留焦点，↓ 可用。Esc 关闭后显示 `Incoming revision` |
| DF-02 | 两栏有文字后立即从左侧滚动 | 前 17 次右栏停在首行，随后跳到第 60 行（从 0 起算） | 计算期间 19 次均同步移动 |
| DF-03 | 差异导航可用后，每侧滚动 34 次，记录左右两组中位数 | 33.09 / 37.94 | 17.79 / 24.07 |
| DF-03 | 四组连续 9 刻度的滚动耗时范围 | 26.81–74.77 | 14.83–20.72 |

两版均未观察到反向移动。定位按视口首行换算，增删行数不同时，下一处相同文本不保证等高。本样例最多相差 6 行。

证据目录位于本文所列临时目录下。

| 用例 | 3986d4e7 | 7122b687 |
| --- | --- | --- |
| BR-03 | `sol_scrollmenu-branch-menu-3986d4e7-log-filters-7f101ad66d` | `sol_scrollmenu-branch-menu-7122b687-log-filters-0e0881c9ea` |
| DF-02 | `sol_scrollmenu-wheel-3986d4e7-diff-paint-21d95944bd` | `sol_scrollmenu-wheel-7122b687-diff-paint-b3744baaeb` |
| DF-03 | `sol_scrollmenu-wheel-ready-3986d4e7-diff-paint-9209f30a90` | `sol_scrollmenu-wheel-ready-7122b687-diff-paint-7814d501c9` |

## 修复版复测（3986d4e7）

Sol 在同一个 Windows x64 便携版上复测了基线报告中确认的四项差异。以下 12 个用例都通过，被测程序均正常退出。可执行文件的 SHA-256 为 `3986d4e7de536811dc5e96dcef7203065594ce3f7a9415067f0a8147c34396a2`。对照依据是下方列明的 IntelliJ 源码。用例在隔离桌面使用临时仓库、本机远端和模拟输入，未操作实际业务仓库或验证外部认证。

| 对应用例 | 复跑模式 | 操作与实测结果 | 证据目录 |
| --- | --- | --- | --- |
| MR-03 | `update-all` | 三个远端各增加一次提交。选中 `ygframe` 的日志行，按 Ctrl+T 选择 Merge。`repo`、`ygframe`、`web` 分别快进到 `ea7d8abc`、`45576ccb`、`027690e2`。本地修改保留。 | `sol_retest-update-all-multi-repo-a28de658b1` |
| MR-03 | `update-rebase` | 三个仓库的本地和上游各新增一次提交，选择 Rebase。三个本地提交的父提交分别变为各自上游的目标，文件内容、暂存状态、工作区修改和 stash 与变基前一致。 | `sol_retest-update-rebase-multi-repo-2dca8af1ed` |
| MR-03 | `update-skip` | 给 `ygframe` 取消上游，把 `web` 切到分离 HEAD。项目更新只移动了 `repo` 的分支。 | `sol_retest-update-skip-multi-repo-44e9a799db` |
| MR-03 | `update-cancel` | 在项目更新确认窗口选择取消。三个仓库的分支、远程跟踪引用、工作区和暂存区均未变化。 | `sol_retest-update-cancel-multi-repo-8641d7df7a` |
| MR-03 | `update-unreachable` | 让一个上游不可访问。出现错误提示后，三个本地分支、工作区和暂存区均未变化。已成功获取的 `repo` 远程跟踪引用有变化。 | `sol_retest-update-unreachable-multi-repo-467396a9b6` |
| MR-03 | `update-branch` | 在分支菜单对 `ygframe` 的当前分支执行 Update，只有它更新到 `45576ccb`。 | `sol_retest-update-branch-multi-repo-dff237e4d4` |
| MR-03 | `update-single` | 单仓库连接本机 HTTP 远端，按 Ctrl+T 更新。分支正常快进，暂存、未暂存的内容以及 stash 状态符合预期。 | `sol_update-native-mapper-587ab6c816` |
| MR-02 | `branch-cross` | 在 `repo` 上搜索 `only-framework` 能看到 `ygframe` 分支。Esc 先清空搜索，再关闭面板。收藏只写入 `ygframe`，项目映射保持原样。 | `sol_retest-branch-cross-multi-repo-aed0ce827c` |
| MR-02 | `branch-checkout` | 在 `repo` 上搜索并检出 `only-framework`。仅 `ygframe` 从 `main` 切到同一提交上的 `only-framework`。`repo` 和 `web` 的分支和提交均未变。 | `sol_retest-branch-checkout-multi-repo-a12f566339` |
| LG-08 | `jump-clear` | Paths 排除 `Incoming revision` 后按哈希跳转。选择清除筛选后跳转，日志选中该提交。 | `sol_retest-jump-clear-log-filters-4fbdbee4e7` |
| LG-08 | `jump-new-log` | 使用相同路径筛选，选择在新日志打开。`Log (2)` 定位目标，切回原日志时保留原筛选和 `Initial history` 选择。切回第二个日志可再次查看目标，关闭后回到原日志。 | `sol_retest-jump-new-log-log-filters-7b3a36df98` |
| LG-09 | `jump-invalid` | 输入 `bogus-name-no-ref`。输入框收起，焦点回到日志。关闭提示时筛选和选中提交不变，再次打开可成功跳转。 | `sol_retest-jump-invalid-log-filters-e8fa06edd5` |

各目录相对于项目的 [`tmp/01a27884-f59c-7133-85ae-ca868d356f25/`](../../../tmp/01a27884-f59c-7133-85ae-ca868d356f25/)，结果记录在 `evidence.json`。在对应临时目录的根目录运行下例，将 `update-all` 换成表中所需的模式。

```text
uv run --offline --no-project --python 3.12 python -B sol_retest_intellij.py update-all 3986d4e7de536811dc5e96dcef7203065594ce3f7a9415067f0a8147c34396a2
```

项目更新先获取全部目标，再逐个应用。本轮验证了获取失败时本地分支不动。如果在应用过程中中止，已完成的仓库会保留更新。应用中途冲突和外部远端未在这批用例中验证。

## 基线版本的差异（21af869f）

以下各节保留修复前的现象、对照依据和用例。表中 MR-02、MR-03、LG-08、LG-09 在修复版上的结果见上方复测表。

| 用例 | 优先级 | Notepad++ 实测 | IntelliJ 预期与用户影响 |
| --- | --- | --- | --- |
| MR-03 项目更新范围 | P1 | 同一页有三个仓库且上游各领先一个提交，选中 `ygframe` 的日志行后按 Ctrl+T。只有 `ygframe` 的 HEAD 到达各自的远端目标，`repo` 和 `web` 仍在原提交。对话框标题仍是 Update Project。 | IntelliJ 的 Update Project 以项目根集合为输入，Git 更新器接收所有有资格更新的 Git 根。在 Notepad++ 里一次项目更新可能只更新一个根。 [项目范围](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/update/CommonUpdateProjectAction.java#L20-L32) · [Git 更新根集合](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/update/GitUpdateEnvironment.java#L75-L94) |
| MR-02 跨仓库查分支 | P2 | `repo`、`ygframe`、`web` 同页。选中 `repo` 的提交后打开分支弹层，搜索 `only-framework` 显示无匹配。选中 `ygframe` 的提交，再打开同一弹层搜索即可找到。 | IntelliJ 的项目级分支弹层在多仓库搜索时使用各仓库都参与的模型，且结果保留所属仓库。Notepad++ 需要先切换活动仓库。 [弹层模型选择](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/shared/src/com/intellij/vcs/git/branch/popup/GitDefaultBranchesPopupStep.kt#L80-L112) · [逐仓库搜索模型](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/shared/src/com/intellij/vcs/git/branch/tree/GitBranchesTreeMultiRepoFilteringModel.kt#L48-L104) |
| LG-08 跳转到被筛选排除的提交 | P2 | Paths 只显示修改过 `source files/space file.txt` 的提交。按完整哈希跳到仍存在的 `Incoming revision` 时，浮层关闭，页顶显示 `The commit is outside the current log filters.`，仍选中原来的 `Initial history`。提示没有可执行动作。 | IntelliJ 的提示提供清除筛选后跳转，并在项目日志视图中提供无筛选的新日志标签。Notepad++ 需要手动清除筛选后重试，或自行另开视图。 [提示和动作](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/VcsLogUiImpl.java#L96-L125) |
| LG-09 跳转到不存在的引用 | P3 | 输入 `bogus-name-no-ref` 后，浮层保留原输入并显示 `Commit or reference not found`，Esc 关闭。 | IntelliJ 的异步查询结束后关闭浮层，通过 VCS 通知报告失败。两边都能告知失败。 [弹层关闭](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/actions/GoToHashOrRefPopup.java#L68-L131) · [失败通知](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/AbstractVcsLogUi.java#L117-L129) |

另有一项符合已确认的宿主键位要求。Notepad++ 在 Diff 中用 **Ctrl+W** 关闭当前标签，用 **Ctrl+S** 保存当前工作区文档。IntelliJ 在 Windows 默认用 **Ctrl+F4** 关闭内容，**Ctrl+W** 扩大编辑器选区，**Ctrl+S** 执行 Save All。这项列在 KY-01，不计入待对齐差异。 [IntelliJ Windows 默认键表](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/platform-resources/src/keymaps/%24default.xml#L368-L375) · [选区及保存](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/platform-resources/src/keymaps/%24default.xml#L831-L857) · [项目键位要求](../git-workspace-用户意图.md)

## 实测范围

- 实测端是 Windows 上的 Notepad++，代码 `d656ddc041c083a2245b9eefb1d0b3a4e6a7941a`。启动唯一现有的 `src/notepad-plus-plus/PowerEditor/bin64/portable/notepad++.exe`，SHA256 为 `21af869f15897d8629f618b646d8cb7230fc9627b90d5e98f71135a8948bed77`。
- 用例在非输入桌面启动独立实例，配置和会话放在每次运行的临时目录。鼠标点击、图形悬停和键盘通过 Win32 窗口消息模拟。对话框确认、取消在部分用例中通过窗口命令消息发送。截图从被测进程的窗口获取。实际验证了窗口响应、Git 命令、文件内容、索引、提交及本地远端状态。原生物理输入、真实前台焦点行为和外部远端不在本轮验证内。
- IntelliJ 对照使用本地固定版本 `679d365c02e93867ed07eab503353a4ef41b642a` 的源码。未启动 IntelliJ。表中的“一致”仅指列出的、能从该版本源码确认预期的动作或结果。
- P1 表示可能影响常用操作涵盖的仓库或实际 Git 结果。P2 表示常见流程少了功能或多出手动步骤。P3 表示提示、交互方式或验证覆盖上的差异。已确认的差异共四项，另单列宿主键位差异。

## 测试用例

单仓库日志样例有 `Initial history`、`Current revision` 和 `Incoming revision`。两条分支有不同作者，仓库另有一个链接工作树。三仓库样例通过临时项目的 `.idea/vcs.xml` 加载主仓库 `repo`、嵌套仓库 `ygframe` 和外部目录仓库 `web`。下面的目录均相对于本文末尾的证据根目录。

| ID | 优先级 | 准备与步骤 | IntelliJ 预期与出处 | Notepad++ 实测与证据 | 判定 |
| --- | --- | --- | --- | --- | --- |
| LG-01 | P2 | 在单仓库的 Branch 输入 `main..inc`，补全后提交。再提交 `main\|incoming`，用 Delete 清除。 | 支持选择多个分支或范围，以及清空筛选。 [Branch 筛选](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/BranchFilterPopupComponent.java#L96-L120) | 范围只显示 `Incoming revision`，两个分支都选时能看到两条分支，清除后恢复。见 `sol_log-filters-376007bd0c`。 | 一致 |
| LG-02 | P3 | 建本地、`origin` 和 `upstream` 组。用方向键、Enter、Esc 进出子菜单。选择分支后清除，再从 Recent 重选。 | Branch 菜单支持分组、最近项和多项选择。 [Branch 菜单](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/BranchFilterPopupComponent.java#L96-L144) | 进入 Local、origin、upstream，Esc 先关闭子菜单，从 Recent 恢复结果。见 `sol_branch-groups-1a0b64c0cb`。 | 一致 |
| LG-03 | P2 | 在两个作者的日志中输入 `Second`，选中补全结果。再用 `me` 和两作者筛选，清除后恢复。 | 提供用户搜索、当前用户和多值。 [User 筛选](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/UserFilterPopupComponent.java#L48-L79) | `Second Author` 选中 `Incoming revision`，本人和双作者筛选都更新日志。见 `sol_filters-log-filters-22e4ca01e3`。 | 一致 |
| LG-04 | P2 | 打开 Date，分别试最近一天、最近一周和自选。取消一次，然后选 2026-12-03 至 2026-12-04，再组合 User，只清除 User。 | 有两种相对日期和可取消的日期区间，日期筛选独立于 User。 [Date 筛选](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/DateFilterPopupComponent.java#L53-L112) | 最近一天和一周发出查询。取消关闭窗口。自选区间留下 `Current revision`，只清作者后日期仍生效。见 `sol_filters-log-filters-22e4ca01e3` 与 `sol_log-filters-7927836bd0`。 | 一致 |
| LG-05 | P2 | 在 Paths 输入 `source files/space file.txt`，再输入该路径和 `merge.txt` 两行。从目录树选择 `source files`，清除。 | 可以编辑路径列表或从树中选择目录。 [Paths 筛选](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/StructureFilterPopupComponent.java#L375-L450) | 带空格路径和多路径按原样查询，目录覆盖目录里的文件，日志选中项随查询更新。见 `sol_filters-dark-log-filters-29021984a4`。 | 一致 |
| LG-06 | P2 | 在 Text or hash 按 Enter 提交 `Incoming`，再试完整提交号。另以 12,000 个提交查常见词、稀有词和不存在的词。 | 文本转为提交说明筛选，识别的哈希也交给哈希筛选。 [日志文字输入](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/VcsLogClassicFilterUi.kt#L223-L267) · [哈希筛选](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/TextFilterModel.kt#L89-L102) | 提交说明和完整哈希都定位到正确提交，无结果时旧详情清除。大样例找到预期的常见和稀有命中。见 `sol_parity-log-filters-790e8964c9` 与 `sol_search-cancel-search-graph-8eb5042376`。大样例用于查结果。 | 一致 |
| LG-07 | P2 | 在 Go to Hash/Branch/Tag 输入 `inco`，再分别输入缩写提交号和标签 `only-release`。 | 自动补全引用，可以按哈希或选中的引用跳到对应行。 [跳转浮层](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/actions/GoToHashOrRefPopup.java#L68-L94) · [显示目标行](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/AbstractVcsLogUi.java#L139-L154) | 分支、短哈希和标签都跳到正确提交，成功后键盘回到日志。见 `sol_log-filters-376007bd0c` 和 `sol_group-search-branch-groups-1a79f58067`。 | 一致 |
| LG-08 | P2 | Paths 只选样例中带空格路径，使用 Go to 输入 `Incoming revision` 的完整哈希。 | 通知可清除筛选后跳转，项目日志也可在新日志标签查看。 [通知动作](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/VcsLogUiImpl.java#L96-L125) | 保留原选择并显示筛选范围提示。见 `sol_parity-log-filters-790e8964c9/filtered-jump.png`。 | 差异 |
| LG-09 | P3 | 在 Go to 输入 `bogus-name-no-ref`，Enter 后 Esc。 | 异步结果返回后关窗，找不到时以通知提示。 [浮层](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/actions/GoToHashOrRefPopup.java#L68-L100) · [通知](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/AbstractVcsLogUi.java#L117-L129) | 错误显示在保留输入的浮层里，Esc 退出。见 `sol_parity-log-filters-790e8964c9/invalid-jump.png`。 | 差异 |
| LG-10 | P2 | 建含合并和可折叠线段的日志。在节点、直线、空白中移动，再点击图元素和折叠控制。 | 图形命中由绘图元素判断，移动可更新光标，点击可推进图导航。 [图控制器](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/table/GraphCommitCellController.java#L56-L123) | 节点、直线、折叠控制返回手形光标，抽测空白无手形。展开、折叠及选中对应提交可操作。见 `sol_search-graph-0553bdbbd6` 的 `cursor_checks` 和图片。 | 一致 |
| BR-01 | P2 | 用快捷键打开分支弹层，直接输入并用 Ctrl+F、方向键和 Enter 操作。启动 New Branch 后取消，重新打开弹层并点击外部。 | 搜索、树和选中的分支动作由弹层处理。 [分支弹层](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/shared/src/com/intellij/vcs/git/branch/popup/GitDefaultBranchesPopup.kt) | 搜索定位到分支动作，新建取消后 HEAD 和索引未变，点外部关闭弹层并回到日志焦点。见 `sol_keys-picker-ca3b53894e`。 | 一致 |
| BR-02 | P2 | 单仓库建 `release-2` 标签。在 Git Branches 弹层用 Ctrl+F 查标签，Enter 打开动作菜单，Esc 逐层退出。 | 分支树可包含 Tags，选择标签进入对应动作。 [标签类型](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/shared/src/com/intellij/vcs/git/branch/tree/GitBranchesTreeModel.kt#L119-L137) · [弹层动作](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/shared/src/com/intellij/vcs/git/branch/popup/GitDefaultBranchesPopupStep.kt) | 标签命中后打开 6 项的菜单，退出菜单和搜索后焦点回到入口。见 `sol_tags-parity-picker-e29ceb279f`。菜单项目逐项对照和标签显示设置持久化未验证。 | 一致 |
| MR-01 | P2 | 三仓库同页，Paths 切根再清空，Branch 用 `only-framework` 筛选，从 Go to 选同一分支。另在 `ygframe` 新增提交，按 Log Refresh。 | 日志能按 Git 根过滤，并按选中的根定位引用。 [根筛选](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/StructureFilterPopupComponent.java#L229-L256) · [引用与根](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/actions/GoToHashOrRefPopup.java#L151-L194) | 合并视图显示三仓库，筛选、清除、子仓库跳转都可用，刷新显示 `Framework new tip`。另两仓库 HEAD 与项目映射文件未变。见 `sol_multi-repo-e5241376b1`、`sol_multi-parity-multi-repo-35a22a1f20`。 | 一致 |
| MR-02 | P2 | 同一组三仓库，先选只存在于 `repo` 的提交，再在 Git Branches 按 Ctrl+F 搜 `only-framework`。关闭，改选 `ygframe` 提交，重试。 | 项目级分支搜索覆盖全部已映射的仓库。 [搜索模型](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/shared/src/com/intellij/vcs/git/branch/popup/GitDefaultBranchesPopupStep.kt#L80-L112) | 在 `repo` 上无匹配，切到 `ygframe` 后出现。见 `sol_multi-parity-multi-repo-35a22a1f20` 的两张 `branch-search-*.png`。 | 差异 |
| MR-03 | P1 | 给三个仓库各建独立本地裸远端和上游，三个远端各新增一个提交。选 `ygframe` 提交，按 Ctrl+T，确认默认更新。 | Update Project 更新项目 Git 根集合中的可更新仓库。 [范围](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/update/CommonUpdateProjectAction.java) · [更新过程](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/update/GitUpdateEnvironment.java#L73-L96) | `ygframe` 到远端 `45576ccb`，`repo` 和 `web` 均停在 `7251e3e9`；两者远端目标分别为 `ea7d8abc` 和 `027690e2`。见 `sol_multi-update-multi-repo-14417ad01a/evidence.json` 的 `observations`。 | 差异 |
| MR-04 | P3 | 三仓库同页时打开 Branch Options 的 Git Repositories，减去临时列表中的一个根，关闭后打开 Paths。 | IntelliJ 根名单由版本控制目录映射的配置管理。 [目录映射入口](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/configurable/VcsDirectoryConfigurationPanel.kt) | 临时工作区仓库列表和 Paths 弹层能操作，原 `.idea/vcs.xml` 字节未变。此项是项目确认的映射只读行为。见 `sol_multi-repo-9814ca2775`。 | 按项目要求通过 |
| CM-01 | P2 | 在 Commit 改动树按 Ctrl+K，填消息后用 Enter 换行、Ctrl+Z 撤销。按 Ctrl+Enter。 | 提交入口以所选改动和提交说明生成提交。 [IntelliJ 提交选中改动的验证](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/testSrc/git4idea/tests/GitPartialCommitTest.kt) | Ctrl+Enter 实际提交，Git 读回新说明，界面清空已成功提交的消息。见 `sol_commit-native-mapper-4941f844a8`。 | 一致 |
| CM-02 | P1 | `a.txt` 有分开的改动和可逐行取消的改动，`z.txt` 已暂存。取消勾选 `z.txt`，在双栏比较勾选所需行，返回 Commit 提交。 | 撤掉所选范围后提交余下的改动。工作树仍保有未提交的范围。 [部分提交测试](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/testSrc/git4idea/tests/GitPartialCommitTest.kt#L57-L85) | `HEAD:a.txt` 精确匹配预期，工作区 `a.txt` 仍有未选内容，`z.txt` 保持已暂存且没被纳入本次提交。见 `sol_line-workflows-c81aad863d`。 | 一致 |
| SH-01 | P2 | 三个文件搁置成一条记录，并制造一个同路径改动。Unshelve 选择保留副本，冲突时先取消退出确认并继续编辑，再采用搁置一侧。 | 可以选择目标 changelist、保留已用补丁，并为冲突进入合并流程。 [Unshelve 对话框](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/changes/shelf/UnshelveWithDialogAction.java) | 三个文件内容及保留的搁置项符合预期，已有索引与 HEAD 原样保留。见 `sol_save-workflows-681fc66e81`。 | 一致 |
| SH-02 | P1 | 从同样的冲突恢复流程退出。在冲突打开后，用另一进程改写另一个已经应用过补丁的文件，再中止整个恢复。 | 中止和外部编辑保护的完整对应流程未实测 IntelliJ。 | 中止时只报告无法回退的外部改动文件，保住外部内容，回退可安全回退的文件，搁置项仍然可用。见 `sol_external-workflows-75f7ddc94c`。 | Notepad++ 通过，相同行为未验证 |
| DF-01 | P1 | 改动树中用 Ctrl+D 打开 `a.txt`；编辑工作侧，Ctrl+S，Ctrl+Z，再保存，Ctrl+W。 | 比较可进入编辑器预览。保存和关闭按当前编辑器的宿主动作。 [编辑器 Diff](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/diff-impl/src/com/intellij/openapi/vcs/changes/EditorTabDiffPreview.kt) | 保存及撤销后再次保存均核对了磁盘内容。关闭回到原改动树并恢复焦点。见 `sol_save-native-mapper-c60b283692`。 | 一致，键位见 KY-01 |
| CF-01 | P1 | 制造文本冲突，打开三栏合并。自动组合不重叠的修改，撤回解决并撤销撤回，取消合并。 | 合并窗口处理所选文件、取消及返回上一级。 [多文件合并](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/merge/MultipleFileMergeDialog.kt) | 合并内容变化和撤销可观察，取消后原冲突、索引、HEAD 和无关文件仍在预期状态。见 `sol_simple-workflows-fe79841743`。 | 三栏与取消一致 |
| CF-02 | P1 | 在待应用的冲突解决结果提交前，从另一进程修改原文件。 | 外部写入保护的具体对应界面未实测 IntelliJ。 | 拒绝应用过时的冲突解决，保留并报告待处理状态。撤回后能回原工作区，HEAD 和无关文件保留。见 `sol_stale-workflows-10a6ff59d4`。 | Notepad++ 通过，相同行为未验证 |
| RT-01 | P1 | 以 `127.0.0.1` 上的临时 Git HTTP 后端为上游。用 Ctrl+Shift+K 打开 Push，另以 Commit and Push 提交后推送。 | Push 显示待推提交、目标和确认操作。 [IntelliJ Push 动作](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/dvcs-impl/src/com/intellij/dvcs/push/VcsPushAction.java) · [Commit and Push](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/dvcs-impl/src/com/intellij/dvcs/commit/CommitAndPushExecutor.kt) | 对话框预览目标 `main`，两条路径实际发出成功的 receive-pack POST，裸仓库 HEAD 与本地目标一致。见 `sol_push-native-mapper-54a9467874`、`sol_send-native-mapper-16fe8b4a12`。 | 一致 |
| RT-02 | P1 | 单仓库上游领先，本地同时有暂存和未暂存编辑。Ctrl+T，确认更新和 Local Changes 提示。 | Update Project 按配置应用更新；可处理更新时已有本地修改。 [Git 更新过程](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/update/GitUpdateProcess.java) | 回环 HTTP 实际更新，HEAD 快进，已有暂存和未暂存编辑及 stash 状态逐项核对。见 `sol_update-native-mapper-e9903ee34e`。 | 单仓库一致，多仓库见 MR-03 |
| KY-01 | P3 | 用带工作文件的 Diff 测 Ctrl+S、Ctrl+W，核对磁盘和焦点。 | Ctrl+S 是 Save All，Ctrl+W 扩展选区，Ctrl+F4 关闭当前内容。 [Windows 键表](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/platform-resources/src/keymaps/%24default.xml) | Ctrl+S 保存活动工作文件，Ctrl+W 关闭活动 Diff 标签。见 `sol_save-native-mapper-c60b283692`。 | 符合项目已确认的宿主键位 |

## 证据与复跑

证据根目录是项目下的 [`tmp/01a27884-f59c-7133-85ae-ca868d356f25/`](../../../tmp/01a27884-f59c-7133-85ae-ca868d356f25/)。每个用例建新的 `sol_*` 子目录，`evidence.json` 记录构建摘要、步骤、结果和被测进程退出码，`git-events.jsonl` 记录实际 Git 调用。重点结论已有截图。用例运行成功时执行器返回 0。旧脚本依赖的控件编号、等待时机和截图入口在此版本有变化，报告只采用相应动作已完成并有结果的运行。运行的本地临时仓库和证据保留在原目录。

在证据根目录运行下列命令，用表中对应的脚本和模式替换最后三个参数中的前两项。只使用这个已限制模式的运行入口。旧用例直接运行时可能尝试复制可执行文件或使用其它启动方式。

```text
uv run --offline --no-project --python 3.12 python -B sol_run_audit.py review_multiple_repositories.py multi-update 21af869f15897d8629f618b646d8cb7230fc9627b90d5e98f71135a8948bed77
```

| 用例 | 脚本 | 模式 |
| --- | --- | --- |
| LG-01、LG-07、LG-09 | `review_log_filters.py` | `refs` |
| LG-02 | `review_branch_groups.py` | `group` |
| LG-03、LG-04 | `review_log_filters.py` | `filters`、`filters-period` |
| LG-05 | `review_log_filters.py` | `filters-dark` |
| LG-06、LG-08、LG-09 | `review_log_filters.py` | `parity` |
| LG-06 大样例、LG-10 | `review_search_graph.py` | `search-cancel`、`pointer` |
| LG-07 标签、BR-01、BR-02 | `review_branch_groups.py`、`review_picker.py` | `group-search`、`keys`、`tags-parity` |
| MR-01 至 MR-04 | `review_multiple_repositories.py` | `multi-view`、`multi-parity`、`multi-update`、`multi-settings` |
| CM-01、DF-01、KY-01 | `review_native_submit_save.py` | `commit`、`save` |
| CM-02 | `review_editor_commit.py` | `line` |
| SH-01、SH-02 | `review_shelf.py` | `save`、`external` |
| CF-01、CF-02 | `review_conflicts.py` | `simple`、`stale` |
| RT-01、RT-02 | `review_native_shortcut_http.py` | `push`、`send`、`update` |

本轮未完成统一 Diff 逐行提交的对照。在双栏用例通过后，统一视图的旧序列得到不同的提交片段，输入在新版合并后的边栏究竟命中了块还是行，现有证据无法区分。`sol_u-line-workflows-42cff64517` 保留了片段和截图。标签显示选项跨重启、正在进行的 Go to 请求被取消、精确悬停提示、拖拽、原生改键界面、外部 HTTPS／SSH、远端拒绝后的分支操作，以及全部次要菜单没有取得可用的本轮对照证据。
