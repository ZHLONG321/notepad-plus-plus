// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitControls.h"
#include "AsyncRead.h"
#include "StartupNoActivate.h"
#include <stdexcept>
#include <commctrl.h>
#include <imm.h>

namespace GitWorkspace
{
	inline bool composingText(HWND input)
	{
		const HIMC context = ImmGetContext(input);
		if (!context) return false;
		const bool active = ImmGetCompositionStringW(context, GCS_COMPSTR, nullptr, 0) > 0;
		ImmReleaseContext(input, context);
		return active;
	}

	// Keep the editor, view-only decorations and fold separators on one DC.
	// WM_PRINTCLIENT lets another subclass add its layer without a second blit.
	template<class Paint>
	inline void bufferedPaint(HWND window, Paint paint, bool fullClient = false)
	{
		PAINTSTRUCT ps{};
		const HDC target = BeginPaint(window, &ps);
		if (target && !IsRectEmpty(&ps.rcPaint)) {
			RECT area = ps.rcPaint;
			if (fullClient) GetClientRect(window, &area);
			NppDarkMode::BufferedPaint buffer(target, area);
			paint(buffer.getDC(), ps.rcPaint);
		}
		EndPaint(window, &ps);
	}

	template<class Overlay>
	inline LRESULT paintDiffEditor(HWND editor, UINT message, WPARAM w, LPARAM l, Overlay overlay)
	{
		auto draw = [&](HDC dc, const RECT& update) {
			const int saved = SaveDC(dc);
			const auto result = DefSubclassProc(editor, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), message == WM_PRINTCLIENT ? l : PRF_CLIENT);
			if (saved) RestoreDC(dc, saved);
			overlay(dc, update);
			return result;
		};
		if (message == WM_PRINTCLIENT) {
			RECT area{};
			auto dc = reinterpret_cast<HDC>(w);
			if (!dc) return 0;
			if (GetClipBox(dc, &area) == ERROR) GetClientRect(editor, &area);
			return draw(dc, area);
		}
		// DirectWrite binds its DC target to the entire client rectangle.
		bufferedPaint(editor, draw, SendMessageW(editor, SCI_GETTECHNOLOGY, 0, 0) == SC_TECHNOLOGY_DIRECTWRITEDC);
		return 0;
	}

	// Owns a modal window. All content controls are Git surfaces or Scintilla.
	class Modal
	{
	public:
		HWND window = nullptr;
		HINSTANCE instance = nullptr;
		HFONT font = nullptr;
		std::function<void()> init, layout, accept;
		std::function<void(HDC)> paint;
		std::function<bool(UINT, WPARAM, LPARAM)> event;

		std::function<bool(HWND, UINT, WPARAM, LPARAM)> shortcut;

		void bindInput(HWND input, bool acceptOnEnter = true)
		{
			SetWindowSubclass(input, inputKeys, acceptOnEnter ? 1 : 0, reinterpret_cast<DWORD_PTR>(this));
		}

		static LRESULT CALLBACK inputKeys(HWND input, UINT message, WPARAM key, LPARAM param, UINT_PTR acceptOnEnter, DWORD_PTR context)
		{
			auto& modal = *reinterpret_cast<Modal*>(context);
			// Windows selects the full contents of the initial dialog field.
			// Code panes manage their own caret, selection and navigation.
			if (!acceptOnEnter && message == WM_GETDLGCODE)
				return DefSubclassProc(input, message, key, param) & ~DLGC_HASSETSEL;
			if (message == WM_KEYDOWN && (key == VK_ESCAPE || key == VK_RETURN || key == VK_TAB) && composingText(input))
				return DefSubclassProc(input, message, key, param);
			if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) &&
				modal.shortcut && modal.shortcut(input, message, key, param)) return 0;
			if (acceptOnEnter && message == WM_KEYDOWN && key == VK_TAB && GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_MENU) >= 0) {
				SendMessageW(modal.window, WM_NEXTDLGCTL, GetKeyState(VK_SHIFT) < 0, FALSE);
				return 0;
			}
			if (message == WM_KEYDOWN && (key == VK_ESCAPE || (acceptOnEnter && key == VK_RETURN)) &&
				GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_SHIFT) >= 0 && GetKeyState(VK_MENU) >= 0) {
				SendMessageW(modal.window, WM_COMMAND, key == VK_RETURN ? IDOK : IDCANCEL, 0);
				return 0;
			}
			if (message == WM_NCDESTROY) RemoveWindowSubclass(input, inputKeys, acceptOnEnter);
			return DefSubclassProc(input, message, key, param);
		}

		~Modal() { if (font) DeleteObject(font); }

		bool run(HWND owner, const std::wstring& title, int width, int height)
		{
			instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(owner, GWLP_HINSTANCE));
			font = Appearance::createFont(NppParameters::getInstance()._dpiManager.getDPIY());
			_title = title;
			_width = width;
			_height = height;
			struct alignas(DWORD) EmptyTemplate {
				DLGTEMPLATE dialog;
				WORD menu, windowClass, title;
			} platform{};
			platform.dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_CLIPCHILDREN | DS_MODALFRAME;
			platform.dialog.dwExtendedStyle = WS_EX_CONTROLPARENT;
			StartupNoActivate noActivate(!StartupNoActivate::permitsFocus());
			const auto result = DialogBoxIndirectParamW(instance, &platform.dialog, owner, procedure,
				reinterpret_cast<LPARAM>(this));
			window = nullptr;
			if (result == -1) throw std::runtime_error("Cannot open the Git dialog.");
			if (_failure) std::rethrow_exception(_failure);
			return result == IDOK;
		}

		void finish(bool accepted) const { EndDialog(window, accepted ? IDOK : IDCANCEL); }

		void button(Button& value, int id, const wchar_t* name, std::function<void()> action)
		{
			button(value, id, name, Caption(name), std::move(action));
		}

		void button(Button& value, int id, const wchar_t* name, Caption content, std::function<void()> action)
		{
			value.create(window, instance, id, name, std::move(content));
			value.font(font);
			value.action = std::move(action);
		}

	private:
		std::wstring _title;
		int _width = 0, _height = 0;

		static INT_PTR CALLBACK procedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
		{
			try { return dispatch(hwnd, message, wParam, lParam); }
			catch (...) {
				auto self = reinterpret_cast<Modal*>(GetWindowLongPtrW(hwnd, DWLP_USER));
				if (self) self->_failure = std::current_exception();
				EndDialog(hwnd, IDCANCEL);
				return TRUE;
			}
		}

		static INT_PTR dispatch(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
		{
			auto self = reinterpret_cast<Modal*>(GetWindowLongPtrW(hwnd, DWLP_USER));
			if (message == WM_INITDIALOG) {
				self = reinterpret_cast<Modal*>(lParam);
				self->window = hwnd;
				SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(self));
				SetWindowTextW(hwnd, self->_title.c_str());
				NppDarkMode::setDarkTitleBar(hwnd);
				const auto monitor = MonitorFromWindow(GetWindow(hwnd, GW_OWNER), MONITOR_DEFAULTTONEAREST);
				MONITORINFO info{sizeof(info)};
				GetMonitorInfoW(monitor, &info);
				const auto bounds = info.rcWork;
				const int width = (std::min)(pixels(self->_width), static_cast<int>(bounds.right - bounds.left));
				const int height = (std::min)(pixels(self->_height), static_cast<int>(bounds.bottom - bounds.top));
				SetWindowPos(hwnd, nullptr, (bounds.left + bounds.right - width) / 2,
					(bounds.top + bounds.bottom - height) / 2, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
				if (self->init) self->init();
				self->_initialized = true;
				if (self->layout) self->layout();
				return TRUE;
			}
			if (!self || !self->_initialized) return FALSE;
			if (self->event && self->event(message, wParam, lParam)) return TRUE;
			switch (message) {
			case WM_ERASEBKGND: return TRUE;
			case WM_PAINT: {
				bufferedPaint(hwnd, [&](HDC dc, const RECT& clip) {
					Appearance::fill(dc, clip, Appearance::background());
					auto original = SelectObject(dc, self->font);
					if (self->paint) self->paint(dc);
					SelectObject(dc, original);
				});
				return TRUE;
			}
			case WM_SIZE:
				if (self->layout) self->layout();
				InvalidateRect(hwnd, nullptr, FALSE);
				return TRUE;
			case WM_COMMAND:
				if (LOWORD(wParam) == IDCANCEL) { self->finish(false); return TRUE; }
				if (LOWORD(wParam) == IDOK && self->accept) { self->accept(); return TRUE; }
				break;
			}
			return FALSE;
		}
		bool _initialized = false;
		std::exception_ptr _failure;
	};

	inline bool prompt(HWND owner, const std::wstring& title, const std::wstring& message,
		std::vector<std::pair<std::wstring, std::wstring>>& fields, const wchar_t* positive = L"OK",
		std::pair<std::wstring, bool>* option = nullptr)
	{
		Modal dialog;
		Button ok, cancel, check;
		std::vector<HWND> editors;
		std::vector<RECT> border;
		RECT messageRect{};
		dialog.init = [&] {
			for (size_t i = 0; i < fields.size(); ++i) {
				auto edit = createText(dialog.window, dialog.instance, 10 + static_cast<int>(i), fields[i].first.c_str());
				textStyle(edit, dialog.font);
				editorText(edit, fields[i].second);
				SendMessageW(edit, SCI_CLEARCMDKEY, SCK_TAB, 0);
				SendMessageW(edit, SCI_CLEARCMDKEY, SCK_RETURN, 0);
				dialog.bindInput(edit);
				editors.push_back(edit);
			}
			border.resize(fields.size());
			if (option) {
				dialog.button(check, 3, option->first.c_str(), [&] { check.checked = !check.checked; check.repaint(); });
				check.checkbox = true;
				check.checked = option->second;
			}
			dialog.button(ok, IDOK, positive, dialog.accept);
			dialog.button(cancel, IDCANCEL, L"Cancel", [&] { dialog.finish(false); });
		};
		dialog.layout = [&] {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			int y = pixels(10);
			if (!message.empty()) {
				messageRect = {pixels(12), y, rect.right - pixels(12), y + pixels(69)};
				y = messageRect.bottom;
			}
			for (size_t i = 0; i < editors.size(); ++i) {
				y += pixels(21);
				border[i] = {pixels(12), y, rect.right - pixels(12), y + pixels(22)};
				const int h = static_cast<int>(SendMessageW(editors[i], SCI_TEXTHEIGHT, 0, 0));
				place(editors[i], pixels(17), y + (pixels(22) - h) / 2, rect.right - pixels(34), h);
				y += pixels(29);
			}
			if (option) place(check.window(), pixels(12), y, rect.right - pixels(24), pixels(24));
			place(ok.window(), rect.right - pixels(206), rect.bottom - pixels(36), pixels(105), pixels(27));
			place(cancel.window(), rect.right - pixels(93), rect.bottom - pixels(36), pixels(81), pixels(27));
		};
		dialog.paint = [&](HDC dc) {
			if (!message.empty()) {
				SetBkMode(dc, TRANSPARENT);
				SetTextColor(dc, Appearance::text());
				DrawTextW(dc, message.c_str(), -1, &messageRect, DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
			}
			const auto brush = CreateSolidBrush(Appearance::border());
			for (size_t i = 0; i < fields.size(); ++i) {
				auto frame = border[i];
				Appearance::label(dc, {frame.left, frame.top - pixels(21), frame.right, frame.top}, fields[i].first, Appearance::text());
				FrameRect(dc, &frame, brush);
			}
			DeleteObject(brush);
		};
		// Read the values while the modal controls still exist.
		dialog.accept = [&] {
			for (size_t i = 0; i < fields.size(); ++i) fields[i].second = editorText(editors[i]);
			if (option) option->second = check.checked;
			dialog.finish(true);
		};
		return dialog.run(owner, title, 500, 104 + static_cast<int>(fields.size()) * 50 + (message.empty() ? 0 : 69) + (option ? 27 : 0));
	}

	inline bool confirm(HWND owner, const std::wstring& title, const std::wstring& message, const wchar_t* positive = L"OK")
	{
		std::vector<std::pair<std::wstring, std::wstring>> noFields;
		return prompt(owner, title, message, noFields, positive);
	}

	inline int chooseAction(HWND owner, const std::wstring& title, const std::wstring& message,
		const wchar_t* first, const wchar_t* second, const wchar_t* cancelLabel)
	{
		Modal dialog;
		Button yes, no, cancel;
		int choice = IDCANCEL;
		dialog.accept = [&] { choice = IDYES; dialog.finish(true); };
		dialog.init = [&] {
			dialog.button(yes, IDOK, first, dialog.accept);
			dialog.button(no, IDNO, second, [&] { choice = IDNO; dialog.finish(false); });
			dialog.button(cancel, IDCANCEL, cancelLabel, [&] { dialog.finish(false); });
			yes.framed = no.framed = cancel.framed = true;
		};
		dialog.layout = [&] {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			int x = rect.right - pixels(12);
			for (auto b : {&cancel, &no, &yes}) {
				const int width = pixels(b == &yes ? 169 : b == &no ? 130 : 147);
				x -= width;
				place(b->window(), x, rect.bottom - pixels(38), width, pixels(27));
				x -= pixels(8);
			}
		};
		dialog.paint = [&](HDC dc) {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			rect = {pixels(14), pixels(13), rect.right - pixels(14), rect.bottom - pixels(44)};
			SetBkMode(dc, TRANSPARENT);
			SetTextColor(dc, Appearance::text());
			DrawTextW(dc, message.c_str(), -1, &rect, DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
		};
		dialog.run(owner, title, 530, 175);
		return choice;
	}

	inline bool showDetails(HWND owner, const std::wstring& title, const std::wstring& description,
		const std::wstring& details, const wchar_t* action = nullptr, const wchar_t* cancelLabel = L"Cancel")
	{
		Modal dialog;
		Button ok, cancel;
		HWND edit = nullptr;
		EditorScroll scroll{true};
		dialog.accept = [&] { dialog.finish(true); };
		dialog.init = [&] {
			edit = createText(dialog.window, dialog.instance, 5, L"Details");
			textStyle(edit, dialog.font, true);
			editorText(edit, details);
			SendMessageW(edit, SCI_SETWRAPMODE, SC_WRAP_WORD, 0);
			SendMessageW(edit, SCI_SETREADONLY, TRUE, 0);
			dialog.bindInput(edit, false);
			scroll.create(dialog.window, dialog.instance, edit);
			dialog.button(ok, IDOK, action ? action : L"Close", dialog.accept);
			ok.framed = true;
			if (action) {
				dialog.button(cancel, IDCANCEL, cancelLabel, [&] { dialog.finish(false); });
				cancel.framed = true;
			}
		};
		dialog.layout = [&] {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			const int top = description.empty() ? pixels(10) : pixels(52);
			place(edit, pixels(12), top, rect.right - pixels(38), rect.bottom - top - pixels(47));
			place(scroll.window(), rect.right - pixels(22), top, pixels(10), rect.bottom - top - pixels(47));
			place(ok.window(), rect.right - pixels(action ? 266 : 135), rect.bottom - pixels(38), pixels(123), pixels(27));
			if (action) place(cancel.window(), rect.right - pixels(135), rect.bottom - pixels(38), pixels(123), pixels(27));
		};
		dialog.paint = [&](HDC dc) {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			rect = {pixels(12), pixels(9), rect.right - pixels(12), pixels(49)};
			SetBkMode(dc, TRANSPARENT);
			SetTextColor(dc, Appearance::text());
			DrawTextW(dc, description.c_str(), -1, &rect, DT_WORDBREAK | DT_NOPREFIX);
		};
		dialog.event = [&](UINT message, WPARAM, LPARAM lParam) {
			if (message != WM_NOTIFY) return false;
			if (reinterpret_cast<SCNotification*>(lParam)->nmhdr.code == SCN_UPDATEUI) scroll.repaint();
			return false;
		};
		return dialog.run(owner, title, 620, 358);
	}

	template<class T, class Work> T runOperation(HWND owner, const std::wstring& title, Work work)
	{
		Modal dialog;
		auto task = start<T>(std::move(work));
		std::wstring error;
		T value;
		dialog.init = [&] { SetTimer(dialog.window, 1, 70, nullptr); };
		dialog.event = [&](UINT message, WPARAM code, LPARAM) {
			if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(code) == IDCANCEL)) return true;
			if (message != WM_TIMER) return false;
			std::unique_lock<std::mutex> lock(task->mutex, std::try_to_lock);
			if (lock.owns_lock() && task->done) {
				value = std::move(task->value);
				error = std::move(task->error);
				dialog.finish(true);
			}
			return true;
		};
		dialog.paint = [&](HDC dc) {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			rect.left += pixels(14);
			Appearance::label(dc, rect, title + L"...", Appearance::text());
		};
		dialog.run(owner, title, 360, 102);
		if (!error.empty()) throw std::runtime_error(WcharMbcsConvertor::getInstance().wchar2char(error.c_str(), CP_UTF8));
		return value;
	}

	inline POINT below(HWND window)
	{
		RECT rect{}; GetWindowRect(window, &rect);
		return {rect.left, rect.bottom};
	}

	// Scintilla markers are part of the document. Draw the gap on the view
	// so folding a comparison never marks the ordinary tab of the same file.
	class DiffFolds
	{
		struct Range { size_t first, end; };
		struct Column {
			HWND editor = nullptr;
			std::vector<Range> hidden;
		} columns[3];

		static LRESULT CALLBACK procedure(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR side, DWORD_PTR data)
		{
			auto& self = *reinterpret_cast<DiffFolds*>(data);
			if (msg == WM_NCDESTROY) {
				self.columns[side] = {};
				RemoveWindowSubclass(hwnd, procedure, side);
			}
			if (msg == WM_LBUTTONDOWN && self.visit(static_cast<int>(side), nullptr, GET_Y_LPARAM(l))) return 0;
			if ((msg == WM_PAINT || msg == WM_PRINTCLIENT) && !self.columns[side].hidden.empty())
				return paintDiffEditor(hwnd, msg, w, l, [&](HDC dc, const RECT&) { self.visit(static_cast<int>(side), dc, 0); });
			return DefSubclassProc(hwnd, msg, w, l);
		}

		bool visit(int side, HDC dc, int clicked) {
			auto& column = columns[side];
			if (!column.editor || column.hidden.empty()) return false;
			const auto editor = column.editor;
			RECT rect{}; GetClientRect(editor, &rect);
			const auto first = static_cast<size_t>(SendMessageW(editor, SCI_DOCLINEFROMVISIBLE,
				SendMessageW(editor, SCI_GETFIRSTVISIBLELINE, 0, 0), 0));
			auto it = std::lower_bound(column.hidden.begin(), column.hidden.end(), first,
				[](const Range& range, size_t line) { return range.end < line; });
			const int height = static_cast<int>(SendMessageW(editor, SCI_TEXTHEIGHT, 0, 0));
			for (; it != column.hidden.end(); ++it) {
				if (it->first == it->end || SendMessageW(editor, SCI_GETLINEVISIBLE, it->first, 0)) continue;
				const int y = editorLineY(editor, it->first - 1) + height;
				if (y > rect.bottom) break;
				if (y < 0) continue;
				if (dc) {
					const auto color = Appearance::blend(Appearance::background(), Appearance::text(), 55);
					const auto pen = CreatePen(PS_DASH, 1, color);
					const auto old = SelectObject(dc, pen);
					const auto mode = SetBkMode(dc, TRANSPARENT);
					MoveToEx(dc, pixels(16), y, nullptr);
					LineTo(dc, rect.right, y);
					SetBkMode(dc, mode);
					SelectObject(dc, old);
					DeleteObject(pen);
					chevron(dc, pixels(8), y, true);
				} else if (abs(clicked - y) <= pixels(3)) {
					const size_t index = static_cast<size_t>(it - column.hidden.begin());
					for (auto& pane : columns) if (index < pane.hidden.size()) {
						auto& range = pane.hidden[index];
						if (range.end <= range.first) continue;
						SendMessageW(pane.editor, SCI_SHOWLINES, range.first, range.end - 1);
						range.first = range.end;
						InvalidateRect(pane.editor, nullptr, FALSE);
					}
					return true;
				}
			}
			return false;
		}

	public:
		~DiffFolds() { reset(); }

		void reset() {
			for (int i = 0; i < 3; ++i) {
				auto editor = columns[i].editor;
				if (!editor) continue;
				RemoveWindowSubclass(editor, procedure, i);
				columns[i] = {};
				SendMessageW(editor, SCI_SHOWLINES, 0, SendMessageW(editor, SCI_GETLINECOUNT, 0, 0) - 1);
			}
		}

		void hide(HWND editor, int side, size_t first, size_t end) {
			if (first == 0 || first >= end) return;
			auto& column = columns[side];
			if (!column.editor) {
				column.editor = editor;
				SetWindowSubclass(editor, procedure, side, reinterpret_cast<DWORD_PTR>(this));
			}
			column.hidden.push_back({first, end});
			SendMessageW(editor, SCI_HIDELINES, first, end - 1);
		}
	};

	inline void diffTitle(HDC dc, RECT rect, const std::wstring& text, bool readOnly)
	{
		if (readOnly) {
			drawIcon(dc, {rect.left, rect.top, rect.left + pixels(16), rect.bottom}, Icon::DiffLock);
			rect.left += pixels(18);
		}
		Appearance::label(dc, rect, text, Appearance::text());
	}

	inline bool findInDiff(HWND owner, HWND control, std::wstring& findText)
	{
		std::vector<std::pair<std::wstring, std::wstring>> fields{{L"Find", findText}};
		if (!prompt(owner, L"Find in Diff", L"", fields) || fields.front().second.empty()) return true;
		findText = fields.front().second;
		const auto cp = static_cast<UINT>(SendMessageW(control, SCI_GETCODEPAGE, 0, 0));
		const auto* bytes = WcharMbcsConvertor::getInstance().wchar2char(findText.c_str(), cp);
		const auto start = SendMessageW(control, SCI_GETSELECTIONEND, 0, 0);
		const auto length = SendMessageW(control, SCI_GETLENGTH, 0, 0);
		SendMessageW(control, SCI_SETTARGETRANGE, start, length);
		SendMessageW(control, SCI_SETSEARCHFLAGS, 0, 0);
		auto position = SendMessageW(control, SCI_SEARCHINTARGET, strlen(bytes), reinterpret_cast<LPARAM>(bytes));
		if (position < 0 && start > 0) {
			SendMessageW(control, SCI_SETTARGETRANGE, 0, start);
			position = SendMessageW(control, SCI_SEARCHINTARGET, strlen(bytes), reinterpret_cast<LPARAM>(bytes));
		}
		if (position < 0) return false;
		const auto line = SendMessageW(control, SCI_LINEFROMPOSITION, position, 0);
		SendMessageW(control, SCI_ENSUREVISIBLE, line, 0);
		SendMessageW(control, SCI_SETSEL, position, SendMessageW(control, SCI_GETTARGETEND, 0, 0));
		GitWorkspace::focus(control);
		return true;
	}

	inline void chooseDiffViewer(Menu& menu, Button& button, HFONT font, bool unified, std::function<void(bool)> change)
	{
		menu.open(below(button.window()), button.window(), {
			{marked(L"Side-by-side viewer", !unified), true, [change] { change(false); }},
			{marked(L"Unified viewer", unified), true, [change] { change(true); }}
		}, font);
	}

	inline void chooseWhitespace(Menu& menu, Button& button, HFONT font, int policy, std::function<void(int)> change)
	{
		std::vector<Menu::Item> items;
		const wchar_t* names[]{L"Do not ignore", L"Trim whitespaces", L"Ignore whitespaces"};
		for (int i = 0; i < 3; ++i) items.push_back({marked(names[i], i == policy), true,
			[change, i] { change(i); }});
		menu.open(below(button.window()), button.window(), std::move(items), font);
	}

	inline void chooseDiffSettings(Menu& menu, Button& button, HFONT font, const bool& words, bool split, bool& syncScroll,
		std::function<void(bool)> highlight, std::function<void()> find)
	{
		menu.openOptions(button.window(), font, [&words, &syncScroll, split, highlight, find] {
			return std::vector<Menu::Item>{
				{Menu::Toggle{L"Highlight words", words}, true, [highlight] { highlight(true); }},
				{Menu::Toggle{L"Highlight lines", !words}, true, [highlight] { highlight(false); }},
				{Menu::Toggle{L"Synchronize scrolling", syncScroll}, split, [&syncScroll] { syncScroll = !syncScroll; }},
				{L"Find", true, find, GitCommand::Find}
			};
		});
	}
}
