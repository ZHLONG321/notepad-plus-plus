// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "GitChanges.h"
#include "GitCodeEditor.h"
#include "GitTree.h"


namespace GitWorkspace
{


	// Limit whitespace matching to each original change. A display option may
	// hide a line, but must never match it against a different Git change.
	LineComparison compareSelectable(FileContents file, int policy, bool words, const std::atomic_bool& stop)
	{
		if (!policy) return compareForDisplay(std::move(file.before), std::move(file.after), 0, words, stop, std::move(file.blocks));
		LineComparison result;
		auto slice = [](const DiffText& content, size_t start, size_t end) {
			return DiffText(content.bytes.substr(content.lines[start], content.lines[end] - content.lines[start]));
		};
		for (const auto& change : file.blocks) {
			if (stop) throw std::runtime_error("Cancelled");
			auto part = compareForDisplay(slice(file.before, change.leftBegin, change.leftEnd),
				slice(file.after, change.rightBegin, change.rightEnd), policy, words, stop);
			for (auto block : part.blocks) {
				block.leftBegin += change.leftBegin; block.leftEnd += change.leftBegin;
				block.rightBegin += change.rightBegin; block.rightEnd += change.rightBegin;
				result.blocks.push_back(block);
			}
			for (int side = 0; side < 2; ++side) {
				const size_t first = side ? change.rightBegin : change.leftBegin;
				const auto base = (side ? file.after : file.before).lines[first];
				for (const auto& span : part.words[side])
					result.words[side].push_back({span.line + first, span.start + base, span.end + base});
			}
		}
		return result;
	}

	// The same per-line choices are available in a standalone comparison and
	// in the file picker. A split changelist can only include its own lines.
	class LinePicker
	{
		Modal& dialog;
		const Keymap& keymap;
		ChangeSide mode;
		bool forCommit;
		LineSelection* current = nullptr;
		const LineSelection* membership = nullptr;
		std::wstring emptyText;
		struct Pane {
			GitCodeEditor code;
			HWND editor = nullptr;
			EditorScroll vertical{true}, horizontal{false};
		};
		Pane panes[3];
		DiffFolds folds;
		DiffScroll scroll[2];
		Button previous, following, viewer, whitespace, collapseButton, settings;
		Hint hint;
		RECT captions[2]{}, includeAll{}, summary{}, divider{};
		size_t hovered[3]{SIZE_MAX, SIZE_MAX, SIZE_MAX};
		Menu menu;
		bool scrolling = false, shown = true, unified = false, collapse = false, syncScroll = true, words = true;
		int selectedBlock = -1, policy = 0, lastEditor = 1;
		LineComparison view;
		std::shared_ptr<Pending<LineComparison>> comparing;
		std::vector<size_t> starts;
		std::wstring findText, noticeText;

		bool allowed(int side, size_t line) const {
			return !membership || (side ? membership->added[line] : membership->removed[line]);
		}

		LRESULT send(int side, UINT message, WPARAM w = 0, LPARAM l = 0) {
			return SendMessageW(panes[side].editor, message, w, l);
		}

		std::pair<size_t, size_t> lineLimit(const DiffBlock& block, int side) {
			return side ? std::make_pair(block.rightBegin, block.rightEnd) : std::make_pair(block.leftBegin, block.leftEnd);
		}

		size_t firstRow(size_t index, int side) const {
			const auto& block = view.blocks[index];
			if (!unified) return side ? block.rightBegin : block.leftBegin;
			return starts[index] + (side ? block.leftEnd - block.leftBegin : 0);
		}

		size_t anchor(size_t index) {
			return (std::min)(firstRow(index, 1), static_cast<size_t>(send(unified ? 2 : 1, SCI_GETLINECOUNT) - 1));
		}

		int lineState(const DiffBlock& block) { return current->state(block, membership); }

		void updateBlock(size_t index) {
			const auto& block = view.blocks[index];
			const int state = lineState(block);
			const int blockPane = unified ? 2 : 1;
			const auto first = anchor(index);
			for (int side = 0; side < 2; ++side) {
				const auto limits = lineLimit(block, side);
				const auto& flags = side ? current->added : current->removed;
				const int pane = unified ? 2 : side;
				size_t row = firstRow(index, side);
				for (size_t n = limits.first; n < limits.second; ++n, ++row) {
					for (int marker : {1, 3, 7 + side * 2, 8 + side * 2}) send(pane, SCI_MARKERDELETE, row, marker);
					if (diffCheck(state, pane == blockPane && row == first, allowed(side, n), row == hovered[pane]) == DiffCheck::Line)
						send(pane, SCI_MARKERADD, row, flags[n] ? 3 : 1);
					send(pane, SCI_MARKERADD, row, (flags[n] && allowed(side, n) ? 7 : 8) + side * 2);
				}
			}
			for (int marker : {4, 5, 6}) send(blockPane, SCI_MARKERDELETE, first, marker);
			if (diffCheck(state, true, false, false) == DiffCheck::Block)
				send(blockPane, SCI_MARKERADD, first, 4 + state);
		}

		void notify() {
			InvalidateRect(dialog.window, &includeAll, FALSE);
			InvalidateRect(dialog.window, &summary, FALSE);
			InvalidateRect(dialog.window, &divider, FALSE);
			if (changed) changed();
		}

		void checkBlock(const DiffBlock& block, bool enabled) { current->include(block, enabled, membership); }
		int allState() { return current->state(membership); }

		void setText(int pane, const char* text) {
			send(pane, SCI_SETREADONLY, FALSE);
			send(pane, SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(text));
			send(pane, SCI_GOTOPOS, 0);
			send(pane, SCI_SETREADONLY, TRUE);
		}

		void buildUnified() {
			std::string text;
			std::vector<std::string> numbers;
			std::vector<DiffBlock> ranges;
			const auto& file = current->file;
			starts.clear();
			size_t left = 0, right = 0;
			auto append = [&](size_t a, size_t b) {
				const auto& line = b == SIZE_MAX ? file.before.keys[a] : file.after.keys[b];
				text += line;
				if (line.empty() || line.back() != '\n') text += '\n';
				numbers.push_back((a == SIZE_MAX ? std::string{} : std::to_string(a + 1)) +
					"   " + (b == SIZE_MAX ? std::string{} : std::to_string(b + 1)));
			};
			for (const auto& block : view.blocks) {
				while (left < block.leftBegin && right < block.rightBegin) append(left++, right++);
				starts.push_back(numbers.size());
				while (left < block.leftEnd) append(left++, SIZE_MAX);
				while (right < block.rightEnd) append(SIZE_MAX, right++);
				ranges.push_back({starts.back(), numbers.size(), 0, 0});
			}
			while (left < file.before.count() && right < file.after.count()) append(left++, right++);
			setText(2, text.c_str());
			send(2, SCI_MARGINTEXTCLEARALL);
			for (size_t row = 0; row < numbers.size(); ++row)
				send(2, SCI_MARGINSETTEXT, row, reinterpret_cast<LPARAM>(numbers[row].c_str()));
			if (collapse) collapseContext(ranges, 0, numbers.size(), [&](size_t first, size_t end) {
				folds.hide(panes[2].editor, 0, first, end);
			});
		}

