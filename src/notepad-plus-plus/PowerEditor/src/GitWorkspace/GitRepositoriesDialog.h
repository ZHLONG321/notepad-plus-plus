// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitDialog.h"
#include "GitWorkspacePage.h"
#include <filesystem>

namespace GitWorkspace
{
	inline COLORREF repositoryColor(size_t index)
	{
		// Same marker in the branches, changes, paths menu and commit table.
		constexpr COLORREF colors[] = {RGB(74, 148, 92), RGB(174, 91, 124), RGB(105, 91, 177),
			RGB(56, 141, 165), RGB(174, 121, 52), RGB(69, 110, 183), RGB(159, 85, 65), RGB(112, 136, 50)};
		return colors[index % std::size(colors)];
	}

	inline void repositoryMark(HDC dc, RECT cell, size_t index)
	{
		const int half = pixels(7);
		const int mid = (cell.top + cell.bottom) / 2;
		roundedFill(dc, {cell.left, mid - half, cell.left + 2 * half, mid + half}, repositoryColor(index), pixels(2));
	}

	inline bool editRepositories(HWND owner, const ProjectRoots& project)
	{
		Modal dialog;
		Rows roots;
		Button add, remove, reset, ok, cancel;
		auto paths = project.paths;
		auto update = [&](int selected) {
			roots.setCount(static_cast<int>(paths.size()));
			roots.select(bounded(selected, roots.size() - 1));
			EnableWindow(remove.window(), paths.size() > 1 && roots.valid(roots.cursor()));
			EnableWindow(reset.window(), !project.detected.empty() && project.detected != paths);
			EnableWindow(ok.window(), !paths.empty());
		};
		dialog.accept = [&] {
			if (paths.empty()) return;
			try {
				if (paths != project.paths) saveProjectRoots(project, paths);
				dialog.finish(true);
			} catch (const std::exception& e) { confirm(dialog.window, L"Git Repositories", fromUtf8(e.what())); }
		};
		dialog.init = [&] {
			roots.create(dialog.window, dialog.instance, 10, L"Git Repositories");
			roots.font(dialog.font);
			roots.frame = true;
			roots.drawRow = [&](HDC dc, int row, RECT rect, COLORREF fg, COLORREF) {
				rect.left += pixels(8);
				repositoryMark(dc, rect, row);
				rect.left += pixels(21);
				rect.right -= pixels(8);
				const std::filesystem::path folder(paths[row]);
				const auto name = folder.filename().wstring();
				SIZE extent{};
				GetTextExtentPoint32W(dc, name.c_str(), static_cast<int>(name.size()), &extent);
				RECT title = rect;
				title.right = (std::min)(rect.left + extent.cx + pixels(3), rect.left + (rect.right - rect.left) / 2);
				Appearance::label(dc, title, name, fg);
				rect.left = title.right + pixels(9);
				if (rect.left >= rect.right) return;
				auto parent = folder.parent_path();
				parent.make_preferred();
				const auto previous = SetTextColor(dc, roots.selected(row) ? fg : Appearance::muted());
				DrawTextW(dc, parent.c_str(), -1, &rect, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_PATH_ELLIPSIS);
				SetTextColor(dc, previous);
			};
			dialog.button(add, 11, L"Add Repository", Caption(L"Add...", Icon::Add), [&] {
				const auto path = chooseGitFolder(dialog.window, L"Add Git Repository");
				if (path.empty()) return;
				try {
					const auto root = runOperation<std::wstring>(dialog.window, L"Read Git Repository", [path](const std::atomic_bool& stop) {
						return std::filesystem::canonical(worktreeRoot(path, stop)).generic_wstring();
					});
					for (size_t i = 0; i < paths.size(); ++i) {
						if (CompareStringOrdinal(root.c_str(), -1, paths[i].c_str(), -1, TRUE) == CSTR_EQUAL) {
							roots.select(static_cast<int>(i)); return;
						}
					}
					paths.push_back(root);
					update(static_cast<int>(paths.size()) - 1);
				} catch (const std::exception& e) { confirm(dialog.window, L"Add Git Repository", fromUtf8(e.what())); }
			});
			dialog.button(remove, 12, L"Remove", Caption(L"Remove", Icon::Remove), [&] {
				const int row = roots.cursor();
				if (paths.size() <= 1 || !roots.valid(row)) return;
				paths.erase(paths.begin() + row);
				update(row);
			});
			dialog.button(reset, 13, L"Use Project Mappings", [&] { paths = project.detected; update(0); });
			dialog.button(ok, IDOK, L"OK", dialog.accept);
			dialog.button(cancel, IDCANCEL, L"Cancel", [&] { dialog.finish(false); });
			update(0);
		};
		dialog.layout = [&] {
			RECT r{}; GetClientRect(dialog.window, &r);
			const int y = r.bottom - pixels(37);
			place(roots.window(), pixels(12), pixels(34), r.right - pixels(24), y - pixels(71));
			place(add.window(), pixels(12), y - pixels(32), pixels(76), pixels(26));
			place(remove.window(), pixels(94), y - pixels(32), pixels(96), pixels(26));
			place(reset.window(), pixels(196), y - pixels(32), pixels(176), pixels(26));
			place(ok.window(), r.right - pixels(189), y, pixels(84), pixels(26));
			place(cancel.window(), r.right - pixels(98), y, pixels(86), pixels(26));
		};
		dialog.paint = [&](HDC dc) {
			const auto text = project.unavailable.empty() ? std::wstring(L"Removing a repository only removes it from this Git page.") :
				L"Unavailable mapping: " + project.unavailable.front();
			RECT r{}; GetClientRect(dialog.window, &r);
			Appearance::label(dc, {pixels(13), pixels(3), r.right - pixels(12), pixels(33)}, text, Appearance::text());
		};
		return dialog.run(owner, L"Git Repositories", 625, 355) && paths != project.paths;
	}
}
