// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitAppearance.h"
#include <utility>

namespace GitWorkspace
{
	enum class Icon
	{
		None, Folder, Document, TextFile, CodeFile, DataFile, ImageFile, Branch, Worktree, Commit, Tag,
		CurrentBranch, CurrentFavorite, Favorite, FavoriteOutline, Person, Refresh, Rollback, Shelve,
		ExpandAll, CollapseAll, Settings, Group, Diff, Split, Unified, Preview, Search, CherryPick, History,
		Fetch, Push, Update, Compare, Resolve, Add, Remove, Down, Right, Up, Left, Check, Close, ArrowUp,
		ArrowDown, ArrowLeft, ArrowRight, Forward, Backward, Fold, Whitespace, Regex, MatchCase, Clear,
		Prune, Lock, Unlock, Vcs, Edit, DiffLock, ApplyLeft, ApplyBoth, ApplyRight, GutterEmpty,
		GutterPartial, GutterChecked, GutterAppendRight, GutterAppendLeft, C, Header, CS, Java, Js, Ts, Html,
		Css, Xml, Yaml, Toml, Markdown, Csv, Config, Sql, Shell, GitIgnore, Rst, Archive, Patch, Binary,
		PythonFile, KotlinFile, TreeEmpty, TreePartial, TreeChecked, BranchOpen, LogPreview,
		Count
	};

	// A filename or a translated caption is always text, even when it is a single character.
	struct Caption {
		std::wstring text;
		Icon leading = Icon::None;
		Icon trailing = Icon::None;

		Caption() = default;
		Caption(const wchar_t* value) : text(value) {}
		Caption(std::wstring value, Icon end = Icon::None) : text(std::move(value)), trailing(end) {}
		Caption(Icon start, std::wstring value = {}, Icon end = Icon::None)
			: text(std::move(value)), leading(start), trailing(end) {}
	};

	inline Caption marked(const std::wstring& text, bool on) { return {on ? Icon::Check : Icon::None, text}; }

	void drawIcon(HDC dc, const RECT& box, Icon icon, COLORREF tint = CLR_INVALID);
	void drawCheckBox(HDC dc, int x, int center, int state, bool gutter = false);
	void roundedFill(HDC dc, const RECT& rect, COLORREF color, int radius);
	void defineSelectionMarkers(HWND editor);
	void graphEdge(HDC dc, COLORREF color, int x1, int y1, int x2, int y2, bool dotted, bool outline);
	void graphNode(HDC dc, COLORREF color, int x, int y, bool outline);
	void changeBand(HDC dc, int left, int right, int a, int b, int c, int d, COLORREF color);
}
