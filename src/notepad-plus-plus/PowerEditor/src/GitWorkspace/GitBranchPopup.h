// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitBranches.h"
#include "GitDialog.h"
#include "GitTree.h"
#include "GitRepositoriesDialog.h"
#include <cwctype>

namespace GitWorkspace
{
	// Borrowed only while the popup is open. The owner closes it before replacing any snapshot.
	struct BranchPopupSource {
		const Snapshot* snapshot;
		const BranchDisplay* display;
		std::wstring label;
	};
	class BranchPopup
	{
		using Item = Menu::Item;
		static constexpr UINT checkFocus = WM_APP + 1;
		Surface _frame;
		HWND _owner = nullptr, _search = nullptr;
		HFONT _font = nullptr;
		Rows _rows;
		Button _fetch, _options;
		Menu _menu;
		Hint _hint;
		Tree _tree;
		std::vector<BranchPopupSource> _sources;
		size_t _active = 0;
		const BranchDisplay* _settings = nullptr;
		const std::vector<std::wstring>* _recent = nullptr;
		std::vector<Item> _commands;
		Item _fetchAction{};
		std::wstring _pattern;
		RECT _field{};
		POINT _origin{}, _grab{};
		int _hover = -1, _pressed = -1;
		bool _resizing = false;
		std::function<bool(size_t, BranchDisplay)> _save;
		std::function<std::vector<Item>(size_t, const Ref&)> _referenceActions;
		std::function<void(Ref)> _compare;

		const Tree::Node& node(int row) const { return _tree.nodes[_tree.rows[row].node]; }
		const Ref& reference(const Tree::Node& item) const { return _sources[item.repository].snapshot->refs[item.index]; }
		bool favorite(size_t index, const Ref& ref) const { return _sources[index].display->favorites.count(ref.name) != 0; }
		bool current(size_t index, const Ref& ref) const { return ref.local() && ref.shortName() == _sources[index].snapshot->branch; }
		bool valid(int row) const { return row >= 0 && row < _rows.size(); }

		// Prefer exact names and prefixes, then a contiguous match, then
		// letters in order. All names stay available in their original spelling.
		int match(const std::wstring& text) const
		{
			if (_pattern.empty()) return 0;
			auto lower = text;
			for (auto& ch : lower) ch = static_cast<wchar_t>(std::towlower(ch));
			const auto at = lower.find(_pattern);
			if (at == 0) return lower.size() == _pattern.size() ? 5 : 4;
			if (at != std::wstring::npos) return 3;
			size_t position = 0;
			for (auto ch : lower) if (ch == _pattern[position] && ++position == _pattern.size()) return 1;
			return 0;
		}

