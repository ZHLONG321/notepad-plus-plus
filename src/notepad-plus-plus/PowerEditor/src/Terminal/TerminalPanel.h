// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

// Included by TerminalPlugin.cpp after the terminal session and menu functions.
HWND bottomTerminalWindow{}, bottomTerminalStrip{}, bottomTerminalReturnFocus{};
bool bottomTerminalRegistered = false;

HWND panelWindow()
{
	return bottomTerminalWindow;
}

bool panelVisible()
{
	return bottomTerminalWindow && bottomTerminalRegistered;
}

bool panelContains(HWND window)
{
	return bottomTerminalWindow && window &&
		(window == bottomTerminalWindow || IsChild(bottomTerminalWindow,window));
}

bool panelFocused()
{
	return panelVisible() && panelContains(GetFocus());
}

bool panelMayFocus()
{
	return host && host->permitsFocus() && GetActiveWindow() == owner() &&
		GetForegroundWindow() == owner() && IsWindowEnabled(owner());
}

bool panelCanReturnFocus(HWND window)
{
	return window && IsChild(owner(),window) && !panelContains(window) &&
		IsWindowVisible(window) && IsWindowEnabled(window);
}

Pane* panelPane(const TabPtr& tab)
{
	return tab && !tab->panes.empty() ? tab->panes.front().get() : nullptr;
}

void hidePanelPane(const TabPtr& tab)
{
	if (auto* pane = panelPane(tab); pane && pane->window)
		SetWindowPos(pane->window,nullptr,0,0,0,0,
			SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW | SWP_DEFERERASE);
}

void layoutTerminalPanel()
{
	if (!bottomTerminalWindow || !bottomTerminalStrip) return;
	RECT area{};
	GetClientRect(bottomTerminalWindow,&area);
	RECT body = area;
	TabCtrl_AdjustRect(bottomTerminalStrip,FALSE,&body);
	const int header = std::clamp(body.top,0L,area.bottom);
	const UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_DEFERERASE;
	SetWindowPos(bottomTerminalStrip,nullptr,0,0,area.right,header,flags);
	if (auto* pane = panelPane(selectedPanelTab); pane && pane->window && panelVisible()) {
		const bool show = (GetWindowLongPtrW(pane->window,GWL_STYLE) & WS_VISIBLE) == 0;
		SetWindowPos(pane->window,nullptr,0,header,area.right,area.bottom-header,flags | (show ? SWP_SHOWWINDOW : 0));
	}
}

int panelTabIndex(const TabPtr& tab)
{
	const auto it = std::find(panelTabs.begin(),panelTabs.end(),tab);
	return it == panelTabs.end() ? -1 : static_cast<int>(it-panelTabs.begin());
}

TabPtr panelTabAt(int index)
{
	return index >= 0 && static_cast<size_t>(index) < panelTabs.size() ? panelTabs[index] : TabPtr{};
}

bool setPanelTabLabel(int index,const TabPtr& tab,bool insert)
{
	const auto& title = tab->saved.title;
	wstring label;
	label.reserve(title.size());
	// TabBarPlus removes the first ampersand from each run.
	for (size_t i = 0; i < title.size(); ++i) {
		if (title[i] == L'&' && (i == 0 || title[i-1] != L'&')) label += L'&';
		label += title[i];
	}
	TCITEMW item{};
	item.mask = TCIF_TEXT;
	item.pszText = label.data();
	if (insert) {
		item.mask |= TCIF_IMAGE;
		item.iImage = -1;
		return SendMessageW(bottomTerminalStrip,TCM_INSERTITEMW,index,reinterpret_cast<LPARAM>(&item)) == index;
	}
	return SendMessageW(bottomTerminalStrip,TCM_SETITEMW,index,reinterpret_cast<LPARAM>(&item)) != FALSE;
}

