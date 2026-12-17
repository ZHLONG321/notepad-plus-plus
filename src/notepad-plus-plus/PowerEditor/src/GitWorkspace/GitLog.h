// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitControls.h"
#include "GitGraph.h"

namespace GitWorkspace
{
	struct LogPresentation
	{
		bool compact = true, showTags = false, left = false, longEdges = false;
		bool commitDate = false, showAuthor = true, showDate = true, showHash = false;
		bool highlightMine = true, highlightMerge = true, highlightCurrent = true, compareBranch = false;
		bool showDetails = true;
		HFONT bold = nullptr;

		~LogPresentation() { if (bold) DeleteObject(bold); }
		void useFont(HFONT font) {
			LOGFONTW info{};
			if (bold) DeleteObject(bold);
			bold = nullptr;
			if (GetObjectW(font, sizeof(info), &info)) {
				info.lfWeight = FW_SEMIBOLD;
				bold = CreateFontIndirectW(&info);
			}
		}

		// Keep reference names separate. A comma is valid in a Git ref.
		enum class Kind { Head, Local, Remote, Tag };
		struct Label { Kind kind; std::wstring name; };
		std::unordered_map<std::wstring, std::vector<Label>> labels;
		void addReferences(const Snapshot& source, size_t root) {
			if (!source.head.empty()) labels[Commit::key(root, source.head)].push_back({Kind::Head, L"HEAD"});
			for (const auto& ref : source.refs) {
				const auto kind = ref.tag() ? Kind::Tag : ref.remote() ? Kind::Remote : Kind::Local;
				auto& group = labels[Commit::key(root, ref.hash)];
				if (ref.local() && ref.shortName() == source.branch && ref.hash == source.head && !group.empty())
					group.front().name = source.branch;
				else group.push_back({kind, ref.shortName()});
			}
		}

		static COLORREF color(Kind kind) {
			switch (kind) {
			case Kind::Head: return Appearance::changeColor(L'M');
			case Kind::Local: return Appearance::changeColor(L'A');
			case Kind::Remote: return NppDarkMode::isEnabled() ? RGB(195, 145, 229) : RGB(128, 76, 162);
			default: return NppDarkMode::isEnabled() ? RGB(177, 179, 182) : RGB(101, 108, 119);
			}
		}


		void drawReferences(HDC dc, const Commit& commit, RECT& area, COLORREF fg, COLORREF bg) const {
			const auto item = labels.find(commit.key());
			if (item == labels.end()) return;
			const auto& refs = item->second;
			const int widthAvailable = area.right - area.left;
			int limit = widthAvailable * 39 / 100;
			if (!compact) {
				SIZE subject{};
				GetTextExtentPoint32W(dc, commit.subject.c_str(), static_cast<int>(commit.subject.size()), &subject);
				const int reserve = (std::min)(widthAvailable * 44 / 100, static_cast<int>(subject.cx) + pixels(20));
				limit = widthAvailable - reserve - pixels(10);
			}
			if (limit < pixels(24)) return;
			const int gap = pixels(4);
			const bool stacked = compact && refs.size() > 1;
			const int inset = pixels(stacked ? 21 : 17);
			int used = 0;
			std::vector<int> widths;
			for (const auto& ref : refs) {
				SIZE extent{};
				if (ref.kind != Kind::Tag || showTags)
					GetTextExtentPoint32W(dc, ref.name.c_str(), static_cast<int>(ref.name.size()), &extent);
				const int width = (std::min)(limit - used, inset + static_cast<int>(extent.cx) + pixels(5));
				if (width < inset) break;
				widths.push_back(width);
				used += width + gap;
				if (compact || used >= limit) break;
			}
			if (widths.empty()) return;
			int x = left ? area.left : area.right - used + gap;
			used += pixels(5);
			if (left) area.left += used; else area.right -= used;
			const auto background = Appearance::blend(bg, fg, 9);
			for (size_t i = 0; i < widths.size(); ++i) {
				const auto& ref = refs[i];
				RECT chip{x, area.top + pixels(3), x + widths[i], area.bottom - pixels(3)};
				roundedFill(dc, chip, background, pixels(3));
				if (stacked) drawIcon(dc, {x + pixels(5), chip.top, x + pixels(21), chip.bottom}, Icon::Tag, color(refs[1].kind));
				drawIcon(dc, {x + pixels(1), chip.top, x + pixels(17), chip.bottom}, Icon::Tag, color(ref.kind));
				if (ref.kind != Kind::Tag || showTags) {
					chip.left += inset;
					chip.right -= pixels(3);
					Appearance::label(dc, chip, ref.name, fg);
				}
				x += widths[i] + gap;
			}
		}