		void highlight() {
			for (int side = 0; side < 2; ++side) {
				const auto pane = unified ? 2 : side;
				send(pane, SCI_SETINDICATORCURRENT, 8 + side);
				send(pane, SCI_INDICATORCLEARRANGE, 0, send(pane, SCI_GETLENGTH));
				if (!words) continue;
				size_t index = 0;
				for (const auto& span : view.words[side]) {
					size_t start = span.start;
					if (unified) {
						while (index < view.blocks.size() && span.line >= lineLimit(view.blocks[index], side).second) ++index;
						if (index == view.blocks.size()) break;
						const auto row = firstRow(index, side) + span.line - lineLimit(view.blocks[index], side).first;
						const auto source = (side ? current->file.after : current->file.before).lines[span.line];
						start = static_cast<size_t>(send(2, SCI_POSITIONFROMLINE, row)) + span.start - source;
					}
					send(pane, SCI_INDICATORFILLRANGE, start, span.end - span.start);
				}
			}
		}

		void present() {
			scrolling = true;
			folds.reset();
			for (int i = 0; i < 3; ++i) {
				hovered[i] = SIZE_MAX;
				send(i, SCI_MARKERDELETEALL, static_cast<WPARAM>(-1));
				const auto lines = static_cast<size_t>(send(i, SCI_GETLINECOUNT));
				send(i, SCI_SHOWLINES, 0, lines - 1);
				if (current && !unified && i < 2 && collapse)
					collapseContext(view.blocks, i, lines, [&](size_t first, size_t end) { folds.hide(panes[i].editor, i, first, end); });
			}
			if (current && unified) buildUnified();
			for (size_t i = 0; i < view.blocks.size(); ++i) updateBlock(i);
			highlight();
			for (auto& side : scroll) side.remember();
			scrolling = false;
			EnableWindow(previous.window(), !view.blocks.empty());
			EnableWindow(following.window(), !view.blocks.empty());
			InvalidateRect(dialog.window, nullptr, FALSE);
		}

		void compare() {
			cancel(comparing);
			KillTimer(dialog.window, 2);
			noticeText.clear();
			if (!current) return;
			if (!policy && !words) {
				view = {};
				appliedPolicy = 0;
				selectedBlock = -1;
				view.blocks = current->file.blocks;
				present();
				return;
			}
			comparing = start<LineComparison>([file = current->file, mode = policy, mark = words](const std::atomic_bool& stop) mutable {
				return compareSelectable(std::move(file), mode, mark, stop);
			});
			SetTimer(dialog.window, 2, 45, nullptr);
		}

		void poll() {
			auto task = comparing;
			std::unique_lock<std::mutex> guard(task->mutex, std::try_to_lock);
			if (!guard.owns_lock() || !task->done) return;
			KillTimer(dialog.window, 2);
			comparing.reset();
			if (!task->error.empty()) {
				noticeText = task->error;
				InvalidateRect(dialog.window, &summary, FALSE);
				return;
			}
			view = std::move(task->value);
			if (policy != 0 || appliedPolicy != 0) {
				selectedBlock = -1;
				present();
			} else highlight();
			appliedPolicy = policy;
		}
		int appliedPolicy = 0;

		void navigate(bool forward) {
			if (view.blocks.empty()) return;
			const int count = static_cast<int>(view.blocks.size());
			const int step = forward ? 1 : -1;
			int next = selectedBlock < 0 ? (forward ? 0 : count - 1) : selectedBlock + step;
			while (next >= 0 && next < count && lineState(view.blocks[next]) < 0) next += step;
			if (next < 0 || next >= count) return;
			selectedBlock = next;
			scrolling = true;
			for (int side = 0; side < (unified ? 1 : 2); ++side) {
				const auto pane = unified ? 2 : side;
				const auto line = (std::min)(firstRow(selectedBlock, side), static_cast<size_t>(send(pane, SCI_GETLINECOUNT) - 1));
				send(pane, SCI_GOTOLINE, line);
				const auto start = send(pane, SCI_VISIBLEFROMDOCLINE, line);
				send(pane, SCI_SETFIRSTVISIBLELINE, start > 3 ? start - 3 : 0);
			}
			for (auto& side : scroll) side.remember();
			scrolling = false;
		}

		void find() {
			noticeText = findInDiff(dialog.window, panes[unified ? 2 : lastEditor].editor, findText) ? L"" : L"No matches";
			InvalidateRect(dialog.window, &summary, FALSE);
		}

		bool shortcut(HWND target, UINT, WPARAM key, LPARAM param) {
			if (!current || (target != panes[0].editor && target != panes[1].editor && target != panes[2].editor)) return false;
			bool handled = false;
			std::vector<GitCommand> actions{GitCommand::NextDifference, GitCommand::PreviousDifference, GitCommand::Find, GitCommand::SwitchPane};
			if (fileStep) actions.insert(actions.end(), {GitCommand::NextFile, GitCommand::PreviousFile});
			const auto id = keymap.action(KeyStroke::current(key), actions, (param & (1LL << 30)) != 0, handled);
			if (id == GitCommand::NextFile || id == GitCommand::PreviousFile) fileStep(id == GitCommand::NextFile);
			else if (id == GitCommand::Find) find();
			else if (id == GitCommand::SwitchPane) { if (!unified) focus(panes[target == panes[0].editor ? 1 : 0].editor); }
			else if (id != GitCommand::None) navigate(id == GitCommand::NextDifference);
			return handled;
		}

		// Translate only displayed changed rows back to the two original documents.
		template<class Visit> void visitRows(int pane, size_t begin, size_t end, Visit visit) {
			for (size_t i = 0; i < view.blocks.size(); ++i) {
				for (int side = 0; side < 2; ++side) {
					if (!unified && side != pane) continue;
					const auto source = lineLimit(view.blocks[i], side);
					const auto first = firstRow(i, side);
					const auto last = first + source.second - source.first;
					for (size_t row = (std::max)(first, begin); row < (std::min)(last, end); ++row) {
						const size_t line = row - first + source.first;
						if (allowed(side, line)) visit(i, side, line);
					}
				}
			}
		}

	public:
		std::function<void()> changed;
		std::function<void(bool)> fileStep;

