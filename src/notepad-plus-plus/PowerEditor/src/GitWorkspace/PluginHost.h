// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once
#include <windows.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <string>
#include <stdexcept>
#include "MISC/PluginsManager/DocumentPageApi.h"
#include "MISC/PluginsManager/Notepad_plus_msgs.h"
#include "Scintilla.h"

inline const DocumentPageApi* pageHost = nullptr;
inline HWND pluginOwner = nullptr;
inline HINSTANCE pluginInstance = nullptr;

inline int OrdinalIgnoreCaseCompareStrings(const wchar_t* left, const wchar_t* right)
{
	return CompareStringOrdinal(left, -1, right, -1, TRUE) - CSTR_EQUAL;
}

namespace GitWorkspace
{
	inline std::string wideToBytes(const std::wstring& text, UINT codepage)
	{
		if (text.empty()) return {};
		const auto length = static_cast<int>(text.size());
		const auto count = WideCharToMultiByte(codepage, 0, text.data(), length, nullptr, 0, nullptr, nullptr);
		if (!count) throw std::runtime_error("Cannot encode text.");
		std::string bytes(count, 0);
		WideCharToMultiByte(codepage, 0, text.data(), length, bytes.data(), count, nullptr, nullptr);
		return bytes;
	}
}

class StartupNoActivate
{
	void* _guard = nullptr;
public:
	static bool permitsFocus() { return pageHost->permitsFocus() != FALSE; }
	explicit StartupNoActivate(bool requested) : _guard(requested ? pageHost->suppressActivation() : nullptr) {}
	~StartupNoActivate() { if (_guard) pageHost->restoreActivation(_guard); }
	StartupNoActivate(const StartupNoActivate&) = delete;
	StartupNoActivate& operator=(const StartupNoActivate&) = delete;
};

namespace NppDarkMode
{
	inline bool isEnabled() { return pageHost->darkMode() != FALSE; }
	inline COLORREF getDarkerTextColor() { return pageHost->mutedText(); }
	inline COLORREF getHotBackgroundColor() { return pageHost->hotBackground(); }
	inline COLORREF getEdgeColor() { return pageHost->edge(); }
	inline COLORREF getTextColor() { return pageHost->text(); }
	inline void setDarkTitleBar(HWND window) { pageHost->themeTitleBar(window); }

	class BufferedPaint
	{
		HPAINTBUFFER _paint = nullptr;
		HDC _dc;
	public:
		BufferedPaint(HDC target, const RECT& bounds) : _dc(target)
		{
			HDC surface = nullptr;
			_paint = BeginBufferedPaint(target, &bounds, BPBF_COMPATIBLEBITMAP, nullptr, &surface);
			if (_paint) _dc = surface;
		}
		HDC getDC() const { return _dc; }
		~BufferedPaint() { if (_paint) EndBufferedPaint(_paint, TRUE); }
		BufferedPaint(const BufferedPaint&) = delete;
		BufferedPaint& operator=(const BufferedPaint&) = delete;
	};
}
