// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "GitMergeDialog.h"
#include "GitRemote.h"
#include "GitTree.h"
#include <filesystem>

namespace GitWorkspace
{
	namespace
	{
		using RemoteEntry = std::pair<std::wstring, std::wstring>;
		using Stop = const std::atomic_bool&;

		bool editRemote(HWND owner, const std::wstring& root, const RemoteEntry& before, bool suggestOrigin)
		{
			const bool add = before.first.empty();
			std::vector<RemoteEntry> fields{{L"Name", suggestOrigin ? L"origin" : before.first}, {L"URL", before.second}};
			std::pair<std::wstring, bool> fetch{L"Fetch remote", true};
			while (prompt(owner, add ? L"Define Remote" : L"Edit Remote", L"", fields, L"OK", &fetch)) {
				const auto& name = fields[0].second;
				const auto& url = fields[1].second;
				if (name.empty() || name[0] == L'-' || url.empty() || url.find_first_of(L"\r\n") != std::wstring::npos) {
					confirm(owner, L"Remote", L"Enter a remote name and URL.");
					continue;
				}
				if (name == before.first && url == before.second) return false;
				runOperation<bool>(owner, L"Save Remote", [=](Stop stop) {
					gitCommand(root, {L"check-ref-format", L"refs/remotes/" + name + L"/HEAD"}, stop);
					if (add) gitCommand(root, {L"remote", L"add", L"--", name, url}, stop);
					else {
						checkRemote(root, before.first, stop);
						if (name != before.first) gitCommand(root, {L"remote", L"rename", L"--", before.first, name}, stop);
						if (url != before.second) gitCommand(root, {L"remote", L"set-url", L"--", name, url}, stop);
					}
					return true;
				});
				if (fetch.second) {
					try {
						runOperation<std::string>(owner, L"Fetch", [=](Stop stop) {
							return gitCommand(root, {L"fetch", L"--", name}, stop);
						});
					} catch (const std::exception& e) {
						showDetails(owner, L"Fetch", L"The remote was saved. Fetch failed.", fromUtf8(e.what()));
					}
				}
				return true;
			}
			return false;
		}

		bool suitable(const std::vector<std::wstring>& selected, const std::wstring& flag)
		{
			const auto has = [&](const wchar_t* name) { return std::find(selected.begin(), selected.end(), name) != selected.end(); };
			if (flag == L"--no-verify") return true;
			if (flag == L"--no-commit") return !has(L"--rebase");
			if (flag == L"--rebase" && has(L"--no-commit")) return false;
			for (const auto* other : {L"--rebase", L"--ff-only", L"--no-ff", L"--squash"})
				if (flag != other && has(other)) return false;
			return true;
		}

		template<class T, class Use> void receive(std::shared_ptr<Pending<T>>& pending, Use use)
		{
			if (!pending) return;
			auto task = pending;
			std::unique_lock<std::mutex> lock(task->mutex, std::try_to_lock);
			if (!lock.owns_lock() || !task->done) return;
			pending.reset();
			lock.unlock();
			use(std::move(task->value), task->error);
		}

		struct PushPreview
		{
			Rows history, files;
			Tree tree;
			Button compare, expand, collapse, showMessage;
			EditorScroll scroll{true};
			HWND details = nullptr;
			std::vector<Commit> commits;
			std::vector<CommitFile> paths;
			std::vector<std::wstring> tips;
			std::shared_ptr<Pending<History>> loading;
			std::shared_ptr<Pending<CommitDetails>> selected;
			std::shared_ptr<Pending<PushCheck>> checking;
			PushCheck check;
			std::wstring root, notice;
			bool more = false, failed = false, fetchFailed = false;
			HWND window = nullptr, editor = nullptr;
			RECT middle{}, separator{};
			std::function<void()> changed;

			void message(const std::wstring& value)
			{
				SendMessageW(details, SCI_SETREADONLY, FALSE, 0);
				editorText(details, value);
				SendMessageW(details, SCI_STARTSTYLING, 0, 0);
				SendMessageW(details, SCI_SETSTYLING, SendMessageW(details, SCI_GETLINEENDPOSITION, 0, 0), 1);
				SendMessageW(details, SCI_SETREADONLY, TRUE, 0);
				scroll.repaint();
			}

			void reset()
			{
				cancel(loading);
				cancel(selected);
				cancel(checking);
				check = {};
				tips.clear();
				commits.clear();
				paths.clear();
				tree = {};
				more = failed = fetchFailed = false;
				notice.clear();
				history.setCount(0);
				files.setCount(0);
				message({});
				EnableWindow(compare.window(), FALSE);
			}