		void show(bool visible) {
			shown = visible;
			for (int i = 0; i < 3; ++i) {
				const int state = visible && (unified == (i == 2)) ? SW_SHOWNA : SW_HIDE;
				auto& pane = panes[i];
				ShowWindow(pane.editor, state);
				ShowWindow(pane.horizontal.window(), state);
				ShowWindow(pane.vertical.window(), state);
			}
			for (auto control : {&previous, &following, &viewer, &whitespace, &collapseButton, &settings})
				ShowWindow(control->window(), visible ? SW_SHOWNA : SW_HIDE);
		}

		LinePicker(Modal& owner, const Keymap& keys, ChangeSide side = ChangeSide::Working, bool commit = false)
			: dialog(owner), keymap(keys), mode(side), forCommit(commit) {}
		~LinePicker() { destroy(); }

		void destroy() {
			current = nullptr;
			membership = nullptr;
			cancel(comparing);
			for (auto& pane : panes) pane.editor = nullptr;
			folds.reset();
			for (auto& pane : panes) pane.code.destroy();
		}

		void create() {
			for (int i = 0; i < 3; ++i) {
				auto& pane = panes[i];
				pane.editor = pane.code.create(dialog.window, dialog.instance, i == 2 ? 20 : 10 + i,
					i == 2 ? L"Unified Diff" : i ? L"Your version" : L"Base version");
				const auto technology = send(i, SCI_GETTECHNOLOGY);
				if (technology == SC_TECHNOLOGY_DIRECTWRITE || technology == SC_TECHNOLOGY_DIRECTWRITERETAIN)
					send(i, SCI_SETTECHNOLOGY, SC_TECHNOLOGY_DIRECTWRITEDC);
				send(i, SCI_SETMARGINWIDTHN, 0, pixels(i == 2 ? 78 : 43));
				send(i, SCI_SETMARGINTYPEN, 0, i == 2 ? SC_MARGIN_RTEXT : SC_MARGIN_NUMBER);
				send(i, SCI_SETMARGINWIDTHN, 1, 0);
				send(i, SCI_SETMARGINTYPEN, 2, SC_MARGIN_SYMBOL);
				send(i, SCI_SETMARGINMASKN, 2, 0x7e);
				send(i, SCI_SETMARGINWIDTHN, 2, pixels(21));
				send(i, SCI_SETMARGINSENSITIVEN, 2, TRUE);
				defineSelectionMarkers(pane.editor);
				for (int side = 0; side < 2; ++side) {
					const auto color = Appearance::changeColor(side ? L'A' : L'D');
					for (int marker : {7, 8}) {
						send(i, SCI_MARKERDEFINE, marker + 2 * side, SC_MARK_BACKGROUND);
						send(i, SCI_MARKERSETBACK, marker + 2 * side,
							Appearance::blend(Appearance::background(), color, marker == 7 ? 30 : 10));
					}
					send(i, SCI_INDICSETSTYLE, 8 + side, INDIC_STRAIGHTBOX);
					send(i, SCI_INDICSETFORE, 8 + side, color);
					send(i, SCI_INDICSETUNDER, 8 + side, TRUE);
					send(i, SCI_INDICSETALPHA, 8 + side, 104);
					send(i, SCI_INDICSETOUTLINEALPHA, 8 + side, 65);
				}
				send(i, SCI_SETMOUSEDWELLTIME, 100);
				send(i, SCI_SETREADONLY, TRUE);
				send(i, SCI_SETUNDOCOLLECTION, FALSE);
				dialog.bindInput(pane.editor);
				pane.vertical.create(dialog.window, dialog.instance, pane.editor);
				if (i < 2) scroll[i].bind(pane.editor, [this, i](LRESULT) {
					if (!current || !syncScroll || unified || scrolling) return;
					scroll[1 - i].align(correspondingLine(view.blocks, scroll[i].line(), i == 1));
					InvalidateRect(dialog.window, &divider, FALSE);
				});
				pane.horizontal.create(dialog.window, dialog.instance, pane.editor);
			}
			hint.create(dialog.window, dialog.instance);
			auto button = [&](Button& control, int id, const wchar_t* label, Caption content, std::function<void()> action) {
				control.create(dialog.window, dialog.instance, id, label, std::move(content));
				control.font(dialog.font);
				control.action = std::move(action);
				control.hover = [this, &control, label](bool active) {
					if (active) hint.show(control.window(), label, dialog.font);
					else hint.hide();
				};
			};
			button(previous, 12, L"Previous Difference", Icon::ArrowUp, [this] { navigate(false); });
			button(following, 13, L"Next Difference", Icon::ArrowDown, [this] { navigate(true); });
			button(viewer, 21, L"Diff Viewer", Icon::Split, [this] {
				chooseDiffViewer(menu, viewer, dialog.font, unified, [this](bool value) {
					if (unified == value) return;
					unified = viewer.checked = value;
					viewer.setContent(unified ? Icon::Unified : Icon::Split);
					show(shown);
					dialog.layout();
					present();
					if (selectedBlock >= 0) { --selectedBlock; navigate(true); }
				});
			});
			button(whitespace, 22, L"Whitespace", Icon::Whitespace, [this] {
				chooseWhitespace(menu, whitespace, dialog.font, policy, [this](int value) {
					if (policy == value) return;
					policy = value;
					whitespace.checked = value != 0;
					whitespace.repaint();
					compare();
				});
			});
			button(collapseButton, 23, L"Collapse Unchanged Fragments", Icon::Fold, [this] {
				collapse = collapseButton.checked = !collapse;
				collapseButton.repaint();
				present();
			});
			button(settings, 24, L"Diff Settings", Icon::Settings, [this] {
				chooseDiffSettings(menu, settings, dialog.font, words, !unified, syncScroll,
					[this](bool mark) { if (words != mark) { words = mark; compare(); } }, [this] { find(); });
			});
			menu.create(dialog.window, dialog.instance);
			menu.keymap = &keymap;
			dialog.shortcut = [this](HWND target, UINT msg, WPARAM key, LPARAM param) {
				return shortcut(target, msg, key, param);
			};
			show(true);
		}

		void display(const Change* change, LineSelection* data, const LineSelection* limit = nullptr, const std::wstring& message = {}) {
			if (limit && (!data || !limit->matches(data->file)))
				throw std::runtime_error("The file changed. Refresh its changelist before selecting lines.");
			current = nullptr;
			membership = nullptr;
			emptyText = message;
			selectedBlock = -1;
			view = {};
			starts.clear();
			appliedPolicy = 0;
			setText(0, data ? data->file.before.bytes.c_str() : "");
			setText(1, data ? data->file.after.bytes.c_str() : "");
			setText(2, "");
			const std::wstring plain;
			const auto& afterPath = change ? change->path : plain;
			const auto& beforePath = change && mode != ChangeSide::Unstaged && !change->originalPath.empty() ?
				change->originalPath : afterPath;
			panes[0].code.language(beforePath);
			panes[1].code.language(afterPath);
			panes[2].code.language(afterPath);
			send(2, SCI_MARGINTEXTCLEARALL);
			current = data;
			membership = limit;
			if (current) view.blocks = current->file.blocks;
			present();
			compare();
		}