void hideTerminalPanelWindow()
{
	if (!panelVisible()) return;
	const HWND panel = bottomTerminalWindow;
	const bool restoreFocus = panelFocused();
	HWND previous = std::exchange(bottomTerminalReturnFocus,nullptr);
	bottomTerminalRegistered = false;
	hidePanelPane(selectedPanelTab);
	if (!SendMessageW(owner(),NPPM_SHOWBOTTOMPANEL,FALSE,reinterpret_cast<LPARAM>(panel)) && IsWindow(panel))
		ShowWindow(panel,SW_HIDE);
	if (restoreFocus && panelMayFocus()) {
		if (!panelCanReturnFocus(previous)) previous = currentEditor();
		if (panelCanReturnFocus(previous))
			SetFocus(previous);
		else if (panelContains(GetFocus()))
			SetFocus(nullptr);
	}
}

LRESULT CALLBACK terminalPanelProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR)
{
	switch (msg) {
	case WM_SIZE:
		layoutTerminalPanel();
		return 0;
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT paint{};
		HDC dc = BeginPaint(hwnd,&paint);
		const auto* pane = panelPane(selectedPanelTab);
		const COLORREF background = pane ? pane->appearance.background : GetSysColor(COLOR_BTNFACE);
		SetDCBrushColor(dc,background);
		FillRect(dc,&paint.rcPaint,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
		EndPaint(hwnd,&paint);
		return 0;
	}
	case WM_DRAWITEM: {
		const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
		if (item && item->CtlType == ODT_TAB && item->hwndItem && item->hwndItem == bottomTerminalStrip)
			return SendMessageW(bottomTerminalStrip,WM_DRAWITEM,wp,lp);
		break;
	}
	case NPPM_PANELTABCLOSE: {
		if (!panelVisible() || stopping || quitting || reinterpret_cast<HWND>(lp) != bottomTerminalStrip ||
			wp >= panelTabs.size())
			return FALSE;
		const auto tab = panelTabs[wp];
		command([&]{ panelClose(tab); });
		return TRUE;
	}
	case WM_NOTIFY: {
		const auto* notice = reinterpret_cast<const NMHDR*>(lp);
		if (notice && notice->hwndFrom == bottomTerminalStrip && notice->code == TCN_SELCHANGE)
			command([]{ panelSelect(panelTabAt(TabCtrl_GetCurSel(bottomTerminalStrip)),true); });
		break;
	}
	case NPPM_BOTTOMPANELKEY: {
		auto* key = reinterpret_cast<MSG*>(lp);
		const auto tab = selectedPanelTab;
		return key && tab && panelVisible() && panelContains(key->hwnd) && translateTab(*tab,*key);
	}
	case WM_NCDESTROY:
		if (hwnd == bottomTerminalWindow) {
			bottomTerminalWindow = nullptr;
			bottomTerminalRegistered = false;
			bottomTerminalReturnFocus = nullptr;
		}
		RemoveWindowSubclass(hwnd,terminalPanelProc,1);
		break;
	}
	return DefSubclassProc(hwnd,msg,wp,lp);
}

int hitPanelTab(HWND strip,POINT local)
{
	TCHITTESTINFO hit{};
	hit.pt = local;
	return TabCtrl_HitTest(strip,&hit);
}

void showPanelTabMenu(HWND strip,POINT local)
{
	const auto tab = panelTabAt(hitPanelTab(strip,local));
	if (!tab) {
		menu();
		return;
	}

	Popup popup;
	if (!popup.menu) return;
	constexpr UINT renameItem = 1, closeItem = 2, hideItem = 3, firstSlot = 4;
	const auto all = profiles().list();
	Popup destinations;
	if (destinations.menu) {
		populateDestinations(destinations.menu,all,[](size_t slot) { return firstSlot+static_cast<UINT>(slot); });
		if (AppendMenuW(popup.menu,MF_POPUP,reinterpret_cast<UINT_PTR>(destinations.menu),L"New Terminal from Profile...")) {
			destinations.menu = nullptr;
			AppendMenuW(popup.menu,MF_SEPARATOR,0,nullptr);
		}
	}
	Popup::append(popup.menu,renameItem,L"Rename Terminal...");
	Popup::append(popup.menu,closeItem,L"Close Terminal");
	AppendMenuW(popup.menu,MF_SEPARATOR,0,nullptr);
	Popup::append(popup.menu,hideItem,L"Hide Terminal Panel");
	ClientToScreen(strip,&local);
	const UINT picked = TrackPopupMenuEx(popup.menu,TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
		local.x,local.y,owner(),nullptr);
	if (stopping || quitting || bottomTerminalStrip != strip || !panelVisible()) return;
	if (picked >= firstSlot) {
		selectProfile(all,picked-firstSlot);
		return;
	}
	switch (picked) {
	case hideItem:
		panelHide();
		break;
	case renameItem:
		if (tab->inPanel) renameSession(tab);
		break;
	case closeItem:
		if (tab->inPanel) panelClose(tab);
		break;
	}
}