			void nextPage()
			{
				loading = start<History>([root = root, tips = tips, skip = commits.size()](Stop stop) {
					return readHistory(root, tips, {}, skip, stop);
				});
			}

			void load(const RemoteTarget& target)
			{
				root = target.root;
				tips.push_back(target.hash);
				const auto tip = target.tip();
				if (!tip.empty()) {
					tips.push_back(L"^" + tip);
					checking = start<PushCheck>([target](Stop stop) { return checkPush(target, stop); });
				} else {
					const auto remotes = target.branches.find(target.remote);
					if (remotes != target.branches.end())
						for (const auto& ref : remotes->second) tips.push_back(L"^" + ref.second);
				}
				nextPage();
			}

			void select()
			{
				cancel(selected);
				paths.clear();
				tree = {};
				files.setCount(0);
				EnableWindow(compare.window(), FALSE);
				std::vector<Commit> chosen;
				for (int row : history.selection()) chosen.push_back(commits[row]);
				if (chosen.empty()) { message({}); return; }
				message(chosen.size() == 1 ? chosen.front().subject : std::to_wstring(chosen.size()) + L" commits selected");
				selected = start<CommitDetails>([root = root, chosen = std::move(chosen)](Stop stop) {
					return readSelectedCommits(root, chosen, stop);
				});
			}

			void poll()
			{
				receive(loading, [&](History page, const std::wstring& error) {
					failed = !error.empty();
					more = !failed && page.more;
					if (failed) message(error);
					else {
						const bool first = commits.empty();
						commits.insert(commits.end(), std::make_move_iterator(page.commits.begin()), std::make_move_iterator(page.commits.end()));
						history.setCount(static_cast<int>(commits.size()), !first);
						if (first && !commits.empty()) history.select(0);
						if (commits.empty()) message(L"No outgoing commits.");
					}
					changed();
				});
				receive(checking, [&](PushCheck value, const std::wstring& error) {
					check = std::move(value);
					if (!error.empty()) notice = error;
					else if (check.fetch) notice = L"Fetch the remote commits before pushing.";
					else if (!check.remoteOnly.empty()) notice = L"The remote branch has " + check.remoteOnly + L" commits missing from the local branch.";
					changed();
				});
				receive(selected, [&](CommitDetails result, const std::wstring& error) {
					if (!error.empty()) { message(error); return; }
					paths = std::move(result.combinedFiles);
					const auto name = std::filesystem::path(root).filename().wstring();
					populateTree(tree, files, paths, name);
					if (!result.message.empty()) {
						const auto row = history.cursor();
						const auto revision = row < 0 ? L"" : commits[row].hash.substr(0, 9);
						message(result.message + L"\n\n" + revision + L"   " + result.author + L"  <" + result.authorEmail + L">\n" + result.authoredAt);
					}
					EnableWindow(compare.window(), !paths.empty());
				});
				if (more && !loading && history.first() + history.page() * 2 >= history.size()) nextPage();
			}

			void open(bool doubleClick)
			{
				const auto row = files.cursor();
				if (row >= 0 && tree.fileAt(row) < 0 && doubleClick) { tree.toggle(files, row); return; }
				if (paths.empty()) return;
				DiffSelection selection;
				const auto pos = tree.fileAt(row);
				std::vector<int> indices;
				std::vector<bool> seen(paths.size());
				for (int item : files.selection()) tree.addFiles(tree.rows[item].node, seen, indices);
				if (indices.size() <= 1 && (row < 0 || pos >= 0)) {
					indices.clear();
					for (int i = 0; i < static_cast<int>(paths.size()); ++i) indices.push_back(i);
				}
				for (int i : indices) {
					if (pos == i) selection.index = selection.files.size();
					selection.files.push_back(commitDiff(root, paths[i]));
				}
				if (!selection.files.empty()) viewPatch(window, editor, L"Show Diff", std::move(selection));
			}

			void expandAll(bool value)
			{
				for (auto& node : tree.nodes) node.expanded = value;
				tree.rebuild(files);
			}

