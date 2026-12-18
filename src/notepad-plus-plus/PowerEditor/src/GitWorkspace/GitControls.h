// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitDrawing.h"
#include "GitKeymap.h"
#include "Parameters.h"
#include "StartupNoActivate.h"
#include "Scintilla.h"
#include "ScintillaEditView.h"
#include <windowsx.h>
#include <algorithm>
#include <functional>
#include <memory>
#include <initializer_list>
#include <stdexcept>
#include <utility>
#include <vector>

namespace GitWorkspace
{
	inline int pixels(int value) { return NppParameters::getInstance()._dpiManager.scaleX(value); }
	inline int bounded(int value, int maximum) { return (std::max)(0, (std::min)(value, maximum)); }

	inline void place(HWND window, int left, int top, int width, int height)
	{
		SetWindowPos(window, nullptr, left, top, (std::max)(0, width), (std::max)(0, height), SWP_NOZORDER | SWP_NOACTIVATE);
	}

	inline void focus(HWND window)
	{
		if (window && StartupNoActivate::permitsFocus()) SetFocus(window);
	}

	inline bool isFocused(HWND window)
	{
		return GetFocus() == window && StartupNoActivate::permitsFocus() && GetAncestor(window, GA_ROOT) == GetActiveWindow();
	}


	// A block and its individual lines share one icon column. A partial
	// selection replaces the block control with explicit per-line choices.
	enum class DiffCheck { None, Block, Line };

	inline DiffCheck diffCheck(int state, bool anchor, bool line, bool hovered)
	{
		if (state < 0) return DiffCheck::None;
		if (state != 1 && anchor) return DiffCheck::Block;
		return line && (state == 1 || hovered) ? DiffCheck::Line : DiffCheck::None;
	}

	struct DiffGutter {
		int left, right, height;
		bool contains(int x) const { return left <= x && x < right; }
	};

	inline DiffGutter diffGutter(HWND editor)
	{
		const auto width = [editor](int n) { return static_cast<int>(SendMessageW(editor, SCI_GETMARGINWIDTHN, n, 0)); };
		const int left = width(0) + width(1);
		return {left, left + width(2), static_cast<int>(SendMessageW(editor, SCI_TEXTHEIGHT, 0, 0))};
	}

	inline void diffCheckMark(HDC dc, int x, int y, int state)
	{
		drawCheckBox(dc, x, y, state, true);
	}

	inline void chevron(HDC dc, int x, int y, bool down)
	{
		const int half = pixels(8);
		drawIcon(dc, {x - half, y - half, x + half, y + half}, down ? Icon::Down : Icon::Right);
	}

	class Surface
	{
	public:
		Surface() = default;
		Surface(const Surface&) = delete;
		Surface& operator=(const Surface&) = delete;
		~Surface()
		{
			if (!_window) return;
			// DestroyWindow sends messages after the owner's other members may have been released.
			SetWindowLongPtrW(_window, GWLP_USERDATA, 0);
			DestroyWindow(_window);
		}
		HWND window() const { return _window; }

		void create(HWND parent, HINSTANCE instance, int id, const wchar_t* name, DWORD style)
		{
			WNDCLASSW description{};
			description.style = CS_DBLCLKS;
			description.hInstance = instance;
			description.lpfnWndProc = procedure;
			description.hCursor = LoadCursor(nullptr, IDC_ARROW);
			description.lpszClassName = L"NppGitSurface";
			RegisterClassW(&description);
			if (!CreateWindowExW(0, description.lpszClassName, name, WS_CHILD | WS_CLIPSIBLINGS | style, 0, 0, 0, 0, parent,
				reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, this))
				throw std::runtime_error("Cannot create a Git component.");
		}

		RECT bounds() const { RECT rect{}; GetClientRect(_window, &rect); return rect; }
		void repaint() const { if (_window) InvalidateRect(_window, nullptr, FALSE); }
		void font(HFONT value) { _font = value; repaint(); }
		std::function<void(HDC, const RECT&)> draw;
		std::function<LRESULT(UINT, WPARAM, LPARAM)> handle;

	private:
		void paint(HDC dc, const RECT& clip)
		{
			auto rect = bounds();
			const int width = clip.right - clip.left, height = clip.bottom - clip.top;
			if (width <= 0 || height <= 0) return;
			HDC buffer = CreateCompatibleDC(dc);
			const HBITMAP bitmap = CreateCompatibleBitmap(dc, width, height);
			if (!buffer || !bitmap) {
				if (buffer) DeleteDC(buffer);
				if (bitmap) DeleteObject(bitmap);
				drawContent(dc, rect);
				return;
			}
			const auto original = SelectObject(buffer, bitmap);
			SetViewportOrgEx(buffer, -clip.left, -clip.top, nullptr);
			IntersectClipRect(buffer, clip.left, clip.top, clip.right, clip.bottom);
			drawContent(buffer, rect);
			BitBlt(dc, clip.left, clip.top, clip.right - clip.left, clip.bottom - clip.top, buffer,
				clip.left, clip.top, SRCCOPY);
			SelectObject(buffer, original);
			DeleteObject(bitmap);
			DeleteDC(buffer);
		}

		void drawContent(HDC dc, const RECT& rect)
		{
			const auto previous = SelectObject(dc, _font ? _font : GetStockObject(DEFAULT_GUI_FONT));
			Appearance::fill(dc, rect, Appearance::background());
			if (draw) draw(dc, rect);
			SelectObject(dc, previous);
		}

		static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
		{
			auto self = reinterpret_cast<Surface*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
			if (message == WM_NCCREATE) {
				self = static_cast<Surface*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
				self->_window = hwnd;
				SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
			}
			if (!self) return DefWindowProcW(hwnd, message, wParam, lParam);
			switch (message) {
			case WM_PAINT: {
				PAINTSTRUCT paint{};
				HDC dc = BeginPaint(hwnd, &paint);
				self->paint(dc, paint.rcPaint);
				EndPaint(hwnd, &paint);
				return 0;
			}
			case WM_PRINTCLIENT:
				self->drawContent(reinterpret_cast<HDC>(wParam), self->bounds());
				return 0;
			case WM_ERASEBKGND:
				return 1;
			case WM_NCDESTROY:
				SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
				self->_window = nullptr;
				break;
			default:
				if (self->handle) return self->handle(message, wParam, lParam);
				break;
			}
			return DefWindowProcW(hwnd, message, wParam, lParam);
		}

		HWND _window = nullptr;
		HFONT _font = nullptr;
	};

	class ScrollBar
	{
	public:
		ScrollBar(Surface& surface, bool vertical) : _surface(surface), _vertical(vertical) {}
		void draw(HDC dc, RECT rect, int total, int page, int position) const
		{
			if (total <= page) return;
			const auto thumb = geometry(rect, total, page, position);
			Appearance::fill(dc, thumb, Appearance::blend(Appearance::background(), Appearance::text(), _dragging ? 48 : 32));
		}

