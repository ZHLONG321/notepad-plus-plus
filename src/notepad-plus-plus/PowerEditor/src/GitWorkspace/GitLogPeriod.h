// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitDialog.h"
#include <ctime>

namespace GitWorkspace
{
	inline std::wstring logDate(int daysAgo) {
		auto now = std::time(nullptr);
		std::tm local{};
		localtime_s(&local, &now);
		local.tm_mday -= daysAgo;
		local.tm_isdst = -1;
		std::mktime(&local);
		wchar_t value[24]{};
		std::wcsftime(value, 24, L"%Y-%m-%d %H:%M:%S", &local);
		return value;
	}

	inline bool parseLogDate(const std::wstring& text, SYSTEMTIME& value) {
		if (text.size() != 10 || text[4] != L'-' || text[7] != L'-') return false;
		SYSTEMTIME date{};
		for (size_t i = 0; i < text.size(); ++i) {
			if (i == 4 || i == 7) continue;
			if (text[i] < L'0' || text[i] > L'9') return false;
			auto& part = i < 4 ? date.wYear : (i < 7 ? date.wMonth : date.wDay);
			part = static_cast<WORD>(part * 10 + text[i] - L'0');
		}
		FILETIME stamp{};
		return SystemTimeToFileTime(&date, &stamp) && FileTimeToSystemTime(&stamp, &value);
	}