		int state() { return current ? allState() : 0; }

		void layout(int offset = 0, int start = 0) {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			const int mid = rect.right / 2, bar = pixels(11), top = offset + pixels(53), bottom = rect.bottom - pixels(43);
			int x = start + pixels(6);
			for (auto control : {&previous, &following, &viewer, &whitespace, &collapseButton, &settings}) {
				place(control->window(), x, offset + pixels(4), pixels(24), pixels(23));
				x += pixels(26);
			}
			summary = {x + pixels(6), offset + pixels(4), rect.right - pixels(8), offset + pixels(27)};
			for (int side = 0; side < (unified ? 1 : 2); ++side) {
				const int left = side ? mid + pixels(10) : pixels(4);
				const int width = unified ? rect.right - pixels(8) : (side ? rect.right - mid : mid) - pixels(14);
				auto& pane = panes[unified ? 2 : side];
				captions[side] = {left + pixels(5), offset + pixels(28), left + width, top};
				place(pane.editor, left, top, width - bar, bottom - top);
				place(pane.vertical.window(), left + width - bar, top, bar, bottom - top);
				place(pane.horizontal.window(), left, bottom, width - bar, bar);
			}
			divider = {mid - pixels(10) - bar, top, mid + pixels(10), bottom};
			auto& title = captions[unified ? 0 : 1];
			includeAll = title;
			includeAll.right = includeAll.left + pixels(21);
			title.left = includeAll.right;
		}

		void paint(HDC dc) {
			if (!current) {
				Appearance::label(dc, summary, emptyText, Appearance::muted());
				return;
			}
			const std::wstring left = mode == ChangeSide::Unstaged ? L"Staged" : L"HEAD";
			const std::wstring right = mode == ChangeSide::Staged ? L"Staged" : L"Your version";
			diffTitle(dc, captions[0], unified ? left + L"  \u2192  " + right : left, true);
			if (!unified) diffTitle(dc, captions[1], right, true);
			diffCheckMark(dc, includeAll.left, (includeAll.top + includeAll.bottom) / 2, allState());
			const int saved = SaveDC(dc);
			IntersectClipRect(dc, divider.left, divider.top, divider.right, divider.bottom);
			if (!unified) for (auto it = firstConnector(view.blocks, panes[0].editor, panes[1].editor); it != view.blocks.end(); ++it) {
				const auto& block = *it;
				const auto y = [&](int side, size_t line) { return divider.top + editorLineY(panes[side].editor, line); };
				const auto a = y(0, block.leftBegin), b = y(0, block.leftEnd);
				const auto c = y(1, block.rightBegin), d = y(1, block.rightEnd);
				if ((std::min)(a, c) >= divider.bottom) break;
				if ((std::max)(b, d) < divider.top) continue;
				const auto state = lineState(block);
				if (state == 1) {
					partialChangeBand(dc, divider.left, divider.right, a, b, c, d);
					continue;
				}
				const wchar_t color = a == b ? L'A' : c == d ? L'D' : L'M';
				changeBand(dc, divider.left, divider.right, a, b, c, d,
					Appearance::blend(Appearance::background(), Appearance::changeColor(color), state > 0 ? 30 : 10));
			}
			RestoreDC(dc, saved);
			Appearance::label(dc, summary, !noticeText.empty() ? noticeText : current->summary(view.blocks, membership), Appearance::muted());
		}

		bool event(UINT message, WPARAM w, LPARAM l) {
			if (message == WM_TIMER && w == 2 && comparing) { poll(); return true; }
			if (!current) return false;
			if (message == WM_LBUTTONDOWN) {
				const POINT point{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
				if (PtInRect(&includeAll, point)) {
					const bool checked = allState() != 2;
					for (const auto& block : current->file.blocks) checkBlock(block, checked);
					for (size_t i = 0; i < view.blocks.size(); ++i) updateBlock(i);
					notify();
					return true;
				}
			}
			if (message == WM_CONTEXTMENU) {
				const auto edit = reinterpret_cast<HWND>(w);
				for (int pane = 0; pane < 3; ++pane) if (panes[pane].editor == edit) {
					auto items = editorMenuItems(edit);
					const auto point = editorMenuPoint(edit, l);
					auto begin = send(pane, SCI_GETSELECTIONSTART), end = send(pane, SCI_GETSELECTIONEND);
					if (begin == end && l != -1) {
						auto client = point;
						ScreenToClient(edit, &client);
						begin = end = send(pane, SCI_POSITIONFROMPOINT, client.x, client.y);
					}
					const auto first = static_cast<size_t>(send(pane, SCI_LINEFROMPOSITION, begin));
					const auto limit = static_cast<size_t>(send(pane, SCI_LINEFROMPOSITION, end > begin ? end - 1 : end)) + 1;
					for (bool include : {false, true}) {
						bool available = false;
						visitRows(pane, first, limit, [&](size_t, int side, size_t line) {
							if ((side ? current->added : current->removed)[line] != include) available = true;
						});
						if (!available) continue;
						const auto label = forCommit ?
							(include ? L"Split Chunks and Include Selected Lines into Commit" : L"Exclude Selected Lines from Commit") :
							(include ? L"Include Selected Lines" : L"Exclude Selected Lines");
						items.insert(items.begin(), {label, true, [this, pane, include, first, limit] {
							std::set<size_t> modified;
							visitRows(pane, first, limit, [&](size_t block, int side, size_t line) {
								(side ? current->added : current->removed)[line] = include;
								modified.insert(block);
							});
							for (size_t index : modified) updateBlock(index);
							notify();
						}});
					}
					menu.open(point, edit, std::move(items), dialog.font);
					return true;
				}
			}
			if (message != WM_NOTIFY) return false;
			const auto& notice = *reinterpret_cast<SCNotification*>(l);
			const int pane = notice.nmhdr.hwndFrom == panes[1].editor ? 1 : notice.nmhdr.hwndFrom == panes[2].editor ? 2 : 0;
			if (notice.nmhdr.hwndFrom != panes[pane].editor) return false;
			if (notice.nmhdr.code == SCN_FOCUSIN && pane != 2) lastEditor = pane;
			if (!scrolling && (notice.nmhdr.code == SCN_DWELLSTART || notice.nmhdr.code == SCN_DWELLEND)) {
				const auto old = hovered[pane];
				hovered[pane] = SIZE_MAX;
				const auto area = diffGutter(panes[pane].editor);
				if (notice.nmhdr.code == SCN_DWELLSTART && area.contains(notice.x) && area.height > 0 && notice.y >= 0) {
					const auto visible = send(pane, SCI_GETFIRSTVISIBLELINE) + notice.y / area.height;
					const auto line = send(pane, SCI_DOCLINEFROMVISIBLE, visible);
					if (line >= 0 && line < send(pane, SCI_GETLINECOUNT) && send(pane, SCI_VISIBLEFROMDOCLINE, line) == visible)
						hovered[pane] = static_cast<size_t>(line);
				}
				for (auto row : {old, hovered[pane]}) if (row != SIZE_MAX)
					visitRows(pane, row, row + 1, [this](size_t i, int, size_t) { updateBlock(i); });
			}
			if (notice.nmhdr.code == SCN_UPDATEUI && notice.updated & (SC_UPDATE_V_SCROLL | SC_UPDATE_H_SCROLL)) {
				if (!unified) InvalidateRect(dialog.window, &divider, FALSE);
				panes[pane].vertical.repaint(); panes[pane].horizontal.repaint();
				if (pane < 2 && (notice.updated & SC_UPDATE_V_SCROLL)) scroll[pane].notify();
			}
			if (notice.nmhdr.code == SCN_MARGINCLICK && notice.margin == 2) {
				const auto row = static_cast<size_t>(send(pane, SCI_LINEFROMPOSITION, notice.position));
				const auto markers = send(pane, SCI_MARKERGET, row);
				if (pane && (markers & 0x50)) {
					for (size_t i = 0; i < view.blocks.size(); ++i) {
						if (anchor(i) != row) continue;
						const int state = lineState(view.blocks[i]);
						if (diffCheck(state, true, false, false) != DiffCheck::Block) continue;
						checkBlock(view.blocks[i], state != 2);
						updateBlock(i);
						notify();
						break;
					}
				} else if (markers & 0x0a) {
					visitRows(pane, row, row + 1, [&](size_t i, int side, size_t line) {
						hovered[pane] = SIZE_MAX;
						auto& checked = side ? current->added : current->removed;
						checked[line] = !checked[line];
						updateBlock(i);
						notify();
					});
				}
			}
			return false;
		}
	};

