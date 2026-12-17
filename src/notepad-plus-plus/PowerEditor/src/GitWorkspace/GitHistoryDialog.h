// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitDialog.h"
#include "GitKeymap.h"
#include "GitWorktree.h"

namespace GitWorkspace
{
	void showMergeHistory(HWND owner, HWND editor, const std::wstring& title, const Keymap& keymap,
		const MergeFile& file, int side);
	bool editCommitMessage(HWND owner, const std::wstring& title, const wchar_t* action, std::wstring& message);
	bool editRebasePlan(HWND owner, HWND editor, const std::wstring& root, const Keymap& keymap, RebasePlan& plan);
}