		void drawText(HDC dc, const Commit& commit, RECT area, COLORREF fg, COLORREF bg, bool selected, const LogHighlights* highlights) const {
			const bool mine = highlightMine && highlights && !highlights->myEmail.empty() &&
				_wcsicmp(commit.authorEmail.c_str(), highlights->myEmail.c_str()) == 0;
			if (!selected && ((highlightMerge && commit.parents.find(L' ') != std::wstring::npos) ||
				(compareBranch && highlights && !highlights->notPicked.count(commit.hash))))
				fg = Appearance::blend(fg, bg, 45);
			const int width = (std::max)(0L, area.right - area.left);
			const int requested = (showAuthor ? 120 : 0) + (showDate ? 128 : 0) + (showHash ? 77 : 0);
			const int available = (std::min)(pixels(requested), width * 55 / 100);
			auto column = [&](const std::wstring& value, int ideal, bool strong) {
				const int size = MulDiv(available, ideal, requested);
				RECT cell{area.right - size, area.top, area.right - pixels(6), area.bottom};
				auto old = strong && bold ? SelectObject(dc, bold) : nullptr;
				Appearance::label(dc, cell, value, fg);
				if (old) SelectObject(dc, old);
				area.right -= size;
			};
			if (showHash) column(commit.hash.substr(0, 8), 77, false);
			if (showDate) {
				auto date = (commitDate ? commit.committedAt : commit.date).substr(0, 16);
				if (date.size() > 10 && date[10] == L'T') date[10] = L' ';
				column(date, 128, false);
			}
			if (showAuthor) column(commit.author, 120, mine);
			area.right -= pixels(6);
			drawReferences(dc, commit, area, fg, bg);
			auto old = mine && !showAuthor && bold ? SelectObject(dc, bold) : nullptr;
			Appearance::label(dc, area, commit.subject, fg);
			if (old) SelectObject(dc, old);
		}
	};

	class CommitPopup
	{
		Surface _panel;
		HWND _text = nullptr, _origin = nullptr;
		EditorScroll _bar{true};
	public:
		bool visible() const { return _panel.window() && IsWindowVisible(_panel.window()); }
		void close(bool restore) {
			if (_panel.window()) ShowWindow(_panel.window(), SW_HIDE);
			if (restore && IsWindowVisible(_origin)) focus(_origin);
		}
		void show(HWND parent, HWND origin, HFONT font, const std::wstring& value, bool compact) {
			if (!_panel.window()) {
				const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(parent, GWLP_HINSTANCE));
				_panel.create(parent, instance, 0, L"Commit Message", WS_CLIPCHILDREN);
				const auto panel = _panel.window();
				_text = createText(panel, instance, 1, L"Commit Message");
				_bar.create(panel, instance, _text);
				SendMessageW(_text, SCI_SETWRAPMODE, SC_WRAP_WORD, 0);
				_panel.draw = [](HDC dc, RECT bounds) {
					Appearance::fill(dc, bounds, Appearance::border());
					InflateRect(&bounds, -1, -1);
					Appearance::fill(dc, bounds, Appearance::background());
				};
				_panel.handle = [this, panel](UINT message, WPARAM w, LPARAM l) {
					if (message == WM_NOTIFY) {
						const auto& event = *reinterpret_cast<NMHDR*>(l);
						if (event.hwndFrom == _text && event.code == SCN_FOCUSOUT) close(false);
						if (event.code == SCN_UPDATEUI) _bar.repaint();
					}
					return DefWindowProcW(panel, message, w, l);
				};
			}
			_origin = origin;
			textStyle(_text, font);
			SendMessageW(_text, SCI_SETREADONLY, FALSE, 0);
			editorText(_text, value);
			SendMessageW(_text, SCI_SETREADONLY, TRUE, 0);
			SendMessageW(_text, SCI_GOTOPOS, 0, 0);
			RECT client{}; GetClientRect(parent, &client);
			const int width = (std::min)(static_cast<int>(client.right), pixels(compact ? 465 : 760));
			const int height = (std::min)(static_cast<int>(client.bottom), pixels(compact ? 190 : 460));
			place(_text, pixels(9), pixels(9), width - pixels(28), height - pixels(18));
			place(_bar.window(), width - pixels(15), pixels(8), pixels(11), height - pixels(16));
			SetWindowPos(_panel.window(), HWND_TOP, (client.right - width) / 2, (client.bottom - height) / 2,
				width, height, SWP_SHOWWINDOW | SWP_NOACTIVATE);
			focus(_text);
		}
		bool translate(MSG& message) {
			if (!visible() || message.hwnd != _text) return false;
			if (message.wParam == VK_ESCAPE) close(true);
			else { TranslateMessage(&message); DispatchMessageW(&message); }
			return true;
		}
	};
}