		bool press(POINT point, RECT rect, int total, int page, int position)
		{
			if (total <= page || !PtInRect(&rect, point)) return false;
			const auto thumb = geometry(rect, total, page, position);
			const int location = _vertical ? point.y : point.x;
			if (PtInRect(&thumb, point)) {
				_dragging = true;
				_offset = location - (_vertical ? thumb.top : thumb.left);
				SetCapture(_surface.window());
			} else {
				change(position + (location < (_vertical ? thumb.top : thumb.left) ? -page : page));
			}
			return true;
		}

		void move(POINT point, RECT rect, int total, int page, int position) const
		{
			if (!_dragging || total <= page) return;
			const auto thumb = geometry(rect, total, page, position);
			const int size = _vertical ? thumb.bottom - thumb.top : thumb.right - thumb.left;
			const int track = _vertical ? rect.bottom - rect.top : rect.right - rect.left;
			const int location = _vertical ? point.y - rect.top : point.x - rect.left;
			if (track > size) change(MulDiv(location - _offset, total - page, track - size));
		}

		void released()
		{
			if (!_dragging) return;
			_dragging = false;
			if (GetCapture() == _surface.window()) ReleaseCapture();
			_surface.repaint();
		}

		std::function<void(int)> change;

	private:
		RECT geometry(RECT rect, int total, int page, int position) const
		{
			const int track = _vertical ? rect.bottom - rect.top : rect.right - rect.left;
			const int length = (std::min)(track, (std::max)(pixels(20), MulDiv(track, page, total)));
			const int start = MulDiv(track - length, position, total - page);
			if (_vertical) {
				rect.top += start;
				rect.bottom = rect.top + length;
				rect.left += pixels(3);
				rect.right -= pixels(2);
			} else {
				rect.left += start;
				rect.right = rect.left + length;
				rect.top += pixels(3);
				rect.bottom -= pixels(2);
			}
			return rect;
		}
		Surface& _surface;
		bool _vertical, _dragging = false;
		int _offset = 0;
	};

	class EditorScroll
	{
	public:
		explicit EditorScroll(bool vertical) : _bar(_surface, vertical), _vertical(vertical) {}
		void target(HWND editor) { _editor = editor; repaint(); }

		void create(HWND parent, HINSTANCE instance, HWND editor)
		{
			_editor = editor;
			_surface.create(parent, instance, 0, _vertical ? L"Vertical scroll" : L"Horizontal scroll", WS_VISIBLE);
			_bar.change = [this](int position) {
				const auto limits = range();
				const auto next = bounded(position, limits.total - limits.page);
				send(_vertical ? SCI_SETFIRSTVISIBLELINE : SCI_SETXOFFSET, next);
				repaint();
			};
			_surface.draw = [this](HDC dc, const RECT& rect) {
				const auto info = range();
				_bar.draw(dc, rect, info.total, info.page, info.position);
			};
			_surface.handle = [this](UINT message, WPARAM wParam, LPARAM lParam) {
				switch (message) {
				case WM_LBUTTONDOWN: case WM_MOUSEMOVE: {
					if (message == WM_MOUSEMOVE && GetCapture() != window()) return LRESULT{0};
					const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
					const auto info = range();
					if (message == WM_LBUTTONDOWN) _bar.press(point, _surface.bounds(), info.total, info.page, info.position);
					else _bar.move(point, _surface.bounds(), info.total, info.page, info.position);
					return LRESULT{0};
				}
				case WM_LBUTTONUP: case WM_CAPTURECHANGED: _bar.released(); return LRESULT{0};
				case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: return SendMessageW(_editor, message, wParam, lParam);
				}
				return DefWindowProcW(_surface.window(), message, wParam, lParam);
			};
		}

		HWND window() const { return _surface.window(); }
		void repaint() const { if (window()) _surface.repaint(); }

	private:
		struct Range { int total, page, position; };

		int send(UINT message, int wParam = 0) const { return static_cast<int>(SendMessageW(_editor, message, wParam, 0)); }

		Range range() const
		{
			if (!IsWindow(_editor)) return {0, 1, 0};
			if (_vertical) {
				// The bundled Scintilla stores the display height at the boundary after the last line.
				// Use that cached value even while a theme change is rebuilding the editor fonts.
				const int lines = send(SCI_GETLINECOUNT);
				return {send(SCI_VISIBLEFROMDOCLINE, lines),
					(std::max)(1, send(SCI_LINESONSCREEN)), send(SCI_GETFIRSTVISIBLELINE)};
			}
			RECT rect{}; GetClientRect(_editor, &rect);
			int margin = send(SCI_GETMARGINLEFT) + send(SCI_GETMARGINRIGHT);
			for (int number = 0; number < send(SCI_GETMARGINS); ++number)
				margin += send(SCI_GETMARGINWIDTHN, number);
			return {send(SCI_GETSCROLLWIDTH), (std::max)(1, static_cast<int>(rect.right) - margin), send(SCI_GETXOFFSET)};
		}

		Surface _surface;
		ScrollBar _bar;
		bool _vertical;
		HWND _editor = nullptr;
	};

	inline void hideEditorScrollbars(HWND editor)
	{
		SendMessageW(editor, SCI_SETHSCROLLBAR, FALSE, 0);
		SendMessageW(editor, SCI_SETVSCROLLBAR, FALSE, 0);
	}

	class Rows
	{
	public:
		void create(HWND parent, HINSTANCE instance, int id, const wchar_t* name, bool multiple = false, bool visible = true)
		{
			_multiple = multiple;
			_surface.create(parent, instance, id, name, WS_TABSTOP | (visible ? WS_VISIBLE : 0));
			_scroll.change = [this](int position) { scroll(position); };
			_surface.draw = [this](HDC dc, const RECT& rect) { paint(dc, rect); };
			_surface.handle = [this](UINT message, WPARAM wParam, LPARAM lParam) { return handle(message, wParam, lParam); };
		}

		HWND window() const { return _surface.window(); }
		void font(HFONT value) { _surface.font(value); }
		void repaint() { _surface.repaint(); }
		int size() const { return static_cast<int>(_selected.size()); }
		int cursor() const { return _cursor; }
		int first() const { return _first; }
		int page() const { return (std::max)(1, static_cast<int>(_surface.bounds().bottom) / cellHeight()); }
		bool valid(int row) const { return row >= 0 && row < size(); }
		bool selected(int row) const { return valid(row) && _selected[row]; }
		static int rowHeight() { return pixels(23); }
		int cellHeight() const { return twoLines ? pixels(42) : treeRows ? pixels(22) : rowHeight(); }
		bool twoLines = false;

		std::vector<int> selection() const
		{
			std::vector<int> rows;
			for (int row = 0; row < size(); ++row) {
				if (_selected[row]) rows.push_back(row);
			}
			return rows;
		}

		void setCount(int count, bool keep = false)
		{
			if (!keep || count < size() || onPointer) resetPointer();
			if (keep) {
				_selected.resize(count);
				if (!valid(_cursor)) _cursor = -1;
				if (!valid(_anchor)) _anchor = -1;
			} else {
				_selected.assign(count, false);
				_cursor = _anchor = -1;
				_first = 0;
			}
			scroll(_first);
		}

