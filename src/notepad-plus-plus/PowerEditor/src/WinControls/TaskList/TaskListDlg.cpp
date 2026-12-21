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



#include <algorithm>
#include "TaskListDlg.h"
#include "Parameters.h"
#include "resource.h"

int TaskListDlg::_instanceCount = 0;

namespace
{
	constexpr UINT firstPaintFlags = RDW_INVALIDATE | RDW_FRAME | RDW_ERASE | RDW_UPDATENOW | RDW_ALLCHILDREN;

	void useRegularWindow(HWND hwnd)
	{
		const LONG_PTR style = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
		::SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
		::SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
			SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
		if (::IsWindowVisible(hwnd))
			::RedrawWindow(hwnd, nullptr, nullptr, firstPaintFlags);
	}

	HBRUSH backgroundBrush(HDC dc)
	{
		::SetDCBrushColor(dc, TaskList::backgroundColor());
		return static_cast<HBRUSH>(::GetStockObject(DC_BRUSH));
	}
}

LRESULT CALLBACK hookProc(int nCode, WPARAM wParam, LPARAM lParam)
{
	if ((nCode >= 0) && (wParam == WM_RBUTTONUP))
    {
		::PostMessage(hWndServer, WM_RBUTTONUP, 0, 0);
    }
	else if ((nCode >= 0) && (wParam == WM_MOUSEWHEEL) && windowsVersion >= WV_WIN10)
	{
		MSLLHOOKSTRUCT* pMD = (MSLLHOOKSTRUCT*)lParam;
		RECT rCtrl;
		GetWindowRect(hWndServer, &rCtrl);
		//to avoid duplicate messages, only send this message to the list control if it comes from outside the control window. if the message occurs whilst the mouse is inside the control, the control will have receive the mouse wheel message itself
		if (false == PtInRect(&rCtrl, pMD->pt))
		{
			::PostMessage(hWndServer, WM_MOUSEWHEEL, (WPARAM)pMD->mouseData, MAKELPARAM(pMD->pt.x, pMD->pt.y));
		}
	}

	return ::CallNextHookEx(hook, nCode, wParam, lParam);
}

 int TaskListDlg::doDialog(bool isRTL) 
 {
	if (isRTL)
	{
		DLGTEMPLATE *pMyDlgTemplate = NULL;
		HGLOBAL hMyDlgTemplate = makeRTLResource(IDD_TASKLIST_DLG, &pMyDlgTemplate);
		int result = static_cast<int32_t>(::DialogBoxIndirectParam(_hInst, pMyDlgTemplate, _hParent, dlgProc, reinterpret_cast<LPARAM>(this)));
		::GlobalFree(hMyDlgTemplate);
		return result;
	}
	return static_cast<int32_t>(::DialogBoxParam(_hInst, MAKEINTRESOURCE(IDD_TASKLIST_DLG), _hParent, dlgProc, reinterpret_cast<LPARAM>(this)));
}

