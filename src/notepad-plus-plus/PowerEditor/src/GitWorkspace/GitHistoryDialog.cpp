// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "GitHistoryDialog.h"
#include "GitMergeDialog.h"
#include "GitTree.h"
#include <set>

namespace GitWorkspace
{
	bool editCommitMessage(HWND owner, const std::wstring& title, const wchar_t* action, std::wstring& message)
	{
		Modal dialog;
		Button submit, cancel;
		HWND text = nullptr;
		EditorScroll scroll{true};
		Menu menu;
		RECT frame{};
		auto update = [&] {
			const auto value = editorText(text);
			EnableWindow(submit.window(), value.find_first_not_of(L" \t\r\n") != std::wstring::npos);
		};
		dialog.accept = [&] {
			if (!IsWindowEnabled(submit.window())) return;
			message = editorText(text);
			dialog.finish(true);
		};
		dialog.init = [&] {
			text = createText(dialog.window, dialog.instance, 10, L"Commit Message");
			textStyle(text, dialog.font);
			editorText(text, message);
			SendMessageW(text, SCI_SETWRAPMODE, SC_WRAP_WORD, 0);
			SendMessageW(text, SCI_SETSEL, 0, SendMessageW(text, SCI_GETLINEENDPOSITION, 0, 0));
			dialog.bindInput(text, false);
			scroll.create(dialog.window, dialog.instance, text);
			menu.create(dialog.window, dialog.instance);
			dialog.button(submit, IDOK, action, dialog.accept);
			dialog.button(cancel, IDCANCEL, L"Cancel", [&] { dialog.finish(false); });
			submit.primary = cancel.framed = true;
			update();
		};
		dialog.layout = [&] {
			RECT r{}; GetClientRect(dialog.window, &r);
			frame = {pixels(12), pixels(12), r.right - pixels(12), r.bottom - pixels(51)};
			place(text, frame.left + pixels(4), frame.top + pixels(4), frame.right - frame.left - pixels(19), frame.bottom - frame.top - pixels(8));
			place(scroll.window(), frame.right - pixels(12), frame.top + pixels(3), pixels(10), frame.bottom - frame.top - pixels(6));
			place(submit.window(), r.right - pixels(234), r.bottom - pixels(39), pixels(130), pixels(27));
			place(cancel.window(), r.right - pixels(94), r.bottom - pixels(39), pixels(82), pixels(27));
		};
		dialog.paint = [&](HDC dc) {
			SetDCBrushColor(dc, Appearance::border());
			FrameRect(dc, &frame, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
		};
		dialog.event = [&](UINT msg, WPARAM, LPARAM l) {
			if (msg == WM_NOTIFY) {
				auto& n = *reinterpret_cast<SCNotification*>(l);
				if (n.nmhdr.code == SCN_MODIFIED && (n.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) update();
				if (n.nmhdr.code == SCN_UPDATEUI) scroll.repaint();
			} else if (msg == WM_CONTEXTMENU) {
				menu.open(editorMenuPoint(text, l), text, editorMenuItems(text), dialog.font);
				return true;
			}
			return false;
		};
		return dialog.run(owner, title, 615, 296);
	}

	namespace
	{
		const wchar_t* verb(RebaseStep step)
		{
			switch (step) {
			case RebaseStep::Pick: return L"pick";
			case RebaseStep::Reword: return L"reword";
			case RebaseStep::Edit: return L"edit";
			case RebaseStep::Drop: return L"drop";
			case RebaseStep::Fixup: return L"fixup";
			case RebaseStep::Squash: return L"squash";
			}
			return L"";
		}
	}

	void openCommitComparison(HWND owner, HWND editor, const std::wstring& root,
		const std::vector<CommitFile>& paths, int index)
	{
		if (index < 0 || index >= static_cast<int>(paths.size())) return;
		DiffSelection selection;
		selection.index = index;
		for (const auto& path : paths) selection.files.push_back(commitDiff(root, path));
		viewPatch(owner, editor, paths[index].path, std::move(selection));
	}

	void showMergeHistory(HWND owner, HWND editor, const std::wstring& title, const Keymap& keymap,
		const MergeFile& file, int side)
	{
		const auto& source = file.history[side];
		const bool range = !source.other.empty();
		Modal dialog;
		Rows list, paths;
		Button filter, close;
		HWND details = nullptr;
		EditorScroll scroll{true};
		Tree tree;
		Menu menu;
		std::vector<Commit> commits;
		std::vector<CommitFile> files;
		std::shared_ptr<Pending<History>> history;
		std::shared_ptr<Pending<CommitDetails>> loading;
		auto message = [&](const std::wstring& text) {
			SendMessageW(details, SCI_SETREADONLY, FALSE, 0);
			editorText(details, text);
			SendMessageW(details, SCI_GOTOPOS, 0, 0);
			SendMessageW(details, SCI_SETREADONLY, TRUE, 0);
			scroll.repaint();
		};
		auto select = [&](int) {
			cancel(loading);
			files.clear();
			populateTree(tree, paths, files);
			std::vector<Commit> selected;
			std::wstring summary;
			for (int index : list.selection()) {
				const auto& commit = commits[index];
				selected.push_back(commit);
				summary += commit.hash.substr(0, 10) + L"   " + commit.author + L"\n" + commit.subject + L"\n";
			}
			message(summary);
			if (!selected.empty()) {
				loading = start<CommitDetails>([root = file.root, selected = std::move(selected)](const std::atomic_bool& stop) {
					return readSelectedCommits(root, selected, stop);
				});
				SetTimer(dialog.window, 1, 65, nullptr);
			}
		};
		auto reload = [&] {
			cancel(history);
			cancel(loading);
			commits.clear();
			files.clear();
			list.setCount(0);
			populateTree(tree, paths, files);
			message(L"Loading commits...");
			history = start<History>([root = file.root, source, path = filter.checked ? file.path : std::wstring{}](const std::atomic_bool& stop) {
				History result;
				if (source.other.empty()) {
					Commit commit;
					commit.hash = source.revision;
					result.commits.push_back(std::move(commit));
					return result;
				}
				LogFilter criteria;
				if (!path.empty()) criteria.paths.push_back(path);
				const std::vector<std::wstring> tips{source.revision, L"^" + source.other};
				do {
					auto page = readHistory(root, tips, criteria, result.commits.size(), stop, result.graph);
					result.graph = std::move(page.graph);
					result.commits.insert(result.commits.end(), std::make_move_iterator(page.commits.begin()),
						std::make_move_iterator(page.commits.end()));
					if (!page.more) break;
				} while (!stop);
				return result;
			});
			SetTimer(dialog.window, 1, 65, nullptr);
		};
		auto open = [&](int row) {
			const auto index = tree.fileAt(row);
			if (index >= 0) openCommitComparison(dialog.window, editor, file.root, files, index);
			else if (row >= 0 && row < paths.size()) tree.toggle(paths, row);
		};
		dialog.accept = [&] { dialog.finish(true); };
		dialog.init = [&] {
			list.create(dialog.window, dialog.instance, 10, L"Commits", true, range);
			list.font(dialog.font);
			list.drawRow = [&](HDC dc, int row, RECT rect, COLORREF fg, COLORREF bg) {
				const auto& commit = commits[row];
				rect.left += pixels(7);
				RECT id = rect;
				id.right = rect.left + pixels(85);
				Appearance::label(dc, id, commit.hash.substr(0, 9), bg == Appearance::background() ? Appearance::muted() : fg);
				rect.left = id.right;
				Appearance::label(dc, rect, commit.subject, fg);
			};
			list.onSelection = select;
			paths.create(dialog.window, dialog.instance, 11, L"Changed Files");
			paths.font(dialog.font);
			paths.drawRow = [&](HDC dc, int row, RECT r, COLORREF fg, COLORREF bg) { drawTree(tree, files, dc, row, r, fg, bg); };
			paths.onDisclosure = [&](int row, int x, bool keyboard) { return tree.disclosure(paths, row, x, keyboard); };
			paths.onOpen = open;
			paths.onMenu = [&](POINT where) {
				menu.open(where, paths.window(), {{L"Show Diff", tree.fileAt(paths.cursor()) >= 0, [&] { open(paths.cursor()); }, GitCommand::ShowDiff}}, dialog.font);
			};
			details = createText(dialog.window, dialog.instance, 12, L"Commit Details");
			textStyle(details, dialog.font);
			SendMessageW(details, SCI_SETWRAPMODE, SC_WRAP_WORD, 0);
			scroll.create(dialog.window, dialog.instance, details);
			for (auto hwnd : {list.window(), paths.window(), details}) dialog.bindInput(hwnd, false);
			menu.create(dialog.window, dialog.instance);
			menu.keymap = &keymap;
			if (range) {
				dialog.button(filter, 13, L"Show only commits affecting the conflicted file", [&] {
					filter.checked = !filter.checked;
					filter.repaint();
					reload();
				});
				filter.checked = filter.checkbox = true;
			}
			dialog.button(close, IDOK, L"Close", dialog.accept);
			close.framed = true;
			reload();
		};
		RECT vertical{}, horizontal{};
		dialog.paint = [&](HDC dc) {
			if (range) Appearance::fill(dc, vertical, Appearance::border());
			Appearance::fill(dc, horizontal, Appearance::border());
		};
		dialog.layout = [&] {
			RECT r{}; GetClientRect(dialog.window, &r);
			const int split = range ? r.right / 2 : 0, height = r.bottom - pixels(57);
			vertical = {split, pixels(8), split + 1, height + pixels(8)};
			horizontal = {split + pixels(6), height / 2 + pixels(12), r.right - pixels(8), height / 2 + pixels(12) + 1};
			if (range) {
				place(list.window(), pixels(7), pixels(8), split - pixels(11), height);
				place(filter.window(), pixels(7), r.bottom - pixels(37), r.right - pixels(116), pixels(25));
			}
			place(paths.window(), split + pixels(6), pixels(8), r.right - split - pixels(14), height / 2);
			place(details, split + pixels(8), height / 2 + pixels(16), r.right - split - pixels(28), height / 2 - pixels(10));
			place(scroll.window(), r.right - pixels(18), height / 2 + pixels(16), pixels(10), height / 2 - pixels(10));
			place(close.window(), r.right - pixels(96), r.bottom - pixels(38), pixels(86), pixels(27));
		};
		dialog.shortcut = [&](HWND target, UINT, WPARAM key, LPARAM param) {
			if (target != paths.window()) return false;
			bool handled = false;
			if (keymap.action(KeyStroke::current(key), {GitCommand::ShowDiff}, (param & (1LL << 30)) != 0, handled)
				== GitCommand::ShowDiff && tree.fileAt(paths.cursor()) >= 0) open(paths.cursor());
			return handled;
		};
		dialog.event = [&](UINT msg, WPARAM w, LPARAM l) {
			if (msg == WM_DESTROY) { cancel(history); cancel(loading); }
			if (msg == WM_NOTIFY && reinterpret_cast<SCNotification*>(l)->nmhdr.code == SCN_UPDATEUI) scroll.repaint();
			if (msg == WM_CONTEXTMENU && reinterpret_cast<HWND>(w) == details) {
				menu.open(editorMenuPoint(details, l), details, editorMenuItems(details), dialog.font);
				return true;
			}
			if (msg != WM_TIMER || w != 1) return false;
			if (history) {
				auto state = history;
				std::unique_lock<std::mutex> lock(state->mutex, std::try_to_lock);
				if (!lock.owns_lock() || !state->done) return true;
				history.reset();
				commits = std::move(state->value.commits);
				list.setCount(static_cast<int>(commits.size()));
				if (!commits.empty()) list.select(0);
				else message(state->error.empty() ? L"No commits for this file" : state->error);
			}
			if (loading) {
				auto state = loading;
				std::unique_lock<std::mutex> lock(state->mutex, std::try_to_lock);
				if (!lock.owns_lock() || !state->done) return true;
				loading.reset();
				auto& info = state->value;
				if (!state->error.empty()) message(state->error);
				else {
					if (list.selection().size() == 1)
						message(commits[list.cursor()].hash + L"\n" + info.author + L"   " + info.authoredAt + L"\n\n" + info.message);
					files = std::move(info.files);
					populateTree(tree, paths, files);
					for (int row = 0; row < paths.size(); ++row) {
						const int index = tree.fileAt(row);
						if (index >= 0 && files[index].path == file.path) { paths.select(row); break; }
					}
				}
			}
			if (!loading && !history) KillTimer(dialog.window, 1);
			return true;
		};
		dialog.run(owner, title, range ? 914 : 628, 540);
	}

	bool editRebasePlan(HWND owner, HWND editor, const std::wstring& root, const Keymap& keymap, RebasePlan& plan)
	{
		if (plan.entries.empty()) return false;
		Modal dialog;
		Rows list, files;
		Menu menu;
		Button up, down, pick, edit, reword, squash, drop, reset, startButton, cancelButton;
		HWND details = nullptr;
		EditorScroll scroll{true};
		RECT divider{};
		using Entries = std::vector<RebaseEntry>;
		Entries rows = plan.entries;
		std::vector<Entries> undo, redo;
		std::vector<CommitFile> paths;
		std::shared_ptr<Pending<CommitDetails>> loading;
		const int count = static_cast<int>(rows.size());
		auto changed = [&] {
			return !std::equal(rows.begin(), rows.end(), plan.entries.begin(), [](const auto& a, const auto& b) {
				return a.hash == b.hash && a.message == b.message && a.step == b.step;
			});
		};
		auto update = [&] {
			const auto selected = list.selection();
			const bool any = !selected.empty();
			EnableWindow(up.window(), any && selected.front() > 0);
			EnableWindow(down.window(), any && selected.back() + 1 < count);
			EnableWindow(reword.window(), selected.size() == 1);
			EnableWindow(squash.window(), selected.size() > 1);
			for (auto* button : {&pick, &edit, &drop}) EnableWindow(button->window(), any);
			EnableWindow(reset.window(), changed());
			const auto first = std::find_if(rows.begin(), rows.end(), [](const auto& e) { return e.step != RebaseStep::Drop; });
			const bool valid = first == rows.end() ? !plan.upstream.empty() :
				first->step != RebaseStep::Fixup && first->step != RebaseStep::Squash;
			EnableWindow(startButton.window(), valid);
			list.repaint();
		};
		auto showDetailsText = [&](const std::wstring& message) {
			SendMessageW(details, SCI_SETREADONLY, FALSE, 0);
			editorText(details, message);
			SendMessageW(details, SCI_GOTOPOS, 0, 0);
			SendMessageW(details, SCI_SETREADONLY, TRUE, 0);
			scroll.repaint();
		};
		bool selecting = false;
		auto select = [&](int) {
			if (selecting) return;
			update();
			cancel(loading);
			KillTimer(dialog.window, 1);
			files.setCount(0);
			paths.clear();
			std::vector<Commit> commits;
			std::wstring text;
			for (int i : list.selection()) {
				const auto& entry = rows[i];
				Commit commit;
				commit.hash = entry.hash;
				commits.push_back(std::move(commit));
				if (!text.empty()) text += L"\n\n";
				text += entry.hash.substr(0, 10) + L"  " + entry.author + L"\n\n" + entry.message;
			}
			showDetailsText(text);
			if (commits.empty()) return;
			loading = start<CommitDetails>([root, commits = std::move(commits)](const std::atomic_bool& stop) {
				return readSelectedCommits(root, commits, stop);
			});
			SetTimer(dialog.window, 1, 65, nullptr);
		};
		auto reselect = [&](const std::vector<int>& indices) {
			selecting = true;
			list.setCount(count);
			bool extend = false;
			for (int i : indices) { list.select(i, false, extend); extend = true; }
			selecting = false;
			select(list.cursor());
		};
		auto record = [&] { undo.push_back(rows); redo.clear(); };
		auto restore = [&](bool backwards) {
			auto& from = backwards ? undo : redo;
			auto& to = backwards ? redo : undo;
			if (from.empty()) return;
			to.push_back(std::move(rows));
			rows = std::move(from.back());
			from.pop_back();
			select(list.cursor());
		};
		auto move = [&](bool later) {
			auto indices = list.selection();
			if (indices.empty() || (later ? indices.back() == count - 1 : indices.front() == 0)) return;
			record();
			if (later) std::reverse(indices.begin(), indices.end());
			for (auto& i : indices) {
				const int target = i + (later ? 1 : -1);
				std::swap(rows[i], rows[target]);
				i = target;
			}
			if (later) std::reverse(indices.begin(), indices.end());
			reselect(indices);
		};
		auto mark = [&](RebaseStep step) {
			auto indices = list.selection();
			if (indices.empty()) return;
			const int anchor = indices.front();
			const bool fold = step == RebaseStep::Squash || step == RebaseStep::Fixup;
			if (fold && indices.size() < 2) return;
			std::wstring message = rows[anchor].message;
			if (step == RebaseStep::Reword) {
				if (indices.size() != 1 || !editCommitMessage(dialog.window, L"Edit Commit Message", L"OK", message)) return;
			} else if (step == RebaseStep::Squash) {
				for (size_t i = 1; i < indices.size(); ++i) message += L"\n\n" + rows[indices[i]].message;
				if (!editCommitMessage(dialog.window, L"Squash Commits", L"Squash", message)) return;
			}
			record();
			if (fold) {
				std::set<std::wstring> group;
				for (int i : indices) group.insert(rows[i].hash);
				std::stable_partition(rows.begin() + anchor, rows.end(), [&](const auto& e) { return group.count(e.hash) != 0; });
				auto& first = rows[anchor];
				if (step == RebaseStep::Squash) {
					first.message = message;
					first.step = RebaseStep::Reword;
				} else if (first.step != RebaseStep::Reword) first.step = RebaseStep::Pick;
				for (size_t i = 1; i < indices.size(); ++i) {
					indices[i] = anchor + static_cast<int>(i);
					rows[indices[i]].step = RebaseStep::Fixup;
				}
				reselect(indices);
			} else {
				if (step == RebaseStep::Reword) rows[anchor].message = message;
				for (int i : indices) rows[i].step = step;
				select(list.cursor());
			}
		};
		auto openFile = [&](int index) {
			openCommitComparison(dialog.window, editor, root, paths, index);
		};
		dialog.accept = [&] {
			if (!IsWindowEnabled(startButton.window())) return;
			plan.entries = std::move(rows);
			dialog.finish(true);
		};
		auto cancelEdit = [&] {
			if (!changed() || confirm(dialog.window, L"Cancel Rebase", L"Discard the changes to the rebase plan?", L"Discard"))
				dialog.finish(false);
		};
		dialog.init = [&] {
			menu.create(dialog.window, dialog.instance);
			menu.keymap = &keymap;
			list.create(dialog.window, dialog.instance, 10, L"Commits", true);
			list.font(dialog.font);
			files.create(dialog.window, dialog.instance, 11, L"Changed Files");
			files.font(dialog.font);
			details = createText(dialog.window, dialog.instance, 12, L"Commit Details");
			textStyle(details, dialog.font);
			SendMessageW(details, SCI_SETWRAPMODE, SC_WRAP_WORD, 0);
			SendMessageW(details, SCI_SETREADONLY, TRUE, 0);
			scroll.create(dialog.window, dialog.instance, details);
			for (HWND target : {list.window(), files.window(), details}) dialog.bindInput(target, false);
			list.drawRow = [&](HDC dc, int i, RECT r, COLORREF color, COLORREF background) {
				const auto& entry = rows[i];
				const auto secondary = background == Appearance::background() ? Appearance::muted() : color;
				r.left += pixels(8);
				auto cell = r;
				cell.right = r.left + pixels(64);
				Appearance::label(dc, cell, verb(entry.step), entry.step == RebaseStep::Drop ? Appearance::changeColor('D') : secondary);
				cell.left = cell.right;
				cell.right += pixels(82);
				Appearance::label(dc, cell, entry.hash.substr(0, 8), secondary);
				r.left = cell.right + pixels(entry.step == RebaseStep::Fixup ? 20 : 0);
				const auto subject = entry.step == RebaseStep::Reword ? entry.message.substr(0, entry.message.find_first_of(L"\r\n")) : entry.subject;
				Appearance::label(dc, r, subject, entry.step == RebaseStep::Drop ? secondary : color);
			};
			list.onSelection = select;
			list.onOpen = [&](int) { mark(RebaseStep::Reword); };
			list.onMenu = [&](POINT point) {
				menu.open(point, list.window(), {
					{L"Pick", true, [&] { mark(RebaseStep::Pick); }, GitCommand::RebasePick},
					{L"Stop to Edit", true, [&] { mark(RebaseStep::Edit); }, GitCommand::RebaseEdit},
					{L"Reword", list.selection().size() == 1, [&] { mark(RebaseStep::Reword); }, GitCommand::RebaseReword},
					{L"Squash", list.selection().size() > 1, [&] { mark(RebaseStep::Squash); }, GitCommand::RebaseSquash},
					{L"Fixup", list.selection().size() > 1, [&] { mark(RebaseStep::Fixup); }, GitCommand::RebaseFixup},
					{L"Drop", true, [&] { mark(RebaseStep::Drop); }, GitCommand::RebaseDrop}
				}, dialog.font);
			};
			files.drawRow = [&](HDC dc, int i, RECT r, COLORREF color, COLORREF background) {
				r.left += pixels(7);
				const auto& path = paths[i];
				Appearance::label(dc, r, path.path, background == Appearance::background() && !path.status.empty() ?
					Appearance::changeColor(path.status.front()) : color);
			};
			files.onOpen = openFile;
			files.onMenu = [&](POINT point) {
				menu.open(point, files.window(), {{L"Show Diff", files.cursor() >= 0, [&] { openFile(files.cursor()); }, GitCommand::ShowDiff}}, dialog.font);
			};
			dialog.button(up, 13, L"Move Up", Icon::ArrowUp, [&] { move(false); });
			dialog.button(down, 14, L"Move Down", Icon::ArrowDown, [&] { move(true); });
			dialog.button(pick, 15, L"Pick", [&] { mark(RebaseStep::Pick); });
			dialog.button(edit, 16, L"Stop to Edit", [&] { mark(RebaseStep::Edit); });
			dialog.button(reword, 17, L"Reword", [&] { mark(RebaseStep::Reword); });
			dialog.button(squash, 18, L"Squash", Caption(L"Squash", Icon::Down), [&] {
				menu.open(below(squash.window()), squash.window(), {
					{L"Squash", true, [&] { mark(RebaseStep::Squash); }},
					{L"Fixup", true, [&] { mark(RebaseStep::Fixup); }}
				}, dialog.font);
			});
			dialog.button(drop, 19, L"Drop", [&] { mark(RebaseStep::Drop); });
			dialog.button(reset, 20, L"Reset", [&] { record(); rows = plan.entries; reselect({0}); });
			dialog.button(startButton, IDOK, L"Start Rebasing", dialog.accept);
			dialog.button(cancelButton, IDCANCEL, L"Cancel", cancelEdit);
			startButton.primary = cancelButton.framed = true;
			reselect({0});
		};
		dialog.layout = [&] {
			RECT r{}; GetClientRect(dialog.window, &r);
			const int split = (std::min)(static_cast<int>(r.right) - pixels(180), (std::max)(pixels(493), static_cast<int>(r.right * 3 / 5)));
			const int height = r.bottom - pixels(56);
			divider = {split, pixels(8), split + 1, height + pixels(8)};
			int x = pixels(8);
			auto button = [&](Button& control, int width) {
				place(control.window(), x, pixels(6), pixels(width), pixels(26));
				x += pixels(width + 2);
			};
			button(up, 26); button(down, 26); button(pick, 44); button(edit, 86);
			button(reword, 68); button(squash, 84); button(drop, 53); button(reset, 54);
			place(list.window(), pixels(7), pixels(37), split - pixels(14), height - pixels(30));
			place(files.window(), split + pixels(6), pixels(8), r.right - split - pixels(14), height / 2);
			place(details, split + pixels(10), height / 2 + pixels(18), r.right - split - pixels(32), height / 2 - pixels(13));
			place(scroll.window(), r.right - pixels(18), height / 2 + pixels(18), pixels(10), height / 2 - pixels(13));
			place(startButton.window(), r.right - pixels(242), r.bottom - pixels(38), pixels(134), pixels(27));
			place(cancelButton.window(), r.right - pixels(97), r.bottom - pixels(38), pixels(87), pixels(27));
		};
		dialog.paint = [&](HDC dc) { Appearance::fill(dc, divider, Appearance::border()); };
		dialog.shortcut = [&](HWND target, UINT, WPARAM key, LPARAM param) {
			if (target != list.window() && target != files.window()) return false;
			const auto stroke = KeyStroke::current(key);
			bool consumed = false;
			const std::vector<GitCommand> actions = target == files.window() ? std::vector<GitCommand>{GitCommand::ShowDiff} :
				std::vector<GitCommand>{GitCommand::RebasePick, GitCommand::RebaseEdit, GitCommand::RebaseReword,
					GitCommand::RebaseSquash, GitCommand::RebaseFixup, GitCommand::RebaseDrop,
					GitCommand::Undo, GitCommand::Redo, GitCommand::RebaseMoveUp, GitCommand::RebaseMoveDown};
			const auto id = keymap.action(stroke, actions, (param & (1LL << 30)) != 0, consumed);
			if (id == GitCommand::RebasePick) mark(RebaseStep::Pick);
			else if (id == GitCommand::RebaseEdit) mark(RebaseStep::Edit);
			else if (id == GitCommand::RebaseReword) mark(RebaseStep::Reword);
			else if (id == GitCommand::RebaseSquash) mark(RebaseStep::Squash);
			else if (id == GitCommand::RebaseFixup) mark(RebaseStep::Fixup);
			else if (id == GitCommand::RebaseDrop) mark(RebaseStep::Drop);
			else if (id == GitCommand::Undo || id == GitCommand::Redo) restore(id == GitCommand::Undo);
			else if (id == GitCommand::RebaseMoveUp || id == GitCommand::RebaseMoveDown) move(id == GitCommand::RebaseMoveDown);
			else if (id == GitCommand::ShowDiff) openFile(files.cursor());
			return consumed;
		};
		dialog.event = [&](UINT msg, WPARAM w, LPARAM l) {
			if (msg == WM_DESTROY) { cancel(loading); return false; }
			if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(w) == IDCANCEL)) { cancelEdit(); return true; }
			if (msg == WM_TIMER && w == 1 && loading) {
				auto task = loading;
				std::unique_lock<std::mutex> lock(task->mutex, std::try_to_lock);
				if (!lock.owns_lock() || !task->done) return true;
				KillTimer(dialog.window, 1);
				loading.reset();
				if (!task->error.empty()) showDetailsText(task->error);
				else {
					paths = std::move(task->value.files);
					files.setCount(static_cast<int>(paths.size()));
				}
				return true;
			}
			if (msg == WM_NOTIFY && reinterpret_cast<SCNotification*>(l)->nmhdr.code == SCN_UPDATEUI) scroll.repaint();
			if (msg == WM_CONTEXTMENU && reinterpret_cast<HWND>(w) == details) {
				menu.open(editorMenuPoint(details, l), details, editorMenuItems(details), dialog.font);
				return true;
			}
			return false;
		};
		return dialog.run(owner, L"Interactive Rebase", 1030, 635);
	}
}

