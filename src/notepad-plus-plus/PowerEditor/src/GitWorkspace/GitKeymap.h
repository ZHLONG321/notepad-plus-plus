// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "PluginHost.h"
#include "menuCmdID.h"
#include "Scintilla.h"
#include <algorithm>
#include <commctrl.h>
#include <iterator>
#include <map>
#include <sstream>
#include <cwctype>
#include <stdexcept>
#include <vector>

namespace GitWorkspace
{
	// The numeric values are persistent PluginCommand internalIDs in shortcuts.xml.
	// Never renumber or reuse them. The editor commands at the end keep their own bindings.
	enum class GitCommand : unsigned short
	{
		None = 0,
		OpenCommit = 1,
		CommitAndPush = 2,
		CommitOptions = 3,
		Push = 4,
		Unshelve = 5,
		UnshelveSilently = 6,
		UpdateProject = 7,
		Branches = 8,
		QuickActions = 9,
		ThreeWayDiff = 10,
		ShowDiff = 12,
		NextDifference = 13,
		PreviousDifference = 14,
		NextFile = 15,
		PreviousFile = 16,
		SwitchPane = 17,
		ApplyLeft = 18,
		ApplyRight = 19,
		AppendLeft = 20,
		AppendRight = 21,
		IgnoreLeft = 22,
		IgnoreRight = 23,
		ResolveBlock = 24,
		ResolveSimple = 25,
		CompareBaseLeft = 26,
		CompareBaseRight = 27,
		CompareBaseResult = 28,
		Refresh = 31,
		GroupFiles = 32,
		FocusLogFilter = 35,
		ParentCommit = 36,
		ChildCommit = 37,
		Rollback = 44,
		MoveChanges = 45,
		Shelve = 46,
		ShelveSilently = 47,
		SaveToShelf = 48,
		AddFiles = 49,
		CommitFiles = 50,
		ToggleBlock = 51,
		IncludeLines = 52,
		ExcludeLines = 53,
		MoveLines = 54,
		CreatePatch = 55,
		DefaultList = 56,
		NewList = 57,
		RenameList = 58,
		RemoveList = 59,
		CopyPatch = 60,
		ExportPatch = 61,
		ShowDeleted = 62,
		StandaloneDiff = 63,
		RenameShelf = 64,
		RestoreShelf = 65,
		ImportPatch = 66,
		DeleteShelf = 67,
		ExpandFiles = 68,
		CollapseFiles = 69,
		IntentToAdd = 70,
		StashFiles = 71,
		Fetch = 74,
		Pull = 75,
		FetchBeforePush = 76,
		ForcePush = 77,
		SubmitPush = 78,
		PushThrough = 79,
		PushSelected = 80,
		AddToRemote = 81,
		Remotes = 82,
		PullWithRebase = 83,
		PullWithMerge = 84,
		MergeBranch = 85,
		RebaseBranch = 86,
		PushTag = 87,
		BranchOptions = 89,
		IncludeBranchActions = 90,
		ResetBranchPopup = 91,
		RecentBranches = 92,
		NewBranch = 96,
		FilterBranch = 97,
		ToggleBranches = 98,
		FilterOnSelect = 99,
		NavigateOnSelect = 100,
		GroupBranches = 101,
		ShowTags = 102,
		Checkout = 103,
		CheckoutWorktree = 104,
		CheckoutNew = 105,
		CheckoutRebase = 106,
		UpdateBranch = 107,
		CheckoutUpdate = 108,
		CompareLocal = 109,
		NewWorktree = 110,
		Worktrees = 111,
		LockWorktree = 112,
		OpenWorktree = 113,
		PruneWorktrees = 114,
		CheckoutRevision = 115,
		ShowTrackedBranch = 116,
		ResolveConflicts = 117,
		Stash = 118,
		Unstash = 119,
		CreateTag = 121,
		RenameBranch = 122,
		RewordCommit = 123,
		SquashCommits = 124,
		DropCommits = 125,
		FixupCommit = 126,
		SquashInto = 127,
		InteractiveRebase = 128,
		UndoCommit = 129,
		ResetToCommit = 130,
		RevertCommit = 131,
		CherryPick = 132,
		RebaseMoveUp = 135,
		RebaseMoveDown = 136,
		CommitMerge = 137,
		AbortRebase = 138,
		SkipCommit = 139,
		ContinueRebase = 140,
		AbortMerge = 141,
		AbortCherryPick = 142,
		ContinueCherryPick = 143,
		AbortRevert = 144,
		CompareBranch = 145,
		LogOptions = 147,
		GraphOptions = 148,
		CollapseGraph = 149,
		ExpandGraph = 150,
		PreviewDiff = 151,
		CommitMessage = 152,
		ShowTagNames = 153,
		LongEdges = 154,
		AlignLabels = 155,
		CompactRefs = 156,
		UseCommitDate = 157,
		Columns = 158,
		Details = 159,
		ChangesFromParents = 160,
		AffectedFiles = 161,
		MatchCase = 162,
		Regex = 163,
		HighlightUnpicked = 164,
		CompareCommits = 165,
		DiffLocal = 166,
		RestoreVersion = 167,
		CopyBranchName = 168,
		Unresolve = 173,
		ResolveManually = 174,
		AcceptOurs = 176,
		AcceptTheirs = 177,
		ShowTooltip = 183,
		EditSource = 184,
		CopyHash = 186,
		Stage = 187,
		Unstage = 188,
		RevertUnstaged = 189,
		DeleteRef = 191,
		NavigateToBranch = 193,
		RefreshWorktrees = 194,
		RemoveWorktree = 195,
		GoToRef = 196,
		SubmitCommit = 198,
		RebasePick = 199,
		RebaseEdit = 200,
		RebaseReword = 201,
		RebaseFixup = 202,
		RebaseSquash = 203,
		RebaseDrop = 204,
		FileHistory = 205,
		FileBlame = 206,
		CompareFileBranch = 207,
		ShowInExplorer = 208,
		CopyFullPath = 209,
		CopyRelativePath = 210,
		CopyName = 211,
		CopyDirectory = 212,
		IgnoreFile = 213,
		ExcludeFile = 214,
		UntrackFile = 215,
		DeleteFile = 216,
		RecordDeletion = 217,
		CompareHeadFile = 218,
		CompareBefore = 219,
		AddToIndex = 220,
		FileRevision = 221,
		Find = 0xff00, Copy, Undo, Redo
	};