			void init(Modal& dialog, HWND hostEditor, Menu& menu)
			{
				window = dialog.window;
				editor = hostEditor;
				history.create(window, dialog.instance, 20, L"Outgoing Commits", true);
				files.create(window, dialog.instance, 21, L"Changed Files", true);
				history.font(dialog.font);
				files.font(dialog.font);
				details = createText(window, dialog.instance, 22, L"Commit Details");
				textStyle(details, dialog.font);
				SendMessageW(details, SCI_STYLESETBOLD, 1, TRUE);
				SendMessageW(details, SCI_SETWRAPMODE, SC_WRAP_WORD, 0);
				SendMessageW(details, SCI_SETREADONLY, TRUE, 0);
				scroll.create(window, dialog.instance, details);
				for (auto input : {history.window(), files.window(), details}) dialog.bindInput(input, false);
				history.drawRow = [this](HDC dc, int row, RECT r, COLORREF fg, COLORREF) {
					r.left += pixels(24);
					Appearance::label(dc, r, commits[row].subject, fg);
				};
				history.onSelection = [this](int) { select(); };
				history.onOpen = [this](int) { open(false); };
				files.drawRow = [this](HDC dc, int row, RECT r, COLORREF fg, COLORREF bg) { drawTree(tree, paths, dc, row, r, fg, bg); };
				files.onDisclosure = [this](int row, int x, bool key) { return tree.disclosure(files, row, x, key); };
				files.onOpen = [this](int) { open(true); };
				files.onMenu = [this, &menu, &dialog](POINT p) {
					menu.open(p, files.window(), {{L"Show Diff", !paths.empty(), [this] { open(false); }, GitCommand::ShowDiff},
						{L"Expand All", !paths.empty(), [this] { expandAll(true); }, GitCommand::ExpandFiles},
						{L"Collapse All", !paths.empty(), [this] { expandAll(false); }, GitCommand::CollapseFiles}}, dialog.font);
				};
				dialog.button(compare, 23, L"Compare Contents", Icon::Compare, [this] { open(false); });
				dialog.button(expand, 24, L"Expand All", Icon::ExpandAll, [this] { expandAll(true); });
				dialog.button(collapse, 25, L"Collapse All", Icon::CollapseAll, [this] { expandAll(false); });
				dialog.button(showMessage, 26, L"Show Commit Message", Icon::Unified, [this, &dialog] {
					showMessage.checked = !showMessage.checked;
					showMessage.repaint();
					dialog.layout();
					InvalidateRect(window, nullptr, FALSE);
				});
				showMessage.checked = true;
			}

			void layout(int width, int bottom)
			{
				const int split = width / 2;
				const int half = showMessage.checked ? (bottom + pixels(42)) / 2 : bottom;
				middle = {split, 0, split + 1, bottom};
				separator = {split, half, width, half + 1};
				place(history.window(), 0, pixels(39), split, bottom - pixels(39));
				int x = split + pixels(6);
				for (auto* button : {&compare, &showMessage, &expand, &collapse}) {
					if (button == &expand) x = width - pixels(67);
					place(button->window(), x, pixels(6), pixels(28), pixels(26));
					x += pixels(31);
				}
				place(files.window(), split + 1, pixels(38), width - split - 1, half - pixels(38));
				for (auto control : {details, scroll.window()}) ShowWindow(control, showMessage.checked ? SW_SHOWNA : SW_HIDE);
				if (showMessage.checked) {
					place(details, split + pixels(10), half + pixels(9), width - split - pixels(26), bottom - half - pixels(16));
					place(scroll.window(), width - pixels(12), half + pixels(5), pixels(11), bottom - half - pixels(10));
				}
			}
		};
	}