		void rebuild(const std::wstring& keep = {}, size_t keepRoot = SIZE_MAX)
		{
			KillTimer(_frame.window(), 1);
			_hover = _pressed = -1;
			_menu.closeCommands();
			_tree = {};
			int preferred = -1, best = -1;
			const bool filter = !_pattern.empty();
			if (!filter || _settings->actions) for (size_t i = 0; i < _commands.size(); ++i) {
				const auto& command = _commands[i];
				const int score = match(command.label);
				if (filter && !score) continue;
				const int id = _tree.add(0, command.label, Tree::Kind::Action, static_cast<int>(i));
				if (command.enabled && score > best) { preferred = id; best = score; }
			}

			const bool byRepository = filter && _sources.size() > 1;
			auto addRepository = [&](size_t index) {
				const auto& source = _sources[index];
				const auto& refsInRoot = source.snapshot->refs;
				std::vector<int> locals, remotes, tags, recent;
				std::vector<int> score(refsInRoot.size());
				for (size_t i = 0; i < refsInRoot.size(); ++i) {
					const auto& ref = refsInRoot[i];
					if (ref.tag() && !_settings->tags) continue;
					if (_compare && current(index, ref)) continue;
					score[i] = match(ref.shortName());
					if (filter && !score[i]) continue;
					(ref.local() ? locals : ref.remote() ? remotes : tags).push_back(static_cast<int>(i));
				}
				if (!byRepository && _settings->recent) for (const auto& name : *_recent) {
					auto it = std::find_if(locals.begin(), locals.end(), [&](int i) { return refsInRoot[i].name == name; });
					if (it != locals.end()) recent.push_back(*it);
				}
				if (locals.empty() && remotes.empty() && tags.empty()) return;
				const int root = byRepository ? _tree.add(0, source.label, Tree::Kind::Repository) : 0;
				if (root) _tree.nodes[root].repository = index;
				std::map<std::pair<int, std::wstring>, int> folders;
				auto group = [&](const wchar_t* label, std::vector<int>& refs, bool isRecent) {
					if (refs.empty()) return;
					if (!isRecent) {
						const auto split = std::stable_partition(refs.begin(), refs.end(), [&](int i) { return current(index, refsInRoot[i]); });
						std::stable_partition(split, refs.end(), [&](int i) { return favorite(index, refsInRoot[i]); });
					}
					const int parent = _tree.add(root, label, Tree::Kind::Folder, -1, filter || isRecent);
					for (int i : refs) {
						const auto& ref = refsInRoot[i];
						const auto name = ref.shortName();
						const int id = _settings->group ? addPath(_tree, folders, parent, name, Tree::Kind::Reference, i) :
							_tree.add(parent, name, Tree::Kind::Reference, i);
						_tree.nodes[id].repository = index;
						const int priority = keepRoot == index && keep == ref.name ? 10 : filter ? score[i] : current(index, ref) ? 3 : isRecent ? 2 : 1;
						if (priority > best) { preferred = id; best = priority; }
					}
				};
				group(L"Recent", recent, true);
				group(L"Local", locals, false);
				group(L"Remote", remotes, false);
				group(L"Tags", tags, false);
			};
			addRepository(_active);
			if (byRepository) for (size_t i = 0; i < _sources.size(); ++i)
				if (i != _active) addRepository(i);
			if (preferred >= 0) for (int id = _tree.nodes[preferred].parent; id; id = _tree.nodes[id].parent)
				_tree.nodes[id].expanded = true;
			auto rows = _tree.rebuild(_rows);
			if (preferred >= 0) _rows.select(rows[preferred]);
			const auto cue = !_compare && _settings->actions ? "Search for branches and actions" : "Search for branches";
			SendMessageW(_search, SCI_EOLANNOTATIONSETTEXT, 0, reinterpret_cast<LPARAM>(filter ? nullptr : cue));
			ShowWindow(_rows.window(), rows.size() > 1 ? SW_SHOWNA : SW_HIDE);
			_frame.repaint();
		}

		void drawRow(HDC dc, int row, RECT box, COLORREF fg, COLORREF bg)
		{
			const auto& item = node(row);
			const int depth = _tree.rows[row].depth;
			const bool chosen = _rows.selected(row);
			if (row > 0 && !chosen && (item.kind == Tree::Kind::Action ? (item.index == 3 && _pattern.empty()) :
				node(row - 1).kind == Tree::Kind::Action))
				Appearance::fill(dc, {box.left, box.top, box.right, box.top + 1}, Appearance::border());

			const int center = (box.bottom + box.top) / 2;
			if (item.kind == Tree::Kind::Folder || item.kind == Tree::Kind::Repository) {
				if (depth) drawTree(_tree, {}, dc, row, box, fg, bg);
				else {
					const TreeLayout layout(depth, false, box.left);
					chevron(dc, layout.arrow, center, item.expanded);
					box.left = layout.content;
					if (item.kind == Tree::Kind::Repository) {
						repositoryMark(dc, box, item.repository);
						box.left += pixels(19);
					}
					Appearance::label(dc, box, item.name, fg);
				}
				return;
			}
			const bool action = item.kind == Tree::Kind::Action;
			std::wstring suffix;
			if (action) {
				const auto& command = _commands[item.index];
				if (!command.enabled) fg = Appearance::blend(bg, fg, 55);
				if (command.id != GitCommand::None) suffix = _menu.keymap->caption(command.id);
				const auto id = command.id;
				const auto symbol = id == GitCommand::UpdateProject ? Icon::Update : id == GitCommand::Push ? Icon::Push :
					id == GitCommand::OpenCommit ? Icon::Commit : id == GitCommand::NewBranch ? Icon::Add :
					id == GitCommand::NewWorktree ? Icon::Worktree : Icon::None;
				drawIcon(dc, {box.left, box.top, box.left + pixels(22), box.bottom}, symbol, command.enabled ? CLR_INVALID : Appearance::disabledIcon());
				box.left += pixels(27);
			} else {
				const auto& ref = reference(item);
				const int icon = TreeLayout(depth, false, box.left).arrow;
				RECT mark{icon - pixels(10), box.top, icon + pixels(10), box.bottom};
				const bool star = favorite(item.repository, ref);
				const auto symbol = !star && chosen ? Icon::FavoriteOutline :
					current(item.repository, ref) ? (star ? Icon::CurrentFavorite : Icon::CurrentBranch) :
					star ? Icon::Favorite : ref.tag() ? Icon::Tag : Icon::Branch;
				drawIcon(dc, mark, symbol);
				box.left = icon + pixels(15);
				chevron(dc, box.right - pixels(10), center, false);
				box.right -= pixels(19);
				if (ref.local() && !ref.upstream.empty())
					suffix = ref.upstream.substr(ref.upstream.compare(0, 13, L"refs/remotes/") == 0 ? 13 :
						ref.upstream.compare(0, 11, L"refs/heads/") == 0 ? 11 : 0);
			}
			box.right -= pixels(7);
			if (!suffix.empty()) {
				SIZE extent{};
				GetTextExtentPoint32W(dc, suffix.c_str(), static_cast<int>(suffix.size()), &extent);
				RECT second = box;
				second.left = (std::max)(box.left + (box.right - box.left) * 55 / 100, box.right - extent.cx);
				Appearance::label(dc, second, suffix, chosen ? fg : Appearance::blend(bg, fg, 78));
				box.right = second.left - pixels(8);
			}
			Appearance::label(dc, box, item.name, fg);
		}