	inline bool chooseLogPeriod(HWND owner, std::wstring& after, std::wstring& before) {
		Modal dialog;
		Button ok, cancelButton, enabled[2], drop[2];
		HWND fields[2]{};
		RECT border[2]{};
		Surface calendar;
		int active = -1;
		SYSTEMTIME month{};
		const std::wstring initial[]{after, before};
		std::wstring error;
		const auto width = pixels(32), height = pixels(24);
		auto dateCell = [&](int column, int row) {
			return RECT{column * width, row * height, (column + 1) * width, (row + 1) * height};
		};
		auto dayAt = [&](int cell) -> std::wstring {
			wchar_t buf[16]{};
			const int day = cell - month.wDayOfWeek + 1;
			if (day <= 0 || day > 31) return {};
			swprintf_s(buf, L"%04u-%02u-%02d", unsigned(month.wYear), unsigned(month.wMonth), day);
			SYSTEMTIME date{};
			return parseLogDate(buf, date) ? buf : L"";
		};
		auto showMonth = [&](int which) {
			active = which;
			if (active >= 0) {
				if (!parseLogDate(editorText(fields[active]), month)) GetLocalTime(&month);
				month.wDay = 1;
				FILETIME stamp{};
				SystemTimeToFileTime(&month, &stamp);
				FileTimeToSystemTime(&stamp, &month);
			}
			RECT box{}; GetWindowRect(dialog.window, &box);
			SetWindowPos(dialog.window, nullptr, 0, 0, box.right - box.left, pixels(155) + (active >= 0 ? height * 8 : 0),
				SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
			dialog.layout();
			ShowWindow(calendar.window(), active >= 0 ? SW_SHOWNA : SW_HIDE);
			calendar.repaint();
		};
		dialog.accept = [&] {
			SYSTEMTIME date{};
			std::wstring values[2];
			error.clear();
			for (int i = 0; i < 2; ++i) if (enabled[i].checked) {
				const auto text = editorText(fields[i]);
				if (!parseLogDate(text, date)) { error = L"Use a valid YYYY-MM-DD date."; break; }
				values[i] = text == initial[i].substr(0, 10) ? initial[i] : text + L" 00:00:00";
			}
			if (error.empty() && !values[0].empty() && !values[1].empty() && values[0] > values[1])
				error = L"The start must precede the end.";
			if (!error.empty()) { InvalidateRect(dialog.window, nullptr, FALSE); return; }
			after = values[0]; before = values[1];
			dialog.finish(true);
		};
		dialog.init = [&] {
			for (int i = 0; i < 2; ++i) {
				const auto name = i ? L"Before" : L"After";
				dialog.button(enabled[i], 20 + i, name, [&, i] {
					enabled[i].checked = !enabled[i].checked;
					enabled[i].repaint();
					EnableWindow(fields[i], enabled[i].checked);
					EnableWindow(drop[i].window(), enabled[i].checked);
					if (active == i) showMonth(-1);
					if (enabled[i].checked) { focus(fields[i]); SendMessageW(fields[i], SCI_SELECTALL, 0, 0); }
				});
				enabled[i].checkbox = true;
				enabled[i].checked = !initial[i].empty();
				fields[i] = createText(dialog.window, dialog.instance, 10 + i, name);
				textStyle(fields[i], dialog.font);
				editorText(fields[i], (initial[i].empty() ? logDate(0) : initial[i]).substr(0, 10));
				dialog.bindInput(fields[i]);
				dialog.button(drop[i], 30 + i, L"Choose date", Icon::Down, [&, i] { showMonth(active == i ? -1 : i); });
				EnableWindow(fields[i], enabled[i].checked);
				EnableWindow(drop[i].window(), enabled[i].checked);
			}
			dialog.button(ok, IDOK, L"OK", dialog.accept);
			ok.primary = true;
			dialog.button(cancelButton, IDCANCEL, L"Cancel", [&] { dialog.finish(false); });
			calendar.create(dialog.window, dialog.instance, 40, L"Calendar", 0);
			calendar.font(dialog.font);
			calendar.draw = [&](HDC dc, RECT rect) {
				if (active < 0) return;
				const auto current = editorText(fields[active]);
				auto center = [&](RECT cell, const std::wstring& text, COLORREF color) {
					SetBkMode(dc, TRANSPARENT);
					SetTextColor(dc, color);
					DrawTextW(dc, text.c_str(), -1, &cell, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
				};
				drawIcon(dc, dateCell(0, 0), Icon::Left);
				drawIcon(dc, dateCell(6, 0), Icon::Right);
				wchar_t title[80]{};
				GetDateFormatW(LOCALE_USER_DEFAULT, 0, &month, L"MMMM yyyy", title, 80);
				center({width, 0, rect.right - width, height}, title, Appearance::text());
				for (int i = 0; i < 7; ++i) {
					wchar_t weekday[32]{};
					GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_SABBREVDAYNAME1 + (i + 6) % 7, weekday, 32);
					center(dateCell(i, 1), weekday, Appearance::muted());
				}
				for (int i = 0; i < 42; ++i) {
					const auto day = dayAt(i);
					if (day.empty()) continue;
					const auto cell = dateCell(i % 7, i / 7 + 2);
					if (current == day) roundedFill(dc, cell, Appearance::selection(), pixels(4));
					center(cell, day.substr(day[8] == L'0' ? 9 : 8), current == day ? Appearance::selectionText() : Appearance::text());
				}
			};
			calendar.handle = [&](UINT msg, WPARAM key, LPARAM data) -> LRESULT {
				if (msg != WM_LBUTTONDOWN || active < 0) return DefWindowProcW(calendar.window(), msg, key, data);
				const int col = GET_X_LPARAM(data) / width, row = GET_Y_LPARAM(data) / height;
				if (!row && (col == 0 || col == 6)) {
					int m = month.wMonth + (col ? 1 : -1), y = month.wYear;
					if (m > 12) { m = 1; ++y; }
					if (!m) { m = 12; --y; }
					wchar_t first[16]{};
					swprintf_s(first, L"%04d-%02d-01", y, m);
					parseLogDate(first, month);
					calendar.repaint();
				} else if (row >= 2) {
					auto day = dayAt((row - 2) * 7 + col);
					if (!day.empty()) { editorText(fields[active], day); showMonth(-1); }
				}
				return 0;
			};
		};
		dialog.layout = [&] {
			RECT box{}; GetClientRect(dialog.window, &box);
			for (int i = 0; i < 2; ++i) {
				const int x = box.right * i / 2 + pixels(10), right = box.right * (i + 1) / 2 - pixels(10);
				place(enabled[i].window(), x, pixels(14), pixels(86), pixels(26));
				border[i] = {x + pixels(86), pixels(14), right, pixels(40)};
				place(fields[i], x + pixels(88), pixels(18), right - x - pixels(115), pixels(20));
				place(drop[i].window(), right - pixels(25), pixels(15), pixels(24), pixels(24));
			}
			if (active >= 0) place(calendar.window(), active ? box.right - width * 7 - pixels(12) : pixels(12), pixels(45), width * 7, height * 8);
			place(ok.window(), box.right - pixels(184), box.bottom - pixels(36), pixels(80), pixels(26));
			place(cancelButton.window(), box.right - pixels(94), box.bottom - pixels(36), pixels(82), pixels(26));
		};
		dialog.paint = [&](HDC dc) {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			const auto brush = CreateSolidBrush(Appearance::border());
			for (const auto& frame : border) FrameRect(dc, &frame, brush);
			DeleteObject(brush);
			Appearance::label(dc, {pixels(12), rect.bottom - pixels(38), rect.right - pixels(188), rect.bottom},
				error.empty() ? L"YYYY-MM-DD" : error, Appearance::muted());
		};
		return dialog.run(owner, L"Select Period", 530, 155);
	}
}