	bool remoteDialog(HWND owner, HWND editor, const Keymap& keymap, RemoteTarget& target, RemoteAction action)
	{
		const bool push = action == RemoteAction::Push;
		const bool pull = action == RemoteAction::Pull;
		Modal dialog;
		Menu menu;
		Button remote, branches, submit, dismiss, options, tags, mode, skip, upstream;
		PushPreview preview;
		HWND branch = nullptr;
		RECT frame{}, label{}, bar{}, warning{};
		const auto source = target.branchSource() ? target.local : target.hash.substr(0, 9);
		bool settingText = false, delayed = false;
		auto& opts = target.pullOptions;
		auto ui = [&] {
			const bool valid = !target.remote.empty() && !target.branch.empty() && target.branch[0] != L'-' &&
				target.branch.find_first_of(L" \r\n\t") == std::wstring::npos;
			remote.setContent(target.remote.empty() ? Caption(L"Define Remote...") : Caption(target.remote, Icon::Down));
			EnableWindow(branches.window(), !target.remote.empty());
			if (push) {
				const bool fetch = preview.check.fetch && !preview.fetchFailed;
				submit.setContent(fetch ? L"Fetch" : L"Push");
				EnableWindow(submit.window(), valid && !delayed && !preview.failed && (!preview.loading || !preview.commits.empty()));
				EnableWindow(options.window(), IsWindowEnabled(submit.window()) && !fetch);
				EnableWindow(mode.window(), tags.checked);
				const bool canSet = target.branchSource() && !target.tracking() &&
					(!target.trackingRemote.empty() || !target.tip().empty());
				ShowWindow(upstream.window(), canSet ? SW_SHOWNA : SW_HIDE);
				if (!canSet) upstream.checked = target.upstream = false;
			} else {
				EnableWindow(submit.window(), valid && (pull || !target.tip().empty()));
				if (pull) {
					std::wstring text;
					for (const auto& option : opts) text += option + L"  ";
					options.setContent(Caption(text.empty() ? L"Modify options" : text, Icon::Down));
				}
			}
			InvalidateRect(dialog.window, nullptr, FALSE);
		};
		preview.changed = ui;
		auto update = [&](bool delay) {
			if (push) {
				preview.reset();
				target.lease.clear();
				target.force = false;
				KillTimer(dialog.window, 2);
				delayed = false;
				if (!target.remote.empty() && !target.branch.empty()) {
					if (delay) { delayed = true; SetTimer(dialog.window, 2, 210, nullptr); }
					else preview.load(target);
				}
			}
			ui();
		};
		const auto setBranch = [&](std::wstring name) {
			settingText = true;
			target.branch = std::move(name);
			editorText(branch, target.branch);
			SendMessageW(branch, SCI_GOTOPOS, SendMessageW(branch, SCI_GETLENGTH, 0, 0), 0);
			settingText = false;
			dialog.layout();
			update(false);
		};
		const auto switchRemote = [&](const std::wstring& name) {
			target.remote = name;
			if (name == target.trackingRemote) setBranch(target.trackingBranch);
			else if (!push && target.tip().empty() && !target.branches[name].empty()) setBranch(target.branches[name].begin()->first);
			else setBranch(target.branch);
		};
		auto chooseRemote = [&] {
			if (target.remotes.empty()) {
				try {
					if (!editRemote(dialog.window, target.root, {}, true)) return;
					auto changed = runOperation<RemoteTarget>(dialog.window, L"Read Remote", [target, push](Stop stop) {
						return readTarget(target.root, target.local, target.branchSource() ? L"" : target.hash, push, stop);
					});
					target = std::move(changed);
					switchRemote(target.remote);
				} catch (const std::exception& e) { showDetails(dialog.window, L"Define Remote", L"Cannot configure remote.", fromUtf8(e.what())); }
				return;
			}
			std::vector<Menu::Item> items;
			for (const auto& name : target.remotes) items.push_back({name, true, [&, name] { switchRemote(name); }});
			menu.open(below(remote.window()), remote.window(), std::move(items), dialog.font);
		};
		auto chooseBranch = [&] {
			std::vector<Menu::Item> items;
			for (const auto& entry : target.branches[target.remote])
				items.push_back({entry.first, true, [&, name = entry.first] { setBranch(name); }});
			if (items.empty()) items.push_back({L"No remote branches", false, {}});
			menu.open(below(branch), branch, std::move(items), dialog.font);
		};
		auto finish = [&](bool force) {
			if (!IsWindowEnabled(submit.window())) return;
			try {
				if (push && preview.check.fetch && !preview.fetchFailed) {
					if (force) return;
					try {
						target.branches[target.remote][target.branch] = runOperation<std::wstring>(dialog.window, L"Fetch", [target](Stop stop) {
							return fetchBranch(target, stop);
						});
						update(false);
					} catch (const std::exception& e) {
						preview.fetchFailed = true;
						preview.notice = L"Fetch failed. " + fromUtf8(e.what());
						ui();
					}
					return;
				}
				runOperation<bool>(dialog.window, L"Check Remote Branch", [target](Stop stop) {
					validateTarget(target, stop);
					return true;
				});
				if (force && (target.protectedBranch() || target.tip().empty() ||
					!confirm(dialog.window, L"Force Push", L"Replace the history of " + target.remote + L"/" + target.branch +
						L"? Remote commits may be lost. Git will check that the remote branch has not changed.", L"Force Push"))) return;
				target.force = force;
				target.lease = preview.check.lease;
				if (push) {
					if (!tags.checked) target.tags.clear();
					target.skipHooks = skip.checked;
					target.upstream = upstream.checked;
				}
				dialog.finish(true);
			} catch (const std::exception& e) { showDetails(dialog.window, L"Remote Branch", L"Check the selected target.", fromUtf8(e.what())); }
		};
		dialog.accept = [&] { finish(false); };
		auto modifyOptions = [&] {
			if (push) {
				menu.open(below(options.window()), options.window(), {
					{L"Push", true, dialog.accept, GitCommand::SubmitPush},
					{L"Force Push", !target.protectedBranch() && !target.tip().empty(), [&] { finish(true); }, GitCommand::ForcePush}
				}, dialog.font);
				return;
			}
			menu.openOptions(options.window(), dialog.font, [&] {
				std::vector<Menu::Item> items;
				for (const std::wstring flag : {L"--rebase", L"--ff-only", L"--no-ff", L"--squash", L"--no-commit", L"--no-verify"}) {
					const bool on = std::find(opts.begin(), opts.end(), flag) != opts.end();
					items.push_back({Menu::Toggle{flag, on}, on || suitable(opts, flag), [&, flag] {
						const auto i = std::find(opts.begin(), opts.end(), flag);
						if (i == opts.end()) opts.push_back(flag);
						else opts.erase(i);
						ui();
					}});
				}
				return items;
			});
		};
		dialog.init = [&] {
			menu.create(dialog.window, dialog.instance);
			menu.keymap = &keymap;
			dialog.button(remote, 10, L"Remote", chooseRemote);
			branch = createText(dialog.window, dialog.instance, 11, L"Remote Branch");
			textStyle(branch, dialog.font);
			dialog.bindInput(branch);
			SendMessageW(branch, SCI_CLEARCMDKEY, SCK_TAB, 0);
			SendMessageW(branch, SCI_CLEARCMDKEY, SCK_RETURN, 0);
			dialog.button(branches, 12, L"Choose Branch", Icon::Down, chooseBranch);
			dialog.button(submit, IDOK, push ? L"Push" : pull ? L"Pull" : L"Select", dialog.accept);
			dialog.button(dismiss, IDCANCEL, L"Cancel", [&] { dialog.finish(false); });
			submit.primary = dismiss.framed = true;
			remote.framed = !push;
			remote.link = push;
			options.link = pull;
			mode.framed = true;
			if (push || pull) dialog.button(options, 13, L"Modify options", push ? Caption(Icon::Down) : Caption(L"Modify options", Icon::Down), modifyOptions);
			if (push) {
				options.primary = true;
				tags.checkbox = skip.checkbox = upstream.checkbox = true;
				dialog.button(tags, 14, L"Push tags", [&] { tags.checked = !tags.checked; tags.repaint(); ui(); });
				dialog.button(mode, 15, L"Push Tags", Caption(L"All", Icon::Down), [&] {
					menu.open(below(mode.window()), mode.window(), {
						{L"All", true, [&] { target.tags = L"--tags"; mode.setContent(Caption(L"All", Icon::Down)); }},
						{L"Current Branch", true, [&] { target.tags = L"--follow-tags"; mode.setContent(Caption(L"Current Branch", Icon::Down)); }}}, dialog.font);
				});
				tags.checked = !target.tags.empty();
				if (!tags.checked) target.tags = L"--tags";
				if (target.haveHook)
					dialog.button(skip, 16, L"Skip Git hooks", [&] { skip.checked = !skip.checked; skip.repaint(); });
				dialog.button(upstream, 17, L"Set upstream", [&] { upstream.checked = !upstream.checked; upstream.repaint(); });
				preview.init(dialog, editor, menu);
				SetTimer(dialog.window, 1, 70, nullptr);
			}
			if (!push && target.tip().empty() && !target.branches[target.remote].empty()) setBranch(target.branches[target.remote].begin()->first);
			else setBranch(target.branch);
		};
		dialog.layout = [&] {
			RECT r{}; GetClientRect(dialog.window, &r);
			const int y = pixels(push ? 6 : 14);
			const int right = push ? r.right / 2 - pixels(8) : r.right - pixels(12);
			const auto dc = GetDC(dialog.window);
			const auto old = SelectObject(dc, dialog.font);
			auto measure = [&](const std::wstring& text, int padding) {
				SIZE extent{};
				GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &extent);
				return static_cast<int>(extent.cx) + pixels(padding);
			};
			const int left = push ? (std::min)(measure(source, 42), right / 3) : pixels(101);
			const int size = push ? (std::min)(target.remote.empty() ? pixels(126) : measure(target.remote, 29), right / 3) : pixels(129);
			SelectObject(dc, old);
			ReleaseDC(dialog.window, dc);
			label = {pixels(12), y, left, y + pixels(26)};
			place(remote.window(), left, y, size, pixels(26));
			const int x = left + size - (push ? 0 : 1);
			frame = {x, y, right, y + pixels(26)};
			const int height = static_cast<int>(SendMessageW(branch, SCI_TEXTHEIGHT, 0, 0));
			place(branch, x + pixels(5), y + (pixels(26) - height) / 2, right - x - pixels(31), height);
			place(branches.window(), right - pixels(24), y + 1, pixels(23), pixels(26) - 2);
			const int bottom = r.bottom - pixels(40);
			const int split = r.right - pixels(push ? 116 : 99);
			place(dismiss.window(), split - pixels(96), bottom, pixels(85), pixels(27));
			place(submit.window(), split, bottom, pixels(push ? 77 : 85), pixels(27));
			if (push) {
				place(options.window(), split + pixels(77), bottom, pixels(26), pixels(27));
				place(tags.window(), pixels(12), bottom, pixels(101), pixels(27));
				place(mode.window(), pixels(115), bottom, pixels(139), pixels(27));
				place(upstream.window(), pixels(266), bottom, pixels(136), pixels(27));
				if (target.haveHook) place(skip.window(), pixels(406), bottom, pixels(134), pixels(27));
				const int content = bottom - pixels(35);
				bar = {0, content, r.right, content + 1};
				warning = {pixels(12), content + 1, r.right - pixels(12), bottom};
				preview.layout(r.right, content);
			} else if (pull) place(options.window(), pixels(12), bottom, split - pixels(118), pixels(27));
		};
		dialog.paint = [&](HDC dc) {
			auto caption = label;
			if (!push) caption.left += pixels(10);
			drawCaption(dc, caption, push ? Caption(source, Icon::ArrowRight) : Caption(pull ? L"git pull" : L"Branch"), Appearance::text(), true);
			SetDCBrushColor(dc, Appearance::border());
			if (!push) {
				FrameRect(dc, &frame, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
				FrameRect(dc, &label, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
			} else {
				Appearance::fill(dc, {preview.middle.right, pixels(36), bar.right, pixels(36) + 1}, Appearance::border());
				Appearance::fill(dc, preview.middle, Appearance::border());
				Appearance::fill(dc, preview.separator, Appearance::border());
				Appearance::fill(dc, bar, Appearance::border());
				Appearance::label(dc, warning, preview.notice, Appearance::text());
			}
		};
		dialog.shortcut = [&](HWND input, UINT, WPARAM key, LPARAM param) {
			if (input == branch && key == VK_DOWN) { chooseBranch(); return true; }
			if (!push || input == branch || input == preview.details) return false;
			std::vector<GitCommand> actions{GitCommand::ShowDiff, GitCommand::SubmitPush, GitCommand::ForcePush, GitCommand::FetchBeforePush};
			if (input == preview.files.window()) actions.insert(actions.end(), {GitCommand::ExpandFiles, GitCommand::CollapseFiles});
			bool consumed = false;
			const auto id = keymap.action(KeyStroke::current(key), actions, (param & (1LL << 30)) != 0, consumed);
			if (id == GitCommand::ShowDiff) preview.open(false);
			else if (id == GitCommand::ExpandFiles || id == GitCommand::CollapseFiles) preview.expandAll(id == GitCommand::ExpandFiles);
			else if (id == GitCommand::FetchBeforePush && preview.check.fetch && !preview.fetchFailed) finish(false);
			else if (id == GitCommand::SubmitPush || id == GitCommand::ForcePush) finish(id == GitCommand::ForcePush);
			return consumed;
		};
		dialog.event = [&](UINT msg, WPARAM w, LPARAM l) {
			if (msg == WM_DESTROY) { cancel(preview.loading); cancel(preview.selected); cancel(preview.checking); }
			if (msg == WM_TIMER && w == 1) { preview.poll(); return true; }
			if (msg == WM_TIMER && w == 2) { update(false); return true; }
			if (msg == WM_NOTIFY) {
				auto& n = *reinterpret_cast<SCNotification*>(l);
				if (!settingText && n.nmhdr.hwndFrom == branch && n.nmhdr.code == SCN_MODIFIED &&
					(n.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) {
					target.branch = editorText(branch);
					update(true);
				}
				if (push && n.nmhdr.hwndFrom == preview.details && n.nmhdr.code == SCN_UPDATEUI) preview.scroll.repaint();
			}
			if (msg == WM_CONTEXTMENU && (reinterpret_cast<HWND>(w) == branch || (push && reinterpret_cast<HWND>(w) == preview.details))) {
				const auto input = reinterpret_cast<HWND>(w);
				menu.open(editorMenuPoint(input, l), input, editorMenuItems(input), dialog.font);
				return true;
			}
			return false;
		};
		const auto project = std::filesystem::path(target.root).filename().wstring();
		const std::wstring title = push ? (target.remotes.empty() ? L"Push Commits" : L"Push Commits to " + project) :
			pull ? (target.current.empty() ? L"Pull" : L"Pull to " + target.current) : L"Select Remote Branch";
		return dialog.run(owner, title, push ? 915 : 575, push ? 482 : 142);
	}

	void configureRemotes(HWND owner, const std::wstring& root)
	{
		Modal dialog;
		Rows list;
		Button add, edit, remove, ok;
		std::vector<RemoteEntry> entries;
		auto selection = [&](int row) {
			EnableWindow(edit.window(), row >= 0);
			EnableWindow(remove.window(), row >= 0);
		};
		auto refresh = [&] {
			entries = runOperation<std::vector<RemoteEntry>>(dialog.window, L"Read Remotes", [root](Stop stop) {
				return readRemotes(root, stop);
			});
			list.setCount(static_cast<int>(entries.size()));
			if (entries.empty()) selection(-1);
			else list.select(0);
		};
		auto change = [&](bool create, bool erase) {
			const auto row = list.cursor();
			if (!create && row < 0) return;
			try {
				if (erase) {
					const auto name = entries[row].first;
					if (!confirm(dialog.window, L"Remove Remote", L"Remove " + name + L" and its remote-tracking branches from this repository?", L"Remove")) return;
					runOperation<std::string>(dialog.window, L"Remove Remote", [=](Stop stop) {
						return gitCommand(root, {L"remote", L"remove", L"--", name}, stop);
					});
				} else {
					const bool origin = std::none_of(entries.begin(), entries.end(), [](const auto& entry) { return entry.first == L"origin"; });
					if (!editRemote(dialog.window, root, create ? RemoteEntry{} : entries[row], create && origin)) return;
				}
			} catch (const std::exception& e) { showDetails(dialog.window, L"Git Remotes", L"Git reported an error.", fromUtf8(e.what())); }
			refresh();
		};
		dialog.accept = [&] { dialog.finish(true); };
		dialog.init = [&] {
			list.create(dialog.window, dialog.instance, 10, L"Remotes");
			list.font(dialog.font);
			dialog.bindInput(list.window(), false);
			list.drawRow = [&](HDC dc, int row, RECT r, COLORREF fg, COLORREF) {
				const auto split = (std::max)(pixels(110), static_cast<int>(r.right) / 4);
				Appearance::label(dc, {pixels(7), r.top, split - pixels(7), r.bottom}, entries[row].first, fg);
				Appearance::label(dc, {split, r.top, r.right - pixels(7), r.bottom}, entries[row].second, fg);
			};
			list.onOpen = [&](int) { change(false, false); };
			list.onSelection = selection;
			list.frame = true;
			dialog.button(add, 11, L"Add Remote", Icon::Add, [&] { change(true, false); });
			dialog.button(remove, 12, L"Remove Remote", Icon::Remove, [&] { change(false, true); });
			dialog.button(edit, 13, L"Edit", [&] { change(false, false); });
			dialog.button(ok, IDOK, L"OK", dialog.accept);
			ok.primary = true;
			refresh();
		};
		dialog.layout = [&] {
			RECT r{}; GetClientRect(dialog.window, &r);
			place(add.window(), pixels(10), pixels(6), pixels(28), pixels(25));
			place(remove.window(), pixels(40), pixels(6), pixels(28), pixels(25));
			place(edit.window(), pixels(72), pixels(6), pixels(45), pixels(25));
			place(list.window(), pixels(10), pixels(58), r.right - pixels(20), r.bottom - pixels(110));
			place(ok.window(), r.right - pixels(96), r.bottom - pixels(39), pixels(84), pixels(27));
		};
		dialog.paint = [&](HDC dc) {
			RECT r{}; GetClientRect(dialog.window, &r);
			const auto split = (std::max)(pixels(110), static_cast<int>(r.right - pixels(20)) / 4) + pixels(10);
			Appearance::label(dc, {pixels(17), pixels(32), split, pixels(58)}, L"Name", Appearance::muted());
			Appearance::label(dc, {split, pixels(32), r.right, pixels(58)}, L"URL", Appearance::muted());
		};
		dialog.run(owner, L"Git Remotes", 620, 345);
	}

	UpdateMethod updateDialog(HWND owner, const RemoteTarget& target, bool rejected, bool canForce,
		const std::vector<std::wstring>& project)
	{
		Modal dialog;
		Rows destinations;
		const int listHeight = project.empty() ? 0 : (std::min)(static_cast<int>(project.size()), 7) * Rows::rowHeight() + pixels(8);
		Button merge, rebase, reset, submit, dismiss;
		UpdateMethod choice = UpdateMethod::Cancel;
		const auto name = target.remote + L"/" + target.branch;
		const auto title = rejected ? L"Push Rejected" : L"Update Project";
		auto select = [&](UpdateMethod method) {
			if (rejected) { choice = method; dialog.finish(true); return; }
			merge.checked = method == UpdateMethod::Merge;
			rebase.checked = method == UpdateMethod::Rebase;
			merge.repaint();
			rebase.repaint();
		};
		dialog.accept = [&] {
			choice = rebase.checked ? UpdateMethod::Rebase : UpdateMethod::Merge;
			dialog.finish(true);
		};
		dialog.init = [&] {
			dialog.button(merge, rejected ? IDOK : 11, rejected ? L"Merge" : L"Merge incoming changes into the current branch",
				[&] { select(UpdateMethod::Merge); });
			dialog.button(rebase, 12, rejected ? L"Rebase" : L"Rebase the current branch on top of incoming changes",
				[&] { select(UpdateMethod::Rebase); });
			if (!project.empty()) {
				destinations.create(dialog.window, dialog.instance, 14, L"Project branches");
				destinations.font(dialog.font);
				destinations.frame = true;
				destinations.drawRow = [&](HDC dc, int row, RECT box, COLORREF fg, COLORREF) {
					box.left += pixels(6);
					Appearance::label(dc, box, project[row], fg);
				};
				destinations.setCount(static_cast<int>(project.size()));
			}
			if (project.empty() && (!rejected || canForce)) {
				dialog.button(reset, 13, rejected ? L"Force Push" : L"Reset to Remote Branch...", [&] {
					if (!rejected && !confirm(dialog.window, L"Reset to Remote Branch",
						L"Reset " + target.current + L" to " + name + L"? Local commits will be removed from this branch.", L"Reset")) return;
					if (rejected && !confirm(dialog.window, L"Force Push",
						L"Replace the history of " + name + L"? Remote commits may be lost.", L"Force Push")) return;
					choice = rejected ? UpdateMethod::Force : UpdateMethod::Reset;
					dialog.finish(true);
				});
			}
			dialog.button(dismiss, IDCANCEL, L"Cancel", [&] { dialog.finish(false); });
			dismiss.framed = true;
			if (rejected) merge.primary = rebase.framed = true;
			else {
				merge.checkbox = rebase.checkbox = true;
				select(UpdateMethod::Merge);
				dialog.button(submit, IDOK, L"OK", dialog.accept);
				submit.primary = true;
			}
		};
		dialog.layout = [&] {
			RECT r{}; GetClientRect(dialog.window, &r);
			const auto y = r.bottom - pixels(39);
			place(dismiss.window(), r.right - pixels(99), y, pixels(85), pixels(27));
			if (rejected) {
				place(merge.window(), r.right - pixels(288), y, pixels(87), pixels(27));
				place(rebase.window(), r.right - pixels(194), y, pixels(87), pixels(27));
				if (canForce) place(reset.window(), pixels(12), y, pixels(112), pixels(27));
			} else {
				if (!project.empty()) place(destinations.window(), pixels(14), pixels(39), r.right - pixels(28), listHeight - pixels(6));
				place(merge.window(), pixels(13), pixels(45) + listHeight, r.right - pixels(26), pixels(29));
				place(rebase.window(), pixels(13), pixels(77) + listHeight, r.right - pixels(26), pixels(29));
				if (project.empty()) place(reset.window(), pixels(12), y, pixels(215), pixels(27));
				place(submit.window(), r.right - pixels(194), y, pixels(87), pixels(27));
			}
		};
		dialog.paint = [&](HDC dc) {
			RECT r{}; GetClientRect(dialog.window, &r);
			if (rejected) {
				const auto text = L"Push to " + name + L" was rejected. Update " + target.current + L" and try pushing again.";
				RECT area{pixels(17), pixels(16), r.right - pixels(17), r.bottom - pixels(50)};
				SetTextColor(dc, Appearance::text());
				SetBkMode(dc, TRANSPARENT);
				DrawTextW(dc, text.c_str(), -1, &area, DT_WORDBREAK | DT_NOPREFIX);
			} else Appearance::label(dc, {pixels(17), pixels(10), r.right - pixels(17), pixels(38)},
				project.empty() ? L"Update " + target.current + L" from " + name : L"Update tracked branches in this project", Appearance::text());
		};
		dialog.run(owner, title, project.empty() ? 530 : 640, rejected ? 168 : 219 + MulDiv(listHeight, 96, pixels(96)));
		return choice;
	}
}