		void select(int row, bool range = false, bool extend = false, bool moveOnly = false)
		{
			if (!valid(row)) return;
			if (_multiple && range) {
				if (!extend) std::fill(_selected.begin(), _selected.end(), false);
				if (_anchor < 0) _anchor = _cursor < 0 ? row : _cursor;
				const auto ends = std::minmax(row, _anchor);
				std::fill(_selected.begin() + ends.first, _selected.begin() + ends.second + 1, true);
			} else {
				if (!moveOnly) {
					const bool toggled = _multiple && extend;
					const bool selected = !_selected[row];
					if (!toggled) std::fill(_selected.begin(), _selected.end(), false);
					_selected[row] = toggled ? selected : true;
					_anchor = row;
				}
			}
			_cursor = row;
			ensureVisible(row);
			if (!moveOnly && onSelection) onSelection(row);
		}

		void restoreSelection(const std::vector<int>& rows, int cursor, int anchor, int first, bool revealCursor = true)
		{
			std::fill(_selected.begin(), _selected.end(), false);
			for (int row : rows) if (valid(row)) _selected[row] = true;
			_cursor = valid(cursor) ? cursor : -1;
			_anchor = valid(anchor) ? anchor : -1;
			scroll(first);
			if (revealCursor && _cursor >= 0) ensureVisible(_cursor);
		}

		int anchor() const { return _anchor; }
		int hit(POINT point) const
		{
			const auto rect = _surface.bounds();
			if (!PtInRect(&rect, point) || (size() > page() && point.x >= scrollRect(rect).left)) return -1;
			const int row = _first + (std::max)(0, static_cast<int>(point.y) - (frame ? 1 : 0)) / cellHeight();
			return row < size() ? row : -1;
		}

		void ensureVisible(int row)
		{
			if (row < _first) scroll(row);
			else if (row >= _first + page()) scroll(row - page() + 1);
			else repaint();
		}

		POINT anchorPoint() const
		{
			POINT point{pixels(12), _cursor < 0 ? 0 : (_cursor - _first + 1) * cellHeight()};
			ClientToScreen(window(), &point);
			return point;
		}

		std::function<void(HDC, int, RECT, COLORREF, COLORREF)> drawRow;
		std::function<void(int)> onSelection, onOpen;
		std::function<void(int)> onSpace, onHint, onCheck;
		struct PointerHit { bool element, hand, changed; };
		std::function<PointerHit(int, RECT, POINT)> onPointer;
		std::function<void()> onElementClick;
		void clearPointer() { resetPointer(); }
		std::function<bool(int, int)> hitCheck;
		std::function<bool(int, int, bool)> onDisclosure;
		std::function<void(POINT)> onMenu;
		std::function<void()> onFocus;
		std::function<void(HWND)> onBlur;
		bool frame = false, treeRows = false;

	private:
		RECT scrollRect(RECT rect) const
		{
			rect.left = (std::max)(0L, rect.right - pixels(10));
			return rect;
		}

		void paint(HDC dc, RECT rect)
		{
			const RECT track = scrollRect(rect);
			if (size() > page()) rect.right = track.left;
			if (frame) {
				Appearance::fill(dc, rect, Appearance::border());
				InflateRect(&rect, -1, -1);
				Appearance::fill(dc, rect, Appearance::background());
			}
			const bool focused = isFocused(window());
			for (int row = _first, y = rect.top; row < size() && y < rect.bottom; ++row, y += cellHeight()) {
				const RECT cell{rect.left, y, rect.right, y + cellHeight()};
				if (!RectVisible(dc, &cell)) continue;
				const auto paper = Appearance::background();
				const bool dark = NppDarkMode::isEnabled();
				auto bg = paper;
				if (_selected[row]) {
					if (treeRows) {
						bg = focused ? (dark ? RGB(42, 67, 113) : RGB(208, 223, 254))
							: (dark ? RGB(51, 53, 59) : RGB(233, 234, 238));
					} else bg = focused ? Appearance::selection() : Appearance::inactiveSelection();
				} else if (row == _hover) {
					bg = treeRows ? Appearance::overlay(paper, dark ? 0x10 : 0x08)
						: Appearance::blend(paper, Appearance::text(), 8);
				}
				const auto fg = !treeRows && _selected[row] && focused ? Appearance::selectionText() : Appearance::text();
				Appearance::fill(dc, cell, treeRows ? paper : bg);
				if (treeRows && bg != paper) {
					const int inset = pixels(2);
					roundedFill(dc, {cell.left + inset, cell.top, cell.right - inset, cell.bottom}, bg, pixels(4));
				}
				const auto saved = SaveDC(dc);
				IntersectClipRect(dc, cell.left, cell.top, cell.right, cell.bottom);
				drawRow(dc, row, cell, fg, bg);
				RestoreDC(dc, saved);
				if (!_selected[row] && focused && row == _cursor) DrawFocusRect(dc, &cell);
			}
			_scroll.draw(dc, track, size(), page(), _first);
		}

		void setHover(int row, POINT point = {})
		{
			bool changed = false;
			if (onPointer && (row >= 0 || _hover >= 0)) {
				RECT cell{};
				if (row >= 0) {
					cell = _surface.bounds();
					if (size() > page()) cell.right = scrollRect(cell).left;
					if (frame) InflateRect(&cell, -1, -1);
					cell.top += (row - _first) * cellHeight();
					cell.bottom = cell.top + cellHeight();
				}
				const auto target = onPointer(row, cell, point);
				_element = target.element;
				if (_hand != target.hand) {
					_hand = target.hand;
					POINT screen{};
					if (row >= 0 || (GetCursorPos(&screen) && WindowFromPoint(screen) == window()))
						SetCursor(LoadCursor(nullptr, _hand ? IDC_HAND : IDC_ARROW));
				}
				changed = target.changed;
			}
			if (_hover == row && !changed) return;
			for (int index : {_hover, row}) {
				if (index < _first) continue;
				RECT rect = _surface.bounds();
				rect.top = (index - _first) * cellHeight() + (frame ? 1 : 0);
				rect.bottom = rect.top + cellHeight();
				if (window()) InvalidateRect(window(), &rect, FALSE);
			}
			_hover = row;
			if (onHint) onHint(-1);
			if (row >= 0) {
				TRACKMOUSEEVENT trackMouse{sizeof(trackMouse), TME_LEAVE | (onHint ? TME_HOVER : 0u), window(), 500};
				TrackMouseEvent(&trackMouse);
			}
		}

		struct Press {
			int row = -1;
			bool checkbox = false;
		};

		void resetPointer()
		{
			_press = {};
			setHover(-1);
		}

