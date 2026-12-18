// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitRepository.h"
#include <set>
#include <windows.h>

namespace GitWorkspace
{
	struct BranchDisplay
	{
		bool group = true, tags = true, recent = true, actions = true;
		int width = 0, height = 0;
		std::set<std::wstring> favorites{L"refs/heads/main", L"refs/heads/master",
			L"refs/remotes/origin/main", L"refs/remotes/origin/master"};
	};
	BranchDisplay readBranchDisplay(const Snapshot& source);
	void saveBranchDisplay(const Snapshot& source, const BranchDisplay& settings);
	std::vector<std::wstring> recentBranches(const Snapshot& source, const std::atomic_bool& stop);

	struct CheckoutPlan {
		std::vector<std::wstring> args;
		std::wstring local, localHash, upstream, rebase, openPath;
	};
	std::pair<std::wstring, std::wstring> remoteBranch(const Snapshot& source, const Ref& ref);
	bool planCheckout(HWND owner, const Snapshot& source, const Ref& ref, CheckoutPlan& plan);
	std::string checkout(const Snapshot& source, const Ref& ref, const CheckoutPlan& plan, const std::atomic_bool& stop);
	std::wstring createWorkingTree(HWND owner, const Snapshot& source, const Ref& initial);
	bool canDeleteRefs(const Snapshot& source, const std::vector<Ref>& selection);
	void deleteRefs(const Snapshot& source, const std::vector<Ref>& selection, const std::atomic_bool& stop);

	struct Worktree {
		std::wstring path, hash, ref, lockReason, pruneReason;
		bool main = false, current = false, bare = false, locked = false, prunable = false;
	};
	std::vector<Worktree> readWorktrees(const std::wstring& root, const std::atomic_bool& stop);
	std::set<std::wstring> myBranches(const Snapshot& snapshot, const std::atomic_bool& stop);
	std::wstring resolveCommit(const std::wstring& root, const std::wstring& name, const std::atomic_bool& stop, bool allowMissing = false);
	bool ancestorOf(const std::wstring& root, const std::wstring& from, const std::wstring& to, const std::atomic_bool& stop);
	std::vector<CommitFile> compareToWorkingTree(const std::wstring& root, const std::wstring& hash, const std::atomic_bool& stop);
	void restoreFromBranch(const std::wstring& root, const std::wstring& hash, const std::vector<std::wstring>& paths,
		const std::atomic_bool& stop);
	void updateOtherBranches(const Snapshot& source, const std::vector<Ref>& refs, const std::atomic_bool& stop);
}