LRESULT CALLBACK terminalPanelStripProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR)
{
	const POINT point{static_cast<short>(LOWORD(lp)),static_cast<short>(HIWORD(lp))};
	switch (msg) {
	case WM_SETFOCUS:
		if (panelVisible() && selectedPanelTab) visitPanelSwitcherItem(*selectedPanelTab);
		break;
	case WM_RBUTTONDOWN:
		return 0;
	case WM_RBUTTONUP:
		command([&]{ showPanelTabMenu(hwnd,point); });
		return 0;
	case WM_CONTEXTMENU:
		if (lp == -1) {
			RECT item{};
			TabCtrl_GetItemRect(hwnd,TabCtrl_GetCurSel(hwnd),&item);
			command([&]{ showPanelTabMenu(hwnd,{(item.left+item.right)/2,(item.top+item.bottom)/2}); });
		} else {
			POINT local = point;
			ScreenToClient(hwnd,&local);
			command([&]{ showPanelTabMenu(hwnd,local); });
		}
		return 0;
	case WM_NCDESTROY:
		if (hwnd == bottomTerminalStrip) bottomTerminalStrip = nullptr;
		RemoveWindowSubclass(hwnd,terminalPanelStripProc,1);
		break;
	}
	return DefSubclassProc(hwnd,msg,wp,lp);
}

void createTerminalPanel()
{
	if (bottomTerminalWindow) return;
	const HWND panel = CreateWindowExW(WS_EX_CONTROLPARENT,L"STATIC",L"",WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
		0,0,0,0,owner(),nullptr,module,nullptr);
	if (!panel || !SetWindowSubclass(panel,terminalPanelProc,1,0)) {
		if (panel) DestroyWindow(panel);
		throw std::runtime_error("Cannot create the terminal panel.");
	}

	bottomTerminalWindow = panel;
	const auto strip = reinterpret_cast<HWND>(SendMessageW(owner(),NPPM_CREATEPANELTABBAR,0,
		reinterpret_cast<LPARAM>(panel)));
	if (!strip || GetParent(strip) != panel || !SetWindowSubclass(strip,terminalPanelStripProc,1,0)) {
		DestroyWindow(panel);
		throw std::runtime_error("Cannot create the terminal tab strip.");
	}

	bottomTerminalStrip = strip;
	for (size_t i = 0; i < panelTabs.size(); ++i) {
		if (!setPanelTabLabel(static_cast<int>(i),panelTabs[i],true)) {
			DestroyWindow(panel);
			throw std::runtime_error("Cannot add terminal sessions to the tab strip.");
		}
	}
	TabCtrl_SetCurSel(strip,panelTabIndex(selectedPanelTab));
}

