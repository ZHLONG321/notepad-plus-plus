// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "DocumentPage.h"
#include <memory>
#include <functional>
#include "GitRepository.h"

inline constexpr UINT WM_GIT_INDEX_CHANGED = WM_APP + 21;
namespace GitWorkspace { struct CommitLines; struct LineSelection; }

std::optional<size_t> readCommitLines(const PageFocusTarget& origin, const GitWorkspace::DiffRequest& request,
	GitWorkspace::CommitLines* lines = nullptr);
bool updateCommitLines(HWND owner, const PageFocusTarget& origin, const GitWorkspace::DiffRequest& request,
	GitWorkspace::CommitLines& lines, const GitWorkspace::LineSelection* move = nullptr);
std::wstring chooseGitFolder(HWND owner, const wchar_t* title);

using OpenWorkspaceDiff = std::function<void(GitWorkspace::DiffSelection, HWND, int, bool)>;
using OpenGitWorkspace = std::function<HWND(HWND, const std::wstring&, const std::wstring&, const std::wstring&)>;
std::shared_ptr<DocumentPage> makeGitWorkspacePage(const std::wstring& folder, OpenWorkspaceDiff openDiff,
	OpenGitWorkspace openWorkspace, const std::wstring& base, const std::wstring& target);
std::wstring branchPageIdentity(const std::wstring& folder, const std::wstring& base, const std::wstring& target);
std::wstring gitWorkspacePageTitle(const std::wstring& folder, const std::wstring& base = {}, const std::wstring& target = {});