		void layout(int width, int height)
		{
			RECT area{};
			GetClientRect(GetParent(_frame.window()), &area);
			width = (std::min)(static_cast<int>(area.right), (std::max)(pixels(375), width));
			height = (std::min)(static_cast<int>(area.bottom), (std::max)(pixels(300), height));
			const int x = bounded(_origin.x, area.right - width), y = bounded(_origin.y, area.bottom - height);
			SetWindowPos(_frame.window(), HWND_TOP, x, y, width, height, SWP_NOACTIVATE);
			const int pad = pixels(10), button = pixels(27);
			_field = {pad, pad, width - pad - 2 * button - pixels(4), pad + button};
			const auto line = static_cast<int>(SendMessageW(_search, SCI_TEXTHEIGHT, 0, 0));
			place(_search, pad + pixels(20), pad + (button - line) / 2, _field.right - pad - pixels(24), line);
			place(_fetch.window(), width - pad - 2 * button, pad, button, button);
			place(_options.window(), width - pad - button, pad, button, button);
			place(_rows.window(), pad, _field.bottom + pixels(5), width - 2 * pad, height - _field.bottom - pad - pixels(5));
			_rows.ensureVisible(_rows.cursor());
			_frame.repaint();
		}

		void defaultLayout()
		{
			const auto width = pixels(_settings->width > 0 ? _settings->width : 437);
			const auto height = pixels(_settings->height > 0 ? _settings->height : 518);
			layout(width, height);
		}

		void drawFrame(HDC dc, const RECT& bounds)
		{
			const auto edge = CreateSolidBrush(Appearance::border());
			FrameRect(dc, &bounds, edge);
			FrameRect(dc, &_field, edge);
			DeleteObject(edge);
			drawIcon(dc, {_field.left, _field.top, _field.left + pixels(23), _field.bottom}, Icon::Search);
			if (!_rows.size()) {
				RECT message{_field.left, _field.bottom + pixels(12), bounds.right - pixels(10), _field.bottom + pixels(40)};
				Appearance::label(dc, message, L"No matches found", Appearance::muted());
			}
			for (int distance : {5, 9}) {
				const POINT grip[]{{bounds.right - pixels(distance), bounds.bottom - pixels(3)},
					{bounds.right - pixels(3), bounds.bottom - pixels(distance)}};
				Appearance::line(dc, Appearance::border(), grip, 2);
			}
		}

