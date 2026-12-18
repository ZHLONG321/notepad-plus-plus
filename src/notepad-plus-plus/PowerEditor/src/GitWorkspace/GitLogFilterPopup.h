// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitDialog.h"
#include "GitBranches.h"
#include "GitRepositoriesDialog.h"
#include <cwctype>

namespace GitWorkspace
{
	// The menu and its multiline editor live in the log page. Both use
	// Scintilla for text input so IME, clipboard and selection stay local.
	class LogFilterPopup
	{
	public:
		using Values = std::vector<std::wstring>;
		using Submit = std::function<void(const std::wstring&)>;
		struct Choice {
			std::wstring label;
			std::function<void()> run;
			bool divider = false, inlineSection = false, menuOnly = false;
			std::vector<Choice> children;
			std::wstring reference;
			size_t repository = SIZE_MAX;
			std::wstring comment;

			static Choice branch(const std::wstring& name, const std::wstring& ref) {
				Choice item{name, {}};
				item.reference = ref;
				return item;
			}
		};
		std::function<bool(const std::wstring&)> isFavorite;
		std::function<void(const std::wstring&)> toggleFavorite;
		std::function<bool(size_t)> isRootChecked;
		std::function<void(size_t, bool)> toggleRoot;
		Submit jumpFailed;

	private:
		static constexpr UINT checkFocus = WM_APP + 1;
		Surface _panel;
		Rows _rows, _submenu;
		int _group = -1, _pending = -1;
		UINT _delay = 0;
		HWND _owner = nullptr, _text = nullptr;
		std::vector<Choice> _items;
		Values _variants;
		// Choices stay in place until close. Search and the child list use
		// the very same actions and ref names as the unfiltered menu.
		struct Match {
			const Choice* item;
			size_t variant = 0;
			bool heading = false;
		};
		std::vector<Match> _matches;
		bool _editing = false, _changing = false;
		struct Press { HWND window = nullptr; int row = -1; bool star = false; };
		Press _pressed;
		int _fieldHeight = 0;
		std::wstring _notice;
		bool _revisions = false;
		Values _authorRoots;
		std::shared_ptr<Pending<Values>> _authors;
		HWND _jumpLog = nullptr;
		Values _jumpRoots;
		std::vector<size_t> _jumpOrder;
		std::shared_ptr<Pending<std::wstring>> _resolving;
		bool _branchEdit = false;
		std::function<void()> _reset;
		Submit _submit;