void panelSelect(const TabPtr& requested,bool takeFocus)
{
	const auto tab = requested;
	const int index = panelTabIndex(tab);
	if (!tab || !tab->inPanel || index < 0 || stopping || quitting) return;

	createTerminalPanel();
	const HWND currentFocus = GetFocus();
	if ((takeFocus || !panelVisible()) && panelCanReturnFocus(currentFocus))
		bottomTerminalReturnFocus = currentFocus;

	const bool alreadyVisible = panelVisible();
	if (!alreadyVisible) {
		if (!SendMessageW(owner(),NPPM_SHOWBOTTOMPANEL,TRUE,reinterpret_cast<LPARAM>(bottomTerminalWindow))) {
			bottomTerminalReturnFocus = nullptr;
			throw std::runtime_error("Cannot show the terminal panel.");
		}
		bottomTerminalRegistered = true;
	}

	try {
		if (auto* pane = panelPane(tab))
			pane->applyAppearance();
		else {
			const HWND editor = currentEditor();
			if (!IsWindow(editor) || !tab->show(editor,bottomTerminalWindow))
				throw std::runtime_error("Cannot show the terminal session.");
		}
	} catch (...) {
		if (!alreadyVisible) hideTerminalPanelWindow();
		TabCtrl_SetCurSel(bottomTerminalStrip,panelTabIndex(selectedPanelTab));
		throw;
	}

	if (selectedPanelTab != tab)
		hidePanelPane(selectedPanelTab);
	selectedPanelTab = tab;
	if (takeFocus) visitPanelSwitcherItem(*tab);
	TabCtrl_SetCurSel(bottomTerminalStrip,index);
	layoutTerminalPanel();
	if (takeFocus && panelMayFocus()) {
		if (auto* pane = panelPane(tab); pane && IsWindowVisible(pane->window)) {
			if (GetFocus() == pane->window && pane->view)
				pane->view->focus();
			else
				SetFocus(pane->window);
		}
	}

	updateTerminalMenu();
	savePanelState();
}

void panelAdd(const TabPtr& tab,bool activate)
{
	if (!tab || panelTabIndex(tab) >= 0) return;
	if (!tab->switcherId) {
		const UINT_PTR id = lastPanelSwitcherId + 1;
		if (!id) throw std::overflow_error("No terminal switcher IDs are available.");
		tab->switcherId = lastPanelSwitcherId = id;
	}
	panelTabs.push_back(tab);
	const auto index = static_cast<int>(panelTabs.size()-1);
	if (bottomTerminalStrip && !setPanelTabLabel(index,tab,true)) {
		panelTabs.pop_back();
		throw std::runtime_error("Cannot add the terminal session to the tab strip.");
	}
	if (!selectedPanelTab)
		selectedPanelTab = tab;
	if (activate)
		panelSelect(tab,true);
}

void panelHide()
{
	hideTerminalPanelWindow();
	updateTerminalMenu();
	savePanelState();
}

void panelClose(const TabPtr& requested)
{
	const auto tab = requested;
	const int index = panelTabIndex(tab);
	if (index < 0) return;
	const bool wasSelected = selectedPanelTab == tab;
	const bool hadFocus = panelFocused();
	if (wasSelected) {
		if (panelTabs.size() == 1)
			hideTerminalPanelWindow();
		else {
			if (hadFocus && panelMayFocus())
				SetFocus(bottomTerminalStrip);
			hidePanelPane(tab);
		}
	}
	if (bottomTerminalStrip)
		TabCtrl_DeleteItem(bottomTerminalStrip,index);
	panelTabs.erase(panelTabs.begin()+index);

	if (wasSelected) {
		const int last = static_cast<int>(panelTabs.size())-1;
		selectedPanelTab = panelTabAt((std::min)(index,last));
	}
	if (bottomTerminalStrip)
		TabCtrl_SetCurSel(bottomTerminalStrip,panelTabIndex(selectedPanelTab));

	forgetPanelTab(tab);
	if (wasSelected && selectedPanelTab && panelVisible()) {
		try {
			panelSelect(selectedPanelTab,hadFocus);
			return;
		} catch (...) {
			updateTerminalMenu();
			savePanelState();
			throw;
		}
	}
	updateTerminalMenu();
	savePanelState();
}

void panelRename(const TabPtr& tab)
{
	const int index = panelTabIndex(tab);
	if (index < 0) return;
	if (bottomTerminalStrip)
		setPanelTabLabel(index,tab,false);
	savePanelState();
}

void panelShutdown()
{
	bottomTerminalRegistered = false;
	bottomTerminalReturnFocus = nullptr;
	selectedPanelTab.reset();
	auto closing = std::move(panelTabs);
	panelTabs.clear();
	for (const auto& tab : closing)
		forgetPanelTab(tab);
	if (bottomTerminalWindow)
		DestroyWindow(bottomTerminalWindow);
}