		void change(BranchDisplay updated)
		{
			const bool resize = updated.width != _settings->width || updated.height != _settings->height;
			if (!_save(_active, std::move(updated)) || !visible()) return;
			if (resize) defaultLayout();
			rebuild();
			if (!_menu.showingOptions()) focus(_rows.size() ? _rows.window() : _search);
		}

		void toggle(int row)
		{
			if (!valid(row) || node(row).kind != Tree::Kind::Reference) return;
			const auto index = node(row).repository;
			const auto name = reference(node(row)).name;
			auto next = *_sources[index].display;
			if (!next.favorites.erase(name)) next.favorites.insert(name);
			if (_save(index, std::move(next)) && visible()) rebuild(name, index);
		}

		std::vector<Item> settingsMenu()
		{
			auto option = [this](const wchar_t* label, bool BranchDisplay::*member, GitCommand id) -> Item {
				return {Menu::Toggle{label, _settings->*member}, true, [this, member] {
					auto next = *_settings;
					next.*member = !(next.*member);
					change(std::move(next));
				}, id, member == &BranchDisplay::group};
			};
			return {
				option(L"Show Actions in Search Results", &BranchDisplay::actions, GitCommand::IncludeBranchActions),
				option(L"Group by Directory", &BranchDisplay::group, GitCommand::GroupBranches),
				option(L"Show Recent Branches", &BranchDisplay::recent, GitCommand::RecentBranches),
				option(L"Show Tags", &BranchDisplay::tags, GitCommand::ShowTags),
				{L"Restore Popup Size", _settings->width > 0, [this] {
					auto next = *_settings;
					next.width = next.height = 0;
					change(std::move(next));
				}, GitCommand::ResetBranchPopup}
			};
		}

		void run(Item command)
		{
			if (!command.enabled || !command.action) return;
			close(true);
			command.action();
		}

		const Ref* tracked(size_t index, const Ref& ref) const
		{
			if (!ref.local() || ref.upstream.empty()) return nullptr;
			for (const auto& remote : _sources[index].snapshot->refs) if (remote.remote() && remote.name == ref.upstream) return &remote;
			return nullptr;
		}

		void showActions(size_t index, const Ref& ref, int row)
		{
			auto actions = _referenceActions(index, ref);
			for (auto& command : actions) {
				auto invoke = std::move(command.action);
				command.action = [this, invoke] { close(true); invoke(); };
			}
			if (const auto upstream = tracked(index, ref)) {
				auto position = std::find_if(actions.begin(), actions.end(), [](const Item& action) {
					return action.id == GitCommand::RenameBranch || action.id == GitCommand::DeleteRef;
				});
				actions.insert(position, {Caption(L"Tracked Branch '" + upstream->shortName() + L"'", Icon::Right), true,
					[this, index, upstream = *upstream, row] { showActions(index, upstream, row); }, GitCommand::ShowTrackedBranch});
			}
			if (actions.empty()) return;
			RECT popup{};
			GetWindowRect(_frame.window(), &popup);
			POINT anchor{0, (row - _rows.first()) * _rows.cellHeight()};
			ClientToScreen(_rows.window(), &anchor);
			anchor.x = popup.right;
			_menu.open(anchor, _rows.window(), std::move(actions), _font);
		}

		void choose(int row)
		{
			if (!valid(row)) return;
			KillTimer(_frame.window(), 1);
			const auto& item = node(row);
			if (item.kind == Tree::Kind::Folder || item.kind == Tree::Kind::Repository) _tree.toggle(_rows, row);
			else if (item.kind == Tree::Kind::Action) run(_commands[item.index]);
			else if (_compare) {
				auto ref = reference(item);
				auto compare = _compare;
				close(true);
				compare(std::move(ref));
			}
			else showActions(item.repository, reference(item), row);
		}

		void searchChanged(const SCNotification& event)
		{
			if (event.modificationType & SC_MOD_INSERTCHECK) {
				const auto end = std::string(event.text, event.length).find_first_of("\r\n");
				if (end != std::string::npos) SendMessageW(_search, SCI_CHANGEINSERTION, end, reinterpret_cast<LPARAM>(event.text));
			}
			if (event.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT)) {
				_pattern = editorText(_search);
				for (auto& ch : _pattern) ch = static_cast<wchar_t>(std::towlower(ch));
				if (visible()) rebuild();
			}
		}

