// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "NppDarkMode.h"
#include <commctrl.h>
#include <string>

namespace GitWorkspace
{
namespace Appearance
{
	inline COLORREF background()
	{
		return NppDarkMode::isEnabled() ? RGB(25, 26, 28) : GetSysColor(COLOR_WINDOW);
	}

	inline COLORREF text()
	{
		return NppDarkMode::isEnabled() ? RGB(209, 211, 217) : GetSysColor(COLOR_WINDOWTEXT);
	}

	inline COLORREF muted()
	{
		return NppDarkMode::isEnabled() ? NppDarkMode::getDarkerTextColor() : GetSysColor(COLOR_WINDOWTEXT);
	}

	inline COLORREF selection()
	{
		return NppDarkMode::isEnabled() ? NppDarkMode::getHotBackgroundColor() : GetSysColor(COLOR_HIGHLIGHT);
	}

	inline COLORREF border()
	{
		return NppDarkMode::isEnabled() ? NppDarkMode::getEdgeColor() : GetSysColor(COLOR_3DSHADOW);
	}

	inline COLORREF selectionText()
	{
		return NppDarkMode::isEnabled() ? NppDarkMode::getTextColor() : GetSysColor(COLOR_HIGHLIGHTTEXT);
	}

	inline COLORREF blend(COLORREF base, COLORREF tint, int percent)
	{
		auto channel = [percent](int low, int high) { return (low * (100 - percent) + high * percent) / 100; };
		return RGB(channel(GetRValue(base), GetRValue(tint)), channel(GetGValue(base), GetGValue(tint)),
			channel(GetBValue(base), GetBValue(tint)));
	}

	// JetBrains Islands tool-window palette. Alpha values are on a 0..255 scale.
	inline COLORREF overlay(COLORREF paper, int alpha)
	{
		const int tint = NppDarkMode::isEnabled() ? 255 : 0;
		const auto channel = [=](int base) { return (base * (255 - alpha) + tint * alpha + 127) / 255; };
		return RGB(channel(GetRValue(paper)), channel(GetGValue(paper)), channel(GetBValue(paper)));
	}

	inline COLORREF disabledIcon()
	{
		return NppDarkMode::isEnabled() ? RGB(95, 98, 105) : RGB(195, 197, 203);
	}

	inline COLORREF fileColor(wchar_t status)
	{
		const bool dark = NppDarkMode::isEnabled();
		switch (status) {
		case L'A': return dark ? RGB(115, 189, 121) : RGB(6, 125, 23);
		case L'?': return dark ? RGB(232, 143, 137) : RGB(178, 50, 71);
		case L'D': return dark ? RGB(111, 115, 122) : RGB(108, 112, 126);
		case L'U': return dark ? RGB(222, 106, 102) : RGB(222, 27, 46);
		default: return dark ? RGB(112, 174, 255) : RGB(0, 51, 179);
		}
	}

	inline COLORREF inactiveSelection()
	{
		return blend(background(), text(), 18);
	}

	inline COLORREF changeColor(wchar_t status)
	{
		const bool dark = NppDarkMode::isEnabled();
		switch (status)
		{
		case L'A': case L'?': return dark ? RGB(120, 193, 144) : RGB(30, 112, 61);
		case L'D': return dark ? RGB(232, 134, 140) : RGB(166, 50, 55);
		default: return dark ? RGB(135, 178, 235) : RGB(35, 96, 168);
		}
	}

	inline void fill(HDC dc, const RECT& rect, COLORREF color)
	{
		const auto previous = SetDCBrushColor(dc, color);
		FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
		SetDCBrushColor(dc, previous);
	}

	inline void line(HDC dc, COLORREF color, const POINT* points, int count)
	{
		const auto pen = CreatePen(PS_SOLID, 1, color);
		const auto previous = SelectObject(dc, pen);
		Polyline(dc, points, count);
		SelectObject(dc, previous);
		DeleteObject(pen);
	}

	inline void label(HDC dc, RECT bounds, const std::wstring& value, COLORREF color)
	{
		if (bounds.right <= bounds.left) return;
		SetTextColor(dc, color);
		SetBkMode(dc, TRANSPARENT);
		DrawTextW(dc, value.c_str(), static_cast<int>(value.size()), &bounds,
			DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
	}

	inline HFONT createFont(int dpi)
	{
		NONCLIENTMETRICSW metrics{sizeof(metrics)};
		if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0))
			return nullptr;
		const auto dc = GetDC(nullptr);
		const int systemDpi = GetDeviceCaps(dc, LOGPIXELSY);
		ReleaseDC(nullptr, dc);
		metrics.lfMessageFont.lfHeight = MulDiv(metrics.lfMessageFont.lfHeight, dpi, systemDpi);
		return CreateFontIndirectW(&metrics.lfMessageFont);
	}

}
}
