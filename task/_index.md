<!-- task:version:2 -->

# 项目任务

<!-- task:index:start -->
| task | priority | count | score | progress |
| --- | --- | --- | --- | --- |
| [20261208-git-workspace](<20261208-git-workspace/>) | 2 | 14 | 11.25/14; paused=0; impossible=0 | 本机 Release x64 便携版的唯一入口是 `src/notepad-plus-plus/PowerEditor/bin64/portable/notepad++.exe`。构建 `83f14132` 已实测 Git 与 Diff 的语言格式设置、主题预览和取消，以及用箭头和快捷键切换文件时的标签与窗口标题。构建 `a7a9df7e` 在 Git 标签激活时按仓库检查变化，失焦停用，重新激活时补查。构建 `1c09f311` 接入宿主代码编辑器、双栏同步绘制、分支标题收起和标签目录命令。构建 `dcedd2ab` 加入 Changes、日志文件和 Diff 的常用右键操作，交互验证见任务内的对照记录。构建 `f0110076` 已验证最大化、还原和切换普通文件标签。构建 `7122b687` 已验证双栏 Diff 在计算期间与完成后同步滚动，分支右键菜单在查询结束后保持可用，关闭后显示筛选结果。构建 `3986d4e7` 已修复项目更新范围、跨仓库分支搜索、跳转到被筛选的提交和找不到引用时的提示。隔离仓库已验证三仓库合并与变基、跳过无上游及分离 HEAD、远端不可用时保护本地分支、单分支更新与日志标签切换。构建 `21af869f` 已验证分仓提交、本机远端推送、跨仓库 Diff 和菜单连续勾选。未在实际项目执行 Git 更新、提交或推送，外部认证未验证，低频菜单暂缓。 |
<!-- task:index:end -->

<!-- task:refs:start -->
| ref | description |
| --- | --- |
| [运行说明](../ref/notepad-startup-analysis/README.md) | 构建与优化版运行方法。 |
<!-- task:refs:end -->
