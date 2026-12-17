// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitDialog.h"
#include "GitTree.h"
#include <set>
#include <filesystem>

namespace GitWorkspace
{
	// Keep directory selections as directory pathspecs. Enumerating their
	// current files would lose the history of files that no longer exist.
	struct LogPathChoices
	{
		Tree tree;
		std::vector<std::wstring> paths;
		std::vector<int> marks;
		std::vector<bool> explicitChoice;

		void toggle(int id) {
			if (id <= 0) return;
			const int value = marks[id] == 2 ? 0 : 2;
			// When a child is excluded from a selected directory, keep its
			// siblings selected instead of leaving the parent path in the query.
			for (int child = id; tree.nodes[child].parent; child = tree.nodes[child].parent) {
				const auto parent = tree.nodes[child].parent;
				if (marks[parent] == 2) {
					explicitChoice[parent] = false;
					for (int sibling : tree.nodes[parent].children)
						if (sibling != child && marks[sibling] == 2) explicitChoice[sibling] = true;
				}
			}
			std::vector<int> queue{id};
			while (!queue.empty()) {
				const int node = queue.back();
				queue.pop_back();
				marks[node] = value;
				explicitChoice[node] = value && node == id;
				const auto& children = tree.nodes[node].children;
				queue.insert(queue.end(), children.begin(), children.end());
			}
			for (int parent = tree.nodes[id].parent; parent; parent = tree.nodes[parent].parent) {
				bool any = false;
				for (int child : tree.nodes[parent].children) if (marks[child]) { any = true; break; }
				marks[parent] = any ? 1 : 0;
			}
		}

		static LogPathChoices read(const std::vector<std::wstring>& roots, const std::vector<std::wstring>& current, const std::atomic_bool& stop) {
			LogPathChoices result;
			auto& tree = result.tree;
			std::map<std::pair<int, std::wstring>, int> directories;
			std::set<std::wstring> selected(current.begin(), current.end());
			std::map<int, std::wstring> repositoryPaths;
			for (const auto& root : roots) {
				const int top = roots.size() == 1 ? 0 :
					tree.add(0, std::filesystem::path(root).filename().wstring(), Tree::Kind::Folder, -1, false);
				if (top) { repositoryPaths[top] = root; tree.nodes[top].icon = Icon::Folder; }
				for (const auto& file : trackedPaths(root, stop)) {
					if (stop) throw std::runtime_error("Cancelled");
					addPath(tree, directories, top, file, Tree::Kind::File, -1);
				}
			}
			// A manually entered path can refer to an older revision.
			auto missing = selected;
			result.paths.resize(tree.nodes.size());
			for (size_t i = 1; i < tree.nodes.size(); ++i) {
				auto& item = tree.nodes[i];
				if (item.kind == Tree::Kind::Directory) {
					item.kind = Tree::Kind::Folder; // every directory is independently selectable
					item.icon = Icon::Folder;
					item.expanded = false;
				}
				auto& path = result.paths[i];
				if (item.parent) path = result.paths[item.parent] + L"/";
				const auto origin = repositoryPaths.find(static_cast<int>(i));
				path += origin == repositoryPaths.end() ? item.name : origin->second;
				missing.erase(path);
			}
			for (const auto& path : missing) {
				tree.add(0, path, Tree::Kind::File);
				result.paths.push_back(path);
			}
			tree.sortFiles();
			result.marks.resize(tree.nodes.size());
			result.explicitChoice.resize(tree.nodes.size());
			for (size_t i = 1; i < result.paths.size(); ++i) {
				if (!selected.count(result.paths[i]) || result.marks[i] == 2) continue;
				result.toggle(static_cast<int>(i));
				for (int parent = tree.nodes[i].parent; parent; parent = tree.nodes[parent].parent)
					tree.nodes[parent].expanded = true;
			}
			return result;
		}
	};