		void press(POINT point, WPARAM keys, UINT message)
		{
			const bool second = message == WM_LBUTTONDBLCLK;
			if (!second) {
				_press = {};
				const HWND target = window();
				focus(target);
				// Focus notifications may have rebuilt the list. Hit-test only after they return.
				if (!IsWindow(target)) return;
			}
			const int row = hit(point);
			if (message == WM_RBUTTONDOWN) {
				if (valid(row) && !selected(row)) select(row);
				else if (!valid(row) && onMenu && _multiple) { restoreSelection({}, -1, -1, _first); if (onSelection) onSelection(-1); }
				return;
			}
			if (!second && _scroll.press(point, scrollRect(_surface.bounds()), size(), page(), _first)) return;
			const auto previous = std::exchange(_press, Press{});
			if (!valid(row)) {
				if (!second && !(keys & (MK_CONTROL | MK_SHIFT))) {
					setCount(size());
					if (onSelection) onSelection(-1);
				}
				return;
			}

			// Windows delivers the second press as WM_LBUTTONDBLCLK. The first
			// press must still refer to this row and the same part of the row.
			if (second && previous.row != row) return;
			if (onPointer) {
				setHover(row, point);
				if (_element) {
					if (!second && onElementClick) onElementClick();
					return;
				}
			}
			const bool checkbox = hitCheck && hitCheck(row, point.x);
			if (second && previous.checkbox != checkbox) return;
			if (checkbox) {
				if (!second) _press = {row, true};
				if (onCheck) onCheck(row);
			} else if (second) {
				if (onOpen) onOpen(row);
			} else if (!onDisclosure || !onDisclosure(row, point.x, false)) {
				_press = {row, false};
				select(row, (keys & MK_SHIFT) != 0, (keys & MK_CONTROL) != 0);
			}
		}

		void scroll(int first)
		{
			const int next = bounded(first, size() - page());
			if (next != _first) resetPointer();
			_first = next;
			repaint();
		}

		LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam)
		{
			const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
			switch (message) {
			case WM_SETFOCUS:
				repaint();
				if (onFocus) onFocus();
				return 0;
			case WM_KILLFOCUS:
				if (onPointer) resetPointer();
				else _press = {};
				repaint();
				if (onBlur) onBlur(reinterpret_cast<HWND>(wParam));
				return 0;
			case WM_SHOWWINDOW:
				if (!wParam) resetPointer();
				break;
			case WM_SIZE:
				if (onPointer) resetPointer();
				scroll(_first);
				return 0;
			case WM_SETCURSOR:
				if (_hand && LOWORD(lParam) == HTCLIENT) {
					SetCursor(LoadCursor(nullptr, IDC_HAND));
					return TRUE;
				}
				break;
			case WM_GETDLGCODE:
				return DLGC_WANTARROWS | DLGC_WANTCHARS | (wParam == VK_RETURN && onOpen ? DLGC_WANTMESSAGE : 0);
			case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN:
				press(point, wParam, message);
				return 0;
			case WM_LBUTTONUP:
				_scroll.released();
				return 0;
			case WM_MOUSEMOVE:
				if (GetCapture() == window()) {
					setHover(-1);
					_scroll.move(point, scrollRect(_surface.bounds()), size(), page(), _first);
				} else setHover(hit(point), point);
				return 0;
			case WM_MOUSEHOVER:
				if (onHint && valid(_hover) && hit(point) == _hover) onHint(_hover);
				return 0;
			case WM_MOUSELEAVE:
				setHover(-1);
				return 0;
			case WM_CAPTURECHANGED:
				_scroll.released();
				return 0;
			case WM_MOUSEWHEEL: {
				UINT lines = 0;
				SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
				_wheel += GET_WHEEL_DELTA_WPARAM(wParam);
				scroll(_first - (_wheel / WHEEL_DELTA) * (lines == WHEEL_PAGESCROLL ? page() : static_cast<int>(lines)));
				_wheel %= WHEEL_DELTA;
				if (onPointer && WindowFromPoint(point) == window()) {
					auto local = point;
					if (ScreenToClient(window(), &local)) setHover(hit(local), local);
				}
				return 0;
			}
			case WM_CONTEXTMENU:
				if (onMenu) onMenu(point.x == -1 && point.y == -1 ? anchorPoint() : point);
				return 0;
			case WM_KEYDOWN: {
				_press = {};
				if (!size()) return 0;
				const bool shift = GetKeyState(VK_SHIFT) < 0;
				const bool control = GetKeyState(VK_CONTROL) < 0;
				int next = _cursor < 0 ? 0 : _cursor;
				switch (wParam) {
				case VK_UP: --next; break;
				case VK_DOWN: if (_cursor >= 0) ++next; break;
				case VK_HOME: next = 0; break;
				case VK_END: next = size() - 1; break;
				case VK_PRIOR: next -= page(); break;
				case VK_NEXT: next += page(); break;
				case VK_SPACE:
					if (!shift && !control && onSpace) onSpace(next);
					else select(next, shift, control && _multiple);
					return 0;
				case 'A':
					if (control && _multiple) {
						std::fill(_selected.begin(), _selected.end(), true);
						repaint();
						if (onSelection) onSelection(_cursor);
					}
					return 0;
				case VK_RETURN:
					if (valid(_cursor) && onOpen) onOpen(_cursor);
					return 0;
				case VK_LEFT: case VK_RIGHT:
					if (valid(_cursor) && !shift && !control && onDisclosure)
						onDisclosure(_cursor, static_cast<int>(wParam), true);
					return 0;
				default: return 0;
				}
				select(bounded(next, size() - 1), shift, control, control && !shift && _multiple);
				return 0;
			}
			}
			return DefWindowProcW(window(), message, wParam, lParam);
		}

