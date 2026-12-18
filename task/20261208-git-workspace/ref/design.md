# IntelliJ Git 组件的行为和实现成本

这份草案用于评估如何在定制 Notepad++ 中保留 IntelliJ 的 Git 操作。界面位置参考已讨论的仓库页，具体行为以 IntelliJ Community 源码和官方帮助为准。源码核对固定在 `679d365c02e93867ed07eab503353a4ef41b642a`，帮助截图为 2026.3。Notepad++ 宿主按优化版 `v8.1.4-fast.1` 的源码评估。[需求和进度](../git-workspace-用户意图.md)。

IntelliJ 源码用于核对用户能执行的操作、适用条件和结果。实现按 Notepad++、Scintilla 和 Git 的现有接口独立设计。性能作为选择实现时的考虑，有具体重复开销才处理。开发时可在 DESKTOP 的项目临时目录检索固定版本的 `intellij-community`，同时查 Java、Kotlin 和动作定义。

## 各组件在 Notepad++ 中的位置

| IntelliJ 的入口或操作 | 拟放置的位置与对应行为 |
| --- | --- |
| 打开一个 Git 目录 | 插件菜单的 Open Folder 打开目录选择框，仓库进入一个 Notepad++ 原生标签。各仓库保留自己的选择、筛选、提交消息和后台读取。仓库标识按实际工作树区分，关联的 Git worktree 可以分别打开。 |
| Commit 和 Shelf | 仓库页内用侧边区域承载，Log 与所选提交详情继续留在同页。文件列表及复选框沿用各组件的作用。保留原组件已有的菜单和交互，布局草图中的按钮不作为功能依据。 |
| Log、所选提交详情与文件树 | 放在仓库页主区域。详情、文件树和当前筛选相互关联。分支、提交和文件的动作分别使用对应菜单。 |
| 随选择更新的 Diff | IntelliJ 的内嵌预览留在仓库页内。编辑器式预览使用可复用的原生标签。预览更新不抢树的焦点，进入、退出以及焦点返回按原动作处理。 |
| 显式打开比较或源文件 | 编辑器式比较使用原生标签，一个比较可承载多文件。打开源文件进入已有的普通文件标签流程。IntelliJ 的非模态和模态对话按各自入口保留。 |
| 需要确认或输入的流程 | 目录选择、Unshelve 对话、提交的模态模式、推送确认及 Git 冲突处理按对应动作选择窗口。由发起流程的仓库或对话框拥有，子对话框关闭后回到发起处。 |

Gemini 给出的摆放建议是侧边区域放 Commit／Shelf，主区域保留 Log 和下方详情，多文件 Diff 用一张标签展示，三栏合并使用足够宽的窗口。窄窗口下的优先项是保留 IntelliJ 的选择与焦点行为。统一视图可按 IntelliJ 已有的设置选择，窗口宽度不自行改变 Diff 模式。

## Commit 与暂存区

