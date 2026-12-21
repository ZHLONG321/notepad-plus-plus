// This file is part of Notepad++ project
// Copyright (C)2021 Don HO <don.h@free.fr>

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// at your option any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include <stdexcept>
#include "TaskList.h"
#include "TaskListDlg_rc.h"
#include "colors.h"
#include "ImageListSet.h"
#include "Parameters.h"

void TaskList::init(HINSTANCE hInst, HWND parent, HIMAGELIST hImaLst, int nbItem, int index2set)
{
	Window::init(hInst, parent);

	_currentIndex = index2set;

    INITCOMMONCONTROLSEX icex;
    
    // Ensure that the common control DLL is loaded. 
    icex.dwSize = sizeof(INITCOMMONCONTROLSEX);
    icex.dwICC  = ICC_LISTVIEW_CLASSES;
    InitCommonControlsEx(&icex);

	_nbItem = nbItem;
    
    // Create the list-view window in report view with label editing enabled.
	int listViewStyles = LVS_REPORT | LVS_OWNERDATA | LVS_NOCOLUMNHEADER | LVS_NOSORTHEADER\
						| /*LVS_NOSCROLL |*/ LVS_SINGLESEL | LVS_AUTOARRANGE | LVS_OWNERDRAWFIXED\
						| LVS_SHAREIMAGELISTS/* | WS_BORDER*/;

	_hSelf = ::CreateWindow(WC_LISTVIEW, 
                                TEXT(""), 
                                WS_CHILD | listViewStyles,
                                0,
                                0, 
                                0,
                                0,
                                _hParent, 
                                NULL, 
                                hInst,
                                NULL);
	if (!_hSelf)
	{
		throw std::runtime_error("TaskList::init : CreateWindowEx() function return null");
	}

	::SetWindowLongPtr(_hSelf, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
	_defaultProc = reinterpret_cast<WNDPROC>(::SetWindowLongPtr(_hSelf, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(staticProc)));

	DWORD exStyle = ListView_GetExtendedListViewStyle(_hSelf);
	exStyle |= LVS_EX_FULLROWSELECT | LVS_EX_BORDERSELECT | LVS_EX_DOUBLEBUFFER;
	ListView_SetExtendedListViewStyle(_hSelf, exStyle);


	LVCOLUMN lvColumn;
	lvColumn.mask = LVCF_WIDTH;

	lvColumn.cx = 500;

	ListView_InsertColumn(_hSelf, 0, &lvColumn);

	ListView_SetItemCountEx(_hSelf, _nbItem, LVSICF_NOSCROLL);
	ListView_SetImageList(_hSelf, hImaLst, LVSIL_SMALL);

	ListView_SetItemState(_hSelf, _currentIndex, LVIS_SELECTED|LVIS_FOCUSED, LVIS_SELECTED|LVIS_FOCUSED);
	NppDarkMode::setDarkListView(_hSelf);
	ListView_SetBkColor(_hSelf, backgroundColor());
	ListView_SetTextBkColor(_hSelf, CLR_NONE);
}

COLORREF TaskList::backgroundColor()
{
	return NppDarkMode::isEnabled() ? NppDarkMode::getBackgroundColor() : lightYellow;
}

void TaskList::destroy()
{
	if (_hSelf)
		::DestroyWindow(_hSelf);
	_hSelf = nullptr;
	if (_hFont)
		::DeleteObject(_hFont);
	if (_hFontSelected)
		::DeleteObject(_hFontSelected);
}

RECT TaskList::adjustSize(int labelWidth)
{
	RECT row{};
	ListView_GetItemRect(_hSelf, 0, &row, LVIR_BOUNDS);
	int imageWidth = 0, imageHeight = 0;
	::ImageList_GetIconSize(getImgLst(), &imageWidth, &imageHeight);
	const int spaceWidth = ListView_GetStringWidth(_hSelf, TEXT(" "));
	const int leftMargin = ::GetSystemMetrics(SM_CXFRAME) * 2 + spaceWidth * 4;

	_rc = { 0, 0, labelWidth + imageWidth + leftMargin, _nbItem * (row.bottom - row.top) };
	ListView_SetColumnWidth(_hSelf, 0, _rc.right);

	//if the tasklist exceeds the height of the display, leave some space at the bottom
	if (_rc.bottom > ::GetSystemMetrics(SM_CYSCREEN) - 120)
	{
		_rc.bottom = ::GetSystemMetrics(SM_CYSCREEN) - 120;
	}
	reSizeTo(_rc);

	ListView_EnsureVisible(_hSelf, _currentIndex, FALSE);

	// Task List's border is 1px smaller than ::GetSystemMetrics(SM_CYFRAME) returns
	_rc.bottom += (::GetSystemMetrics(SM_CYFRAME) - 1) * 2;
	return _rc;
}

void TaskList::setFont(const TCHAR *fontName, int fontSize)
{
	if (_hFont)
		::DeleteObject(_hFont);
	if (_hFontSelected)
		::DeleteObject(_hFontSelected);

	_hFont = ::CreateFont(fontSize, 0, 0, 0,
		                   FW_NORMAL,
			               0, 0, 0, 0,
			               0, 0, 0, 0,
				           fontName);

	_hFontSelected = ::CreateFont(fontSize, 0, 0, 0,
		                   FW_BOLD,
			               0, 0, 0, 0,
			               0, 0, 0, 0,
				           fontName);

	if (_hFont)
		::SendMessage(_hSelf, WM_SETFONT, reinterpret_cast<WPARAM>(_hFont), 0);
}

int TaskList::updateCurrentIndex()
{
	const int selected = ListView_GetNextItem(_hSelf, -1, LVNI_SELECTED);
	if (selected >= 0)
		_currentIndex = selected;
	return _currentIndex;
}

void TaskList::moveSelection(int step)
{
	if (_nbItem < 2)
		return;

	const int selected = (_currentIndex + step + _nbItem) % _nbItem;
	constexpr UINT state = LVIS_SELECTED | LVIS_FOCUSED;
	ListView_SetItemState(_hSelf, _currentIndex, 0, state);
	ListView_SetItemState(_hSelf, selected, state, state);
	_currentIndex = selected;
	ListView_EnsureVisible(_hSelf, selected, FALSE);
}

LRESULT TaskList::runProc(HWND hwnd, UINT Message, WPARAM wParam, LPARAM lParam)
{
	switch (Message)
	{
		case WM_KEYUP:
			if (wParam == VK_CONTROL)
				::SendMessage(_hParent, WM_COMMAND, ID_PICKEDUP, _currentIndex);
			return TRUE;

		case WM_MOUSEWHEEL:
		{
			const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
			if (delta)
				moveSelection(delta > 0 ? -1 : 1);
			return TRUE;
		}

		case WM_KEYDOWN:
			if (wParam == VK_ESCAPE)
				::SendMessage(_hParent, WM_COMMAND, IDCANCEL, 0);
			else if (::GetKeyState(VK_CONTROL) < 0)
			{
				if (wParam == VK_TAB)
					moveSelection(::GetKeyState(VK_SHIFT) < 0 ? -1 : 1);
				else if (wParam == VK_UP || wParam == VK_DOWN)
					moveSelection(wParam == VK_UP ? -1 : 1);
			}
			return TRUE;

		case WM_GETDLGCODE:
			return DLGC_WANTALLKEYS;

		default:
			return ::CallWindowProc(_defaultProc, hwnd, Message, wParam, lParam);
	}
}