		const std::wstring& label(const Match& match) const {
			return match.item ? match.item->label : _variants[match.variant];
		}
		bool contains(HWND control) const {
			return control && (control == _panel.window() || control == _submenu.window() || IsChild(_panel.window(), control));
		}
		static bool matches(const std::wstring& value, const std::wstring& pattern) {
			return pattern.empty() || std::search(value.begin(), value.end(), pattern.begin(), pattern.end(),
				[](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); }) != value.end();
		}
		// Scintilla offsets are bytes. Locate the active value in UTF-8
		// before converting it, including when editing a middle line.
		std::pair<size_t, size_t> token(std::wstring* prefix) const {
			const size_t length = SendMessageW(_text, SCI_GETLENGTH, 0, 0);
			std::string data(length + 1, '\0');
			SendMessageW(_text, SCI_GETTEXT, data.size(), reinterpret_cast<LPARAM>(data.data()));
			data.resize(length);
			const auto caret = static_cast<size_t>(SendMessageW(_text, SCI_GETCURRENTPOS, 0, 0));
			auto first = caret ? data.find_last_of("|\n\r", caret - 1) + 1 : 0;
			auto last = data.find_first_of("|\n\r", caret);
			if (_branchEdit) {
				const auto split = data.find("..", first);
				if (split < last) {
					if (caret >= split + 2) first = split + 2;
					else last = split;
				}
			}
			if (prefix) *prefix = fromUtf8(data.substr(first, caret - first));
			return {first, last == std::string::npos ? length : last};
		}
		void complete(const std::wstring& value) {
			const auto range = token(nullptr);
			const int bytes = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, nullptr, 0, nullptr, nullptr);
			std::string encoded(bytes, '\0');
			WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, encoded.data(), bytes, nullptr, nullptr);
			SendMessageW(_text, SCI_SETSEL, range.first, range.second);
			SendMessageW(_text, SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>(encoded.c_str()));
			focus(_text);
		}
		void position() {
			const auto window = _panel.window(), parent = GetParent(window);
			RECT bounds{}; GetClientRect(parent, &bounds);
			auto at = below(_owner);
			ScreenToClient(parent, &at);
			const int width = (std::min)(int(bounds.right), pixels(_revisions ? 520 : _editing || _jumpLog ? 390 : 250));
			const int top = _revisions || _jumpLog ? pixels(51) : _editing ? pixels(86) : (SendMessageW(_text, SCI_GETLENGTH, 0, 0) ? pixels(27) : 0);
			const int footer = pixels(_revisions ? 86 : 23);
			const int wanted = top + footer + 2 + _rows.size() * Rows::rowHeight();
			if (_jumpLog) {
				RECT anchor{}; GetWindowRect(_jumpLog, &anchor);
				MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&anchor), 2);
				at = {(anchor.left + anchor.right - width) / 2, (anchor.top + anchor.bottom - top - footer) / 2};
			}
			const int height = _revisions ? (std::min)(int(bounds.bottom), pixels(416)) :
				(std::min)(wanted, (std::max)(top + footer + Rows::rowHeight(), int(bounds.bottom - at.y)));
			if (_revisions) at = {(bounds.right - width) / 2, (bounds.bottom - height) / 2};
			_fieldHeight = top;
			const int fieldTop = _revisions || _jumpLog ? pixels(26) : pixels(5);
			place(_text, pixels(4), top ? fieldTop : 1, width - pixels(8), top ? top - fieldTop - pixels(2) : 0);
			place(_rows.window(), 1, top + 1, width - 2, height - top - footer - 2);
			SetWindowPos(window, HWND_TOP, bounded(at.x, bounds.right - width), bounded(at.y, bounds.bottom - height),
				width, height, SWP_SHOWWINDOW | SWP_NOACTIVATE);
			_panel.repaint();
		}
		void update() {
			std::wstring pattern;
			if (_editing) {
				if (!_variants.empty() || !_authorRoots.empty() || _authors) token(&pattern);
			} else pattern = editorText(_text);
			if (!_authorRoots.empty() && !pattern.empty()) {
				_authors = start<Values>([roots = std::exchange(_authorRoots, {})](const std::atomic_bool& stop) {
					Values users;
					for (const auto& root : roots) if (!root.empty()) {
						auto names = logAuthors(root, stop);
						users.insert(users.end(), std::make_move_iterator(names.begin()), std::make_move_iterator(names.end()));
					}
					return users;
				});
				SetTimer(_panel.window(), 1, 80, nullptr);
			}
			hideGroup();
			_pressed = {};
			_matches.clear();
			if (!_editing) for (const auto& item : _items) {
				if (item.children.empty() || (pattern.empty() && !item.inlineSection)) {
					if (matches(item.label, pattern)) _matches.push_back({&item});
					continue;
				}
				bool first = true;
				for (const auto& entry : item.children) {
					if ((!pattern.empty() && entry.menuOnly) || !matches(entry.label, pattern)) continue;
					if (first) _matches.push_back({&item, 0, true});
					first = false;
					_matches.push_back({&entry});
				}
			}
			if (!pattern.empty()) {
				for (size_t i = 0; i < _variants.size(); ++i)
					if (matches(_variants[i], pattern)) _matches.push_back({nullptr, i});
			}
			_rows.setCount(static_cast<int>(_matches.size()));
			position();
			if (!_editing && _rows.size()) {
				auto exact = std::find_if(_matches.begin(), _matches.end(), [&](const Match& match) { return !match.heading && label(match) == pattern; });
				if (exact != _matches.end()) _rows.select(static_cast<int>(exact - _matches.begin()));
				else if (!_jumpLog || pattern.find_first_not_of(L"0123456789abcdefABCDEF") != std::wstring::npos)
					_rows.select(_matches.front().heading ? 1 : 0);
			}
		}
		void pollAuthors() {
			auto pending = _authors;
			if (!pending) return;
			std::unique_lock<std::mutex> lock(pending->mutex, std::try_to_lock);
			if (!lock.owns_lock() || !pending->done) return;
			KillTimer(_panel.window(), 1);
			_authors.reset();
			_notice = std::move(pending->error);
			for (auto& user : pending->value) _variants.push_back(std::move(user));
			lock.unlock();
			std::sort(_variants.begin(), _variants.end());
			_variants.erase(std::unique(_variants.begin(), _variants.end()), _variants.end());
			update();
		}
		void pollJump() {
			auto pending = _resolving;
			if (!pending) return;
			std::unique_lock<std::mutex> lock(pending->mutex, std::try_to_lock);
			if (!lock.owns_lock() || !pending->done) return;
			KillTimer(_panel.window(), 1);
			_resolving.reset();
			auto hash = std::move(pending->value);
			auto error = std::move(pending->error);
			lock.unlock();
			const auto accept = _submit;
			const auto log = _jumpLog;
			if (hash.empty() && error.empty()) error = L"Commit or reference not found: " + editorText(_text);
			close(false);
			focus(log);
			if (hash.empty()) jumpFailed(error);
			else accept(hash);
		}
		void submit(const std::wstring& value) {
			if (_jumpLog) {
				if (_resolving || value.empty()) return;
				_resolving = start<std::wstring>([roots = _jumpRoots, order = _jumpOrder, value](const std::atomic_bool& stop) {
					std::string error;
					for (size_t i : order) {
						try {
							auto hash = resolveCommit(roots[i], value, stop, true);
							if (!hash.empty()) return Commit::key(i, hash);
						} catch (const std::exception& e) {
							if (stop) throw;
							if (error.empty()) error = e.what();
						}
					}
					if (!error.empty()) throw std::runtime_error(error);
					return std::wstring{};
				});
				_notice = L"Finding commit...";
				_panel.repaint();
				SetTimer(_panel.window(), 1, 60, nullptr);
				return;
			}
			const auto accept = _submit;
			try { accept(value); }
			catch (const std::exception& e) {
				_notice = fromUtf8(e.what());
				_panel.repaint();
				focus(_text);
				return;
			}
			close(true);
		}
		bool expandable(int row) const {
			if (!_rows.valid(row)) return false;
			const auto& match = _matches[row];
			return !match.heading && match.item && !match.item->children.empty();
		}
		void cancelHover() {
			if (std::exchange(_pending, -1) >= 0) KillTimer(_panel.window(), 2);
		}
		void hideGroup() {
			cancelHover();
			if (_group < 0) return;
			_pressed = {};
			ShowWindow(_submenu.window(), SW_HIDE);
			_submenu.setCount(0);
			_group = -1;
		}
		void showGroup(int row) {
			cancelHover();
			if (!expandable(row)) { hideGroup(); return; }
			if (row == _group) return;
			_pressed = {};
			_group = row;
			const auto parent = GetParent(_panel.window());
			RECT bounds{}, panel{};
			GetClientRect(parent, &bounds);
			GetWindowRect(_panel.window(), &panel);
			MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&panel), 2);
			const int available = (std::max)(panel.left, bounds.right - panel.right);
			const int width = (std::min)(int(bounds.right), (std::min)(pixels(320), (std::max)(pixels(180), available)));
			const int left = panel.right + width <= bounds.right || panel.left < bounds.right - panel.right ?
				panel.right - 1 : panel.left - width + 1;
			const int top = panel.top + _fieldHeight + (row - _rows.first()) * Rows::rowHeight();
			const int count = static_cast<int>(_matches[row].item->children.size());
			const int height = (std::min)(int(bounds.bottom), 2 + count * Rows::rowHeight());
			_submenu.setCount(count);
			SetWindowPos(_submenu.window(), HWND_TOP, bounded(left, bounds.right - width), bounded(top, bounds.bottom - height),
				width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
			_submenu.select(0);
		}
		Match entry(const Rows& list, int row) const {
			if (&list == &_rows) return _matches[row];
			return {&_matches[_group].item->children[row]};
		}
		void choose(Rows& list, int row, bool star = false, bool exclusive = false) {
			if (!list.valid(row)) return;
			const auto match = entry(list, row);
			if (match.heading) return;
			if (!match.item) {
				const auto value = label(match);
				if (_editing) complete(value);
				else submit(value);
			} else if (!match.item->children.empty()) {
				showGroup(row);
			} else if (match.item->repository != SIZE_MAX) {
				// Keep the search, cursor and scroll position. A single click can
				// change every check mark when selecting only this repository.
				toggleRoot(match.item->repository, exclusive);
				_rows.repaint();
			} else if (!match.item->reference.empty()) {
				const auto name = match.item->reference;
				if (!star) submit(name);
				else {
					toggleFavorite(name);
					_rows.repaint();
					_submenu.repaint();
				}
			} else {
				auto run = match.item->run;
				close(true);
				run();
			}
		}
		void navigate(Rows& list, WPARAM key, LPARAM data) {
			const int before = list.cursor();
			SendMessageW(list.window(), WM_KEYDOWN, key, data);
			const int row = list.cursor();
			if (&list == &_rows && list.valid(row) && _matches[row].heading)
				list.select(row > before || row == 0 ? row + 1 : row - 1);
		}
		static RECT starBox(const Rows& list, int row) {
			const int inset = list.frame ? 1 : 0;
			const int top = inset + (row - list.first()) * list.cellHeight();
			return {inset + pixels(6), top, inset + pixels(26), top + list.cellHeight()};
		}
		void drawChoice(HDC dc, const Rows& list, int row, RECT rect, COLORREF fg) {
			const auto match = entry(list, row);
			const auto* item = match.item;
			if (match.heading) {
				Appearance::fill(dc, rect, Appearance::background());
				rect.left += pixels(10);
				SIZE size{};
				GetTextExtentPoint32W(dc, item->label.data(), static_cast<int>(item->label.size()), &size);
				Appearance::label(dc, rect, item->label, Appearance::muted());
				const int mid = (rect.top + rect.bottom) / 2;
				const int left = rect.left + size.cx + pixels(8);
				if (left < rect.right) Appearance::fill(dc, {left, mid, rect.right, mid + 1}, Appearance::border());
				return;
			}
			if (item && item->divider && row)
				Appearance::fill(dc, {rect.left, rect.top, rect.right, rect.top + 1}, Appearance::border());
			rect.left += pixels(10);
			rect.right -= pixels(8);
			if (item && !item->children.empty()) {
				drawIcon(dc, {rect.right - pixels(16), rect.top, rect.right, rect.bottom}, Icon::Right);
				rect.right -= pixels(20);
			}
			if (item && item->repository != SIZE_MAX) {
				drawCheckBox(dc, rect.left, (rect.top + rect.bottom) / 2, isRootChecked(item->repository) ? 2 : 0);
				rect.left += pixels(22);
				repositoryMark(dc, rect, item->repository);
				rect.left += pixels(20);
			}
			if (item && !item->reference.empty()) {
				const bool star = isFavorite(item->reference);
				if (star || list.selected(row))
					drawIcon(dc, starBox(list, row), star ? Icon::Favorite : Icon::FavoriteOutline);
				rect.left += pixels(22);
			}
			Appearance::label(dc, rect, label(match), fg);
		}
		void draw(HDC dc, RECT rect) {
			Appearance::fill(dc, rect, Appearance::border());
			InflateRect(&rect, -1, -1);
			Appearance::fill(dc, rect, Appearance::background());
			if (_revisions) {
				Appearance::label(dc, {pixels(8), 1, rect.right, pixels(24)}, L"File Revisions", Appearance::text());
				rect.top = rect.bottom - pixels(86);
				Appearance::fill(dc, {1, rect.top, rect.right, rect.top + 1}, Appearance::border());
				InflateRect(&rect, -pixels(8), -pixels(6));
				const auto row = _rows.cursor();
				if (_rows.valid(row)) {
					SetTextColor(dc, Appearance::text());
					SetBkMode(dc, TRANSPARENT);
					DrawTextW(dc, _matches[row].item->comment.c_str(), -1, &rect, DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS);
				}
				return;
			}
			if (_jumpLog) Appearance::label(dc, {pixels(8), 1, rect.right, pixels(24)}, L"Enter hash or branch/tag name:", Appearance::text());
			if (_fieldHeight)
				Appearance::fill(dc, {1, _fieldHeight, rect.right, _fieldHeight + 1}, Appearance::border());
			rect.top = rect.bottom - pixels(23);
			Appearance::fill(dc, {1, rect.top, rect.right, rect.top + 1}, Appearance::border());
			rect.left += pixels(9);
			const wchar_t* hint = _editing ? L"One value per line. Ctrl+Enter to apply" : L"Press Delete to clear the filter";
			if (_jumpLog) hint = L"Enter to jump";
			else if (_authors && _matches.empty()) hint = L"Loading authors...";
			else if (!_editing && _matches.empty()) hint = L"No matches";
			Appearance::label(dc, rect, _notice.empty() ? hint : _notice, Appearance::muted());
		}
		void hover(Rows& list, int row) {
			if (&list == &_submenu) {
				cancelHover();
				if (_group >= 0 && _rows.cursor() != _group) _rows.select(_group);
			}
			if (!list.valid(row) || list.cursor() == row || entry(list, row).heading) return;
			list.select(row);
			if (&list != &_rows) return;
			cancelHover();
			if (row != _group && (_group >= 0 || expandable(row))) {
				_pending = row;
				if (!SetTimer(_panel.window(), 2, _delay, nullptr)) showGroup(row);
			}
		}
		static LRESULT CALLBACK child(HWND hwnd, UINT msg, WPARAM key, LPARAM data, UINT_PTR id, DWORD_PTR context) {
			auto& popup = *reinterpret_cast<LogFilterPopup*>(context);
			if (msg == WM_NCDESTROY) {
				RemoveWindowSubclass(hwnd, child, id);
				return DefSubclassProc(hwnd, msg, key, data);
			}
			if (msg == WM_KILLFOCUS && popup._panel.window()) PostMessageW(popup._panel.window(), checkFocus, 0, 0);
			if (hwnd == popup._text) return DefSubclassProc(hwnd, msg, key, data);
			auto& list = hwnd == popup._rows.window() ? popup._rows : popup._submenu;
			if (msg == WM_MOUSEWHEEL || msg == WM_LBUTTONDOWN) {
				popup._pressed = {};
				if (&list == &popup._rows) popup.hideGroup();
			}
			if (msg == WM_LBUTTONDBLCLK) msg = WM_LBUTTONDOWN;
			if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) {
				const POINT point{GET_X_LPARAM(data), GET_Y_LPARAM(data)};
				const int row = list.hit(point);
				if (msg == WM_MOUSEMOVE) {
					if (!(key & MK_LBUTTON)) popup.hover(list, row);
				} else if (list.valid(row) && GetCapture() != hwnd) {
					const auto match = popup.entry(list, row);
					if (match.heading) { popup._pressed = {}; return 0; }
					const auto box = starBox(list, row);
					const bool star = match.item && !match.item->reference.empty() && PtInRect(&box, point);
					if (msg == WM_LBUTTONDOWN) {
						popup.cancelHover();
						list.select(row);
						popup._pressed = {hwnd, row, star};
					} else {
						const auto down = std::exchange(popup._pressed, Press{});
						if (down.window == hwnd && down.row == row && down.star == star &&
							list.cursor() == row && popup.visible()) popup.choose(list, row, star, (key & MK_CONTROL) != 0);
					}
					return 0;
				} else popup._pressed = {};
			}
			return DefSubclassProc(hwnd, msg, key, data);
		}
		void create(HWND parent) {
			const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(parent, GWLP_HINSTANCE));
			_panel.create(parent, instance, 0, L"Log filter", WS_CLIPCHILDREN);
			const auto frame = _panel.window();
			_text = createText(frame, instance, 1, L"Filter values");
			SendMessageW(_text, SCI_SETMODEVENTMASK, SC_MOD_INSERTCHECK | SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT, 0);
			_rows.create(frame, instance, 2, L"Filter choices");
			_submenu.create(parent, instance, 0, L"Filter submenu", false, false);
			_submenu.frame = true;
			SystemParametersInfoW(SPI_GETMENUSHOWDELAY, 0, &_delay, 0);
			for (auto control : {_text, _rows.window(), _submenu.window()})
				SetWindowSubclass(control, child, 0, reinterpret_cast<DWORD_PTR>(this));
			_rows.onSelection = [this](int) { if (_revisions) _panel.repaint(); };
			_rows.drawRow = [this](HDC dc, int row, RECT rect, COLORREF fg, COLORREF) {
				drawChoice(dc, _rows, row, rect, fg);
			};
			_submenu.drawRow = [this](HDC dc, int row, RECT rect, COLORREF fg, COLORREF) {
				drawChoice(dc, _submenu, row, rect, fg);
			};
			_panel.draw = [this](HDC dc, RECT rect) { draw(dc, rect); };
			_panel.handle = [this, frame](UINT msg, WPARAM key, LPARAM data) -> LRESULT {
				if (msg == checkFocus) {
					if (visible() && !contains(GetFocus()) && GetCapture() != _owner) close(false);
					return 0;
				}
				if (msg == WM_TIMER) {
					if (key == 2) {
						if (_pending >= 0 && _pending == _rows.cursor() && visible()) showGroup(_pending);
						else cancelHover();
					} else if (_jumpLog) pollJump();
					else pollAuthors();
					return 0;
				}
				if (msg == WM_NOTIFY && !_changing) {
					const auto& event = *reinterpret_cast<SCNotification*>(data);
					if (event.nmhdr.hwndFrom == _text && event.nmhdr.code == SCN_MODIFIED) {
						if (!_editing && (event.modificationType & SC_MOD_INSERTCHECK)) {
							const auto end = std::string(event.text, event.length).find_first_of("\r\n");
							if (end != std::string::npos) SendMessageW(_text, SCI_CHANGEINSERTION, end, reinterpret_cast<LPARAM>(event.text));
						}
						if (visible() && (event.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) {
							if (_resolving) { cancel(_resolving); KillTimer(frame, 1); }
							_notice.clear();
							update();
						}
					}
				}
				return DefWindowProcW(frame, msg, key, data);
			};
		}
	public:
		~LogFilterPopup() { cancel(_authors); cancel(_resolving); }
		bool visible() const { return _panel.window() && IsWindowVisible(_panel.window()); }
		bool anchoredAt(HWND owner) const { return _owner == owner && visible(); }
		void close(bool restore) {
			if (!_owner) return;
			auto owner = std::exchange(_owner, nullptr);
			cancel(_authors); cancel(_resolving);
			KillTimer(_panel.window(), 1);
			hideGroup();
			_pressed = {};
			ShowWindow(_panel.window(), SW_HIDE);
			_rows.setCount(0);
			_items.clear(); _variants.clear(); _matches.clear();
			_submit = {}; _reset = {};
			if (restore) focus(owner);
		}
		void outsideClick(POINT point) {
			if (!visible()) return;
			ClientToScreen(GetParent(_panel.window()), &point);
			if (_group >= 0) {
				RECT childRect{};
				GetWindowRect(_submenu.window(), &childRect);
				if (PtInRect(&childRect, point)) return;
			}
			RECT frame{}, button{};
			GetWindowRect(_panel.window(), &frame); GetWindowRect(_owner, &button);
			if (!PtInRect(&frame, point) && !PtInRect(&button, point)) close(false);
		}
		void open(HWND owner, HFONT font, std::vector<Choice> items, std::function<void()> reset,
			const std::wstring& initial, Submit accept, Values variants = {}, Values roots = {}, HWND jumpLog = nullptr,
			std::vector<size_t> jumpOrder = {}, bool revisions = false) {
			close(false);
			if (!_panel.window()) create(GetParent(owner));
			_owner = owner;
			_revisions = revisions;
			_items = std::move(items); _reset = std::move(reset); _submit = std::move(accept);
			_variants = std::move(variants); _notice.clear();
			_jumpLog = jumpLog;
			_authorRoots = jumpLog ? Values{} : std::move(roots);
			_jumpRoots = jumpLog ? std::move(roots) : Values{};
			_jumpOrder = std::move(jumpOrder);
			_editing = _items.empty() && !_jumpLog;
			_branchEdit = _editing && _authorRoots.empty() && !_variants.empty();
			_panel.font(font); _rows.font(font); _submenu.font(font);
			_changing = true;
			textStyle(_text, font);
			editorText(_text, initial);
			SendMessageW(_text, SCI_SETWRAPMODE, _editing ? SC_WRAP_WORD : SC_WRAP_NONE, 0);
			SendMessageW(_text, SCI_EMPTYUNDOBUFFER, 0, 0);
			SendMessageW(_text, SCI_SELECTALL, 0, 0);
			_changing = false;
			update();
			focus(_text);
		}
		bool translate(MSG& message) {
			if (!visible() || !contains(message.hwnd)) return false;
			const auto key = KeyStroke::current(message.wParam);
			if (key.alt) return false;
			const bool plain = !key.control && !key.shift;
			cancelHover();
			_pressed = {};
			auto& list = _group < 0 ? _rows : _submenu;
			const auto* selected = list.valid(list.cursor()) ? entry(list, list.cursor()).item : nullptr;
			if (composingText(_text)) {
				TranslateMessage(&message);
				DispatchMessageW(&message);
			} else if (selected && selected->repository != SIZE_MAX && !key.shift &&
				(key.key == VK_RETURN || (plain && (key.key == VK_SPACE || key.key == VK_LEFT || key.key == VK_RIGHT) && editorText(_text).empty()))) {
				if (key.key == VK_RETURN || key.key == VK_SPACE || isRootChecked(selected->repository) != (key.key == VK_RIGHT))
					choose(list, list.cursor(), false, key.control);
			} else if (plain && _group >= 0 && (key.key == VK_ESCAPE || key.key == VK_LEFT)) {
				_rows.select(_group);
				hideGroup();
				focus(_text);
			} else if (plain && key.key == VK_RIGHT && _group < 0 && expandable(_rows.cursor())) showGroup(_rows.cursor());
			else if (plain && key.key == VK_ESCAPE) close(true);
			else if (_reset && plain && key.key == VK_DELETE && editorText(_text).empty()) {
				auto reset = _reset;
				close(true);
				reset();
			} else if (_editing && key.control && key.key == VK_RETURN) submit(editorText(_text));
			else if (plain && list.size() && (key.key == VK_UP || key.key == VK_DOWN || key.key == VK_PRIOR || key.key == VK_NEXT))
				navigate(list, key.key, message.lParam);
			else if (plain && key.key == VK_RETURN && _jumpLog && _rows.cursor() < 0) submit(editorText(_text));
			else if (plain && key.key == VK_RETURN && (!_editing || list.cursor() >= 0)) choose(list, list.cursor());
			else if (plain && key.key == VK_TAB && _editing && _rows.size()) choose(_rows, (std::max)(0, _rows.cursor()));
			else {
				if (GetFocus() != _text) focus(_text);
				MSG input = message;
				input.hwnd = _text;
				TranslateMessage(&input);
				DispatchMessageW(&input);
			}
			return true;
		}
	};
}
