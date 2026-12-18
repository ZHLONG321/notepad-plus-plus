// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once
#include "DocumentPage.h"
#include "GitRepository.h"
#include <memory>
#include <functional>

namespace GitWorkspace { class Modal; }

std::shared_ptr<DocumentPage> makeModalGitDiffPage(GitWorkspace::DiffSelection selection,
	HWND editor, GitWorkspace::Modal& dialog, std::function<void(size_t)> onFile = {},
	std::optional<GitWorkspace::DiffContent> content = {});

std::shared_ptr<DocumentPage> makeGitDiffPage(GitWorkspace::DiffSelection selection,
	HWND editor, HWND parent, HINSTANCE instance, const std::vector<PageFileState>& restore, PageFocusTarget origin);
bool reuseGitDiffPage(DocumentPage& page, const GitWorkspace::DiffSelection& selection, const PageFocusTarget& origin);
GitWorkspace::DiffSelection restoreGitDiffSelection(const std::wstring& identity);
std::wstring gitDiffPageTitle(const GitWorkspace::DiffSelection& selection);