	struct KeyStroke : PageShortcutKey
	{
		static KeyStroke current(WPARAM key) {
			return {{GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_MENU) < 0, GetKeyState(VK_SHIFT) < 0, static_cast<UINT>(key)}};
		}
	};

	inline constexpr wchar_t shortcutModule[] = L"Git Workspace";

	inline void registerShortcuts()
	{
		struct Entry { GitCommand command; LPCWSTR name; PageShortcutKey binding{}; };
		static constexpr Entry commands[]{
			{GitCommand::OpenCommit, L"Open Commit", {true, false, false, 'K'}},
			{GitCommand::CommitAndPush, L"Commit and Push", {true, true, false, 'K'}},
			{GitCommand::CommitOptions, L"Commit Options", {true, false, false, 'O'}},
			{GitCommand::Push, L"Push", {true, false, true, 'K'}},
			{GitCommand::Unshelve, L"Shelf - Unshelve Changes", {true, false, true, 'U'}},
			{GitCommand::UnshelveSilently, L"Shelf - Unshelve Silently", {true, true, false, 'U'}},
			{GitCommand::UpdateProject, L"Update Project", {true, false, false, 'T'}},
			{GitCommand::Branches, L"Branches", {true, false, true, VK_OEM_3}},
			{GitCommand::QuickActions, L"Git Actions", {false, true, false, VK_OEM_3}},
			{GitCommand::ThreeWayDiff, L"Staging - Show Three-Way Diff"},
			{GitCommand::ShowDiff, L"Show Diff", {true, false, false, 'D'}},
			{GitCommand::NextDifference, L"Diff - Next Difference", {false, false, false, VK_F7}},
			{GitCommand::PreviousDifference, L"Diff - Previous Difference", {false, false, true, VK_F7}},
			{GitCommand::NextFile, L"Diff - Next File", {false, true, true, VK_RIGHT}},
			{GitCommand::PreviousFile, L"Diff - Previous File", {false, true, true, VK_LEFT}},
			{GitCommand::SwitchPane, L"Diff - Switch Pane"},
			{GitCommand::ApplyLeft, L"Diff - Apply Left Side", {true, true, false, 'R'}},
			{GitCommand::ApplyRight, L"Diff - Apply Right Side", {true, true, false, 'A'}},
			{GitCommand::AppendLeft, L"Diff - Append Left Side"},
			{GitCommand::AppendRight, L"Diff - Append Right Side"},
			{GitCommand::IgnoreLeft, L"Merge - Ignore Left Side"},
			{GitCommand::IgnoreRight, L"Merge - Ignore Right Side"},
			{GitCommand::ResolveBlock, L"Merge - Mark Conflict Resolved"},
			{GitCommand::ResolveSimple, L"Merge - Resolve Simple Conflicts"},
			{GitCommand::CompareBaseLeft, L"Merge - Compare Base and Left"},
			{GitCommand::CompareBaseRight, L"Merge - Compare Base and Right"},
			{GitCommand::CompareBaseResult, L"Merge - Compare Base and Result"},
			{GitCommand::Refresh, L"Refresh", {true, false, false, VK_F5}},
			{GitCommand::GroupFiles, L"Files - Group by Directory", {true, true, false, 'P'}},
			{GitCommand::FocusLogFilter, L"Log - Focus Text Filter", {true, false, false, 'L'}},
			{GitCommand::ParentCommit, L"Log - Go to Parent", {false, false, false, VK_RIGHT}},
			{GitCommand::ChildCommit, L"Log - Go to Child", {false, false, false, VK_LEFT}},
			{GitCommand::Rollback, L"Changes - Roll Back", {true, true, false, 'Z'}},
			{GitCommand::MoveChanges, L"Changes - Move to Another Changelist", {false, true, true, 'M'}},
			{GitCommand::Shelve, L"Shelf - Shelve Changes"},
			{GitCommand::ShelveSilently, L"Shelf - Shelve Silently", {true, false, true, 'H'}},
			{GitCommand::SaveToShelf, L"Shelf - Save to Shelf"},
			{GitCommand::AddFiles, L"Changes - Add Untracked Files", {true, true, false, 'A'}},
			{GitCommand::CommitFiles, L"Commit Selected Files"},
			{GitCommand::ToggleBlock, L"Diff - Toggle Entire Change in Commit"},
			{GitCommand::IncludeLines, L"Diff - Include Selected Lines in Commit"},
			{GitCommand::ExcludeLines, L"Diff - Exclude Selected Lines from Commit"},
			{GitCommand::MoveLines, L"Diff - Move Selected Lines to Changelist", {false, true, true, 'M'}},
			{GitCommand::CreatePatch, L"Changes - Create Patch"},
			{GitCommand::DefaultList, L"Changelist - Set Active", {true, false, false, VK_SPACE}},
			{GitCommand::NewList, L"Changelist - New"},
			{GitCommand::RenameList, L"Changelist - Rename", {false, false, false, VK_F2}},
			{GitCommand::RemoveList, L"Changelist - Remove"},
			{GitCommand::CopyPatch, L"Changes - Copy Patch to Clipboard"},
			{GitCommand::ExportPatch, L"Shelf - Export Patch"},
			{GitCommand::ShowDeleted, L"Shelf - Show Deleted"},
			{GitCommand::StandaloneDiff, L"Show Diff in a New Tab"},
			{GitCommand::RenameShelf, L"Shelf - Rename", {false, false, false, VK_F2}},
			{GitCommand::RestoreShelf, L"Shelf - Restore"},
			{GitCommand::ImportPatch, L"Shelf - Import Patch"},
			{GitCommand::DeleteShelf, L"Shelf - Delete", {false, false, false, VK_DELETE}},
			{GitCommand::ExpandFiles, L"Tree - Expand All", {true, false, false, VK_ADD}},
			{GitCommand::CollapseFiles, L"Tree - Collapse All", {true, false, false, VK_SUBTRACT}},
			{GitCommand::IntentToAdd, L"Staging - Add Without Content"},
			{GitCommand::StashFiles, L"Staging - Stash Selected Files"},
			{GitCommand::Fetch, L"Fetch"},
			{GitCommand::Pull, L"Pull"},
			{GitCommand::FetchBeforePush, L"Push Dialog - Fetch"},
			{GitCommand::ForcePush, L"Push Dialog - Force Push"},
			{GitCommand::SubmitPush, L"Push Dialog - Push"},
			{GitCommand::PushThrough, L"Log - Push Through Commit"},
			{GitCommand::PushSelected, L"Log - Push Selected Commits"},
			{GitCommand::AddToRemote, L"Log - Add Commit to Remote Branch"},
			{GitCommand::Remotes, L"Manage Remotes"},
			{GitCommand::PullWithRebase, L"Branch - Pull with Rebase"},
			{GitCommand::PullWithMerge, L"Branch - Pull with Merge"},
			{GitCommand::MergeBranch, L"Branch - Merge"},
			{GitCommand::RebaseBranch, L"Branch - Rebase"},
			{GitCommand::PushTag, L"Tag - Push"},
			{GitCommand::BranchOptions, L"Branches - Show Options"},
			{GitCommand::IncludeBranchActions, L"Branches - Search Actions"},
			{GitCommand::ResetBranchPopup, L"Branches - Restore Popup Size"},
			{GitCommand::RecentBranches, L"Branches - Show Recent"},
			{GitCommand::NewBranch, L"New Branch", {true, true, false, 'N'}},
			{GitCommand::FilterBranch, L"Branches - Apply Branch Filter"},
			{GitCommand::ToggleBranches, L"Log - Toggle Branches"},
			{GitCommand::FilterOnSelect, L"Branches - Filter on Selection"},
			{GitCommand::NavigateOnSelect, L"Branches - Navigate on Selection"},
			{GitCommand::GroupBranches, L"Branches - Group by Directory"},
			{GitCommand::ShowTags, L"Branches - Show Tags"},
			{GitCommand::Checkout, L"Branch - Checkout"},
			{GitCommand::CheckoutWorktree, L"Branch - Open Existing Worktree"},
			{GitCommand::CheckoutNew, L"Branch - New Branch from Selection"},
			{GitCommand::CheckoutRebase, L"Branch - Checkout with Rebase"},
			{GitCommand::UpdateBranch, L"Branch - Update Selected Branches"},
			{GitCommand::CheckoutUpdate, L"Branch - Checkout and Update"},
			{GitCommand::CompareLocal, L"Branch - Compare with Working Tree"},
			{GitCommand::NewWorktree, L"Worktree - Create"},
			{GitCommand::Worktrees, L"Worktree - Show"},
			{GitCommand::LockWorktree, L"Worktree - Toggle Lock"},
			{GitCommand::OpenWorktree, L"Worktree - Open"},
			{GitCommand::PruneWorktrees, L"Worktree - Prune"},
			{GitCommand::CheckoutRevision, L"Checkout Tag or Revision"},
			{GitCommand::ShowTrackedBranch, L"Branch - Show Tracked Branch"},
			{GitCommand::ResolveConflicts, L"Resolve Conflicts"},
			{GitCommand::Stash, L"Stash Changes"},
			{GitCommand::Unstash, L"Unstash Changes"},
			{GitCommand::CreateTag, L"New Tag"},
			{GitCommand::RenameBranch, L"Branch - Rename", {false, false, false, VK_F2}},
			{GitCommand::RewordCommit, L"Log - Reword Commit", {false, false, false, VK_F2}},
			{GitCommand::SquashCommits, L"Log - Squash Commits"},
			{GitCommand::DropCommits, L"Log - Drop Commits"},
			{GitCommand::FixupCommit, L"Log - Fixup Commit"},
			{GitCommand::SquashInto, L"Log - Squash into Commit"},
			{GitCommand::InteractiveRebase, L"Log - Interactive Rebase"},
			{GitCommand::UndoCommit, L"Log - Undo Commit"},
			{GitCommand::ResetToCommit, L"Log - Reset to Commit"},
			{GitCommand::RevertCommit, L"Log - Revert Commit"},
			{GitCommand::CherryPick, L"Log - Cherry-Pick"},
			{GitCommand::RebaseMoveUp, L"Rebase - Move Commit Up", {false, true, true, VK_UP}},
			{GitCommand::RebaseMoveDown, L"Rebase - Move Commit Down", {false, true, true, VK_DOWN}},
			{GitCommand::CommitMerge, L"Merge - Commit"},
			{GitCommand::AbortRebase, L"Rebase - Abort"},
			{GitCommand::SkipCommit, L"Rebase - Skip Commit"},
			{GitCommand::ContinueRebase, L"Rebase - Continue"},
			{GitCommand::AbortMerge, L"Merge - Abort"},
			{GitCommand::AbortCherryPick, L"Cherry-Pick - Abort"},
			{GitCommand::ContinueCherryPick, L"Cherry-Pick - Continue"},
			{GitCommand::AbortRevert, L"Revert - Abort"},
			{GitCommand::CompareBranch, L"Branch - Compare with Current"},
			{GitCommand::LogOptions, L"Log - View Options"},
			{GitCommand::GraphOptions, L"Log - Graph Options"},
			{GitCommand::CollapseGraph, L"Log - Collapse Linear Branches"},
			{GitCommand::ExpandGraph, L"Log - Expand Linear Branches"},
			{GitCommand::PreviewDiff, L"Log - Toggle Diff Preview"},
			{GitCommand::CommitMessage, L"Log - Maximize Commit Message"},
			{GitCommand::ShowTagNames, L"Log - Show Tag Names"},
			{GitCommand::LongEdges, L"Log - Show Long Edges"},
			{GitCommand::AlignLabels, L"Log - Align References to Left"},
			{GitCommand::CompactRefs, L"Log - Compact References"},
			{GitCommand::UseCommitDate, L"Log - Show Commit Timestamp"},
			{GitCommand::Columns, L"Log - Choose Columns"},
			{GitCommand::Details, L"Log - Show Details"},
			{GitCommand::ChangesFromParents, L"Log - Show Changes to Parents"},
			{GitCommand::AffectedFiles, L"Log - Show Only Affected Files"},
			{GitCommand::MatchCase, L"Log - Match Case"},
			{GitCommand::Regex, L"Log - Regular Expression"},
			{GitCommand::HighlightUnpicked, L"Log - Highlight Commits Not Cherry-Picked"},
			{GitCommand::CompareCommits, L"Log - Compare Selected Revisions"},
			{GitCommand::DiffLocal, L"Log - Show Diff with Local File"},
			{GitCommand::RestoreVersion, L"Log - Get File Version"},
			{GitCommand::CopyBranchName, L"Copy Branch Name"},
			{GitCommand::Unresolve, L"Merge - Revert Resolution"},
			{GitCommand::ResolveManually, L"Merge - Resolve Manually"},
			{GitCommand::AcceptOurs, L"Merge - Accept Yours"},
			{GitCommand::AcceptTheirs, L"Merge - Accept Theirs"},
			{GitCommand::ShowTooltip, L"Log - Show Commit Tooltip", {true, false, false, 'Q'}},
			{GitCommand::EditSource, L"Open Source File", {false, false, false, VK_F4}},
			{GitCommand::CopyHash, L"Log - Copy Revision Number", {true, true, true, 'C'}},
			{GitCommand::Stage, L"Staging - Stage Selected Files", {true, true, false, 'A'}},
			{GitCommand::Unstage, L"Staging - Unstage Selected Files", {true, true, false, 'Z'}},
			{GitCommand::RevertUnstaged, L"Staging - Roll Back Unstaged Changes"},
			{GitCommand::DeleteRef, L"Branches - Delete Reference", {false, false, false, VK_DELETE}},
			{GitCommand::NavigateToBranch, L"Branches - Go to Selected Branch in Log", {false, true, false, VK_F1}},
			{GitCommand::RefreshWorktrees, L"Worktree - Refresh", {true, true, false, 'Y'}},
			{GitCommand::RemoveWorktree, L"Worktree - Remove", {false, false, false, VK_DELETE}},
			{GitCommand::GoToRef, L"Log - Go to Hash, Branch or Tag", {false, true, false, VK_F3}},
			{GitCommand::SubmitCommit, L"Commit Selected Changes", {true, false, false, VK_RETURN}},
			{GitCommand::RebasePick, L"Rebase - Pick", {false, true, false, 'P'}},
			{GitCommand::RebaseEdit, L"Rebase - Stop to Edit", {false, true, false, 'E'}},
			{GitCommand::RebaseReword, L"Rebase - Reword", {false, true, false, 'R'}},
			{GitCommand::RebaseFixup, L"Rebase - Fixup", {false, true, false, 'F'}},
			{GitCommand::RebaseSquash, L"Rebase - Squash", {false, true, false, 'S'}},
			{GitCommand::RebaseDrop, L"Rebase - Drop", {false, true, false, 'D'}},
			{GitCommand::FileHistory, L"Files - Show History"},
			{GitCommand::FileBlame, L"Files - Annotate"},
			{GitCommand::CompareFileBranch, L"Files - Compare with Branch"},
			{GitCommand::ShowInExplorer, L"Files - Show in Explorer"},
			{GitCommand::CopyFullPath, L"Files - Copy Absolute Path"},
			{GitCommand::CopyRelativePath, L"Files - Copy Repository Path"},
			{GitCommand::CopyName, L"Files - Copy File Name"},
			{GitCommand::CopyDirectory, L"Files - Copy Directory Path"},
			{GitCommand::IgnoreFile, L"Files - Add to .gitignore"},
			{GitCommand::ExcludeFile, L"Files - Add to .git/info/exclude"},
			{GitCommand::UntrackFile, L"Files - Remove from Repository"},
			{GitCommand::DeleteFile, L"Files - Delete File", {false, false, false, VK_DELETE}},
			{GitCommand::RecordDeletion, L"Files - Remove from VCS"},
			{GitCommand::CompareHeadFile, L"Compare with Same Repository Version"},
			{GitCommand::CompareBefore, L"Compare Before with Local"},
			{GitCommand::AddToIndex, L"Files - Git Add"},
			{GitCommand::FileRevision, L"Compare with Revision"},
		};
		std::vector<PageShortcutEntry> entries;
		entries.reserve(std::size(commands));
		for (const auto& entry : commands)
			entries.push_back({static_cast<WORD>(entry.command), entry.name, entry.binding});
		static_cast<void>(pageHost->shortcuts->registerPageShortcuts(shortcutModule, entries.data(),
			static_cast<UINT>(entries.size())));
	}

	// Read the live shortcuts so changes in the mapper apply to open pages.
	class Keymap
	{
		static UINT editorCommand(GitCommand action) {
			return action == GitCommand::Copy ? SCI_COPY : action == GitCommand::Undo ? SCI_UNDO : SCI_REDO;
		}

		static bool matchesEditor(GitCommand action, const KeyStroke& stroke) {
			if (action == GitCommand::Find)
				return pageHost->shortcuts->matchesBinding(PageShortcutMenu, IDM_SEARCH_FIND, &stroke);
			return pageHost->shortcuts->matchesBinding(PageShortcutEditor, editorCommand(action), &stroke);
		}

	public:
		unsigned int hostCommand(const KeyStroke& stroke) const {
			constexpr UINT ids[]{IDM_FILE_CLOSE, IDM_FILE_SAVE, IDM_FILE_SAVEALL, IDM_VIEW_TAB_NEXT,
				IDM_VIEW_TAB_PREV, PageShortcutNextDocument, PageShortcutPreviousDocument};
			return pageHost->shortcuts->matchMenuShortcut(&stroke, ids, static_cast<UINT>(std::size(ids)));
		}

		std::wstring caption(GitCommand action) const {
			const auto kind = action == GitCommand::Find ? PageShortcutMenu :
				action >= GitCommand::Copy ? PageShortcutEditor : PageShortcutLocal;
			const UINT id = action == GitCommand::Find ? IDM_SEARCH_FIND :
				action >= GitCommand::Copy ? editorCommand(action) : static_cast<UINT>(action);
			const auto getLabel = pageHost->shortcuts->getLabel;
			const auto required = getLabel(kind, shortcutModule, id, nullptr, 0);
			if (!required)
				return {};
			std::wstring label(required, L'\0');
			getLabel(kind, shortcutModule, id, label.data(), required);
			label.resize(required - 1);
			return label;
		}

		bool startsShortcut(const KeyStroke& stroke) const {
			return pageHost->shortcuts->matchPageShortcut(shortcutModule, &stroke, nullptr, 0) == 0 ||
				matchesEditor(GitCommand::Find, stroke) || matchesEditor(GitCommand::Copy, stroke);
		}

		GitCommand action(const KeyStroke& stroke, const std::vector<GitCommand>& actions, bool repeated, bool& consumed) const {
			// The caller puts actions for the focused control before workspace-wide ones.
			if (actions.empty()) {
				consumed = false;
				return GitCommand::None;
			}
			std::vector<UINT> ids;
			ids.reserve(actions.size());
			for (const auto action : actions)
				ids.push_back(static_cast<UINT>(action));
			auto best = actions.begin() + pageHost->shortcuts->matchPageShortcut(shortcutModule, &stroke, ids.data(),
				static_cast<UINT>(ids.size()));
			for (auto it = actions.begin(); it != best; ++it) {
				if (*it >= GitCommand::Find && matchesEditor(*it, stroke)) { best = it; break; }
			}
			consumed = best != actions.end();
			return consumed && !repeated ? *best : GitCommand::None;
		}
	};
}