		bool contains(HWND widget) const
		{
			return widget && (widget == _frame.window() || IsChild(_frame.window(), widget) || _menu.contains(widget));
		}

		bool grip(POINT point) const
		{
			const auto bounds = _frame.bounds();
			return point.x >= bounds.right - pixels(11) && point.y >= bounds.bottom - pixels(11);
		}

		LRESULT handle(UINT message, WPARAM key, LPARAM data)
		{
			const HWND frame = _frame.window();
			const POINT point{GET_X_LPARAM(data), GET_Y_LPARAM(data)};
			switch (message) {
			case WM_NOTIFY: {
				const auto& event = *reinterpret_cast<SCNotification*>(data);
				if (event.nmhdr.hwndFrom == _search && event.nmhdr.code == SCN_MODIFIED) searchChanged(event);
				return 0;
			}
			case WM_CONTEXTMENU:
				if (reinterpret_cast<HWND>(key) == _search)
					_menu.open(editorMenuPoint(_search, data), _search, editorMenuItems(_search), _font);
				return 0;
			case WM_TIMER:
				KillTimer(frame, 1);
				if (_hover == _rows.cursor() && valid(_hover) && node(_hover).kind == Tree::Kind::Reference && visible())
					choose(_hover);
				return 0;
			case checkFocus:
				if (visible() && !contains(GetFocus())) close(false);
				return 0;
			case WM_SETCURSOR: {
				POINT at{}; GetCursorPos(&at); ScreenToClient(frame, &at);
				if (_resizing || grip(at)) { SetCursor(LoadCursor(nullptr, IDC_SIZENWSE)); return TRUE; }
				break;
			}
			case WM_LBUTTONDOWN:
				if (grip(point)) {
					const auto bounds = _frame.bounds();
					_grab = {bounds.right - point.x, bounds.bottom - point.y};
					_resizing = true; SetCapture(frame);
				} else if (PtInRect(&_field, point)) focus(_search);
				return 0;
			case WM_MOUSEMOVE:
				if (_resizing) layout(point.x + _grab.x, point.y + _grab.y);
				return 0;
			case WM_CAPTURECHANGED:
				if (std::exchange(_resizing, false)) defaultLayout();
				return 0;
			case WM_LBUTTONUP:
				if (std::exchange(_resizing, false)) {
					ReleaseCapture();
					const auto rect = _frame.bounds();
					auto next = *_settings;
					next.width = MulDiv(rect.right, 96, pixels(96));
					next.height = MulDiv(rect.bottom, 96, pixels(96));
					change(std::move(next));
				}
				return 0;
			}
			return DefWindowProcW(frame, message, key, data);
		}