	inline bool chooseLogPaths(HWND owner, const std::vector<std::wstring>& roots, std::vector<std::wstring>& selected)
	{
		Modal dialog;
		Rows rows;
		Button ok, cancelButton;
		LogPathChoices choices;
		auto& tree = choices.tree;
		auto job = start<LogPathChoices>([roots, selected](const std::atomic_bool& stop) {
			return LogPathChoices::read(roots, selected, stop);
		});
		std::wstring message = L"Loading tracked files...";
		auto update = [&] {
			const auto count = std::count(choices.explicitChoice.begin(), choices.explicitChoice.end(), true);
			message = std::to_wstring(count) + (count == 1 ? L" path selected" : L" paths selected");
			EnableWindow(ok.window(), count > 0);
			InvalidateRect(dialog.window, nullptr, FALSE);
			rows.repaint();
		};
		dialog.accept = [&] {
			if (!IsWindowEnabled(ok.window())) return;
			selected.clear();
			for (size_t i = 1; i < choices.paths.size(); ++i)
				if (choices.explicitChoice[i]) selected.push_back(choices.paths[i]);
			dialog.finish(true);
		};
		dialog.init = [&] {
			rows.create(dialog.window, dialog.instance, 10, L"Tracked paths");
			rows.treeRows = rows.frame = true;
			rows.font(dialog.font);
			rows.drawRow = [&](HDC dc, int row, RECT box, COLORREF fg, COLORREF) {
				const auto entry = tree.rows[row];
				const auto& item = tree.nodes[entry.node];
				const TreeLayout layout(entry.depth, true, box.left);
				const int y = (box.top + box.bottom) / 2;
				if (!item.children.empty()) chevron(dc, layout.arrow, y, item.expanded);
				drawCheckBox(dc, layout.check, y, choices.marks[entry.node]);
				drawIcon(dc, {layout.content, box.top, layout.content + pixels(16), box.bottom}, item.icon);
				box.left = layout.content + pixels(20);
				treeLabel(dc, box, item.name, fg);
			};
			rows.hitCheck = [&](int row, int x) { return TreeLayout(tree.rows[row].depth, true, 1).hitCheck(x); };
			rows.onCheck = rows.onSpace = [&](int row) { choices.toggle(tree.nodeAt(row)); update(); };
			rows.onDisclosure = [&](int row, int key, bool keyboard) { return tree.disclosure(rows, row, key, keyboard); };
			rows.onOpen = [&](int row) {
				if (tree.nodes[tree.nodeAt(row)].children.empty()) rows.onCheck(row);
				else tree.toggle(rows, row);
			};
			dialog.button(ok, IDOK, L"OK", dialog.accept);
			ok.primary = true;
			EnableWindow(ok.window(), FALSE);
			dialog.button(cancelButton, IDCANCEL, L"Cancel", [&] { dialog.finish(false); });
			SetTimer(dialog.window, 1, 60, nullptr);
		};
		dialog.event = [&](UINT msg, WPARAM, LPARAM) {
			if (msg != WM_TIMER || !job) return false;
			auto state = job;
			std::unique_lock<std::mutex> guard(state->mutex, std::try_to_lock);
			if (!guard.owns_lock() || !state->done) return true;
			KillTimer(dialog.window, 1);
			job.reset();
			choices = std::move(state->value);
			message = std::move(state->error);
			guard.unlock();
			if (message.empty()) {
				tree.rebuild(rows);
				update();
				if (rows.size()) rows.select(0);
				else message = L"No tracked paths";
			}
			InvalidateRect(dialog.window, nullptr, FALSE);
			return true;
		};
		dialog.layout = [&] {
			RECT box{}; GetClientRect(dialog.window, &box);
			place(rows.window(), pixels(12), pixels(12), box.right - pixels(24), box.bottom - pixels(64));
			place(ok.window(), box.right - pixels(190), box.bottom - pixels(38), pixels(82), pixels(27));
			place(cancelButton.window(), box.right - pixels(98), box.bottom - pixels(38), pixels(86), pixels(27));
		};
		dialog.paint = [&](HDC dc) {
			RECT box{}; GetClientRect(dialog.window, &box);
			Appearance::label(dc, {pixels(14), box.bottom - pixels(46), box.right - pixels(196), box.bottom}, message, Appearance::muted());
		};
		const bool accepted = dialog.run(owner, L"Select Paths to Filter by", 560, 550);
		cancel(job);
		return accepted;
	}
}
