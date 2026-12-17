// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitDialog.h"
#include "GitDiffPage.h"
#include "GitKeymap.h"
#include "GitWorktree.h"

namespace GitWorkspace
{
	std::vector<std::wstring> stashDialog(HWND owner, const Snapshot& source);
	bool unstashDialog(HWND owner, HWND editor, const Snapshot& source, const Keymap& keys,
		const std::function<bool(HWND, const StashInfo&, const std::vector<std::wstring>&)>& apply);
}