	bool chooseLines(HWND owner, const Change& change, const FileContents& contents,
		LineSelection& selection, bool initiallyChecked, const wchar_t* action, ChangeSide mode, const Keymap& keymap,
		const LineSelection* membership)
	{
		if (!contents.text || contents.blocks.empty())
			throw std::runtime_error("This change has no selectable text lines.");
		auto next = selection;
		if (!next.matches(contents)) {
			next.file = contents;
			next.removed.assign(contents.before.count(), initiallyChecked);
			next.added.assign(contents.after.count(), initiallyChecked);
		}

		Modal dialog;
		LinePicker picker(dialog, keymap, mode, mode == ChangeSide::Working && wcscmp(action, L"OK") == 0);
		Button apply, cancel;
		dialog.accept = [&] { dialog.finish(true); };
		dialog.init = [&] {
			picker.create();
			picker.display(&change, &next, membership);
			dialog.button(apply, IDOK, action, dialog.accept);
			dialog.button(cancel, IDCANCEL, L"Cancel", [&] { dialog.finish(false); });
			apply.primary = cancel.framed = true;
		};
		dialog.layout = [&] {
			picker.layout();
			RECT rect{}; GetClientRect(dialog.window, &rect);
			place(apply.window(), rect.right - pixels(190), rect.bottom - pixels(30), pixels(92), pixels(24));
			place(cancel.window(), rect.right - pixels(91), rect.bottom - pixels(30), pixels(83), pixels(24));
		};
		dialog.paint = [&](HDC dc) { picker.paint(dc); };
		dialog.event = [&](UINT m, WPARAM w, LPARAM l) {
			if (m == WM_DESTROY) { picker.destroy(); return false; }
			return picker.event(m, w, l);
		};
		if (!dialog.run(owner, change.path, 1090, 680)) return false;
		selection = std::move(next);
		return true;
	}