		static LRESULT CALLBACK child(HWND hwnd, UINT msg, WPARAM key, LPARAM data, UINT_PTR id, DWORD_PTR context)
		{
			auto& popup = *reinterpret_cast<BranchPopup*>(context);
			if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, child, id);
			if (msg == WM_KILLFOCUS && popup._frame.window()) PostMessageW(popup._frame.window(), checkFocus, 0, 0);
			if (hwnd == popup._rows.window()) {
				const POINT point{GET_X_LPARAM(data), GET_Y_LPARAM(data)};
				const int row = popup._rows.hit(point);
				if (msg == WM_MOUSEMOVE && !(key & MK_LBUTTON) && row != popup._hover && !popup._menu.showingOptions()) {
					KillTimer(popup._frame.window(), 1);
					popup._hover = row;
					TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
					TrackMouseEvent(&track);
					if (popup.valid(row)) {
						popup._menu.close();
						popup._rows.select(row);
						if (!popup._compare && popup.node(row).kind == Tree::Kind::Reference) SetTimer(popup._frame.window(), 1, 420, nullptr);
					}
					popup._rows.repaint();
				} else if (msg == WM_MOUSELEAVE) {
					KillTimer(popup._frame.window(), 1);
					popup._hover = -1;
					popup._rows.repaint();
				} else if (msg == WM_LBUTTONDOWN) {
					KillTimer(popup._frame.window(), 1);
					popup._pressed = row;
				} else if (msg == WM_LBUTTONUP) {
					const int pressed = std::exchange(popup._pressed, -1);
					const auto result = DefSubclassProc(hwnd, msg, key, data);
					if (pressed == row && popup.valid(row) && row == popup._rows.cursor()) {
						const int icon = TreeLayout(popup._tree.rows[row].depth, false, popup._rows.frame ? 1 : 0).arrow;
						if (popup.node(row).kind == Tree::Kind::Reference && abs(point.x - icon) <= pixels(10))
							popup.toggle(row);
						else popup.choose(row);
					}
					return result;
				}
			}
			return DefSubclassProc(hwnd, msg, key, data);
		}

		void create(HWND parent)
		{
			const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(parent, GWLP_HINSTANCE));
			_frame.create(parent, instance, 66, L"Git Branches", WS_CLIPCHILDREN);
			const auto frame = _frame.window();
			_frame.draw = [this](HDC dc, const RECT& rect) { drawFrame(dc, rect); };
			_frame.handle = [this](UINT msg, WPARAM key, LPARAM data) { return handle(msg, key, data); };
			_search = createText(frame, instance, 1, L"Search for branches");
			SendMessageW(_search, SCI_SETMODEVENTMASK, SC_MOD_INSERTCHECK | SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT, 0);
			SendMessageW(_search, SCI_EOLANNOTATIONSETSTYLEOFFSET, 1, 0);
			SendMessageW(_search, SCI_EOLANNOTATIONSETVISIBLE, EOLANNOTATION_STANDARD, 0);
			_rows.create(frame, instance, 2, L"Branches and actions");
			_rows.drawRow = [this](HDC dc, int row, RECT box, COLORREF fg, COLORREF bg) { drawRow(dc, row, box, fg, bg); };
			_rows.onDisclosure = [this](int row, int key, bool keyboard) {
				if (!keyboard) return false;
				if (!_compare && key == VK_RIGHT && node(row).kind == Tree::Kind::Reference) choose(row);
				else _tree.disclosure(_rows, row, key, true);
				return true;
			};
			_rows.onSpace = [this](int row) { toggle(row); };
			_rows.onOpen = [this](int row) { choose(row); };
			_fetch.create(frame, instance, 3, L"Fetch", Icon::Fetch);
			_fetch.action = [this] { run(_fetchAction); };
			_options.create(frame, instance, 4, L"Settings", Icon::Settings);
			_options.action = [this] {
				KillTimer(_frame.window(), 1);
				_menu.openOptions(_options.window(), _font, [this] { return settingsMenu(); });
			};
			_hint.create(frame, instance);
			_fetch.hover = [this](bool show) { if (show) _hint.show(_fetch.window(), L"Fetch", _font); else _hint.hide(); };
			_options.hover = [this](bool show) { if (show) _hint.show(_options.window(), L"Settings", _font); else _hint.hide(); };
			_menu.create(parent, instance);
			for (HWND widget : {_search, _rows.window(), _fetch.window(), _options.window(), _menu.window()})
				SetWindowSubclass(widget, child, 1, reinterpret_cast<DWORD_PTR>(this));
		}

	public:
		bool visible() const { return _frame.window() && IsWindowVisible(_frame.window()); }
		void close(bool restore)
		{
			if (!_frame.window()) return;
			KillTimer(_frame.window(), 1);
			_hint.hide();
			_menu.close();
			_hover = _pressed = -1;
			ShowWindow(_frame.window(), SW_HIDE);
			if (restore) focus(_owner);
		}

		void open(HWND owner, HFONT font, const Keymap& keymap, std::vector<BranchPopupSource> sources, size_t active,
			const std::vector<std::wstring>& recent, std::vector<Item> commands, Item fetch,
			std::function<std::vector<Item>(size_t, const Ref&)> referenceActions, std::function<bool(size_t, BranchDisplay)> save,
			std::function<void(Ref)> compare = {})
		{
			const auto parent = GetParent(owner);
			if (!_frame.window()) create(parent);
			_sources = std::move(sources);
			_active = active;
			_settings = _sources[active].display;
			_recent = &recent;
			_owner = owner; _font = font;
			_menu.keymap = &keymap;
			_commands = std::move(commands);
			_fetchAction = std::move(fetch);
			_referenceActions = std::move(referenceActions);
			_compare = std::move(compare);
			ShowWindow(_fetch.window(), _compare ? SW_HIDE : SW_SHOWNA);
			_save = std::move(save);
			_frame.font(font); _rows.font(font); _fetch.font(font); _options.font(font);
			textStyle(_search, font);
			SendMessageW(_search, SCI_STYLESETFORE, 1, Appearance::muted());
			editorText(_search, L"");
			SendMessageW(_search, SCI_EMPTYUNDOBUFFER, 0, 0);
			_pattern.clear();
			EnableWindow(_fetch.window(), _fetchAction.enabled);
			_origin = below(owner);
			if (_compare) GetCursorPos(&_origin);
			ScreenToClient(parent, &_origin);
			defaultLayout();
			rebuild();
			ShowWindow(_frame.window(), SW_SHOWNA);
			focus(_rows.size() ? _rows.window() : _search);
		}

		void outsideClick(HWND target)
		{
			if (visible() && !contains(target)) close(false);
		}

		bool translate(MSG& message)
		{
			if (!visible()) return false;
			const auto active = GetFocus();
			if (!contains(active)) { close(false); return false; }
			const auto stroke = KeyStroke::current(message.wParam);
			const bool plain = !stroke.alt && !stroke.control && !stroke.shift;
			const auto key = stroke.key;
			if (active == _menu.window()) {
				if (plain && key == VK_LEFT && !_menu.onToggle()) _menu.close();
				else DispatchMessageW(&message);
				return true;
			}
			if ((key == VK_RETURN || key == VK_ESCAPE || key == VK_TAB || key == VK_SPACE) &&
				active == _search && composingText(_search)) {
				TranslateMessage(&message); DispatchMessageW(&message);
				return true;
			}
			if (plain && key == VK_ESCAPE) {
				if (!_pattern.empty()) editorText(_search, L"");
				else close(true);
				return true;
			}
			KillTimer(_frame.window(), 1);
			if (!stroke.alt && !stroke.control && key == VK_TAB) {
				focus(GetNextDlgTabItem(_frame.window(), active, stroke.shift));
				return true;
			}
			if (plain && (active == _fetch.window() || active == _options.window()) && (key == VK_SPACE || key == VK_RETURN)) {
				DispatchMessageW(&message);
				return true;
			}
			if (plain && (key == VK_DOWN || key == VK_UP || key == VK_RETURN || key == VK_SPACE ||
				key == VK_NEXT || key == VK_PRIOR || (active == _rows.window() &&
					(key == VK_LEFT || key == VK_RIGHT || key == VK_HOME || key == VK_END)))) {
				if (_rows.size()) {
					focus(_rows.window());
					SendMessageW(_rows.window(), WM_KEYDOWN, key, message.lParam);
				}
				return true;
			}
			if (_menu.keymap->startsShortcut(stroke)) {
				auto options = settingsMenu();
				std::vector<GitCommand> ids{GitCommand::Find, GitCommand::BranchOptions};
				for (const auto* commands : {&_commands, &options})
					for (const auto& command : *commands) if (command.id != GitCommand::None && command.enabled) ids.emplace_back(command.id);
				if (_fetchAction.enabled) ids.emplace_back(_fetchAction.id);
				bool consumed = false;
				const auto id = _menu.keymap->action(stroke, ids, (message.lParam & (1LL << 30)) != 0, consumed);
				if (id == GitCommand::Find) { focus(_search); SendMessageW(_search, SCI_SELECTALL, 0, 0); }
				else if (id == GitCommand::BranchOptions) _options.action();
				else if (_fetchAction.enabled && id == _fetchAction.id) run(_fetchAction);
				else if (id != GitCommand::None) {
					for (const auto& command : _commands) if (command.enabled && id == command.id) { run(command); return true; }
					for (const auto& option : options) if (option.enabled && id == option.id) { option.action(); return true; }
				}
				if (consumed) return true;
			}
			if (stroke.alt && !stroke.control) { close(true); return false; }
			if (active != _search) focus(_search);
			auto input = message;
			input.hwnd = _search;
			TranslateMessage(&input);
			DispatchMessageW(&input);
			return true;
		}
	};
}

