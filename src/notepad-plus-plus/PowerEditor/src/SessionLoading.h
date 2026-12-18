#pragma once

#include <windows.h>
#include <chrono>
#include <cstring>
#include <functional>
#include <memory>
#include <utility>

#include "NppDarkMode.h"
#include "Parameters.h"
#include "StartupTrace.h"
#include "localization.h"

class SessionLoading
{
public:
	SessionLoading() = default;
	SessionLoading(const SessionLoading&) = delete;
	SessionLoading& operator=(const SessionLoading&) = delete;

	~SessionLoading()
	{
		if (_window)
			::DestroyWindow(_window);
	}

	HWND window(HWND parent)
	{
		if (!_window && parent)
		{
			const auto instance = ::GetModuleHandleW(nullptr);
			static const wchar_t className[] = L"Notepad++SessionLoading";
			static const ATOM windowClass = [instance]() {
				WNDCLASSW wc{};
				wc.style = CS_HREDRAW | CS_VREDRAW;
				wc.lpfnWndProc = windowProc;
				wc.hInstance = instance;
				wc.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
				wc.lpszClassName = className;
				return ::RegisterClassW(&wc);
			}();
			if (windowClass)
				::CreateWindowExW(WS_EX_NOPARENTNOTIFY, className, L"", WS_CHILD | WS_CLIPSIBLINGS,
					0, 0, 0, 0, parent, nullptr, instance, this);
		}
		return _window;
	}

	HWND handle() const { return _window; }
	bool visible() const { return _window && ::IsWindowVisible(_window); }

	void hide()
	{
		reset();
		if (_window)
			::ShowWindow(_window, SW_HIDE);
	}

	void themeChanged()
	{
		if (_window)
			::InvalidateRect(_window, nullptr, FALSE);
	}

	void untilReady(std::function<bool()> stillLoading)
	{
		if (stillLoading)
			_probe = std::make_shared<std::function<bool()>>(std::move(stillLoading));
		else
			_probe.reset();

		if (_shown)
		{
			if (_probe)
				::SetTimer(_window, readyTimer, readyInterval, nullptr);
			else
				::KillTimer(_window, readyTimer);
		}
	}

private:
	enum : UINT_PTR { textTimer = 1, readyTimer };
	enum : UINT { textDelay = 200, readyInterval = 32, startWhenVisible = WM_APP + 1 };

	HWND _window = nullptr;
	bool _shown = false;
	bool _textReady = false;
	bool _textTraced = false;
	std::chrono::steady_clock::time_point _shownAt{};
	std::shared_ptr<std::function<bool()>> _probe;

	void begin()
	{
		if (_shown)
			return;

		_shown = true;
		_shownAt = std::chrono::steady_clock::now();
		startupTrace("session.loading.begin");
		::SetTimer(_window, textTimer, textDelay, nullptr);
		if (_probe)
			::SetTimer(_window, readyTimer, readyInterval, nullptr);
		themeChanged();
	}

	void reset()
	{
		_shown = false;
		_textReady = false;
		if (_window && _textTraced) ::SetWindowTextW(_window, L"");
		_textTraced = false;
		_probe.reset();
		if (_window)
		{
			::KillTimer(_window, textTimer);
			::KillTimer(_window, readyTimer);
		}
	}