**changelist 模式**保留本地文件树、未跟踪文件、创建及切换活动 changelist、在列表之间移动文件和片段、回滚和创建补丁等现有动作。点击文件行决定查看哪个文件。文件、改动块和行旁的勾选决定纳入提交的内容。同一个文本文件可以分属不同 changelist。刷新后要按实际片段关系更新选择，保留仍能对应的片段和提交说明。提交失败或取消时不能清空草稿或把未选中的改动带进提交。[Commit 官方说明](https://www.jetbrains.com/help/idea/commit-and-push-changes.html) · [Changelist 官方说明](https://www.jetbrains.com/help/idea/managing-changelists.html) · [部分提交的选择模型](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/vcs/commit/PartialCommitInclusionModel.kt)。

分组提交使用本次勾选的行确定新的比较基准，只在提交成功后更新剩余各组。已提交的行退出原分组，其余删除行按新基准位置对应，新增行依然对应工作文件。只剩一个组时，剩下的改动归该组。其他文件原先的勾选状态保留。

从 Commit 打开的编辑器比较按当前列表显示勾选。单选文件可浏览同组其他文件，多选时只在所选文件间切换。双栏和统一视图支持整文件、片段、逐行勾选和移动片段。同一份改动的勾选来自仓库页，切换文件与保存后按新的行位置恢复。已勾选部分行的片段按增删行数计入状态栏，其他列表的片段单独计数。[双栏选择](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/changes/actions/diff/lst/SimpleLocalChangeListDiffViewer.kt#L110) · [逐行选择条件](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/changes/actions/diff/lst/LocalTrackerDiffUtil.kt#L620) · [片段计数](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/diff-impl/src/com/intellij/openapi/vcs/ex/DocumentTracker.kt#L1384)。

文件内的选择按解码后的行保存。写入 Git 对象时，工作文件有 UTF-8 或 UTF-16 字节序标记就按相同格式编码。字节序标记不参与首行勾选。整侧接受保留所选版本的编码。部分提交前检查源文件、版本与编码是否变化。[部分提交编码](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/checkin/GitCheckinEnvironment.kt#L529) · [IntelliJ 文件编码](https://www.jetbrains.com/help/idea/encoding.html) · [Windows 字节序标记](https://learn.microsoft.com/en-us/windows/win32/intl/using-byte-order-marks)。

**Git staging 模式**对应 Git 的真实暂存区。文件可以同时出现在 Staged 和 Unstaged。前者比较 HEAD 与 index，后者比较 index 与工作文件。IntelliJ 的三方暂存比较使用这三个版本。暂存或取消暂存选中的行、改动块或文件要更新 index。根据所在区和状态提供原本可用的动作，包括原流程中的 Commit All。切换模式保留已有 changelist。[暂存 Diff 的来源和动作](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/index/GitStageDiffUtil.kt) · [暂存提交工作流](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/index/GitStageCommitWorkflowHandler.kt)。

Amend 读取所选仓库上一次提交的说明和作者。退出时分别判断这两项是否被手动修改，只恢复仍未改动的项。确认前如果 HEAD 已切换，需要重新选择要修改的提交。

提交说明、历史消息、模板、Amend、作者、Git sign-off、hooks 和 Commit and Push 保留各自在原场景的操作。Commit and Push 先提交，再进入推送确认和错误处理。Push 失败时本地提交依旧存在。IDE 语言服务的提交检查按任务范围排除，Git hooks 由 Git 运行。changelist 中的部分提交需要生成选中内容并保留未选中的工作区变化。IntelliJ 源码保存并恢复的是此次选中路径之外的已有暂存项，选中路径本身可能重新生成暂存内容。恢复阶段须区分这两种情况。[提交实现](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/checkin/GitCheckinEnvironment.kt#L329) · [暂存区准备及恢复](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/checkin/GitIndexInfoStagingAreaStateManager.kt#L30)。

成本高。界面之外需要跟踪已编辑但未保存的文件、工作树、HEAD、index 和勾选片段。构造提交内容不能覆盖工作文件，写入 Git 对象须保留路径对应的过滤规则、文件模式和重命名含义。多个命令之间要处理外部 Git 修改或 hooks 失败。仅靠一次 `git add`、`git commit` 无法还原这组选择行为。[Git hash-object 文档](https://github.com/git/git/blob/v2.39.1/Documentation/git-hash-object.txt#L40)。

选中文件执行 Commit Files 时，使用现有侧栏更新勾选和焦点，保留已有提交草稿。单独创建列表不会默认移动选中文件。显式移动时可以选择已有列表或填写新列表、说明和是否设为活动列表。[选择提交范围](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/actions/commit/CheckinActionUtil.kt#L130-L166) 和 [列表管理](https://www.jetbrains.com/help/idea/managing-changelists.html) 说明了这些条件。

### 文件右键菜单

交互以 IntelliJ 的 [Changes 菜单](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/resources/META-INF/VcsActions.xml#L188-L223)及 [Git 文件操作](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/resources/intellij.vcs.git.backend.xml#L160-L176)为准。独立 Diff 使用编辑器标签，和跟随列表选择的预览分开。普通文件历史针对单个文件，按路径和修订版复用符合条件的日志标签。日志文件的 History Up to Here 从所选修订版向前查看。

[停止跟踪](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/actions/GitRemoveFromVcsAction.kt)按仓库处理，保留工作文件，汇总失败的仓库。删除调用 Windows 文件操作，用户确认后才执行。[忽略菜单](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/changes/ignore/actions/IgnoreFileActionGroup.kt)列出选中文件共用的忽略文件，创建根目录忽略文件前确认。[本地排除](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/ignore/actions/GitExcludeActions.kt)按仓库定位文件，写入后打开对应文件。

## Shelf、补丁和 Stash

Shelf 的原动作包括 Shelve、Shelve Silently、保留工作文件的 Save to Shelf、查看补丁、选择整个 Shelf 或部分文件、导入补丁、重命名、删除及恢复。Unshelve 带对话框时可选目标 changelist 和是否移出成功项。Unshelve Silently 使用当前活动列表和保留设置。保留成功项时可以再次恢复。选择移出时，未选中、跳过及失败的补丁留在原 Shelf。按 IntelliJ 的规则，在已恢复或已删除视图中查看和恢复相应条目。Git stash 有自己的创建、查看、Apply、Pop、保留暂存区和冲突流程，仍按 Git stash 处理。[Shelf 与 Stash 官方说明](https://www.jetbrains.com/help/idea/shelving-and-unshelving-changes.html) · [Shelf 恢复源码](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/changes/shelf/ShelveChangesManager.kt#L816)。

恢复补丁时，干净的条目直接应用，冲突项按原顺序进入对应的比较或合并。跳过单项会留下该项。IntelliJ 的补丁处理还会在失败时询问是否撤回，在批次中止时尝试撤回已应用内容。三栏编辑器可以和 Git 合并共用，Shelf 的完成结果由补丁流程记账。每个补丁只保存实际受影响路径的操作前后内容。撤回时逐项检查磁盘内容是否仍为刚写入的版本，跳过被其他程序修改的路径并列出失败项。普通文本补丁无法直接套用时，先用独立临时 index 做三方合并，保留真实 index。IntelliJ 通过 Local History 执行撤回，本项目无需移植其整套本地历史界面。Git 的 `apply --3way` 会涉及 index，并且和 `--reject` 互斥，不能用这两个选项组合代替整个 Shelf。[Git apply 文档](https://github.com/git/git/blob/v2.39.1/Documentation/git-apply.txt#L86) · [补丁单项结果和批次撤回](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/diff/impl/patch/formove/PatchApplier.java#L245)。

[文件与行选择](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitChanges.cpp)按勾选状态和列表归属组合范围。Save to Shelf 直接保留工作文件并写入 Shelf。Git stash 的[创建与恢复窗口](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitStashDialog.cpp)使用真实 stash 记录。应为 Shelf 状态保存可重建的剩余项，再刷新工作树与 changelist。恢复或撤回失败要显示实际完成到的项目，避免后续重试重复应用。

Commit、Shelf 和弹窗共用文件树。选择目录时按叶子文件去重。勾选与当前预览分开处理。逐行比较可切换双栏和统一视图，折叠线只画在当前视图中。部分搁置保存从 HEAD 到勾选内容的补丁。工作区撤回使用从未选内容到实际文件的另一份差异，避免附近的外部修改破坏补丁上下文。构建 `38014255` 的隔离样例验证了外部插行、已暂存内容、目录选择和单文件恢复。[统一视图](<https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/changes/actions/diff/lst/UnifiedLocalChangeListDiffViewer.kt>) · [补丁文件选择](<https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/changes/patch/ApplyPatchDifferentiatedDialog.java>) · [选择与工作区撤回](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitRepository.cpp)。

## Log 与相关 Git 操作

分支弹窗按仓库页所属工作树读取最近切换记录，保留最多 5 个仍存在的本地分支。弹窗和 Log 的分支树共享收藏、目录分组与标签显示。用户修改显示选项后，设置保存在该工作树 Git 管理目录的 `notepad-plus-plus/branches`。构建 `340be02f` 通过 8 组弹窗检查和 18 组相关工作流检查，包含切换、跟踪分支菜单、重启恢复、键盘和鼠标。普通构建使用系统缩放。临时副本 `7f714675` 在 96 DPI 桌面上模拟 144 DPI，已检查 1920 × 1080 浅色窗口的仓库页、分支弹窗、Diff 和 Shelve。未改系统缩放。[分支操作](https://www.jetbrains.com/help/idea/manage-branches.html) · [最近切换来源](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/repo/GitRecentCheckoutBranches.kt) · [弹窗作用范围](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/shared/src/com/intellij/vcs/git/branch/tree/GitBranchesTreeSingleRepoModel.kt)。

Log 可按提交日期或拓扑顺序排列，也可沿第一父提交浏览和隐藏合并提交。路径筛选时，图中的连线可以跨过没修改该文件的提交。比较、合并详情及历史操作保留 Git 原始父提交。折叠只改变显示，翻页仍按已读取的提交数计算。当前分支、本人、合并和未摘取提交可分别高亮。按提交号或引用跳转会展开目标所在的折叠段。构建 `2fdef87c` 的 9 组隔离检查覆盖明暗主题、跨页折叠、长连线双向跳转、组合筛选、提交提示和多选说明。样例包含 1,320 个连续提交。另有 6 组仓库工作流回归通过。[排序动作](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/VcsLogGraphOptionsChooserGroup.java) · [父提交筛选](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/ParentFilterModel.kt) · [Git 历史与路径筛选](https://git-scm.com/docs/git-log)。

[日志筛选器](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitLogFilterPopup.h)在按钮下方展开。User 支持 `me`、键入查找作者和多选。Date 提供最近 24 小时、最近 7 天及自选起止日期。Paths 支持逐行输入路径和按目录树勾选。Branch 的输入框接受多个分支或一个范围，范围两端可分别补全。多值编辑用 Ctrl+Enter 提交，Esc 或点到外面取消。按 Delete 或点击清除图标只重置当前筛选器。当前仓库标签分别保留最近 10 组用户、路径及分支选择，不写入配置。自选日期和从目录树选择路径保留专门的选择窗口。提交号、分支和标签跳转在日志列表内居中，Git 在后台解析输入，关闭浮层会取消查询。[用户](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/UserFilterPopupComponent.java#L48-L78) · [日期](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/DateFilterPopupComponent.java#L53-L110) · [路径](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/StructureFilterPopupComponent.java#L197-L222) · [多值输入](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/MultilinePopupBuilder.java#L61-L98) · [跳转](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/actions/GoToHashOrRefPopup.java#L68-L134)

日志的 Branch 筛选把最近选择、本地分支和每个远程仓库放进各自的子菜单。HEAD 和收藏分支也列在第一层，有多项收藏时可一次选中。星标与分支树共用收藏设置，点名称才筛选日志。可以悬停、单击、按 → 或 Enter 展开，用 ← 或 Esc 返回。输入文字后按组列出匹配项。最近选择保留完整引用，避免同名标签改变筛选目标。分支补全不列标签，跳转仍可搜标签。User 和 Paths 的最近选择直接显示在 Recent 标题下。工作树创建窗口按本地、远程、标签排序并共用一个列表，推拉窗口按已选远程列出分支。[分支分组](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/log/GitRefManager.kt#L48-L91) · [最近与收藏](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/BranchPopupBuilder.java#L77-L110) · [跨组查找](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/BranchLogSpeedSearchPopup.java#L40-L73) · [星标](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/BranchFilterPopupComponent.java#L192-L218) · [最近选择](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/MultipleValueFilterPopupComponent.java#L64-L76) · [工作树起点](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/workingTrees/dialog/GitWorkingTreeDialog.kt#L401-L419)

同一个 Git 标签可显示多个工作树。只读项目已有的 `.idea/vcs.xml` 中的 Git 映射。默认映射还读取 `.idea/modules.xml` 所列模块的内容目录。支持项目外和嵌套的仓库，按实际目录去重，不递归收集磁盘上的其他项目。分支工具栏的 Branch Options → Git Repositories 可手动添加、移除或恢复项目映射。手动调整按项目记录在 Git 管理目录下的 `notepad-plus-plus/repositories`，不改 IDE 文件。移除只影响该项目显示的仓库。

改动按列表和仓库分组，多仓库页默认不勾选文件。分支树按 Local、Remote、Tags 分组，每组再按仓库列出内容。日志在各仓库内部保留 Git 返回的顺序，按提交时间合并各自的下一条记录。Paths 可以选择整个仓库，按住 Ctrl 单击可只看该仓库。提交图、文件、Diff 和勾选均区分来源。一次提交可以选多个仓库，每个仓库生成自己的提交。部分失败时列出各仓库结果，保留成功的提交和未完成的说明。全部成功后，Commit and Push 依次打开各仓库的推送确认。

[默认映射](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/impl/ModuleDefaultVcsRootPolicy.kt) · [模块目录](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/jps/model-serialization/src/org/jetbrains/jps/model/serialization/PathMacroUtil.java#L36-L52) · [仓库筛选](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/StructureFilterPopupComponent.java#L196-L222) · [按仓库提交](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/checkin/GitCheckinEnvironment.kt#L221-L244)

在 Paths 里点仓库名或勾选框会立即更新日志，菜单保留焦点、当前位置和勾选状态。按 Esc 或点击菜单外部时收起，已选仓库继续生效。未输入搜索文字时，空格切换勾选，按 ← 取消，按 → 勾选。选择最近用过的路径或打开路径编辑器会收起菜单。

日志、分支、文件、提交、Shelf、Diff 和 Pull 的设置菜单允许连续切换开关。每次切换后重新计算勾选和可用状态。例如，选中 Pull 的 `--rebase` 后，与它冲突的选项会在原菜单内变灰。选择比较视图、空白处理方式或执行命令时收起菜单。

[仓库开关](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/StructureFilterPopupComponent.java#L312-L374) · [路径历史](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/filter/StructureFilterPopupComponent.java#L460-L470) · [菜单和方向键](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/platform-impl/src/com/intellij/ui/popup/PopupFactoryImpl.java#L375-L439) · [拉取选项](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/merge/dialog/GitOptionsPopupBuilder.kt#L41-L65)

Update Project 读取项目中各仓库当前分支的上游，范围不受日志筛选和当前选中行影响。确认窗口列出每个仓库的更新目标，分离 HEAD、无提交或无上游的仓库会标明原因。多仓库更新仅提供合并和变基。更新前检查工作区并取得各上游的提交，再逐仓库应用。获取远端失败时，已经取得的远程跟踪引用可能变化，本地分支尚未移动。应用阶段若中止，已完成的仓库保留结果，提示中列出完成和停止的位置。分支菜单里的 Update、Checkout and Update 和推送被拒后的更新仍限定在选定仓库。

Git Branches 输入搜索词时，结果按仓库分组。悬停只显示命令，收藏直接保存在结果所属的仓库。跳转先查当前可见的仓库，再查被筛选隐藏的仓库。目标存在但被过滤时，页内通知可以清除筛选重新定位，或在同一 Git 页里开一个无筛选的日志标签。日志标签各自记住筛选和定位的提交，共用项目、工作区和提交草稿。切回标签时重新读取对应的日志。找不到引用时收起输入框，在日志内提示，保留现有筛选和选择。

[更新预检及抓取](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/update/GitUpdateProcess.java#L143-L164) · [无上游和分离 HEAD](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/update/GitUpdateProcess.java#L377-L435) · [重置限于单仓库](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/update/GitUpdateOptionsDialog.kt#L24-L30) · [交互对照及复测](intellij-interaction-audit.md)

构建 `d61e630a` 的 5 组隔离窗口检查覆盖了作者候选和多选、日期预设及自选日历、组合条件单独清除、含空格的路径和多行路径、勾选目录、分支范围补全、多分支筛选、候选和短提交号跳转、无效输入取消及浮层打开时的原生 Ctrl+W。检查依据包括实际焦点、Git 查询参数和选中提交的详情。样例工作文件、HEAD 和暂存区保持不变。

在 Log 搜索框输入文字时只更新提示。回车或离开搜索框时提交变化。Git 按所选顺序筛选一次，后续各页用 [`--no-walk=unsorted`](https://git-scm.com/docs/git-log) 按匹配顺序取提交详情。没有结果时省去父子关系和分支标记查询。[进程输出](../../../src/notepad-plus-plus/PowerEditor/src/MISC/Process/CapturedProcess.cpp)的标准输出和错误流分别连续读取，取消检查间隔不再影响每批数据的传输。

隔离仓库包含 12,000 条连续提交，另有分支和合并。按回车到旧详情清空并替换列表的时间，构建 `93032fcd` 在大量匹配、13 条匹配和无结果时分别为 16.19、11.67、4.13 秒。构建 `1ab72e3c` 两次测得 0.99–1.25、0.74–0.76、0.25–0.37 秒。窗口每 40 毫秒采样一次。第 500 条与第 501 条顺序连续，翻页没有再次筛选。连续提交两次查询时显示后一次结果。

[提交图](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitGraphCell.h)共用绘制和点击坐标。鼠标先判断节点，再判断实际线段和箭头。可操作位置显示手形，连续提交区段和手动折叠的虚线可切换折叠状态，长线箭头提示并跳到另一端。空白处保留普通行选择。参考 [IntelliJ 指针处理](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/table/GraphCommitCellController.java#L58-L136)、[选中描边](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/paint/SimpleGraphCellPainter.kt#L36-L77)和[折叠交互](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/graph/src/com/intellij/vcs/log/graph/collapsing/CollapsedActionManager.java#L151-L275)。构建 `1ab72e3c` 在隔离桌面通过窗口消息验证了手形切换、节点和连线折叠、虚线展开、长线双向跳转及路径筛选后的左右键导航。绘制调用记录显示浅色主题使用黑色描边，深色主题使用白色描边，空白处没有描边。隔离桌面没有物理鼠标，未测量显示器上的连续移动效果。

保留分支和标签树、提交图、分支／作者／日期／路径／文本及提交号搜索、Regex 和大小写选项、提交说明与变更文件。按原动作支持在提交间导航、查看完整提交与父提交、打开源文件、比较历史与工作文件、查看受筛选影响的文件。合并提交保留综合结果与 Show Changes to Parents。选多个提交时，源码合并所选提交的文件变化。比较两次提交是独立操作，不能把任意多选视为一个提交范围。[所选提交的文件列表](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/frame/VcsLogAsyncChangesTreeModel.kt#L186) · [多选变更的合并](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/util/VcsLogUtil.java#L272) · [Log 官方说明](https://www.jetbrains.com/help/idea/log-tab.html)。

分支、标签和历史操作放在相应对象的菜单。分支创建、切换、对比、合并与 rebase，提交菜单中的 cherry-pick、revert、reset 和历史编辑，以及普通 Fetch、Pull、Push，各自沿用 IntelliJ 的可用条件和确认流程。当前分支、进行中的操作、工作树修改以及远程拒绝都影响后续流程。操作状态取自 Git，多个仓库的读取独立，写入同一个工作树或共享引用时遵守 Git 的锁与实际状态。一个命令报错后应核对 HEAD、暂存区和工作文件，再决定显示何种结果。[分支操作](https://www.jetbrains.com/help/idea/manage-branches.html) · [Merge、Rebase 和 Cherry-pick](https://www.jetbrains.com/help/idea/apply-changes-from-one-branch-to-another.html) · [编辑历史](https://www.jetbrains.com/help/idea/edit-project-history.html) · [同步远程](https://www.jetbrains.com/help/idea/sync-with-a-remote-repository.html)。

[分支菜单](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/ui/branch/dashboard/BranchesDashboardActions.kt#L71-L119) 根据当前选择区分单个引用、两个分支和多选。双向比较标签共用仓库状态，两个方向分别显示提交、筛选和文件详情。与工作树比较时可交换左右位置。工作文件保留原文档和撤销记录，方向改变后仍只编辑工作文件。[Get from Branch](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/util/GitLocalCommitCompareInfo.java#L48-L94) 经确认后按所选文件同时恢复工作树和暂存版本，遇到改名按两个路径处理。

[工作树操作](https://www.jetbrains.com/help/idea/use-git-worktrees.html) 由 [Git worktree](https://git-scm.com/docs/git-worktree) 管理。关联目录复用对应的原生标签。更新选中分支时，未检出的分支按远端分组抓取，其他工作树中的分支先复核当前分支，再在相应目录做快进更新。隔离样例已覆盖新建、打开、锁定和解锁。删除和清理操作仅做源码审查。

成本中等至高。列表和文件详情能从 Git 读取。提交图在筛选后还要维持可见父子关系，并区分用于绘图的连线和用于比较的真实父提交。浏览可分批读取、取消过期查询并只绘制可见行。理顺所有 Git 写操作的确认、冲突和恢复，比新增列表控件费工。

历史编辑按 Git 对象中的父提交核对范围，日志筛选可能隐藏父子关系。按 IntelliJ 默认设置检查远程 main 和 master 上的提交。Undo Commit 使用 `git reset --soft` 并恢复说明。重排和合并使用 Git 交互式变基，由自绘窗口生成操作顺序。说明通过 Git 对象传递，命令中只有经过校验的对象 ID。临时保存工作时使用 `git stash pop --index` 恢复暂存状态，先确认栈顶仍是这次保存的条目。Git 2.39.1 在样例中使用 `--autostash` 未保留同一路径已暂存与未暂存内容的分界。[撤销提交](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/reset/GitUncommitAction.java#L105-L124)、[默认分支保护](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/config/GitSharedSettings.java#L34-L36)、[Git rebase](https://git-scm.com/docs/git-rebase) 和 [Git stash](https://git-scm.com/docs/git-stash) 提供了相关行为依据。

普通推送、提交后推送和日志中的推送统一读取本地分支的推送目标和上游。先按显式映射选分支，再取跟踪分支。推送确认期间本地分支移动需重新预览。强制推送使用带预期远端提交的 `--force-with-lease`，禁止对默认受保护的 main 和 master 强推。推送被拒时仅对当前分支的上游落后提供更新和重试，钩子拒绝保留错误。选取不连续的提交推送时，先在独立的临时索引上按父提交顺序应用，保留原作者和说明，再让用户确认。参见 [IntelliJ 的推送目标选择](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/push/GitPushSupport.java#L97-L136) 和 [Git push](https://git-scm.com/docs/git-push)。

Pull 允许选择远端和选项。更新项目针对跟踪分支，提供合并、变基和二次确认的重置。Windows Git 2.39.1 的样例显示 `git reset --keep` 会重置无关路径的暂存状态，`git switch -C` 在保留该路径工作文件和暂存版本的同时更新当前分支。普通更新遇到冲突时，先保留本次保存的 stash，待操作结束或中止再恢复。参见 [IntelliJ 更新选项](https://www.jetbrains.com/help/idea/sync-with-a-remote-repository.html) 和 [Git switch](https://git-scm.com/docs/git-switch)。

## Diff、编辑和 Merge

提交比较只用一列勾选框。整块全选或全不选时，框在右侧的块首。鼠标移入图标栏才显示单行框，回退箭头占用的行例外。部分选择时显示可以勾选的增删行，隐藏整块框和回退箭头。双栏中旧行对应删除，新行对应添加。统一视图按工作副本行号放置整块框。弹窗用相同的显示规则，点击空白处保留当前选择。

Rebased `261.26222.SNAPSHOT` 的双栏窗口中，悬停在左侧回退箭头、行号和正文时，勾选框保持不变。移到同一片段第二行的左右图标栏时，仅当前侧出现单行框。该版本的 `LocalTrackerDiffUtil.hasIconHighlighters` 检查当前编辑器这一行已有的图标。[上游实现](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/changes/actions/diff/lst/LocalTrackerDiffUtil.kt#L429-L449)只检查勾选框，图标冲突按本机 Rebased 的行为处理。

历史、暂存、统一 Diff、逐行选择和三栏合并用 Notepad++ 的 ScintillaEditView。历史文本只用对应版本的文件名识别语言，不以这个路径注册可保存的文件。工作副本保留原文档的语言和编辑状态。颜色、光标、选区和常用显示设置取自宿主，Git 保留差异标记、边栏、折叠和滚动条。搜索、提交说明等输入框共用宿主的光标与选区设置，按键仍交给相应的 Git 操作。

Diff 文本沿用 Scintilla 绘制。比较视图用 `WM_PRINTCLIENT` 将文字和选区画入宿主 `BufferedPaint`，在同一块缓冲区叠加行底色、词级高亮、勾选框和折叠线。普通文件标签共享文档时不带这些高亮。悬停只更新图标单元格，单独改变选区不会刷新两栏间的连接带。连接带的曲边用 GDI+ 抗锯齿，水平边按整像素填充。

开启同步滚动时，滚轮、滚动条、键盘和拖选产生的滚动在绘制前更新对应栏。比较页用 WS_EX_COMPOSITED 一起呈现各栏与中间连线。差异还在计算时，先按显示行数一起移动。计算结束后，按最后滚动的一栏定位对应的文档行。收到绘制通知时检查首行是否已经处理过，避免另一栏反向拉动。两侧底色和中间连线按有序改动块查找可见范围，保留跨过画面的长连线。

Git 工作区的命令菜单依赖打开时的仓库和选中行。右键选择新分支会触发日志查询，命令菜单显示时暂存查询结果，关闭后再更新列表。允许连续勾选的设置菜单保持即时刷新。

构建 `60ce405c` 的隔离样例在双栏和统一视图中验证了整块切换、取消一行、恢复整块及箭头所在旧行的空白位置。取消一行后，三行替换显示六个增删行勾选框，只有点击的旧行未选。默认绘制与 DirectWrite 下，拖选再滚回原位的可见选区图像一致，样例仓库的 HEAD 与暂存内容未变。与 `aa80996d` 的同一浅色样例相比，正文悬停引起的勾选单元格重画从 10 次降至 0 次，拖选时连接带重画从 4 次降至 0 次。新增块曲线的同一区域从 2 种颜色变为 31 种。记录来自程序绘制调用和窗口截图，未采集显示器逐帧输出。

比较页以入口决定内容和可用动作。历史到历史是只读，工作文件按对应入口的可编辑状态接入编辑器，暂存比较的应用动作更新 index。保留双栏／统一视图、字词／行高亮、空白比较选项、折叠未变更段落、滚动同步、查找、复制、导航以及替换、追加和撤销。涉及识别语言结构的比较选项按范围排除。二进制文件沿用二进制受限比较或选版本流程。可编辑 Diff 与普通标签使用同一份工作文档和撤销记录。切换、关闭和保存时，要涵盖只从 Diff 打开的工作文件。[Diff 官方说明](https://www.jetbrains.com/help/idea/differences-viewer.html) · [双栏比较操作](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/diff-impl/src/com/intellij/diff/tools/simple/SimpleDiffViewer.java#L699) · [Scintilla 文档共享](https://www.scintilla.org/ScintillaDoc.html#DocumentInterface)。

原编辑器式预览有自己的标签标识。选择变化时可更新已有预览，显式 Show Diff 在该模式下也可以激活同一个标签。其他 Show Diff 入口构造有序比较链。前后一个文件与前后一个改动块是不同命令。Esc 在相应的预览流程中关闭预览并把焦点交还文件树。Commit 的文件选择和提交说明属于仓库页。更换查看的文件或关掉预览不会丢弃它们。[预览标签与焦点](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/diff-impl/src/com/intellij/openapi/vcs/changes/EditorTabDiffPreview.kt#L55) · [Log 的焦点返回](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/frame/VcsLogEditorDiffPreview.kt#L28) · [显式多文件比较](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/changes/actions/diff/ShowDiffAction.java#L107)。

双击冲突文件直接进入三栏，打开冲突组则保留分组、多选和待复查的结果。合并草稿的比较只用内存中的版本。关闭冲突列表时可保存已完成文件，有未完成的编辑则先询问。提交整组结果前检查 HEAD、操作、Git 的未合并记录和磁盘内容，暂存区一次更新。在合并等操作仍进行时，可对有 Git 撤回记录的文件重新打开冲突。样例的工作文件、暂存区、外部变化与取消行为由 `review_conflicts.py` 在隔离目录核对。删除确认路径仅做代码审查。[直接合并](<https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/merge/GitChangesViewNodeAction.kt#L41>) · [分组和完成条件](<https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/merge/flow/IterativeMergeFlowDelegate.kt#L289>) · [撤回记录](https://git-scm.com/docs/git-ls-files#Documentation/git-ls-files.txt---resolve-undo) · [合并实现](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitMergeDialog.cpp)。

合并窗口左右的 Show Details 可按当前文件筛选来源提交，打开文件比较后仍回到原草稿。已解决的文件要撤回时，Git 先在独立目录和暂存区副本里重建冲突。提交修改前逐项检查工作文件和原始冲突记录。只有先前写入的内容仍一致时才回退，保留其他程序在操作过程中写入的内容。[来源及筛选](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/merge/GitDefaultMergeDialogCustomizer.kt#L403) · [重建冲突](https://git-scm.com/docs/git-restore) · [指定工作目录](https://git-scm.com/docs/git)。

Git 冲突先在冲突列表中选择文件或接受整侧。三栏合并左右是输入，中间是可编辑结果。Git 通过 index 的未合并阶段提供共同基准和两侧内容。UI 标签使用实际来源，rebase 等操作按原映射调整两侧。保留逐块接受、忽略、应用无冲突改动、手动编辑和撤销。应用时执行未解决项确认，再保存并标记文件已解决。关闭或取消按来源执行放弃、保留和返回规则。标记 Git 冲突已解决由这一操作的回调执行。rebase 是否继续由启动该操作的流程决定，例如 IntelliJ 自己启动的 rebase 在冲突全解决后会从中断点继续。二进制和删除冲突按可用版本处理。[三栏的应用和取消](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/diff-impl/src/com/intellij/diff/merge/MergeThreesideViewer.java#L326) · [冲突列表的保存回调](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/src/com/intellij/openapi/vcs/merge/MultipleFileMergeDialog.kt#L499) · [Git 两侧版本映射](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/merge/GitMergeUtil.java#L105) · [Rebase 冲突后继续](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/plugins/git4idea/backend/src/rebase/GitRebaseProcess.java#L317)。

成本最高。双栏、统一视图、部分提交和三方合并都依赖稳定的文本区域对应关系。还要同时协调文件编码和换行、后台重算、撤销及未应用结果。只要两个界面能分别写盘，就可能覆盖另一个界面尚未保存的编辑，所以文档所有权与保存规则要先设计清楚。

## 快捷键

Git 快捷键由 Notepad++ 原生管理。在“设置 → 管理快捷键 → 插件命令”中筛选 `Git Workspace`，就能为每条命令设置、修改或清除一组按键。“插件 → IntelliJ Git → Open Folder...” 和 Git 快捷键由独立的 GitWorkspace.dll 注册。改动由 Notepad++ 写入当前配置目录的 [shortcuts.xml](https://github.com/notepad-plus-plus/npp-usermanual/blob/master/content/docs/config-files.md)。Git 不再加载、生成或复制 `git-keymap.xml`，也不导入其他程序的键表。

[命令表](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitKeymap.h)用固定的 `internalID` 对应原生 `PluginCommand`。已经分配的编号保持不变。“打开文件夹”可全局使用。其余 Git 命令只在对应页面和对话框里处理，避免抢用普通编辑器的按键。编辑框先处理文字输入和常用编辑键，列表先处理选中项，再由所在页面处理其他适用命令。模态窗口独立处理输入。

关闭、切换标签、保存、全部保存由 Notepad++ 原生命令控制。默认 Ctrl+W 关闭当前标签，Ctrl+PageUp 和 Ctrl+PageDown 切换标签。Ctrl+Shift+Tab 由宿主切换文档，比较窗格的切换可在 `Diff - Switch Pane` 单独设键。日志里的“跳到提交、分支或标签”可用原生查找键和单独的 Git 跳转键，默认分别是 Ctrl+F 和 Alt+F3。

在工作区用 Ctrl+K 打开提交，Ctrl+Enter 提交选中改动，Ctrl+Shift+K 推送，Ctrl+Alt+K 提交并推送，Ctrl+T 更新项目。Ctrl+D 在文件列表打开比较，在普通文件里仍执行原生编辑命令。F7 和 Shift+F7 在差异间移动。暂存区的 Ctrl+Alt+Z 取消暂存，丢弃未暂存修改默认不设键。

构建 `f2fa1808` 在隔离桌面通过 14 组检查。已在原生管理器把“下一处差异”从 F7 改成 F8，并清除“上一处差异”。当前比较页立即生效，重新启动后也保留了两项修改。普通文件、日志、比较、内嵌预览、提交和模态对话框使用同一构建验证。发起提交后需要等提交窗口关闭、主窗口可用再结束样例，仓库的提交号会先于界面更新。

网络检查用 [Git HTTP 后端](https://git-scm.com/docs/git-http-backend) 在本机回环地址提供临时仓库。已核对抓取、拉取、更新、推送和提交后推送的提交号与本地状态。服务返回 503 时能显示错误并继续操作。推送被拒后取消会保留双方原提交，选择变基后重试则保留两边的改动。未接触真实远端或日常凭据。

## 宿主与运行开销

[文档页定位](../../../src/notepad-plus-plus/PowerEditor/src/ScintillaComponent/DocTabView.cpp)在显示 Git 页时将它放在同一主窗口的标签控件上方，调整尺寸时保持窗口顺序。标签控件覆盖整个文档区。仅确认子控件存在、可见或能接收直接发给它的按键，不能证明用户能看到和点击它。隔离桌面上，构建 `f2fa1808` 的整窗是空白的，六处点击位置都落在标签控件。构建 `33d192b1` 的明暗主题均能显示并命中工作区控件，切换仓库、比较页和普通文件后返回以及调整窗口大小也通过了检查。

在 PowerEditor/visual.net 中构建 notepadPlus.sln 的 Release x64 配置，会在 bin64/portable 生成主程序和 `plugins/GitWorkspace/GitWorkspace.dll`。首次使用需同时更新这两个文件。页面接口版本兼容时，单独构建 GitWorkspace.vcxproj 就能更新 DLL。请关闭程序再替换文件。官方原版缺少这套页面接口。

Git 页用 C++ 接入宿主主题、Scintilla 和 Git for Windows。Win32 提供窗口承载、绘图和输入消息。基线的标签项存储 `Buffer*`，保存、关闭、插件通知和会话都从这个标识取得文档。定制版通过 DocumentPageApi.h 提供通用页面接口，保留有效的 Buffer 标识，由宿主管理标签、焦点和文件生命周期。插件通过接口使用编辑器和快捷键，负责仓库模型、页面复用规则及其会话数据的解析。插件缺失时，宿主保留未打开的 Page 记录。用现有 Scintilla 文档共享工作文件，历史内容与未应用的合并结果使用独立文档。普通会话项应继续按公开版能读取的文件格式保存。仓库页和预览身份属于额外信息，恢复失败时仍应保留对未保存文件及备份的访问。[Notepad++ 基线标签代码](https://github.com/ZHLONG321/notepad-plus-plus/blob/v8.1.4-fast.1/src/notepad-plus-plus/PowerEditor/src/ScintillaComponent/DocTabView.cpp) · [插件通信接口](https://npp-user-manual.org/docs/plugin-communication/)。

[Git 控件](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitControls.h)负责列表、树、按钮和菜单的输入与绘制。[GitDrawing.cpp](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitDrawing.cpp)用 GDI+ 绘制图标、提交图和差异连线。直接使用 [IntelliJ Community New UI 图标](https://github.com/JetBrains/intellij-community/tree/679d365c02e93867ed07eab503353a4ef41b642a/platform/icons/src/expui)、分支图标、文件类型及勾选框。原始 SVG 已转换为 [矢量路径和颜色](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitIconData.inc)，其中列出了相应源文件。程序根据宿主的明暗模式和 DPI 选择配色并缩放。按钮和菜单分别保存名称与图标，避免依赖符号字体。[来源和许可](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/IntelliJIcons.LICENSE.txt)随便携程序提供。搜索输入、提交说明和 Diff 文本由 Scintilla 提供编辑、选择、输入法及撤销。

[文件树](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitTree.h)按 Rebased 的紧凑提交面板排列。100% 缩放时每行 22 像素，每层缩进 19 像素，树的勾选框宽 16 像素，Diff 边栏用独立的 14 像素图标。展开箭头和勾选框的点击范围都从当前行的深度和边框位置计算。连续的单子目录合并显示，遇到分叉或同级文件就停止。分组和实际文件仍单独保留。活动变更列表用粗体，文件数用次要文字颜色，空间不足时优先显示名称。行选中和悬停颜色取自 [Islands 主题](https://github.com/JetBrains/intellij-community/tree/679d365c02e93867ed07eab503353a4ef41b642a/platform/platform-resources/src/themes/islands)。

构建 `93032fcd` 在 100% 缩放的隔离桌面上使用同一份程序验证明暗主题。样例中的 `src/deep/sub` 显示为一行，取消一个文件后上级显示部分选中，再次勾选和重新分组后恢复原图。双击文件或点击提交工具栏的 Show Diff 都能打开比较页。双栏加载完成后，两处修改均显示行高亮、方向箭头和右栏的勾选框。样例的 HEAD 和暂存内容没有变化。

列表由共用的 `Rows` 记录鼠标所在行，选中行保留选中颜色。目录、文件、分支和日志采用同一规则，鼠标停留在带引用的日志行时显示引用提示。参考 [IntelliJ 树控件](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/ui.tree/src/com/intellij/ui/tree/ui/DefaultTreeUI.java#L124)和[提交日志](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-log/impl/src/com/intellij/vcs/log/ui/table/VcsLogGraphTable.java#L816)。

[Windows 双击消息](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-lbuttondblclk)用双击消息表示第二次按下。[IntelliJ 提交树](https://github.com/JetBrains/intellij-community/blob/679d365c02e93867ed07eab503353a4ef41b642a/platform/vcs-impl/shared/src/com/intellij/openapi/vcs/changes/ui/ChangesTree.java#L280)将复选框点击独立处理。构建 `a5483bbc` 的第二次按下会收起目录，或打开已选文件的比较页。共用列表现核对两次按下时的行和复选框区域，重建列表、滚动换行或失去焦点会清除这次点击记录。折叠和展开按节点恢复选中项、光标与范围起点。清空提交详情时一并取消该次读取。构建 `b71f79bd` 在隔离桌面按同一组鼠标消息验证了目录和文件的连续勾选、按名称双击、Enter 打开比较页及主题切换。

构建 `33d192b1` 的闪退转储显示，刷新深色模式时，提交详情滚动条在字体重建期间调用 `SCI_WRAPCOUNT`，触发末行排版。滚动条现按随附 Scintilla 的显示行映射读取末行之后的位置，只在绘制和实际滚动时查询范围。构建 `a5483bbc` 在独立桌面上用三级目录验证了勾选、取消、展开、折叠、选中和四次主题切换，提交详情仍能读取，样例仓库的 HEAD 和暂存内容不变。调试器观察到目录、文件、分支和日志的悬停行随鼠标消息进入和清除。隔离桌面没有实际指针，系统立即发送离开消息，未验证停留时的屏幕颜色。

开销主要从启动路径和使用路径两处控制。普通启动时不初始化仓库服务。打开 Git 标签后按需读取，后台计算图和 Diff，避免同一仓库为每个标签各起一套运行环境。可见区域按需绘制，隐藏页不重复重绘。查询结果和当前选择绑定，页面关闭后丢弃过期结果。发布构建需要后续用实际冷启动、首个仓库打开和多个仓库标签观察速度与内存，当前评估来自源码。

从宿主接口、Git 读写命令和文本编辑控件看，以上流程可以用原生标签实现。难点集中在修改数据的流程与普通文件兼容。

## DESKTOP 仓库标签与多文件比较

### Git 工作区的自动刷新

仅在宿主处于前台、没有最小化且当前选中 Git 标签时工作。切换普通标签或失焦时撤销自动查询并释放监听，重新激活时先挂接目录通知再在后台核对仓库状态和引用。手动刷新和 Git 操作完成后的刷新不等待 3 秒检查间隔。

每 3 秒检查各仓库的 Windows 目录变化信号。没有信号、保存通知或待处理的变更时不启动 Git。工作树只需知道有变化，不逐条收集文件名。Git 目录与共享引用另行监听，兼顾 worktree。普通工作树变化只查询对应仓库的文件状态。提交、分支、引用或合并状态发生变化时再重读工作区和历史。目录监听异常在状态栏显示，仍可手动刷新。

菜单和弹窗打开、鼠标拖动时推迟应用结果。按仓库路径识别查询来源，后台读取时若勾选或分组发生变化，则丢弃旧结果并重新核对。Changes 按分组、仓库和文件树路径恢复选中项、折叠目录和滚动位置。文件状态及部分提交选区没有改变时保留原树。未写盘的编辑仍由 Notepad++ 文档管理，自动查询不主动保存。

[目录通知和树状态恢复](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitAutoRefresh.h) · [工作区](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitWorkspacePage.cpp) · [Git 状态查询](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitRepository.cpp)

### 标签菜单与项目映射

Git、分支比较和 Diff 标签复用 Notepad++ 的标签右键菜单。Git 用当前视图正在操作的仓库根目录，Diff 用当前工作文件或所比较文件的父目录。在弹出菜单和执行命令时分别取目录，目录不存在时不启动外部程序。重命名、删除、另存为、重新加载、打印、只读切换和移到新实例等文件命令不能作用于这些页面。工作文件仍由原文档负责保存。

分支选择器收到标题的第二次按下时就关闭，松开按键不再触发打开。点击窗口标题栏、其他视图或页面空白处也关闭。菜单本身和子菜单仍处理各自的输入。

仓库页沿用 Notepad++ 的原生标签。打开目录时由 Git 解析实际工作树根目录。同一工作树从子目录打开时复用已有标签，多工作树各自维护历史和选择。 [仓库查询](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitRepository.cpp) · [宿主入口](../../../src/notepad-plus-plus/PowerEditor/src/NppDocumentPage.cpp)。

在一个提交的 Changed Files 列表多选，Show Diff 创建一张原生标签，并从选中的焦点文件开始查看。Previous File 和 Next File 在这组文件间移动，切换时放弃未完成的旧读取。默认的 F7／Shift+F7 用于差异块，Alt+Shift+方向键用于文件导航。原生快捷键管理器可以清除这些绑定。关闭当前比较时，发起的仓库仍打开就返回对应列表。 [仓库 Diff 入口](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitWorkspacePage.cpp) · [Diff 标签](../../../src/notepad-plus-plus/PowerEditor/src/GitWorkspace/GitDiffPage.cpp)。

工作文件从 Commit 列表打开后，未编辑的文件可复用右侧编辑器。带有未保存内容、撤销或重做记录的文档仍挂在自己的编辑器上，供宿主备份。双栏比较中，点击分隔线箭头会替换所选块。按住 Ctrl 点击修改块的箭头可把左侧内容追加到右侧。两种操作都可以一次撤销。统一视图也支持这两种操作。它把旧版本的删除行标成只读，将其余编辑映射到原工作文档。保存和撤销都由原文档处理。

暂存比较按每个文件的版本决定使用三栏或双栏。三栏共用同一次 index 查询，左侧比较读取 Git 原始内容，右侧比较按工作树规则处理。会话保留 Diff 的比较文件、暂存模式与当前项。文件恢复仍接受单文件 Diff 的旧格式。页面未能打开时，从会话的普通文件条目恢复备份和编码。插件的会话文件列表只返回文件路径。 [会话解析](../../../src/notepad-plus-plus/PowerEditor/src/Parameters.cpp) · [会话恢复](../../../src/notepad-plus-plus/PowerEditor/src/NppIO.cpp) · [插件接口](../../../src/notepad-plus-plus/PowerEditor/src/NppBigSwitch.cpp)。

开发版的后台检查使用两个样例仓库，覆盖深色和浅色主题下的多文件比较。指定 `-settingsDir` 后，快捷键和会话随 Notepad++ 的设置目录加载。