		Surface _surface;
		ScrollBar _scroll{_surface, true};
		Press _press;
		std::vector<bool> _selected;
		int _cursor = -1, _anchor = -1, _first = 0, _wheel = 0, _hover = -1;
		bool _multiple = false, _element = false, _hand = false;
	};

	inline void drawCaption(HDC dc, RECT rect, const Caption& value, COLORREF color, bool alignLeft, bool enabled = true)
	{
		const auto tint = enabled ? CLR_INVALID : Appearance::disabledIcon();
		const bool before = value.leading != Icon::None, after = value.trailing != Icon::None;
		if (value.text.empty()) {
			if (before || after) drawIcon(dc, rect, before ? value.leading : value.trailing, tint);
			return;
		}
		if (before || after) {
			SIZE size{};
			GetTextExtentPoint32W(dc, value.text.c_str(), static_cast<int>(value.text.size()), &size);
			const int slot = pixels(19);
			const int width = size.cx + slot * (int(before) + int(after));
			if (!alignLeft && rect.right - rect.left > width) rect.left += (rect.right - rect.left - width) / 2;
			rect.right = (std::min)(rect.right, rect.left + width);
			if (before) {
				drawIcon(dc, {rect.left, rect.top, rect.left + pixels(16), rect.bottom}, value.leading, tint);
				rect.left += slot;
			}
			if (after) {
				drawIcon(dc, {rect.right - pixels(16), rect.top, rect.right, rect.bottom}, value.trailing, tint);
				rect.right -= slot;
			}
		}
		if (rect.left >= rect.right) return;
		SetTextColor(dc, color);
		SetBkMode(dc, TRANSPARENT);
		DrawTextW(dc, value.text.c_str(), static_cast<int>(value.text.size()), &rect, DT_SINGLELINE | DT_VCENTER |
			(alignLeft ? DT_LEFT : DT_CENTER) | DT_NOPREFIX | DT_END_ELLIPSIS);
	}

	class Button
	{
	public:
		void create(HWND parent, HINSTANCE instance, int id, const wchar_t* name, Caption content)
		{
			_content = std::move(content);
			_surface.create(parent, instance, id, name, WS_VISIBLE | WS_TABSTOP);
			_surface.draw = [this](HDC dc, const RECT& rect) {
				const bool enabled = IsWindowEnabled(window()) != FALSE;
				const bool dark = NppDarkMode::isEnabled();
				const auto paper = Appearance::background();
				const auto bg = primary && enabled ? Appearance::blend(paper, Appearance::changeColor(L'M'), _hot ? 56 : 41)
					: (checked && !checkbox) || (_pressed && enabled) ? Appearance::overlay(paper, dark ? 0x29 : 0x20)
					: _hot && enabled ? Appearance::overlay(paper, dark ? 0x17 : 0x12) : paper;
				const auto fg = enabled ? (link ? Appearance::changeColor(L'M') : Appearance::text()) : Appearance::blend(bg, Appearance::text(), 55);
				if (framed || primary || bg == Appearance::background()) Appearance::fill(dc, rect, bg);
				else {
					Appearance::fill(dc, rect, Appearance::background());
					roundedFill(dc, {rect.left + 1, rect.top + 1, rect.right - 1, rect.bottom - 1}, bg, pixels(4));
				}
				RECT textRect = rect;
				if (checkbox) {
					drawCheckBox(dc, pixels(4), rect.bottom / 2, checked ? 2 : 0);
					textRect.left = pixels(25);
				}
				if (framed || primary) {
					const auto brush = CreateSolidBrush(primary ? Appearance::changeColor(L'M') : Appearance::border());
					FrameRect(dc, &rect, brush);
					DeleteObject(brush);
				}
				if (combo) {
					textRect.left += pixels(6);
					textRect.right -= pixels(20);
					if (checked && clearAction)
						drawIcon(dc, {rect.right - pixels(20), rect.top, rect.right, rect.bottom}, Icon::Clear);
					else chevron(dc, rect.right - pixels(10), rect.bottom / 2, true);
				}
				drawCaption(dc, textRect, _content, fg, checkbox || link || combo, enabled);
				if (isFocused(window())) {
					InflateRect(&textRect, -1, -1);
					DrawFocusRect(dc, &textRect);
				}
			};
			_surface.handle = [this](UINT msg, WPARAM wParam, LPARAM lParam) {
				switch (msg) {
				case WM_MOUSEMOVE:
					if (!_hot) {
						_hot = true;
						TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window(), 0};
						TrackMouseEvent(&track);
						if (hover) SetTimer(window(), 1, 550, nullptr);
						repaint();
					}
					return LRESULT{0};
				case WM_MOUSELEAVE:
					_hot = false;
					KillTimer(window(), 1);
					if (hover) hover(false);
					repaint();
					return LRESULT{0};
				case WM_TIMER:
					KillTimer(window(), 1);
					if (_hot && hover) hover(true);
					return LRESULT{0};
				case WM_LBUTTONDBLCLK:
				case WM_LBUTTONDOWN:
					// Let the owner dismiss its popup before the button takes focus.
					if (dismissPopup && dismissPopup()) return LRESULT{0};
					if (msg == WM_LBUTTONDBLCLK) return DefWindowProcW(window(), msg, wParam, lParam);
					KillTimer(window(), 1);
					if (hover) hover(false);
					focus(window());
					_pressed = true;
					_clearPressed = hitClear(GET_X_LPARAM(lParam));
					SetCapture(window());
					repaint();
					return LRESULT{0};
				case WM_LBUTTONUP: {
					const RECT rect = _surface.bounds();
					const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
					if (std::exchange(_pressed, false) && GetCapture() == window()) {
						ReleaseCapture();
						if (PtInRect(&rect, point)) {
							if (hitClear(point.x) == _clearPressed) {
								if (_clearPressed) { auto clear = clearAction; clear(); }
								else invoke();
							} else repaint();
							return LRESULT{0};
						}
					}
					repaint();
					return LRESULT{0};
				}
				case WM_CAPTURECHANGED: _pressed = false; repaint(); return LRESULT{0};
				case WM_ENABLE: case WM_SETFOCUS: case WM_KILLFOCUS: repaint(); return LRESULT{0};
				case WM_GETDLGCODE: return LRESULT{(wParam == VK_RETURN || wParam == VK_SPACE) ? DLGC_WANTMESSAGE : 0};
				case WM_KEYDOWN:
					if ((wParam == VK_RETURN || wParam == VK_SPACE) && !(lParam & (1LL << 30))) invoke();
					return LRESULT{0};
				default: return DefWindowProcW(window(), msg, wParam, lParam);
				}
			};
		}

		HWND window() const { return _surface.window(); }
		void font(HFONT value) { _surface.font(value); }
		void repaint() { _surface.repaint(); }
		void setContent(Caption value) { _content = std::move(value); repaint(); }
		bool checked = false, checkbox = false, primary = false, framed = false, link = false, combo = false;
		std::function<void()> action, clearAction;
		std::function<bool()> dismissPopup;
		std::function<void(bool)> hover;

	private:
		bool hitClear(int x) const {
			return combo && checked && clearAction && x >= _surface.bounds().right - pixels(20);
		}
		void invoke()
		{
			if (!IsWindowEnabled(window()) || !action) return;
			auto run = action; // The command can close the owning page.
			run();
		}
		Surface _surface;
		Caption _content;
		bool _hot = false, _pressed = false, _clearPressed = false;
	};

	class Hint
	{
	public:
		void create(HWND parent, HINSTANCE instance)
		{
			_surface.create(parent, instance, 0, L"Git hint", 0);
			_surface.draw = [this](HDC dc, RECT rect) {
				Appearance::fill(dc, rect, Appearance::border());
				InflateRect(&rect, -1, -1);
				Appearance::fill(dc, rect, Appearance::blend(Appearance::background(), Appearance::text(), 9));
				rect.left += pixels(6);
				rect.right -= pixels(6);
				Appearance::label(dc, rect, _label, Appearance::text());
			};
			_surface.handle = [this](UINT message, WPARAM wParam, LPARAM lParam) {
				if (message == WM_NCHITTEST) return LRESULT{HTTRANSPARENT};
				return DefWindowProcW(_surface.window(), message, wParam, lParam);
			};
		}

		void hide() { if (_surface.window()) ShowWindow(_surface.window(), SW_HIDE); }

		void show(HWND control, const wchar_t* label, HFONT font, int bottom = -1)
		{
			const auto parent = GetParent(control);
			RECT client{}, button{};
			GetClientRect(parent, &client);
			GetWindowRect(control, &button);
			MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&button), 2);
			if (bottom >= 0) button.bottom = button.top + bottom;
			_label = label;
			const auto dc = GetDC(_surface.window());
			const auto previous = SelectObject(dc, font ? font : GetStockObject(DEFAULT_GUI_FONT));
			SIZE size{};
			GetTextExtentPoint32W(dc, label, static_cast<int>(_label.size()), &size);
			SelectObject(dc, previous);
			ReleaseDC(_surface.window(), dc);
			_surface.font(font);
			const int width = (std::min)(static_cast<int>(client.right), static_cast<int>(size.cx) + pixels(16));
			const int height = pixels(23);
			SetWindowPos(_surface.window(), HWND_TOP, bounded(button.left, client.right - width),
				bounded(button.bottom + pixels(3), client.bottom - height), width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
		}

	private:
		Surface _surface;
		std::wstring _label;
	};

	class Menu
	{
	public:
		struct Toggle {
			std::wstring name;
			bool checked;
		};
		struct Item {
			std::wstring label;
			bool enabled = false;
			std::function<void()> action;
			GitCommand id = GitCommand::None;
			bool divider = false, toggle = false;
			std::vector<Item> children;

			static Item group(const wchar_t* name, std::vector<Item> entries) {
				Item item(Caption(name, Icon::Right), !entries.empty(), {});
				item.children = std::move(entries);
				return item;
			}
			Icon leading = Icon::None, trailing = Icon::None;

			Item() = default;
			Item(Caption caption, bool active, std::function<void()> run, GitCommand command = GitCommand::None, bool separator = false)
				: label(std::move(caption.text)), enabled(active), action(std::move(run)), id(command),
				  divider(separator), leading(caption.leading), trailing(caption.trailing) {}
			Item(Toggle option, bool active, std::function<void()> run, GitCommand command = GitCommand::None, bool separator = false)
				: Item(marked(option.name, option.checked), active, std::move(run), command, separator) { toggle = true; }
		};
		using Options = std::function<std::vector<Item>()>;
		const Keymap* keymap = nullptr;

		void create(HWND parent, HINSTANCE instance)
		{
			_rows.create(parent, instance, 0, L"Git actions", false, false);
			_rows.frame = true;
			_rows.drawRow = [this](HDC dc, int row, RECT rect, COLORREF fg, COLORREF bg) {
				rect.left += pixels(10);
				rect.right -= pixels(10);
				const auto& item = _items[row];
				if (item.divider && row)
					Appearance::fill(dc, {rect.left, rect.top, rect.right, rect.top + 1}, Appearance::border());
				const auto color = item.enabled ? fg : Appearance::blend(bg, fg, 45);
				if (_hasIcons) {
					drawIcon(dc, {rect.left, rect.top, rect.left + pixels(16), rect.bottom}, item.leading, item.enabled ? CLR_INVALID : Appearance::disabledIcon());
					rect.left += pixels(22);
				}
				if (item.trailing != Icon::None) {
					drawIcon(dc, {rect.right - pixels(16), rect.top, rect.right, rect.bottom}, item.trailing, item.enabled ? CLR_INVALID : Appearance::disabledIcon());
					rect.right -= pixels(20);
				}
				if (!_shortcuts[row].empty()) {
					RECT key = rect;
					SetTextColor(dc, Appearance::blend(bg, color, 76));
					SetBkMode(dc, TRANSPARENT);
					DrawTextW(dc, _shortcuts[row].c_str(), -1, &key, DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
					rect.right -= _shortcutWidth;
				}
				Appearance::label(dc, rect, item.label, color);
			};
			_rows.onOpen = [this](int row) { invoke(row); };
			_rows.onSpace = [this](int row) { if (canToggle(row)) invoke(row); };
			_rows.onDisclosure = [this](int row, int key, bool keyboard) {
				if (!keyboard || !canToggle(row)) return false;
				if ((_items[row].leading == Icon::Check) != (key == VK_RIGHT)) invoke(row);
				return true;
			};
			_rows.onBlur = [this](HWND next) {
				if (!_owner) return;
				auto& top = root();
				if (!top.contains(next)) top.close();
			};
			SetWindowSubclass(_rows.window(), menuProcedure, 0, reinterpret_cast<DWORD_PTR>(this));
		}

		void openOptions(HWND owner, HFONT font, Options options)
		{
			RECT rect{};
			GetWindowRect(owner, &rect);
			auto items = options();
			open({rect.left, rect.bottom}, owner, std::move(items), font, std::move(options));
		}

		void open(POINT screenPoint, HWND owner, std::vector<Item> items, HFONT font, Options options = {})
		{
			if (items.empty()) return;
			close();
			_owner = owner ? owner : GetParent(window());
			_options = std::move(options);
			_font = font;
			_at = screenPoint;
			ScreenToClient(GetParent(_rows.window()), &_at);
			_rows.font(font);
			setItems(std::move(items), false);
			_rows.select(0);
			focus(_rows.window());
		}

		// Relayout after changing a setting does not dismiss its own popup.
		void closeCommands() { if (!_options) close(); }
		bool contains(HWND input) const {
			return input && (input == window() || (_child && _child->contains(input)));
		}
		bool showingOptions() const { return visible() && static_cast<bool>(_options); }
		bool onToggle() const { return canToggle(_rows.cursor()); }

		bool visible() const { return _rows.window() && IsWindowVisible(_rows.window()); }
		HWND window() const { return _rows.window(); }

		void close()
		{
			_pressed = -1;
			_options = {};
			cancelHover();
			if (!_owner) return;
			const auto owner = std::exchange(_owner, nullptr);
			const bool restoreFocus = contains(GetFocus());
			hideSubmenu();
			ShowWindow(_rows.window(), SW_HIDE);
			if (restoreFocus && IsWindow(owner)) focus(owner);
		}

	private:
		Menu& root() { return _parent ? _parent->root() : *this; }
		void cancelHover() {
			if (std::exchange(_hoverTarget, -1) >= 0) KillTimer(window(), hoverTimer);
		}
		void hideSubmenu() {
			_openRow = -1;
			if (_child) _child->close();
		}
		void submenu(int row, bool activate) {
			cancelHover();
			if (_openRow != row) hideSubmenu();
			if (!_rows.valid(row) || !_items[row].enabled || _items[row].children.empty()) return;
			if (!_child) {
				_child = std::make_unique<Menu>();
				_child->_parent = this;
				_child->create(GetParent(window()), reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(window(), GWLP_HINSTANCE)));
			}
			if (_openRow != row) {
				_openRow = row;
				_rows.select(row);
				_child->keymap = keymap;
				_child->_owner = window();
				_child->_font = _font;
				_child->_rows.font(_font);
				_child->setItems(_items[row].children, false);
				_child->_rows.select(0);
			}
			if (activate) focus(_child->window());
		}

		void setItems(std::vector<Item> items, bool keep)
		{
			_items = std::move(items);
			const auto parent = GetParent(_rows.window());
			RECT client{}; GetClientRect(parent, &client);
			const HDC dc = GetDC(_rows.window());
			const auto previous = SelectObject(dc, _font ? _font : GetStockObject(DEFAULT_GUI_FONT));
			LONG textWidth = 0;
			_shortcuts.clear();
			_shortcutWidth = 0;
			_hasGroups = std::any_of(_items.begin(), _items.end(), [](const Item& item) { return !item.children.empty(); });
			_hasIcons = false;
			for (const auto& item : _items) {
				SIZE size{};
				GetTextExtentPoint32W(dc, item.label.c_str(), static_cast<int>(item.label.size()), &size);
				_hasIcons = _hasIcons || item.toggle || item.leading != Icon::None;
				textWidth = (std::max)(textWidth, size.cx + (item.trailing == Icon::None ? 0 : pixels(20)));
				_shortcuts.push_back(keymap && item.id != GitCommand::None ? keymap->caption(item.id) : std::wstring{});
				const auto& shortcut = _shortcuts.back();
				if (!shortcut.empty()) {
					GetTextExtentPoint32W(dc, shortcut.c_str(), static_cast<int>(shortcut.size()), &size);
					_shortcutWidth = (std::max)(_shortcutWidth, size.cx + pixels(24));
				}
			}
			textWidth += _shortcutWidth + (_hasIcons ? pixels(22) : 0);
			SelectObject(dc, previous);
			ReleaseDC(_rows.window(), dc);
			const int width = (std::min)(static_cast<int>(client.right), static_cast<int>(textWidth) + pixels(32));
			const int height = (std::min)(static_cast<int>(client.bottom), static_cast<int>(_items.size()) * Rows::rowHeight() + 2);
			_rows.setCount(static_cast<int>(_items.size()), keep);
			if (_parent) {
				RECT edge{}; GetWindowRect(_parent->window(), &edge);
				MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&edge), 2);
				_at.x = edge.right + width <= client.right || edge.left < width ? edge.right : edge.left - width;
				_at.y = edge.top + (_parent->_openRow - _parent->_rows.first()) * Rows::rowHeight();
			}
			SetWindowPos(_rows.window(), HWND_TOP,
				bounded(_at.x, client.right - width),
				bounded(_at.y, client.bottom - height),
				width, height, SWP_SHOWWINDOW | SWP_NOACTIVATE);
		}

		bool canToggle(int row) const {
			return _options && _rows.valid(row) && _items[row].toggle && _items[row].enabled;
		}

		void invoke(int row)
		{
			if (!_rows.valid(row) || !_items[row].enabled) return;
			if (!_items[row].children.empty()) { submenu(row, true); return; }
			if (!_items[row].action) return;
			auto action = _items[row].action;
			if (!canToggle(row)) {
				root().close();
				action();
				return;
			}
			// Settings may affect each other's checks, availability or visibility.
			// Rebuild in place without hiding the list or moving focus back to the toolbar.
			const auto owner = _owner;
			const auto selected = _items[row].label;
			action();
			if (_owner != owner || !showingOptions()) return;
			auto items = _options();
			if (items.empty()) { close(); return; }
			const auto first = _rows.first();
			const auto current = std::find_if(items.begin(), items.end(), [&](const auto& item) {
				return item.toggle && item.label == selected;
			});
			const int cursor = current == items.end() ? 0 : static_cast<int>(current - items.begin());
			setItems(std::move(items), true);
			_rows.restoreSelection({cursor}, cursor, cursor, first);
		}

		static LRESULT CALLBACK menuProcedure(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR data)
		{
			auto& menu = *reinterpret_cast<Menu*>(data);
			if (msg == WM_MOUSEMOVE && menu._hasGroups && GetCapture() != hwnd) {
				const int row = menu._rows.hit({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
				if (row != menu._hoverTarget) {
					menu.cancelHover();
					if (row >= 0 && row != menu._openRow && (menu._openRow >= 0 || !menu._items[row].children.empty())) {
						menu._hoverTarget = row;
						SetTimer(hwnd, hoverTimer, 180, nullptr);
					}
				}
			}
			if (msg == WM_TIMER && wParam == hoverTimer) {
				const int row = menu._hoverTarget;
				menu.cancelHover();
				if (row >= 0 && menu.visible()) menu.submenu(row, false);
				return 0;
			}
			if (msg == WM_MOUSELEAVE || msg == WM_KEYDOWN || msg == WM_MOUSEWHEEL || msg == WM_LBUTTONDOWN)
				menu.cancelHover();
			if (msg == WM_MOUSEWHEEL || (msg == WM_KEYDOWN && (wParam == VK_DOWN || wParam == VK_UP ||
				wParam == VK_NEXT || wParam == VK_PRIOR || wParam == VK_HOME || wParam == VK_END)))
				menu.hideSubmenu();
			if (msg == WM_KEYDOWN && menu._parent && (wParam == VK_LEFT || wParam == VK_ESCAPE)) {
				menu._parent->hideSubmenu(); return 0;
			}
			if (msg == WM_KEYDOWN && wParam == VK_RIGHT && menu._rows.valid(menu._rows.cursor()) &&
				!menu._items[menu._rows.cursor()].children.empty()) {
				menu.submenu(menu._rows.cursor(), true); return 0;
			}
			if (msg == WM_GETDLGCODE && wParam == VK_ESCAPE) return DLGC_WANTMESSAGE;
			if (msg == WM_KEYDOWN && wParam == VK_ESCAPE) { menu.close(); return 0; }
			if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && menu.keymap) {
				const auto stroke = KeyStroke::current(wParam);
				std::vector<GitCommand> actions;
				for (const auto& item : menu._items)
					if (item.enabled && item.id != GitCommand::None) actions.push_back(item.id);
				bool consumed = false;
				const auto id = menu.keymap->action(stroke, actions, (lParam & (1LL << 30)) != 0, consumed);
				if (id != GitCommand::None) {
					for (size_t i = 0; i < menu._items.size(); ++i)
						if (menu._items[i].enabled && menu._items[i].id == id) { menu.invoke(static_cast<int>(i)); break; }
				}
				if (consumed) return 0;
			}
			if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
				menu._pressed = -1;
				const auto result = DefSubclassProc(hwnd, WM_LBUTTONDOWN, wParam, lParam);
				if (menu.visible() && GetCapture() != hwnd)
					menu._pressed = menu._rows.hit({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
				return result;
			}
			if (msg == WM_LBUTTONUP) {
				const int down = std::exchange(menu._pressed, -1);
				const int row = menu._rows.hit({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
				const auto result = DefSubclassProc(hwnd, msg, wParam, lParam);
				if (row >= 0 && down == row && row == menu._rows.cursor() && menu.visible()) menu.invoke(row);
				return result;
			}
			if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, menuProcedure, 0);
			return DefSubclassProc(hwnd, msg, wParam, lParam);
		}

		Rows _rows;
		HWND _owner = nullptr;
		HFONT _font = nullptr;
		POINT _at{};
		int _pressed = -1;
		Options _options;
		std::vector<Item> _items;
		std::vector<std::wstring> _shortcuts;
		LONG _shortcutWidth = 0;
		bool _hasIcons = false, _hasGroups = false;
		static constexpr UINT_PTR hoverTimer = 41;
		int _openRow = -1, _hoverTarget = -1;
		Menu* _parent = nullptr;
		std::unique_ptr<Menu> _child;
	};

	inline POINT editorMenuPoint(HWND editor, LPARAM position)
	{
		POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
		if (point.x == -1 && point.y == -1) {
			const auto caret = SendMessageW(editor, SCI_GETCURRENTPOS, 0, 0);
			point.x = static_cast<LONG>(SendMessageW(editor, SCI_POINTXFROMPOSITION, 0, caret));
			point.y = static_cast<LONG>(SendMessageW(editor, SCI_POINTYFROMPOSITION, 0, caret) + SendMessageW(editor, SCI_TEXTHEIGHT, 0, 0));
			ClientToScreen(editor, &point);
		}
		return point;
	}

	inline std::vector<Menu::Item> editorMenuItems(HWND editor)
	{
		const bool editable = SendMessageW(editor, SCI_GETREADONLY, 0, 0) == 0;
		const bool selected = SendMessageW(editor, SCI_GETSELECTIONEMPTY, 0, 0) == 0;
		std::vector<Menu::Item> items;
		const auto add = [&](const wchar_t* label, UINT message, bool available) {
			items.push_back({label, available, [editor, message] { SendMessageW(editor, message, 0, 0); }});
		};
		if (editable) {
			add(L"Undo", SCI_UNDO, SendMessageW(editor, SCI_CANUNDO, 0, 0) != 0);
			add(L"Redo", SCI_REDO, SendMessageW(editor, SCI_CANREDO, 0, 0) != 0);
			add(L"Cut", SCI_CUT, selected);
		}
		add(L"Copy", SCI_COPY, selected);
		if (editable) {
			add(L"Paste", SCI_PASTE, SendMessageW(editor, SCI_CANPASTE, 0, 0) != 0);
			add(L"Delete", SCI_CLEAR, selected);
		}
		add(L"Select All", SCI_SELECTALL, SendMessageW(editor, SCI_GETLENGTH, 0, 0) != 0);
		return items;
	}

	inline int editorLineY(HWND editor, size_t line)
	{
		auto pos = SendMessageW(editor, SCI_POSITIONFROMLINE, line, 0);
		if (pos < 0) {
			const auto last = SendMessageW(editor, SCI_GETLINECOUNT, 0, 0) - 1;
			pos = SendMessageW(editor, SCI_POSITIONFROMLINE, last, 0);
			return static_cast<int>(SendMessageW(editor, SCI_POINTYFROMPOSITION, 0, pos) + SendMessageW(editor, SCI_TEXTHEIGHT, last, 0));
		}
		return static_cast<int>(SendMessageW(editor, SCI_POINTYFROMPOSITION, 0, pos));
	}


	inline void partialChangeBand(HDC dc, int left, int right, int a, int b, int c, int d)
	{
		if (a != b) changeBand(dc, left, right, a, b, c, c,
			Appearance::blend(Appearance::background(), Appearance::changeColor(L'D'), 36));
		if (c != d) changeBand(dc, left, right, b, b, c, d,
			Appearance::blend(Appearance::background(), Appearance::changeColor(L'A'), 36));
	}

	inline HWND createText(HWND parent, HINSTANCE instance, int id, const wchar_t* name)
	{
		HWND window = CreateWindowExW(0, L"Scintilla", name, WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS, 0, 0, 0, 0, parent,
			reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
		if (!window) throw std::runtime_error("Cannot create a Git text field.");
		SendMessageW(window, SCI_SETCODEPAGE, SC_CP_UTF8, 0);
		SendMessageW(window, SCI_SETIMEINTERACTION, SC_IME_INLINE, 0);
		SendMessageW(window, SCI_USEPOPUP, SC_POPUP_NEVER, 0);
		SendMessageW(window, SCI_SETMARGINWIDTHN, 0, 0);
		SendMessageW(window, SCI_SETMARGINWIDTHN, 1, 0);
		SendMessageW(window, SCI_SETMARGINWIDTHN, 2, 0);
		hideEditorScrollbars(window);
		return window;
	}

	inline void textStyle(HWND window, HFONT font, bool code = false)
	{
		LOGFONTW metrics{};
		GetObjectW(font ? font : GetStockObject(DEFAULT_GUI_FONT), sizeof(metrics), &metrics);
		char family[LF_FACESIZE * 4]{};
		WideCharToMultiByte(CP_UTF8, 0, metrics.lfFaceName, -1, family, sizeof(family), nullptr, nullptr);
		const int dpi = NppParameters::getInstance()._dpiManager.getDPIY();
		SendMessageW(window, SCI_STYLESETFONT, STYLE_DEFAULT, reinterpret_cast<LPARAM>(family));
		SendMessageW(window, SCI_STYLESETSIZEFRACTIONAL, STYLE_DEFAULT, MulDiv(abs(metrics.lfHeight), 7200, dpi));
		SendMessageW(window, SCI_STYLESETBACK, STYLE_DEFAULT, Appearance::background());
		SendMessageW(window, SCI_STYLESETFORE, STYLE_DEFAULT, Appearance::text());
		if (code) SendMessageW(window, SCI_STYLESETFONT, STYLE_DEFAULT, reinterpret_cast<LPARAM>("Consolas"));
		SendMessageW(window, SCI_STYLECLEARALL, 0, 0);
		// STYLECLEARALL resets the line number and symbol margins to system chrome.
		SendMessageW(window, SCI_STYLESETBACK, STYLE_LINENUMBER, Appearance::blend(Appearance::background(), Appearance::text(), 5));
		SendMessageW(window, SCI_STYLESETFORE, STYLE_LINENUMBER, Appearance::muted());
		if (code) {
			SendMessageW(window, SCI_SETSCROLLWIDTH, 1, 0);
			SendMessageW(window, SCI_SETSCROLLWIDTHTRACKING, TRUE, 0);
		}
		ScintillaEditView::applyTextAppearance(window);
		SendMessageW(window, SCI_SETMARGINLEFT, 0, pixels(4));
		SendMessageW(window, SCI_SETMARGINRIGHT, 0, pixels(4));
	}

	inline std::wstring editorText(HWND window)
	{
		const size_t length = static_cast<size_t>(SendMessageW(window, SCI_GETLENGTH, 0, 0));
		std::string bytes(length + 1, '\0');
		SendMessageW(window, SCI_GETTEXT, bytes.size(), reinterpret_cast<LPARAM>(bytes.data()));
		bytes.resize(length);
		const int size = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
		std::wstring text(size, L'\0');
		MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), size ? &text[0] : nullptr, size);
		return text;
	}

	inline void editorText(HWND window, const std::wstring& text)
	{
		const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
		std::string bytes(size, '\0');
		WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, &bytes[0], size, nullptr, nullptr);
		SendMessageW(window, SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(bytes.c_str()));
	}
}