INT_PTR CALLBACK TaskListDlg::run_dlgProc(UINT Message, WPARAM wParam, LPARAM lParam)
{
	switch (Message)
	{
		case WM_INITDIALOG :
		{
			const int count = static_cast<int>(_taskListInfo._tlfsLst.size());
			if (count < 2)
			{
				::EndDialog(_hSelf, -1);
				return FALSE;
			}

			_firstPaintPending = ::SetLayeredWindowAttributes(_hSelf, 0, 0, LWA_ALPHA) != FALSE;
			if (!_firstPaintPending)
				useRegularWindow(_hSelf);

			const int current = (std::max)(0, (std::min)(_taskListInfo._currentIndex, count - 1));
			const int selected = (current + (_initDir == dirDown ? 1 : -1) + count) % count;
			_taskList.init(_hInst, _hSelf, _hImalist, count, selected);
			_taskList.setFont(TEXT("Verdana"), NppParameters::getInstance()._dpiManager.scaleY(14));

			const HWND list = _taskList.getHSelf();
			int labelWidth = 0;
			if (const HDC dc = ::GetDC(list))
			{
				const auto font = _taskList.GetFontSelected();
				const auto oldFont = font ? ::SelectObject(dc, font) : nullptr;
				for (const auto& item : _taskListInfo._tlfsLst)
				{
					SIZE size{};
					if (::GetTextExtentPoint32(dc, item._fn.c_str(), static_cast<int>(item._fn.size()), &size))
						labelWidth = (std::max)(labelWidth, static_cast<int>(size.cx));
				}
				if (oldFont)
					::SelectObject(dc, oldFont);
				::ReleaseDC(list, dc);
			}
			_rc = _taskList.adjustSize(labelWidth);

			RECT parent{};
			::GetClientRect(_hParent, &parent);
			POINT center{parent.right / 2, parent.bottom / 2};
			::ClientToScreen(_hParent, &center);
			::SetWindowPos(_hSelf, nullptr, center.x - _rc.right / 2, center.y - _rc.bottom / 2,
				_rc.right, _rc.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
			::SetWindowPos(list, nullptr, 0, 0, 0, 0,
				SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
			::SetFocus(list);
			hWndServer = _hSelf;
			windowsVersion = NppParameters::getInstance().getWinVersion();

#ifndef WH_MOUSE_LL
#define WH_MOUSE_LL 14
#endif
			_hHooker = ::SetWindowsHookEx(WH_MOUSE_LL, hookProc, _hInst, 0);
			hook = _hHooker;
			return FALSE;
		}

		case WM_WINDOWPOSCHANGED:
		{
			const auto* position = reinterpret_cast<const WINDOWPOS*>(lParam);
			if (_firstPaintPending && (position->flags & SWP_SHOWWINDOW) && ::IsWindowVisible(_hSelf))
			{
				_firstPaintPending = false;
				const HWND shown = _hSelf;
				// Let Win32 paint the dialog and list into the layered surface before revealing it.
				::RedrawWindow(shown, nullptr, nullptr, firstPaintFlags);
				if (::IsWindow(shown) && !::SetLayeredWindowAttributes(shown, 0, 255, LWA_ALPHA))
					useRegularWindow(shown);
			}
			return FALSE;
		}

		case WM_CTLCOLORDLG:
			return reinterpret_cast<INT_PTR>(backgroundBrush(reinterpret_cast<HDC>(wParam)));

		case WM_ERASEBKGND:
		{
			RECT client{};
			::GetClientRect(_hSelf, &client);
			const auto dc = reinterpret_cast<HDC>(wParam);
			::FillRect(dc, &client, backgroundBrush(dc));
			return TRUE;
		}

		case WM_CLOSE:
			::EndDialog(_hSelf, -1);
			return TRUE;

		case WM_DESTROY:
			if (_hHooker)
				::UnhookWindowsHookEx(_hHooker);
			hook = nullptr;
			hWndServer = nullptr;
			_taskList.destroy();
			return TRUE;

		case WM_RBUTTONUP:
		{
			::SendMessage(_hSelf, WM_COMMAND, ID_PICKEDUP, _taskList.getCurrentIndex());
			return TRUE;
		}
		
		case WM_MOUSEWHEEL:
		{
			::SendMessage(_taskList.getHSelf(), WM_MOUSEWHEEL, wParam, lParam);
			return TRUE;
		}

		case WM_DRAWITEM :
		{
			drawItem((DRAWITEMSTRUCT *)lParam);
			return TRUE;
		}

		case WM_NOTIFY:
		{
			switch (((LPNMHDR)lParam)->code)
			{
				case LVN_GETDISPINFO:
				{
					LV_ITEM &lvItem = reinterpret_cast<LV_DISPINFO*>(reinterpret_cast<LV_DISPINFO FAR *>(lParam))->item;

					if (lvItem.iItem < 0 || static_cast<size_t>(lvItem.iItem) >= _taskListInfo._tlfsLst.size())
						return FALSE;
					const auto& item = _taskListInfo._tlfsLst[lvItem.iItem];
					if (lvItem.mask & LVIF_TEXT)
						lvItem.pszText = const_cast<TCHAR*>(item._fn.c_str());
					if (lvItem.mask & LVIF_IMAGE)
						lvItem.iImage = item._status < 0 ? I_IMAGENONE : item._status;

					return TRUE;
				}
		
				case NM_CLICK :
				case NM_RCLICK :
				{
					::SendMessage(_hSelf, WM_COMMAND, ID_PICKEDUP, _taskList.updateCurrentIndex());
					return TRUE;
				}

				default:
					break;
			}
			break;
		}

		case WM_COMMAND : 
		{
			switch (wParam)
			{
				case ID_PICKEDUP:
					if (lParam >= 0 && static_cast<size_t>(lParam) < _taskListInfo._tlfsLst.size())
						::EndDialog(_hSelf, lParam);
					return TRUE;

				case IDCANCEL:
					::EndDialog(_hSelf, -1);
					return TRUE;

				default:
					return FALSE;
			}
		}

		default :
			return FALSE;
	}

	return FALSE;
}

void TaskListDlg::drawItem(LPDRAWITEMSTRUCT draw)
{
	const auto index = static_cast<size_t>(draw->itemID);
	if (index >= _taskListInfo._tlfsLst.size())
		return;

	const auto& item = _taskListInfo._tlfsLst[index];
	RECT row = draw->rcItem;
	const HDC dc = draw->hDC;
	const int savedDC = ::SaveDC(dc);
	const bool dark = NppDarkMode::isEnabled();
	const bool selected = (draw->itemState & ODS_SELECTED) != 0;
	HBRUSH brush = backgroundBrush(dc);
	if (selected)
		brush = dark ? NppDarkMode::getSofterBackgroundBrush() : ::GetSysColorBrush(COLOR_HIGHLIGHT);
	::FillRect(dc, &row, brush);

	if (index > 0 && item._iView != _taskListInfo._tlfsLst[index - 1]._iView)
	{
		::SelectObject(dc, dark ? NppDarkMode::getEdgePen() : ::GetStockObject(DC_PEN));
		if (!dark)
			::SetDCPenColor(dc, ::GetSysColor(COLOR_3DSHADOW));
		::MoveToEx(dc, row.left, row.top, nullptr);
		::LineTo(dc, row.right, row.top);
	}

	const int space = ListView_GetStringWidth(_taskList.getHSelf(), TEXT(" "));
	const HIMAGELIST images = _taskList.getImgLst();
	int imageWidth = 0, imageHeight = 0;
	if (::ImageList_GetIconSize(images, &imageWidth, &imageHeight))
	{
		if (item._status >= 0 && item._status < ::ImageList_GetImageCount(images))
			::ImageList_Draw(images, item._status, dc, row.left + space,
				row.top + (row.bottom - row.top - imageHeight + 1) / 2,
				selected ? ILD_TRANSPARENT : ILD_SELECTED);
	}
	row.left += imageWidth + space * 3;

	if (selected && _taskList.GetFontSelected())
		::SelectObject(dc, _taskList.GetFontSelected());
	::SetBkMode(dc, TRANSPARENT);
	::SetTextColor(dc, dark ? (selected ? NppDarkMode::getTextColor() : NppDarkMode::getDarkerTextColor())
		: (selected ? ::GetSysColor(COLOR_HIGHLIGHTTEXT) : darkGrey));
	::DrawText(dc, item._fn.c_str(), static_cast<int>(item._fn.size()), &row,
		DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
	if (savedDC)
		::RestoreDC(dc, savedDC);
}