	// The same name, description and active-list fields appear when creating,
	// editing and moving changes. Keep the draft local until the user accepts.
	bool editChangelist(HWND owner, const Changelists& lists, ChangelistDraft& draft, bool move)
	{
		const auto original = draft.name;
		const bool editing = !move && !original.empty();
		Modal dialog;
		RECT nameRect{}, descriptionRect{};
		HWND name = nullptr, description = nullptr;
		Button submit, cancel, choose, active;
		Menu menu;
		EditorScroll scroll{true};
		std::wstring problem;
		const auto title = move ? L"Move Changes to Changelist" : editing ? L"Edit Changelist" : L"New Changelist";
		auto validate = [&] {
			auto value = editorText(name);
			const bool existing = lists.has(value);
			problem.clear();
			if (!Changelists::valid(value)) problem = L"Enter a valid changelist name.";
			else if (!move && existing && value != original) problem = L"A changelist with this name already exists.";
			EnableWindow(submit.window(), problem.empty());
			if (move) {
				const bool useExisting = existing && problem.empty();
				if (useExisting || SendMessageW(description, SCI_GETREADONLY, 0, 0)) {
					SendMessageW(description, SCI_SETREADONLY, FALSE, 0);
					editorText(description, useExisting ? lists.description(value) : draft.description);
					SendMessageW(description, SCI_SETREADONLY, useExisting, 0);
				}
				active.checked = existing ? value == lists.active : draft.activate;
				active.repaint();
			}
			EnableWindow(active.window(), !((move && value == lists.active) || (editing && original == lists.active)));
			InvalidateRect(dialog.window, nullptr, FALSE);
		};
		dialog.accept = [&] {
			if (!IsWindowEnabled(submit.window())) return;
			draft = {editorText(name), editorText(description), active.checked};
			dialog.finish(true);
		};
		dialog.init = [&] {
			name = createText(dialog.window, dialog.instance, 10, L"Name");
			description = createText(dialog.window, dialog.instance, 11, L"Description");
			textStyle(name, dialog.font);
			textStyle(description, dialog.font);
			editorText(name, draft.name);
			editorText(description, draft.description);
			SendMessageW(name, SCI_SELECTALL, 0, 0);
			SendMessageW(description, SCI_SETWRAPMODE, SC_WRAP_WORD, 0);
			dialog.bindInput(name);
			dialog.bindInput(description, false);
			scroll.create(dialog.window, dialog.instance, description);
			menu.create(dialog.window, dialog.instance);
			if (move) dialog.button(choose, 12, L"Choose Changelist", Icon::Down, [&] {
				std::vector<Menu::Item> items;
				for (const auto& target : lists.names)
					items.push_back({target, true, [&, target] { editorText(name, target); }});
				menu.open(below(name), name, std::move(items), dialog.font);
			});
			dialog.button(active, 13, L"Set active", [&] {
				active.checked = !active.checked;
				if (!lists.has(editorText(name))) draft.activate = active.checked;
				active.repaint();
			});
			active.checkbox = true;
			active.checked = draft.activate;
			dialog.button(submit, IDOK, move ? L"Move" : editing ? L"OK" : L"Create", dialog.accept);
			dialog.button(cancel, IDCANCEL, L"Cancel", [&] { dialog.finish(false); });
			submit.primary = cancel.framed = true;
			validate();
		};
		dialog.layout = [&] {
			RECT rc{}; GetClientRect(dialog.window, &rc);
			nameRect = {pixels(13), pixels(32), rc.right - pixels(13), pixels(58)};
			descriptionRect = {nameRect.left, pixels(88), nameRect.right, rc.bottom - pixels(90)};
			place(name, nameRect.left + pixels(3), nameRect.top + pixels(3),
				nameRect.right - nameRect.left - pixels(move ? 30 : 6), pixels(20));
			if (move) place(choose.window(), nameRect.right - pixels(25), nameRect.top + 1, pixels(24), pixels(24));
			place(description, descriptionRect.left + pixels(3), descriptionRect.top + pixels(3),
				descriptionRect.right - descriptionRect.left - pixels(17), descriptionRect.bottom - descriptionRect.top - pixels(6));
			place(scroll.window(), descriptionRect.right - pixels(12), descriptionRect.top + pixels(2), pixels(10),
				descriptionRect.bottom - descriptionRect.top - pixels(4));
			place(active.window(), pixels(9), descriptionRect.bottom + pixels(6), pixels(125), pixels(26));
			place(submit.window(), rc.right - pixels(194), rc.bottom - pixels(40), pixels(85), pixels(27));
			place(cancel.window(), rc.right - pixels(99), rc.bottom - pixels(40), pixels(86), pixels(27));
		};
		dialog.paint = [&](HDC dc) {
			SetDCBrushColor(dc, Appearance::border());
			for (RECT* r : {&nameRect, &descriptionRect}) {
				Appearance::label(dc, {r->left, r->top - pixels(24), r->right, r->top},
					r == &nameRect ? L"Name" : L"Description", Appearance::text());
				FrameRect(dc, r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
			}
			Appearance::label(dc, {pixels(137), descriptionRect.bottom + pixels(6), descriptionRect.right, descriptionRect.bottom + pixels(32)},
				problem, Appearance::changeColor('D'));
		};
		dialog.event = [&](UINT msg, WPARAM w, LPARAM l) {
			if (msg == WM_NOTIFY) {
				const auto& n = *reinterpret_cast<const SCNotification*>(l);
				if (n.nmhdr.code == SCN_MODIFIED && (n.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) {
					if (n.nmhdr.hwndFrom == name) validate();
					if (n.nmhdr.hwndFrom == description && !lists.has(editorText(name))) draft.description = editorText(description);
				}
				if (n.nmhdr.hwndFrom == description && n.nmhdr.code == SCN_UPDATEUI) scroll.repaint();
			}
			if (msg == WM_CONTEXTMENU && (reinterpret_cast<HWND>(w) == name || reinterpret_cast<HWND>(w) == description)) {
				const auto target = reinterpret_cast<HWND>(w);
				menu.open(editorMenuPoint(target, l), target, editorMenuItems(target), dialog.font);
				return true;
			}
			return false;
		};
		return dialog.run(owner, title, 510, 310);
	}

	bool selectLocalChanges(HWND owner, const Snapshot& source, std::vector<ChangeOption>& options,
		std::wstring& message, const Keymap& keymap, const std::vector<std::wstring>& history,
		const wchar_t* title, const wchar_t* action, bool* rebaseAfter,
		const std::function<bool(HWND, const std::vector<int>&)>& reload)
	{
		if (options.empty()) return false;
		Modal dialog;
		LinePicker picker(dialog, keymap);
		FileSelector selector;
		auto& list = selector.rows;
		Button submit, cancelButton, groupButton, historyButton, diffButton, previous, following, rebase, refresh, rollback;
		std::set<std::wstring> names;
		std::wstring active;
		for (const auto& option : options) {
			names.insert(option.group);
			if (active.empty() && option.state) active = option.group;
		}
		if (active.empty()) active = options.front().group;
		std::vector<int> visible;
		RECT master{}, summary{};
		bool showDiff = true;
		int checked = 0;
		HWND input = nullptr;
		RECT frame{};
		EditorScroll scroll{true};
		Menu menu;
		LineSelection displayed;
		std::shared_ptr<Pending<FileContents>> pending;
		int current = -1;
		auto update = [&] {
			checked = static_cast<int>(std::count_if(visible.begin(), visible.end(), [&](int i) { return options[i].state != 0; }));
			EnableWindow(submit.window(), checked && editorText(input).find_first_not_of(L" \t\r\n") != std::wstring::npos);
			if (rebaseAfter) EnableWindow(rebase.window(), IsWindowEnabled(submit.window()));
			EnableWindow(previous.window(), selector.next(false) >= 0);
			EnableWindow(following.window(), selector.next(true) >= 0);
			EnableWindow(rollback.window(), !list.selection().empty());
			list.repaint();
			InvalidateRect(dialog.window, &master, FALSE);
			InvalidateRect(dialog.window, &summary, FALSE);
		};
		auto display = [&] {
			auto& item = options[current];
			const auto* limit = item.membership ? &*item.membership : nullptr;
			if ((item.selection && !item.selection->matches(displayed.file)) || (limit && !limit->matches(displayed.file))) {
				picker.display(nullptr, nullptr, nullptr, L"The file changed. Refresh before selecting lines.");
				return;
			}
			if (item.selection) {
				displayed.removed = item.selection->removed;
				displayed.added = item.selection->added;
			} else {
				displayed.removed.assign(displayed.file.before.count(), item.state != 0);
				displayed.added.assign(displayed.file.after.count(), item.state != 0);
				if (limit && item.state) {
					displayed.removed = limit->removed;
					displayed.added = limit->added;
				}
			}
			picker.display(&item.change, &displayed, limit);
		};
		auto load = [&](int row) {
			cancel(pending);
			KillTimer(dialog.window, 1);
			current = row < 0 ? -1 : visible[row];
			update();
			picker.display(nullptr, nullptr, nullptr, row < 0 ? L"" : L"Loading changes...");
			displayed = LineSelection();
			if (row < 0) return;
			pending = start<FileContents>([root = source.root, head = source.head, file = options[current].change](const std::atomic_bool& stop) {
				Snapshot repo;
				repo.root = root; repo.head = head;
				return readChange(repo, file, ChangeSide::Working, stop);
			});
			SetTimer(dialog.window, 1, 50, nullptr);
		};
		selector.state = [&](int i) { return options[visible[i]].state; };
		selector.include = [&](const std::vector<int>& indices, bool checkedState) {
			bool redisplay = false;
			for (int index : indices) {
				auto& item = options[visible[index]];
				item.state = checkedState ? 2 : 0;
				item.selection.reset();
				redisplay |= visible[index] == current;
			}
			if (redisplay && !displayed.file.blocks.empty()) display();
			update();
		};
		auto changeGroup = [&](const std::wstring& group, const std::wstring& path = {}) {
			active = group;
			groupButton.setContent(active.c_str());
			visible.clear();
			std::vector<CommitFile> files;
			int first = -1;
			for (int i = 0; i < static_cast<int>(options.size()); ++i) {
				const auto& item = options[i];
				if (item.group != active) continue;
				const auto& change = item.change;
				if (change.path == path || (first < 0 && item.state)) first = static_cast<int>(files.size());
				const auto status = change.worktree == '.' ? change.index : change.worktree;
				files.push_back({std::wstring(1, static_cast<wchar_t>(status)), change.path, change.originalPath});
				visible.push_back(i);
			}
			selector.files(std::move(files), (std::max)(0, first));
			update();
		};
		auto refreshList = [&](bool revert) {
			std::vector<int> selected;
			if (revert) {
				for (int index : selector.selected()) selected.push_back(visible[index]);
				if (selected.empty()) return;
			}
			const auto path = current < 0 ? std::wstring{} : options[current].change.path;
			try {
				if (!reload(dialog.window, selected)) return;
				names.clear();
				for (const auto& item : options) names.insert(item.group);
				if (!names.count(active) && !names.empty()) active = *names.begin();
				changeGroup(active, path);
			} catch (const std::exception& error) {
				showDetails(dialog.window, revert ? L"Rollback Changes" : L"Refresh Changes", {}, fromUtf8(error.what()));
				if (revert) dialog.finish(false);
			}
		};
		auto showFile = [&](int index) {
			if (index < 0 || visible[index] != current) return;
			try {
				auto& option = options[current];
				const auto contents = displayed.file.blocks.empty() ?
					runOperation<FileContents>(dialog.window, L"Read Changes", [repo = source, file = option.change](const std::atomic_bool& stop) {
						return readChange(repo, file, ChangeSide::Working, stop);
					}) : displayed.file;
				if (option.selection && !option.selection->matches(contents))
					throw std::runtime_error("The file changed. Refresh before selecting lines.");
				LineSelection draft;
				if (option.selection) draft = *option.selection;
				const auto* limit = option.membership ? &*option.membership : nullptr;
				if (!chooseLines(dialog.window, option.change, contents, draft, option.state != 0, L"OK", ChangeSide::Working, keymap, limit)) return;
				cancel(pending);
				KillTimer(dialog.window, 1);
				displayed = std::move(draft);
				picker.display(&option.change, &displayed, limit);
				picker.changed();
			} catch (const std::exception& error) { showDetails(dialog.window, L"Show Diff", {}, fromUtf8(error.what())); }
		};
		auto stepFile = [&](bool next) { selector.select(selector.next(next)); };
		picker.fileStep = stepFile;
		picker.changed = [&] {
			if (current < 0) return;
			auto& item = options[current];
			item.state = picker.state();
			item.selection = displayed;
			update();
		};
		dialog.accept = [&] {
			if (!IsWindowEnabled(submit.window())) return;
			message = editorText(input);
			for (auto& option : options) if (option.group != active) option.state = 0;
			dialog.finish(true);
		};
		dialog.init = [&] {
			selector.create(dialog.window, dialog.instance, dialog.font, 6, L"Changes");
			selector.onSelect = load;
			selector.open = showFile;
			selector.button(dialog.window, dialog.instance, dialog.font, refresh, 33, L"Refresh", Icon::Refresh, [&] { refreshList(false); });
			selector.button(dialog.window, dialog.instance, dialog.font, rollback, 34, L"Rollback", Icon::Rollback, [&] { refreshList(true); });
			dialog.bindInput(list.window(), false);
			list.onMenu = [&](POINT at) {
				menu.open(at, list.window(), {
					{L"Show Diff", selector.cursor() >= 0, [&] { showFile(selector.cursor()); }, GitCommand::ShowDiff},
					{L"Rollback", !list.selection().empty(), [&] { refreshList(true); }, GitCommand::Rollback},
					{L"Refresh", true, [&] { refreshList(false); }, GitCommand::Refresh}
				}, dialog.font);
			};
			input = createText(dialog.window, dialog.instance, 8, L"Commit Message");
			textStyle(input, dialog.font);
			editorText(input, message);
			SendMessageW(input, SCI_SETWRAPMODE, SC_WRAP_WORD, 0);
			dialog.bindInput(input, false);
			scroll.create(dialog.window, dialog.instance, input);
			menu.create(dialog.window, dialog.instance);
			dialog.button(submit, IDOK, action, dialog.accept);
			if (rebaseAfter) {
				dialog.button(rebase, 19, L"Commit and Rebase", [&] {
					*rebaseAfter = true;
					dialog.accept();
				});
				rebase.framed = true;
			}
			dialog.button(cancelButton, IDCANCEL, L"Cancel", [&] { dialog.finish(false); });
			submit.primary = cancelButton.framed = true;
			picker.create();
			menu.keymap = &keymap;
			dialog.shortcut = [&, other = std::move(dialog.shortcut)](HWND target, UINT msg, WPARAM key, LPARAM param) {
				if (target != list.window()) return other && other(target, msg, key, param);
				bool consumed = false;
				const auto id = keymap.action(KeyStroke::current(key),
					{GitCommand::ExpandFiles, GitCommand::CollapseFiles, GitCommand::GroupFiles, GitCommand::ShowDiff,
					GitCommand::StandaloneDiff, GitCommand::Refresh, GitCommand::Rollback}, (param & (1LL << 30)) != 0, consumed);
				if (id == GitCommand::Refresh || id == GitCommand::Rollback) refreshList(id == GitCommand::Rollback);
				else if (id != GitCommand::None && !selector.handle(id)) showFile(selector.cursor());
				return consumed;
			};
			dialog.button(groupButton, 14, L"", [&] {
				std::vector<Menu::Item> choices;
				for (const auto& group : names) choices.push_back({group, true, [&, group] { changeGroup(group); }});
				menu.open(below(groupButton.window()), groupButton.window(), std::move(choices), dialog.font);
			});
			groupButton.framed = groupButton.combo = true;
			dialog.button(historyButton, 15, L"Commit Message History", Icon::History, [&] {
				std::vector<Menu::Item> items;
				for (auto it = history.rbegin(); it != history.rend(); ++it)
					items.push_back({it->substr(0, it->find_first_of(L"\r\n")), true, [&, text = *it] { editorText(input, text); }});
				menu.open(below(historyButton.window()), historyButton.window(), std::move(items), dialog.font);
			});
			EnableWindow(historyButton.window(), !history.empty());
			dialog.button(previous, 16, L"Previous File", Icon::ArrowLeft, [&] { stepFile(false); });
			dialog.button(following, 17, L"Next File", Icon::ArrowRight, [&] { stepFile(true); });
			dialog.button(diffButton, 18, L"Diff", Caption(Icon::Down, L"Diff"), [&] {
				showDiff = !showDiff;
				diffButton.setContent(Caption(showDiff ? Icon::Down : Icon::Right, L"Diff"));
				dialog.layout();
				InvalidateRect(dialog.window, nullptr, FALSE);
			});
			changeGroup(active);
		};
		dialog.layout = [&] {
			RECT r{}; GetClientRect(dialog.window, &r);
			const int tree = showDiff ? (std::min)(pixels(139), static_cast<int>(r.bottom / 5)) : static_cast<int>(r.bottom / 2);
			const int height = showDiff ? (std::min)(pixels(86), static_cast<int>(r.bottom / 8)) : r.bottom - tree - pixels(164);
			const int label = (std::max)(pixels(58), static_cast<int>(r.right) - pixels(334));
			master = {pixels(10), pixels(6), label - pixels(137), pixels(32)};
			place(refresh.window(), master.right, pixels(6), pixels(25), pixels(24));
			place(rollback.window(), master.right + pixels(26), pixels(6), pixels(25), pixels(24));
			selector.layoutTools(master.right + pixels(52), pixels(6));
			place(groupButton.window(), label + pixels(80), pixels(6), r.right - label - pixels(91), pixels(25));
			place(list.window(), pixels(10), pixels(36), r.right - pixels(20), tree);
			summary = {pixels(12), tree + pixels(37), r.right - pixels(12), tree + pixels(60)};
			frame = {pixels(10), tree + pixels(86), r.right - pixels(10), tree + pixels(86) + height};
			place(historyButton.window(), frame.right - pixels(27), frame.top - pixels(25), pixels(25), pixels(24));
			place(input, frame.left + pixels(3), frame.top + pixels(3), frame.right - frame.left - pixels(17), height - pixels(6));
			place(scroll.window(), frame.right - pixels(12), frame.top + pixels(2), pixels(10), height - pixels(4));
			place(diffButton.window(), pixels(5), frame.bottom + pixels(4), pixels(63), pixels(22));
			place(previous.window(), pixels(72), frame.bottom + pixels(4), pixels(24), pixels(22));
			place(following.window(), pixels(98), frame.bottom + pixels(4), pixels(24), pixels(22));
			for (auto* button : {&previous, &following}) ShowWindow(button->window(), showDiff ? SW_SHOWNA : SW_HIDE);
			picker.show(showDiff);
			if (showDiff) picker.layout(frame.bottom, pixels(124));
			place(submit.window(), r.right - pixels(248), r.bottom - pixels(31), pixels(139), pixels(25));
			if (rebaseAfter) place(rebase.window(), r.right - pixels(406), r.bottom - pixels(31), pixels(150), pixels(25));
			place(cancelButton.window(), r.right - pixels(101), r.bottom - pixels(31), pixels(90), pixels(25));
		};
		dialog.paint = [&](HDC dc) {
			Appearance::label(dc, {frame.left, frame.top - pixels(26), frame.right / 2, frame.top}, L"Commit Message", Appearance::text());
			const bool all = std::all_of(visible.begin(), visible.end(), [&](int i) { return options[i].state == 2; });
			drawCheckBox(dc, master.left + pixels(6), (master.top + master.bottom) / 2, !checked ? 0 : all ? 2 : 1);
			Appearance::label(dc, {master.left + pixels(28), master.top, master.right, master.bottom},
				std::to_wstring(visible.size()) + (visible.size() == 1 ? L" file" : L" files"), Appearance::text());
			Appearance::label(dc, {master.right + pixels(137), master.top, master.right + pixels(216), master.bottom}, L"Changelist", Appearance::text());
			Appearance::label(dc, summary, source.branch + L"     " + std::to_wstring(checked) +
				(checked == 1 ? L" file selected" : L" files selected"), Appearance::muted());
			SetDCBrushColor(dc, Appearance::border());
			FrameRect(dc, &frame, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
			if (showDiff) picker.paint(dc);
		};
		dialog.event = [&](UINT msg, WPARAM w, LPARAM l) {
			if (msg == WM_DESTROY) {
				cancel(pending);
				picker.destroy();
				return false;
			}
			if (msg == WM_TIMER && w == 1 && pending) {
				auto task = pending;
				std::unique_lock<std::mutex> lock(task->mutex, std::try_to_lock);
				if (!lock.owns_lock() || !task->done) return true;
				KillTimer(dialog.window, 1);
				pending.reset();
				if (!task->error.empty()) picker.display(nullptr, nullptr, nullptr, task->error);
				else if (!task->value.text) picker.display(nullptr, nullptr, nullptr, L"Binary file");
				else if (task->value.blocks.empty()) picker.display(nullptr, nullptr, nullptr, L"No text changes");
				else {
					displayed.file = std::move(task->value);
					display();
				}
				return true;
			}
			if (msg == WM_NOTIFY) {
				const auto& notice = *reinterpret_cast<SCNotification*>(l);
				if (notice.nmhdr.hwndFrom == input) {
					if (notice.nmhdr.code == SCN_MODIFIED) update();
					if (notice.nmhdr.code == SCN_UPDATEUI) scroll.repaint();
					return false;
				}
			}
			if (msg == WM_CONTEXTMENU && reinterpret_cast<HWND>(w) == input) {
				menu.open(editorMenuPoint(input, l), input, editorMenuItems(input), dialog.font);
				return true;
			}
			if (msg == WM_LBUTTONDOWN) {
				const POINT point{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
				if (PtInRect(&master, point)) {
					const bool all = std::all_of(visible.begin(), visible.end(), [&](int i) { return options[i].state == 2; });
					for (int i : visible) {
						options[i].state = all ? 0 : 2;
						options[i].selection.reset();
					}
					if (current >= 0 && !displayed.file.blocks.empty()) display();
					update();
					return true;
				}
			}
			return (showDiff || msg == WM_TIMER) && picker.event(msg, w, l);
		};
		return dialog.run(owner, title, 1060, 754);
	}
}

