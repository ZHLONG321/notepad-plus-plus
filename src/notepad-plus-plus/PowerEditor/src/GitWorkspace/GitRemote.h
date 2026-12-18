// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitWorktree.h"
#include <windows.h>

namespace GitWorkspace
{
	class Keymap;
	enum class RemoteAction { Push, Pull, Choose };
	struct RemoteTarget {
		std::wstring root, current, local, source, hash;
		std::wstring remote, branch, trackingRemote, trackingBranch;
		std::vector<std::wstring> remotes;
		std::map<std::wstring, std::map<std::wstring, std::wstring>> branches;
		std::vector<std::wstring> pullOptions;
		bool upstream = false, force = false, skipHooks = false, haveHook = false;
		std::wstring tags, lease;
		bool tracking() const { return !remote.empty() && remote == trackingRemote && branch == trackingBranch; }
		bool protectedBranch() const { return branch == L"main" || branch == L"master"; }
		bool branchSource() const { return !local.empty() && source == L"refs/heads/" + local; }
		std::wstring tip() const {
			const auto server = branches.find(remote);
			if (server == branches.end()) return {};
			const auto ref = server->second.find(branch);
			return ref == server->second.end() ? std::wstring{} : ref->second;
		}
	};

	RemoteTarget readTarget(const std::wstring& root, const std::wstring& local, const std::wstring& revision,
		bool push, const std::atomic_bool& stop);
	void checkRemote(const std::wstring& root, const std::wstring& remote, const std::atomic_bool& stop);
	void validateTarget(const RemoteTarget& target, const std::atomic_bool& stop);
	struct PushCheck { bool fetch = false; std::wstring remoteOnly, lease; };
	PushCheck checkPush(const RemoteTarget& target, const std::atomic_bool& stop);
	std::wstring fetchBranch(const RemoteTarget& target, const std::atomic_bool& stop);
	struct PushResult { bool rejected = false; std::wstring output; };
	PushResult pushCommits(const RemoteTarget& target, const std::atomic_bool& stop);
	std::wstring applySelectedCommits(const RemoteTarget& target, const std::vector<std::wstring>& hashes,
		bool fetch, const std::atomic_bool& stop);
	bool remoteDialog(HWND owner, HWND editor, const Keymap& keymap, RemoteTarget& target, RemoteAction action);
	std::vector<std::pair<std::wstring, std::wstring>> readRemotes(const std::wstring& root, const std::atomic_bool& stop);
	void configureRemotes(HWND owner, const std::wstring& root);
	enum class UpdateMethod { Cancel, Merge, Rebase, Reset, Force, PullOptions };
	UpdateMethod updateDialog(HWND owner, const RemoteTarget& target, bool rejected, bool canForce,
		const std::vector<std::wstring>& project = {});
}