	void onTimer(UINT_PTR id)
	{
		if (!_shown)
			return;

		const HWND hwnd = _window;
		// Keep the probe alive if querying the hosted page changes the cover.
		const auto probe = _probe;
		if (probe && visible())
		{
			const bool stillLoading = (*probe)();
			if (::GetWindowLongPtrW(hwnd, GWLP_USERDATA) != reinterpret_cast<LONG_PTR>(this) ||
				!_shown || _probe != probe)
				return;
			if (!stillLoading)
			{
				hide();
				return;
			}
		}

		if (id == textTimer && !_textReady)
		{
			const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - _shownAt).count();
			if (elapsed < textDelay)
			{
				::SetTimer(hwnd, textTimer, textDelay - static_cast<UINT>(elapsed), nullptr);
				return;
			}
			::KillTimer(hwnd, textTimer);
			_textReady = true;
			::InvalidateRect(hwnd, nullptr, FALSE);
		}
	}

	static generic_string loadingText()
	{
		const wchar_t* fallback = L"Loading...";
		const auto* speaker = NppParameters::getInstance().getNativeLangSpeaker();
		if (!speaker)
			return fallback;

		const char* fileName = speaker->getFileName();
		if (fileName)
		{
			if (_stricmp(fileName, "chineseSimplified.xml") == 0)
				fallback = L"\u6B63\u5728\u52A0\u8F7D...";
			else if (_stricmp(fileName, "taiwaneseMandarin.xml") == 0 ||
				_stricmp(fileName, "chinese.xml") == 0 ||
				_stricmp(fileName, "hongKongCantonese.xml") == 0)
				fallback = L"\u8F09\u5165\u4E2D...";
		}

		const auto translated = speaker->getLocalizedStrFromID("session-loading", fallback);
		return translated.empty() ? generic_string(fallback) : translated;
	}

	static void editorColors(COLORREF& foreground, COLORREF& background)
	{
		auto& params = NppParameters::getInstance();
		auto& styles = params.getGlobalStylers();
		const int defaultIndex = styles.getStylerIndexByID(STYLE_DEFAULT);
		if (defaultIndex != -1)
		{
			const auto& style = styles.getStyler(defaultIndex);
			if (style._fgColor != static_cast<COLORREF>(STYLE_NOT_USED))
				foreground = style._fgColor;
			if (style._bgColor != static_cast<COLORREF>(STYLE_NOT_USED))
				background = style._bgColor;
		}

		const auto& overrides = params.getGlobalOverrideStyle();
		if (!overrides.enableFg && !overrides.enableBg)
			return;
		const int overrideIndex = styles.getStylerIndexByName(TEXT("Global override"));
		if (overrideIndex == -1)
			return;

		const auto& style = styles.getStyler(overrideIndex);
		if (overrides.enableFg && (style._colorStyle & COLORSTYLE_FOREGROUND))
			foreground = style._fgColor;
		if (overrides.enableBg && (style._colorStyle & COLORSTYLE_BACKGROUND))
			background = style._bgColor;
	}

	static void fillBackground(HDC dc, const RECT& bounds, COLORREF background)
	{
		const auto oldColor = ::SetDCBrushColor(dc, background);
		::FillRect(dc, &bounds, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
		::SetDCBrushColor(dc, oldColor);
	}

	void paint()
	{
		PAINTSTRUCT ps{};
		const auto dc = ::BeginPaint(_window, &ps);
		if (dc && !::IsRectEmpty(&ps.rcPaint))
		{
			COLORREF foreground = NppDarkMode::isEnabled() ? NppDarkMode::getTextColor() : ::GetSysColor(COLOR_WINDOWTEXT);
			COLORREF background = NppDarkMode::isEnabled() ? NppDarkMode::getBackgroundColor() : ::GetSysColor(COLOR_WINDOW);
			editorColors(foreground, background);
			if (_textReady)
			{
				NppDarkMode::BufferedPaint buffer(dc, ps.rcPaint);
				const auto paintDC = buffer.getDC();
				fillBackground(paintDC, ps.rcPaint, background);
				RECT bounds{};
				::GetClientRect(_window, &bounds);
				const auto oldFont = ::SelectObject(paintDC, ::GetStockObject(DEFAULT_GUI_FONT));
				const auto oldMode = ::SetBkMode(paintDC, TRANSPARENT);
				const auto oldColor = ::SetTextColor(paintDC, RGB(
					(3 * GetRValue(foreground) + GetRValue(background)) / 4,
					(3 * GetGValue(foreground) + GetGValue(background)) / 4,
					(3 * GetBValue(foreground) + GetBValue(background)) / 4));
				const auto label = loadingText();
				const auto drawn = ::DrawTextW(paintDC, label.c_str(), -1, &bounds,
					DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
				::SetTextColor(paintDC, oldColor);
				::SetBkMode(paintDC, oldMode);
				::SelectObject(paintDC, oldFont);
				buffer.finish();
				if (drawn && !_textTraced && visible())
				{
					_textTraced = true;
					::SetWindowTextW(_window, label.c_str());
					startupTrace("session.loading.text");
				}
			}
			else
				fillBackground(dc, ps.rcPaint, background);
		}
		::EndPaint(_window, &ps);
	}

	static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
	{
		auto* self = reinterpret_cast<SessionLoading*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
		if (message == WM_NCCREATE)
		{
			const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
			self = static_cast<SessionLoading*>(create->lpCreateParams);
			self->_window = hwnd;
			::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
		}
		if (!self)
			return ::DefWindowProcW(hwnd, message, wParam, lParam);

		switch (message)
		{
			case WM_SHOWWINDOW:
				if (lParam == 0)
				{
					if (wParam)
						::PostMessageW(hwnd, startWhenVisible, 0, 0);
					else
						self->reset();
				}
				break;

			case WM_WINDOWPOSCHANGED:
			{
				const auto flags = reinterpret_cast<const WINDOWPOS*>(lParam)->flags;
				if (flags & SWP_HIDEWINDOW)
					self->reset();
				else if (flags & SWP_SHOWWINDOW)
					::PostMessageW(hwnd, startWhenVisible, 0, 0);
				break;
			}

			// Initial child layout runs while the owner is still hidden.
			// Start counting on return to the message loop after presentation.
			case startWhenVisible:
				if (self->visible()) self->begin();
				return 0;
			case WM_TIMER:
				self->onTimer(wParam);
				return 0;

			case WM_ERASEBKGND:
				return TRUE;

			case WM_PAINT:
				self->paint();
				return 0;

			case WM_MOUSEACTIVATE:
				return MA_NOACTIVATEANDEAT;

			case WM_CONTEXTMENU:
				return 0;

			case WM_NCDESTROY:
				self->reset();
				self->_window = nullptr;
				::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
				break;
		}

		return ::DefWindowProcW(hwnd, message, wParam, lParam);
	}
};
