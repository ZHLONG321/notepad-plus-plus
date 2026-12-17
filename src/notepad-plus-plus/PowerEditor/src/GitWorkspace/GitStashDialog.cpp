// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "GitStashDialog.h"
#include "GitTree.h"

namespace GitWorkspace
{
	void drawStashRoot(HDC dc, int right, const Snapshot& source)
	{
		Appearance::label(dc, {pixels(12), pixels(8), pixels(125), pixels(30)}, L"Git root", Appearance::muted());
		Appearance::label(dc, {pixels(128), pixels(8), right - pixels(12), pixels(30)}, source.root, Appearance::text());
		Appearance::label(dc, {pixels(12), pixels(32), pixels(125), pixels(54)}, L"Current branch", Appearance::muted());
		Appearance::label(dc, {pixels(128), pixels(32), right - pixels(12), pixels(54)}, source.branch, Appearance::text());
	}

	std::vector<std::wstring> stashDialog(HWND owner, const Snapshot& source)
	{
		Modal dialog;
		Button keep, untracked, save, cancel;
		EditorScroll scroll{true};
		Menu menu;
		HWND message = nullptr;
		std::vector<std::wstring> args;
		dialog.accept = [&] {
			args = {L"stash", L"push"};
			if (keep.checked) args.push_back(L"--keep-index");
			if (untracked.checked) args.push_back(L"--include-untracked");
			const auto text = editorText(message);
			const auto start = text.find_first_not_of(L" \r\n\t");
			if (start != std::wstring::npos) {
				args.push_back(L"--message");
				args.push_back(text.substr(start, text.find_last_not_of(L" \r\n\t") - start + 1));
			}
			dialog.finish(true);
		};
		dialog.init = [&] {
			message = createText(dialog.window, dialog.instance, 5, L"Stash Message");
			textStyle(message, dialog.font);
			dialog.bindInput(message, false);
			SendMessageW(message, SCI_SETWRAPMODE, SC_WRAP_WORD, 0);
			scroll.create(dialog.window, dialog.instance, message);
			menu.create(dialog.window, dialog.instance);
			dialog.button(keep, 6, L"Keep index", [&] { keep.checked = !keep.checked; keep.repaint(); });
			dialog.button(untracked, 7, L"Include untracked", [&] { untracked.checked = !untracked.checked; untracked.repaint(); });
			dialog.button(save, IDOK, L"Create Stash", dialog.accept);
			dialog.button(cancel, IDCANCEL, L"Cancel", [&] { dialog.finish(false); });
			keep.checkbox = untracked.checkbox = cancel.framed = save.primary = true;
		};
		dialog.layout = [&] {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			place(message, pixels(13), pixels(82), rect.right - pixels(38), rect.bottom - pixels(166));
			place(scroll.window(), rect.right - pixels(23), pixels(82), pixels(10), rect.bottom - pixels(166));
			place(keep.window(), pixels(8), rect.bottom - pixels(78), pixels(116), pixels(26));
			place(untracked.window(), pixels(128), rect.bottom - pixels(78), pixels(160), pixels(26));
			place(save.window(), rect.right - pixels(225), rect.bottom - pixels(38), pixels(120), pixels(27));
			place(cancel.window(), rect.right - pixels(97), rect.bottom - pixels(38), pixels(85), pixels(27));
		};
		dialog.paint = [&](HDC dc) {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			drawStashRoot(dc, rect.right, source);
			Appearance::label(dc, {pixels(12), pixels(57), rect.right, pixels(79)}, L"Message", Appearance::text());
			RECT frame{pixels(11), pixels(80), rect.right - pixels(11), rect.bottom - pixels(82)};
			SetDCBrushColor(dc, Appearance::border());
			FrameRect(dc, &frame, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
		};
		dialog.event = [&](UINT msg, WPARAM w, LPARAM l) {
			if (msg == WM_NOTIFY && reinterpret_cast<SCNotification*>(l)->nmhdr.code == SCN_UPDATEUI) scroll.repaint();
			if (msg != WM_CONTEXTMENU || reinterpret_cast<HWND>(w) != message) return false;
			menu.open(editorMenuPoint(message, l), message, editorMenuItems(message), dialog.font);
			return true;
		};
		dialog.run(owner, L"Stash", 530, 302);
		return args;
	}

	void viewStash(HWND owner, HWND editor, const std::wstring& root, const StashInfo& item, const Keymap& keys)
	{
		const auto files = runOperation<std::vector<CommitFile>>(owner, L"Read Stash", [root, item](const std::atomic_bool& stop) {
			return stashFiles(root, item, stop);
		});
		Modal dialog;
		FileSelector selector;
		auto& list = selector.rows;
		Button close;
		std::shared_ptr<DocumentPage> preview;
		HWND pane = nullptr;
		DiffSelection selection;
		for (const auto& file : files) {
			DiffRequest request;
			request.root = root;
			request.left = {file.status.front() == L'A' ? L"" : file.parent,
				file.originalPath.empty() ? file.path : file.originalPath, file.parent.empty() ? L"Empty" : file.parent.substr(0, 10)};
			request.right = {file.status.front() == L'D' ? L"" : file.revision, file.path, item.id};
			selection.files.push_back(std::move(request));
		}
		dialog.accept = [&] { dialog.finish(true); };
		dialog.init = [&] {
			selector.create(dialog.window, dialog.instance, dialog.font, 6, L"Stash Files");
			dialog.bindInput(list.window(), false);
			dialog.shortcut = [&](HWND input, UINT, WPARAM key, LPARAM param) {
				if (input != list.window()) return false;
				bool consumed = false;
				const auto id = keys.action(KeyStroke::current(key),
					{GitCommand::ExpandFiles, GitCommand::CollapseFiles, GitCommand::GroupFiles, GitCommand::ShowDiff},
					(param & (1LL << 30)) != 0, consumed);
				if (id == GitCommand::ShowDiff && selector.cursor() >= 0 && pane) focus(pane);
				else selector.handle(id);
				return consumed;
			};
			selector.files(files);
			if (!files.empty()) {
				preview = makeModalGitDiffPage(selection, editor, dialog, [&](size_t index) {
					selection.index = index;
					selector.select(static_cast<int>(index), true);
				});
				pane = preview->window(editor, dialog.window, dialog.instance);
				ShowWindow(pane, SW_SHOWNA);
				selector.onSelect = [&](int i) {
					if (i < 0 || static_cast<size_t>(i) == selection.index) return;
					selection.index = i;
					reuseGitDiffPage(*preview, selection, {});
				};
				selector.open = [&](int) { focus(pane); };
			}
			dialog.button(close, IDOK, L"Close", dialog.accept);
			close.framed = true;
		};
		dialog.layout = [&] {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			const int split = (std::min)(pixels(270), static_cast<int>(rect.right / 3));
			selector.layoutTools(pixels(6), pixels(6));
			place(list.window(), pixels(6), pixels(32), split - pixels(9), rect.bottom - pixels(78));
			if (pane) place(pane, split, pixels(6), rect.right - split - pixels(6), rect.bottom - pixels(52));
			place(close.window(), rect.right - pixels(96), rect.bottom - pixels(38), pixels(84), pixels(27));
		};
		dialog.event = [&](UINT msg, WPARAM, LPARAM) {
			if (msg == WM_DESTROY) { preview.reset(); pane = nullptr; }
			return false;
		};
		dialog.run(owner, L"Paths Affected by " + item.id, 1040, 645);
	}

	bool unstashDialog(HWND owner, HWND editor, const Snapshot& source, const Keymap& keys,
		const std::function<bool(HWND, const StashInfo&, const std::vector<std::wstring>&)>& apply)
	{
		Modal dialog;
		Rows list;
		Button view, drop, clear, pop, index, submit, close;
		HWND branch = nullptr;
		std::wstring note;
		auto load = [&](HWND window) {
			return runOperation<std::vector<StashInfo>>(window, L"Read Stashes",
				[root = source.root](const std::atomic_bool& stop) { return readStashes(root, stop); });
		};
		auto items = load(owner);
		auto update = [&] {
			const bool selected = list.cursor() >= 0 && static_cast<size_t>(list.cursor()) < items.size();
			const auto name = editorText(branch);
			const bool create = !name.empty();
			if (create || !IsWindowEnabled(pop.window())) pop.checked = index.checked = create;
			EnableWindow(pop.window(), !create);
			EnableWindow(index.window(), !create);
			pop.repaint(); index.repaint();
			EnableWindow(view.window(), selected);
			EnableWindow(drop.window(), selected);
			EnableWindow(clear.window(), !items.empty());
			note.clear();
			if (create && (name.front() == L'-' || name == L"HEAD" || name.find(L"@{") != std::wstring::npos))
				note = L"Invalid branch name.";
			else if (create && std::any_of(source.refs.begin(), source.refs.end(),
				[&](const Ref& ref) { return ref.name == L"refs/heads/" + name; }))
				note = L"This branch already exists.";
			else if (items.empty()) note = L"No stashed changes.";
			submit.setContent(create ? L"Branch" : pop.checked ? L"Pop Stash" : L"Apply Stash");
			EnableWindow(submit.window(), selected && note.empty());
			InvalidateRect(dialog.window, nullptr, FALSE);
		};
		auto refresh = [&] {
			items = load(dialog.window);
			list.setCount(static_cast<int>(items.size()));
			if (!items.empty()) list.select(0);
			update();
		};
		auto remove = [&](bool all) {
			if (items.empty() || list.cursor() < 0) return;
			const auto selected = items[list.cursor()];
			const auto title = all ? L"Clear Stashes" : L"Drop Stash";
			if (!confirm(dialog.window, title, all ? L"Remove all stashes? This cannot be undone." :
				L"Remove " + selected.id + L"? This cannot be undone.", all ? L"Clear" : L"Drop")) return;
			try {
				runOperation<std::string>(dialog.window, title, [root = source.root, items, selected, all](const std::atomic_bool& stop) {
					if (!all) {
						checkStash(root, selected, stop);
						return gitCommand(root, {L"stash", L"drop", selected.id}, stop);
					}
					const auto current = readStashes(root, stop);
					if (current.size() != items.size() || !std::equal(current.begin(), current.end(), items.begin(),
						[](const StashInfo& a, const StashInfo& b) { return a.hash == b.hash; }))
						throw std::runtime_error("The stash list changed. Review it again.");
					return gitCommand(root, {L"stash", L"clear"}, stop);
				});
			} catch (const std::exception& error) { showDetails(dialog.window, title, {}, fromUtf8(error.what())); }
			refresh();
		};
		dialog.accept = [&] {
			if (!IsWindowEnabled(submit.window()) || list.cursor() < 0) return;
			const auto item = items[list.cursor()];
			const auto name = editorText(branch);
			std::vector<std::wstring> args{L"stash"};
			if (!name.empty()) {
				args.push_back(L"branch");
				args.push_back(name);
			} else {
				args.push_back(pop.checked ? L"pop" : L"apply");
				if (index.checked) args.push_back(L"--index");
			}
			args.push_back(item.id);
			if (apply(dialog.window, item, args)) dialog.finish(true);
			else refresh();
		};
		dialog.init = [&] {
			list.create(dialog.window, dialog.instance, 5, L"Stashes");
			list.font(dialog.font);
			list.setCount(static_cast<int>(items.size()));
			if (!items.empty()) list.select(0);
			list.drawRow = [&](HDC dc, int i, RECT rect, COLORREF text, COLORREF) {
				rect.left += pixels(5);
				Appearance::label(dc, rect, items[i].id + L"  " + items[i].subject, text);
			};
			list.onSelection = [&](int) { update(); };
			auto inspect = [&] {
				if (list.cursor() < 0) return;
				try { viewStash(dialog.window, editor, source.root, items[list.cursor()], keys); }
				catch (const std::exception& error) { showDetails(dialog.window, L"View Stash", {}, fromUtf8(error.what())); }
			};
			list.onOpen = [inspect](int) { inspect(); };
			dialog.button(view, 6, L"View", inspect);
			dialog.button(drop, 7, L"Drop", [&] { remove(false); });
			dialog.button(clear, 8, L"Clear", [&] { remove(true); });
			branch = createText(dialog.window, dialog.instance, 9, L"As new branch");
			textStyle(branch, dialog.font);
			dialog.bindInput(branch);
			dialog.button(pop, 10, L"Pop stash", [&] { pop.checked = !pop.checked; update(); });
			dialog.button(index, 11, L"Reinstate index", [&] { index.checked = !index.checked; index.repaint(); });
			dialog.button(submit, IDOK, L"Apply Stash", dialog.accept);
			dialog.button(close, IDCANCEL, L"Close", [&] { dialog.finish(false); });
			pop.checkbox = index.checkbox = submit.primary = true;
			view.framed = drop.framed = clear.framed = close.framed = true;
			update();
		};
		dialog.layout = [&] {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			place(list.window(), pixels(12), pixels(81), rect.right - pixels(121), rect.bottom - pixels(222));
			int y = pixels(81);
			for (auto button : {&view, &drop, &clear}) {
				place(button->window(), rect.right - pixels(100), y, pixels(88), pixels(26));
				y += pixels(33);
			}
			place(branch, pixels(132), rect.bottom - pixels(128), rect.right - pixels(146), pixels(22));
			place(pop.window(), pixels(8), rect.bottom - pixels(98), pixels(117), pixels(25));
			place(index.window(), pixels(128), rect.bottom - pixels(98), pixels(147), pixels(25));
			place(submit.window(), rect.right - pixels(225), rect.bottom - pixels(38), pixels(120), pixels(27));
			place(close.window(), rect.right - pixels(97), rect.bottom - pixels(38), pixels(85), pixels(27));
		};
		dialog.paint = [&](HDC dc) {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			drawStashRoot(dc, rect.right, source);
			Appearance::label(dc, {pixels(12), pixels(57), rect.right, pixels(79)}, L"Stashes", Appearance::text());
			Appearance::label(dc, {pixels(12), rect.bottom - pixels(132), pixels(128), rect.bottom - pixels(105)},
				L"As new branch", Appearance::text());
			Appearance::label(dc, {pixels(12), rect.bottom - pixels(71), rect.right - pixels(12), rect.bottom - pixels(47)},
				note, Appearance::muted());
			RECT frame{pixels(129), rect.bottom - pixels(131), rect.right - pixels(12), rect.bottom - pixels(103)};
			SetDCBrushColor(dc, Appearance::border());
			FrameRect(dc, &frame, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
		};
		dialog.event = [&](UINT msg, WPARAM, LPARAM l) {
			if (msg == WM_NOTIFY) {
				const auto change = reinterpret_cast<SCNotification*>(l);
				if (change->nmhdr.hwndFrom == branch && change->nmhdr.code == SCN_MODIFIED &&
					(change->modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) update();
			}
			return false;
		};
		return dialog.run(owner, L"Unstash Changes", 650, 455);
	}
}

