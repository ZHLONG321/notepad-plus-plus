// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include <windows.h>
#include <commctrl.h>
#include <algorithm>
#include <climits>
#include <memory>
#include <stdexcept>
#include <utility>
#include "MISC/PluginsManager/DocumentPageApi.h"
#include "MISC/PluginsManager/PluginInterface.h"
#include "menuCmdID.h"
#include "Profiles.h"
#include "Pty.h"
#include "TerminalView.h"
#include "TerminalAppearance.h"
#include "Diagnostics.h"

namespace
{
using namespace terminal;
using std::wstring;

NppData npp{};
HINSTANCE module{};
const DocumentPageApi* host{};
constexpr wchar_t pageType[] = L"terminal";
constexpr wchar_t shortcutsGroup[] = L"Terminal";
constexpr UINT outputMessage = WM_APP + 1, createViewMessage = WM_APP + 2, actionMessage = WM_APP + 3;
constexpr UINT terminalExitMessage = WM_APP + 4;
constexpr UINT_PTR closeRetryTimer = 1;
constexpr int renameDialog = 4001, nameEdit = 4002;
bool stopping = false, quitting = false;
const DocumentPageProvider& provider();

HWND owner() { return npp._nppHandle; }

bool documentView(DocumentViewRequest& request)
{
	return SendMessageW(owner(),NPPM_DOCUMENTVIEW,DOCUMENT_PAGE_API_VERSION,
		reinterpret_cast<LPARAM>(&request)) != FALSE;
}

HWND legacyEditor(int view)
{
	return view == SUB_VIEW ? npp._scintillaSecondHandle : npp._scintillaMainHandle;
}

DocumentViewRequest currentDocumentView()
{
	DocumentViewRequest request{DocumentViewOp::Current};
	if (!documentView(request)) {
		int side = MAIN_VIEW;
		SendMessageW(owner(),NPPM_GETCURRENTSCINTILLA,0,reinterpret_cast<LPARAM>(&side));
		request.view = side == SUB_VIEW ? SUB_VIEW : MAIN_VIEW;
		request.editor = legacyEditor(request.view);
	}
	return request;
}

HWND currentEditor() { return currentDocumentView().editor; }
int currentView() { return currentDocumentView().view; }

HWND otherEditor()
{
	DocumentViewRequest request{DocumentViewOp::Other};
	if (documentView(request)) return request.editor;
	return legacyEditor(currentView() == MAIN_VIEW ? SUB_VIEW : MAIN_VIEW);
}

Profiles profiles();

// Load once on the first terminal and again only when settings are saved.
// Keep the editor face dynamic for users who choose the inherited font.
TerminalViewSettings& terminalSettings()
{
	static TerminalViewSettings settings = profiles().viewSettings();
	return settings;
}

wstring editorFace(HWND editor)
{
	const auto length = SendMessageW(editor,SCI_STYLEGETFONT,STYLE_DEFAULT,0);
	if (length<=0) return {};
	std::string utf8(static_cast<size_t>(length)+1, '\0');
	SendMessageW(editor,SCI_STYLEGETFONT,STYLE_DEFAULT,reinterpret_cast<LPARAM>(utf8.data()));
	wstring face(static_cast<size_t>(length), L'\0');
	const auto count = MultiByteToWideChar(CP_UTF8,0,utf8.data(),static_cast<int>(length),
		face.data(),static_cast<int>(face.size()));
	face.resize(count);
	return face;
}

TerminalAppearance editorAppearance(HWND editor)
{
	// A bottom session can outlive the document group it was opened from.
	if (!IsWindow(editor)) editor = currentEditor();
	const auto& font = terminalSettings().font;
	const bool inherit = font.font.empty();
	BYTE quality = DEFAULT_QUALITY;
	switch (SendMessageW(editor,SCI_GETFONTQUALITY,0,0)) {
	case SC_EFF_QUALITY_NON_ANTIALIASED: quality = NONANTIALIASED_QUALITY; break;
	case SC_EFF_QUALITY_ANTIALIASED: quality = ANTIALIASED_QUALITY; break;
	case SC_EFF_QUALITY_LCD_OPTIMIZED: quality = CLEARTYPE_QUALITY; break;
	}
	return {host->darkMode()!=FALSE,inherit ? editorFace(editor) : font.font,font.size100,
		static_cast<COLORREF>(SendMessageW(owner(),NPPM_GETEDITORDEFAULTFOREGROUNDCOLOR,0,0)),
		static_cast<COLORREF>(SendMessageW(owner(),NPPM_GETEDITORDEFAULTBACKGROUNDCOLOR,0,0)),
		quality,inherit && SendMessageW(editor,SCI_STYLEGETBOLD,STYLE_DEFAULT,0)!=0,
		inherit && SendMessageW(editor,SCI_STYLEGETITALIC,STYLE_DEFAULT,0)!=0,
		font.fallback,font.fallback2,font.ligatures,font.lineSpacing100,font.columnSpacing100};
}

const wstring& configPath()
{
	static const wstring path = [] {
		const auto length = SendMessageW(owner(), NPPM_GETPLUGINSCONFIGDIR, 0, 0);
		if (length <= 0) throw std::runtime_error("No plugin configuration directory.");
		wstring result(static_cast<size_t>(length) + 1, L'\0');
		if (!SendMessageW(owner(), NPPM_GETPLUGINSCONFIGDIR, result.size(), reinterpret_cast<LPARAM>(result.data())))
			throw std::runtime_error("Cannot resolve the plugin configuration directory.");
		result.resize(length);
		return result;
	}();
	return path;
}

Profiles profiles() { return Profiles(module, configPath()); }

template<class F> void command(F action)
{
	if (stopping) return;
	if (!host) {
		MessageBoxW(owner(), L"Terminal requires the Notepad++ document page API.", L"Terminal", MB_ICONERROR);
		return;
	}
	try { action(); }
	catch (const std::exception& ex) { MessageBoxA(owner(), ex.what(), "Terminal", MB_ICONERROR); }
}

struct Tab;
using TabPtr = std::shared_ptr<Tab>;
std::vector<std::weak_ptr<Tab>> tabs;
std::vector<TabPtr> panelTabs;
TabPtr selectedPanelTab;
void panelAdd(const TabPtr& tab,bool activate);
void panelSelect(const TabPtr& tab,bool takeFocus=true);
void panelClose(const TabPtr& tab);
void panelRename(const TabPtr& tab);
void panelHide();
void panelShutdown();
bool panelVisible();
bool panelFocused();
HWND panelWindow();
void togglePanel();
void savePanelState();
void restorePanelState();
void updateTerminalMenu();

struct VisitedPage
{
	void* buffer;
	int view;
};
std::vector<VisitedPage> recentPages;
bool changingTerminalPage = false;

struct TerminalPageChange
{
	bool previous = std::exchange(changingTerminalPage,true);
	~TerminalPageChange() { changingTerminalPage = previous; }
};

struct Saved
{
	wstring profile, title, directory;
	static constexpr wchar_t directoryIdentity[] = L"|1|";

	wstring identity() const
	{
		if (directory.empty()) return profile + L"|" + title;
		return directoryIdentity + std::to_wstring(directory.size()) + L"|" + directory + profile + L"|" + title;
	}

	static Saved parse(const wstring& identity)
	{
		wstring directory;
		size_t profileStart = 0;
		constexpr size_t prefixSize = std::size(directoryIdentity) - 1;
		if (identity.compare(0,prefixSize,directoryIdentity)==0) {
			const auto lengthEnd = identity.find(L'|',prefixSize);
			if (lengthEnd == wstring::npos || lengthEnd == prefixSize) return {};
			const auto directoryStart = lengthEnd + 1;
			const auto remaining = identity.size() - directoryStart;
			size_t length = 0;
			for (size_t i=prefixSize; i<lengthEnd; ++i) {
				const auto ch = identity[i];
				if (ch<L'0' || ch>L'9') return {};
				const auto digit = static_cast<size_t>(ch - L'0');
				if (length > remaining/10 || (length == remaining/10 && digit > remaining%10)) return {};
				length = length*10 + digit;
			}
			if (!length || length >= remaining) return {};
			directory = identity.substr(directoryStart,length);
			profileStart = directoryStart + length;
		}

		const auto pos = identity.find(L'|',profileStart);
		if (pos == wstring::npos || pos == profileStart || pos + 1 >= identity.size()) return {};
		return {identity.substr(profileStart,pos-profileStart), identity.substr(pos + 1), std::move(directory)};
	}
};

// A session owns the process. Each group displaying it owns a terminal pane.
struct Pane
{
	std::weak_ptr<Tab> tab;
	HWND editor{}, window{};
	TerminalAppearance appearance{};
	std::unique_ptr<TerminalView> view;
	void applyAppearance()
	{
		appearance = editorAppearance(editor);
		if (view) view->theme(appearance);
		if (window) InvalidateRect(window,nullptr,FALSE);
	}
	std::shared_ptr<PaneDiagnosticCounters> diagnostics;
	bool ready = false, writing = false, resolving = true;
	int cols = 80, rows = 24;

	~Pane()
	{
		if (diagnostics) diagnostics->present.set(0);
		view.reset();
		if (window) DestroyWindow(window);
	}
	void updateDiagnosticGroup(bool inPanel)
	{
		if (!diagnostics) return;
		if (inPanel) {
			diagnostics->group.set(diagnosticBottomPanel);
			return;
		}
		if (editor == npp._scintillaMainHandle) {
			diagnostics->group.set(MAIN_VIEW);
			return;
		}
		if (editor == npp._scintillaSecondHandle) {
			diagnostics->group.set(SUB_VIEW);
			return;
		}
		DocumentViewRequest request{DocumentViewOp::NextGroup};
		request.view = SUB_VIEW;
		while (documentView(request)) {
			if (request.editor == editor) {
				diagnostics->group.set(request.view);
				return;
			}
		}
		diagnostics->group.set(diagnosticUnknownGroup);
	}
	void layout()
	{
		if (!view) return;
		RECT rect{};
		GetClientRect(window,&rect);
		SetWindowPos(view->window(),nullptr,0,0,rect.right,rect.bottom,
			SWP_NOZORDER | SWP_NOACTIVATE | SWP_DEFERERASE);
	}
	void initialize();
	static LRESULT CALLBACK proc(HWND,UINT,WPARAM,LPARAM,UINT_PTR,DWORD_PTR);
};

struct Tab : std::enable_shared_from_this<Tab>
{
	Saved saved;
	std::optional<Profile> profile;
	void* buffer{};
	TabPtr* token{};
	bool inPanel = false;
	UINT_PTR switcherId = 0;
	UINT64 switcherVisit = 0;
	bool live() const { return token || inPanel; }
	HWND receiver{};
	std::shared_ptr<Diagnostics> diagnostics;
	std::unique_ptr<Pty> pty;
	std::vector<std::unique_ptr<Pane>> panes;
	bool closeScheduled = false, closeSent = false;

	~Tab() { shutdown(); }
	void shutdown()
	{
		pty.reset();
		panes.clear();
		if (receiver) DestroyWindow(std::exchange(receiver,nullptr));
	}

	Pane* find(HWND editor) const
	{
		for (auto& pane : panes) if (pane->editor == editor) return pane.get();
		return nullptr;
	}
	bool contains(HWND editor,HWND target) const
	{
		auto pane = find(editor);
		return pane && target && (pane->window == target || IsChild(pane->window,target));
	}
	void pump()
	{
		if (!pty || panes.empty() || stopping) return;
		bool ready = false;
		for (auto& pane : panes) {
			if (pane->writing) return;
			ready |= pane->ready;
		}
		if (!ready) return;
		const auto bytes = pty->takeOutput();
		if (bytes.empty()) {
			if (!quitting && !closeScheduled && !closeSent && canAutoClose())
				closeScheduled = PostMessageW(receiver,terminalExitMessage,0,0) != FALSE;
			return;
		}
		for (auto& pane : panes) if (pane->ready) {
			pane->writing = true;
			pane->view->write(bytes);
		}
	}
	bool canAutoClose() const
	{
		return live() && pty && profile && profile->closeOnExit && pty->normalExitAndDrained();
	}

	void closeExited(bool fromTimer)
	{
		if (!closeScheduled || closeSent || quitting || !canAutoClose()) {
			if (fromTimer) KillTimer(receiver,closeRetryTimer);
			closeScheduled = false;
			return;
		}
		if (!IsWindowEnabled(owner())) {
			if (!fromTimer)
				closeScheduled = SetTimer(receiver,closeRetryTimer,100,nullptr) != 0;
			return;
		}
		if (fromTimer) KillTimer(receiver,closeRetryTimer);
		closeScheduled = false;
		closeSent = true;
		if (inPanel) {
			panelClose(shared_from_this());
			return;
		}
		const PageCloseRequest request{&provider(),token};
		SendMessageW(owner(),NPPM_CLOSEDOCUMENTPAGE,DOCUMENT_PAGE_CLOSE_VERSION,reinterpret_cast<LPARAM>(&request));
	}

	void start(Pane& pane)
	{
		if (!pty && profile) {
			pty = std::make_unique<Pty>();
			std::shared_ptr<PtyDiagnosticCounters> ptyDiagnostics;
			if (diagnostics) ptyDiagnostics = std::shared_ptr<PtyDiagnosticCounters>(diagnostics,&diagnostics->pty);
			pty->start(receiver,outputMessage,profile->command,profile->directory,profile->environment,
				pane.cols,pane.rows,std::move(ptyDiagnostics));
		}
		pump();
	}

	static LRESULT CALLBACK dispatch(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR data);
	HWND show(HWND editor, HWND parent)
	{
		if (stopping) return nullptr;
		if (!receiver) {
			receiver = CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,module,nullptr);
			if (!receiver || !SetWindowSubclass(receiver,dispatch,1,reinterpret_cast<DWORD_PTR>(this)))
				throw std::runtime_error("Cannot create the terminal notification window.");
			diagnostics = createDiagnostics(receiver,owner());
			if (diagnostics && profile) diagnostics->ssh.set(profile->ssh);
		}
		auto pane = find(editor);
		if (!pane) {
			auto item = std::make_unique<Pane>();
			item->editor = editor;
			item->applyAppearance();
			item->tab = shared_from_this();
			item->window = CreateWindowExW(WS_EX_CONTROLPARENT,L"STATIC",L"",WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
				0,0,0,0,parent,nullptr,module,nullptr);
			if (!item->window || !SetWindowSubclass(item->window,Pane::proc,1,reinterpret_cast<DWORD_PTR>(item.get())))
				throw std::runtime_error("Cannot create the terminal pane.");
			pane = item.get();
			panes.push_back(std::move(item));
			if (diagnostics) {
				pane->diagnostics = createPaneDiagnostics(pane->window,receiver);
				if (pane->diagnostics) {
					pane->updateDiagnosticGroup(inPanel);
					pane->diagnostics->visible.set(IsWindowVisible(pane->window) != FALSE);
					pane->diagnostics->present.set(1);
				}
			}
			// Native move adds the destination before detaching the source.
			// Defer terminal creation until that transaction and layout finish.
			PostMessageW(pane->window,createViewMessage,0,0);
		} else {
			pane->applyAppearance();
		}
		return pane->window;
	}

	void detach(HWND editor)
	{
		auto pane = find(editor);
		if (!pane) return;
		if (pane->view) {
			const auto pending = std::find_if(panes.rbegin(),panes.rend(),[pane](const auto& item) {
				return !item->view && item->window && GetParent(item->window) == GetParent(pane->window);
			});
			if (pending != panes.rend()) {
				auto other = pending->get();
				// Keep the terminal view and its scrollback when moving a tab.
				RECT r{};
				GetWindowRect(other->window,&r);
				MapWindowPoints(nullptr,GetParent(other->window),reinterpret_cast<POINT*>(&r),2);
				const bool focus = contains(other->editor,GetFocus());
				if (other->diagnostics) other->diagnostics->present.set(0);
				pane->editor = other->editor;
				pane->applyAppearance();
				pane->updateDiagnosticGroup(inPanel);
				SetWindowPos(pane->window,HWND_TOP,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_SHOWWINDOW|SWP_NOACTIVATE);
				pane->view->visible(true);
				if (focus && host->permitsFocus()) pane->view->focus();
				pane = other;
			}
		}
		auto it = std::find_if(panes.begin(),panes.end(),[pane](const auto& p){ return p.get() == pane; });
		if (it != panes.end()) panes.erase(it);
		pump();
	}
};

UINT_PTR lastPanelSwitcherId = 0;
UINT64 lastPanelSwitcherVisit = 0;

void visitPanelSwitcherItem(Tab& tab)
{
	if (tab.inPanel)
		tab.switcherVisit = ++lastPanelSwitcherVisit;
}

// Share one pending write across the two splits and all live sessions.
HWND zoomTimerOwner = nullptr;
int originalZoom = 0;
constexpr UINT_PTR zoomTimer = 2;

bool savePendingZoom()
{
	if (!zoomTimerOwner) return true;
	KillTimer(std::exchange(zoomTimerOwner,nullptr),zoomTimer);
	try {
		const int size = terminalSettings().font.size100;
		if (size == originalZoom || profiles().saveFontSize(size)) return true;
	} catch (const std::exception&) {}
	MessageBoxW(owner(),L"The terminal font size changed for this session but could not be saved.",
		L"Terminal",MB_ICONWARNING);
	return false;
}

void refreshVisibleTerminals()
{
	// Tab::show applies the latest appearance when a hidden pane becomes visible.
	const auto pages = tabs;
	for (const auto& ref : pages)
		if (auto tab = ref.lock())
			for (auto& pane : tab->panes)
				if (IsWindowVisible(pane->window)) pane->applyAppearance();
}

void zoomTerminals(HWND receiver,int steps)
{
	if (!receiver || !steps || quitting || stopping) return;
	auto& size = terminalSettings().font.size100;
	const auto next = static_cast<int>(std::clamp(size + 100LL * steps,100LL,static_cast<long long>(INT_MAX)));
	if (next == size) return;
	if (!zoomTimerOwner) originalZoom = size;
	size = next;
	if (zoomTimerOwner && zoomTimerOwner != receiver) KillTimer(zoomTimerOwner,zoomTimer);
	zoomTimerOwner = receiver;
	if (!SetTimer(receiver,zoomTimer,350,nullptr)) savePendingZoom();
	refreshVisibleTerminals();
}

enum Action : UINT { NewTab = 100, SwitchTab, Next, Previous, Close };
constexpr PageShortcutEntry localKeys[] = {
	{NewTab,L"New Session (Terminal)",{TRUE,FALSE,TRUE,'T'}},
	{SwitchTab,L"Show Terminal Tabs",{FALSE,TRUE,FALSE,VK_DOWN}},
	{Next,L"Next Terminal Tab",{FALSE,TRUE,FALSE,VK_RIGHT}},
	{Previous,L"Previous Terminal Tab",{FALSE,TRUE,FALSE,VK_LEFT}},
	{Close,L"Close Terminal Tab",{TRUE,FALSE,FALSE,VK_F4}}
};

bool route(Tab& tab,UINT key,bool ctrl,bool alt,bool shift);
void runAction(UINT action);

LRESULT CALLBACK Tab::dispatch(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR data)
{
	if (hwnd == zoomTimerOwner && (msg == WM_DESTROY || (msg == WM_TIMER && wp == zoomTimer))) {
		savePendingZoom();
		if (msg == WM_TIMER) return 0;
	}
	const bool retry = msg == WM_TIMER && wp == closeRetryTimer;
	if (!stopping && (msg == outputMessage || msg == actionMessage || msg == terminalExitMessage || retry)) {
		auto tab = reinterpret_cast<Tab*>(data)->weak_from_this().lock();
		if (tab && tab->live()) {
			if (msg == outputMessage) {
				if (tab->diagnostics) {
					tab->diagnostics->dispatches.add(1);
					tab->diagnostics->lastDispatchTick.tick();
				}
				tab->pump();
			} else if (msg == terminalExitMessage || retry) tab->closeExited(retry);
			else if (tab->inPanel ? (tab == selectedPanelTab && panelFocused()) :
				reinterpret_cast<void*>(SendMessageW(owner(), NPPM_GETCURRENTBUFFERID,0,0)) == tab->buffer)
				command([&]{ runAction(static_cast<UINT>(wp)); });
		}
		return 0;
	}
	return DefSubclassProc(hwnd,msg,wp,lp);
}

void Pane::initialize()
{
	auto p = tab.lock();
	if (!p || view || stopping) return;
	// Restore the label before resolving executable paths. A background tab
	// must never trigger a PATH scan or start an SSH client at application launch.
	if (!p->profile) {
		for (auto& candidate : profiles().list()) {
			if (candidate.id == p->saved.profile) { p->profile = std::move(candidate); break; }
		}
		if (!p->profile) {
			resolving = false;
			if (diagnostics) diagnostics->failed.set(1);
			InvalidateRect(window,nullptr,FALSE);
			return;
		}
		if (!p->saved.directory.empty() && !p->profile->ssh)
			p->profile->directory = p->saved.directory;
	}
	if (p->diagnostics) p->diagnostics->ssh.set(p->profile->ssh);
	ViewEvents events;
	events.remote = p->profile->ssh;
	events.directory = p->profile->directory;
	events.cloneSource = [this]() -> TerminalView* {
		auto session = tab.lock();
		if (session) {
			for (const auto& other : session->panes)
				if (other.get()!=this && other->ready && other->view) return other->view.get();
		}
		return nullptr;
	};
	events.openFile = [](const wstring& path,int line,int column) {
		if (!SendMessageW(owner(),NPPM_DOOPEN,0,reinterpret_cast<LPARAM>(path.c_str())) || line <= 0) return;
		const auto editor = currentEditor();
		if (!IsWindow(editor)) return;
		const auto lines = SendMessageW(editor,SCI_GETLINECOUNT,0,0);
		const auto row = (std::min)(static_cast<LRESULT>(line - 1),lines - 1);
		if (row < 0) return;
		SendMessageW(editor,SCI_ENSUREVISIBLE,row,0);
		const auto position = SendMessageW(editor,SCI_FINDCOLUMN,row,(std::max)(0,column - 1));
		if (position >= 0) SendMessageW(editor,SCI_GOTOPOS,position,0);
	};
	events.input = [this](std::string bytes) {
		if (auto session = tab.lock(); session && session->pty) session->pty->input(std::move(bytes));
	};
	events.zoom = [ref = tab](int steps) {
		if (auto session = ref.lock()) command([&]{ zoomTerminals(session->receiver,steps); });
	};
	events.tabShortcut = [](TabCommand command) -> wstring {
		const UINT id = command == TabCommand::New ? NewTab : Close;
		const auto label = host->shortcuts->getLabel;
		const UINT length = label(PageShortcutLocal,shortcutsGroup,id,nullptr,0);
		if (length < 2) return {};
		wstring result(length,L'\0');
		if (label(PageShortcutLocal,shortcutsGroup,id,result.data(),length)!=length) return {};
		result.resize(length-1);
		return result;
	};
	events.tabCommand = [ref = tab](TabCommand action) {
		if (auto session = ref.lock(); session && session->live() && session->receiver)
			PostMessageW(session->receiver,actionMessage,action==TabCommand::New ? NewTab : Close,0);
	};
	events.resize = [this](int c,int r) {
		cols = c; rows = r;
		if (auto session = tab.lock(); session && session->pty && (session->panes.size()==1 || editor==currentEditor()))
			session->pty->resize(cols,rows);
	};
	events.ready = [this] {
		resolving = false;
		ready = true;
		if (auto session = tab.lock()) session->start(*this);
	};
	events.drained = [this] {
		writing = false;
		if (auto session = tab.lock()) session->pump();
	};
	events.failed = [this] {
		resolving = ready = writing = false;
		if (auto session = tab.lock(); session && session->receiver) PostMessageW(session->receiver,outputMessage,0,0);
	};
	events.focused = [this] {
		if (auto session = tab.lock(); session && IsWindowVisible(window)) {
			if (session->inPanel) visitPanelSwitcherItem(*session);
			else if (editor != currentEditor()) host->editors->activateView(editor);
			if (session->pty) session->pty->resize(cols,rows);
		}
	};
	// Both panes parse the same PTY stream. Respond to terminal queries once.
	events.reply = [this](std::string bytes) {
		auto session = tab.lock();
		if (!session || !session->pty) return;
		auto primary = session->find(currentEditor());
		if (!primary || !primary->ready) {
			primary = nullptr;
			for (const auto& item : session->panes)
				if (item->ready) { primary = item.get(); break; }
		}
		if (this == primary) session->pty->input(std::move(bytes));
	};
	view = std::make_unique<TerminalView>(window,appearance,
		p->profile->copyOnSelect,p->profile->middlePaste,std::move(events),diagnostics);
	const auto& typeahead = terminalSettings().typeahead;
	view->setTypeahead(typeahead.enabled,typeahead.latencyThresholdMs);
	layout();
	ShowWindow(view->window(),SW_SHOWNA);
	view->visible(IsWindowVisible(window)!=FALSE);
	if (GetFocus()==window && host->permitsFocus()) view->focus();
}

LRESULT CALLBACK Pane::proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR data)
{
	auto& pane = *reinterpret_cast<Pane*>(data);
	switch (msg) {
	case WM_NCDESTROY:
		if (pane.diagnostics) pane.diagnostics->present.set(0);
		pane.window = nullptr;
		RemoveWindowSubclass(hwnd,proc,1);
		break;
	case WM_ERASEBKGND: return 1;
	case WM_PAINT: {
		PAINTSTRUCT ps{};
		HDC dc = BeginPaint(hwnd,&ps);
		RECT area{};
		GetClientRect(hwnd,&area);
		const auto background = pane.appearance.background;
		SetDCBrushColor(dc,background);
		FillRect(dc,&area,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
		if (auto session = pane.tab.lock(); session && !pane.resolving && !session->profile) {
			SetBkMode(dc,TRANSPARENT);
			SetTextColor(dc,pane.appearance.foreground);
			DrawTextW(dc,L"Terminal profile unavailable. Check Plugins > Terminal > Terminal Settings.",-1,&area,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
		}
		EndPaint(hwnd,&ps);
		return 0;
	}
	case WM_WINDOWPOSCHANGED: {
		const auto flags = reinterpret_cast<WINDOWPOS*>(lp)->flags;
		if (flags & (SWP_SHOWWINDOW|SWP_HIDEWINDOW)) {
			if (pane.diagnostics) {
				pane.diagnostics->visible.set(IsWindowVisible(hwnd) != FALSE);
				if (flags & SWP_SHOWWINDOW)
					if (auto session = pane.tab.lock()) pane.updateDiagnosticGroup(session->inPanel);
			}
			if (pane.view) pane.view->visible((flags & SWP_SHOWWINDOW) != 0);
		}
		break;
	}
	case WM_SIZE: pane.layout(); break;
	case WM_SETFOCUS:
		if (pane.view && host->permitsFocus()) pane.view->focus();
		return 0;
	case createViewMessage:
		command([&]{
			try { pane.initialize(); }
			catch (...) {
				pane.resolving = false;
				if (pane.diagnostics) pane.diagnostics->failed.set(1);
				throw;
			}
		});
		return 0;
	}
	return DefSubclassProc(hwnd,msg,wp,lp);
}

TabPtr retain(void* token) { return *static_cast<TabPtr*>(token); }

void* currentBuffer()
{
	return reinterpret_cast<void*>(SendMessageW(owner(),NPPM_GETCURRENTBUFFERID,0,0));
}

TabPtr terminalFor(void* buffer)
{
	if (!buffer) return {};
	for (auto& ref : tabs) if (auto tab = ref.lock(); tab && tab->buffer == buffer && tab->token) return tab;
	return {};
}

TabPtr active() { return terminalFor(currentBuffer()); }

void forgetPage(void* buffer)
{
	recentPages.erase(std::remove_if(recentPages.begin(),recentPages.end(),
		[buffer](const VisitedPage& page){ return page.buffer == buffer; }),recentPages.end());
}

void rememberCurrentPage()
{
	if (changingTerminalPage || stopping) return;
	if (auto buffer = currentBuffer()) {
		forgetPage(buffer);
		recentPages.push_back({buffer,currentView()});
	}
}

void forgetPanelTab(const TabPtr& tab)
{
	if (!tab || !tab->inPanel) return;
	tab->inPanel = false;
	tabs.erase(std::remove_if(tabs.begin(),tabs.end(),[&](auto& ref){ return ref.expired() || ref.lock()==tab; }),tabs.end());
	tab->shutdown();
}

wstring pageDirectory()
{
	wstring path(32768,L'\0');
	if (!SendMessageW(owner(),NPPM_GETPAGEDIRECTORY,path.size(),reinterpret_cast<LPARAM>(path.data()))) return {};
	path.resize(wcslen(path.c_str()));
	return path;
}

void* openTab(Saved saved,std::optional<Profile> profile,HWND editor=nullptr,bool activate=true)
{
	auto tab = std::make_shared<Tab>();
	tab->profile = std::move(profile);
	tab->saved = std::move(saved);
	PageOpenRequest request{&provider(),editor,activate,FALSE,activate,&tab,nullptr,
		[](void* state,HWND)->void* {
			auto& page = *static_cast<TabPtr*>(state);
			return page->token = new TabPtr(page);
		}};
	if (activate) rememberCurrentPage();
	{
		// The host can notify activation before open() returns the new BufferID.
		TerminalPageChange selecting;
		tab->buffer = host->open(host->host,&request,nullptr);
	}
	if (tab->buffer && tab->token) tabs.emplace_back(tab);
	if (!changingTerminalPage) {
		if (activate) rememberCurrentPage();
		updateTerminalMenu();
	}
	return tab->buffer;
}

void* launch(Profile profile, HWND editor=nullptr, wstring directory={},bool bottom=false)
{
	wstring name = profile.name;
	for (int n=2; std::any_of(tabs.begin(),tabs.end(),[&](const auto& weak) {
		auto tab = weak.lock(); return tab && tab->saved.title == name;
	}); ++n) name = profile.name + L" (" + std::to_wstring(n) + L")";
	if (!directory.empty()) profile.directory = directory;
	Saved saved{profile.id,std::move(name),std::move(directory)};
	if (!bottom) return openTab(std::move(saved),std::move(profile),editor);
	auto tab = std::make_shared<Tab>();
	tab->saved = std::move(saved);
	tab->profile = std::move(profile);
	tab->inPanel = true;
	tabs.emplace_back(tab);
	panelAdd(tab,true);
	return tab.get();
}

void* restore(HWND editor,const wchar_t* type,const wchar_t* identity,const PageSavedFile*,size_t)
{
	if (!type || !identity || wcscmp(type,pageType)) return nullptr;
	try {
		auto saved = Saved::parse(identity);
		if (saved.profile.empty()) return nullptr;
		return openTab(std::move(saved),std::nullopt,editor,false);
	} catch (...) { return nullptr; }
}

void togglePanel()
{
	if (panelFocused()) panelHide();
	else if (selectedPanelTab) panelSelect(selectedPanelTab);
	else launch(profiles().defaultLocal(),nullptr,pageDirectory(),true);
}

bool translateTab(Tab& tab,MSG& msg)
{
	if (msg.message!=WM_KEYDOWN && msg.message!=WM_SYSKEYDOWN) return false;
	const PageShortcutKey key{GetKeyState(VK_CONTROL)<0,GetKeyState(VK_MENU)<0,
		GetKeyState(VK_SHIFT)<0,static_cast<UINT>(msg.wParam)};
	// The fixed panel is outside the editor split tree. Consume these even
	// when its tab strip has focus, before the host can act on an editor tab.
	constexpr UINT editorTabCommands[]{IDM_VIEW_GOTO_ANOTHER_VIEW,IDM_VIEW_CLONE_TO_ANOTHER_VIEW};
	if (tab.inPanel && host && !stopping &&
		host->shortcuts->matchMenuShortcut(&key,editorTabCommands,static_cast<UINT>(std::size(editorTabCommands))))
		return true;
	for (const auto& pane : tab.panes) {
		if (msg.hwnd!=pane->window && !IsChild(pane->window,msg.hwnd)) continue;
		if (route(tab,key.key,key.control,key.alt,key.shift)) return true;
		return pane->view && pane->view->translate(msg);
	}
	return false;
}

const DocumentPageProvider& provider()
{
	static const DocumentPageProvider api{
		restore,
		[](void* token) {
			auto page = retain(token);
			page->token = nullptr;
			tabs.erase(std::remove_if(tabs.begin(),tabs.end(),[&](auto& ref){return ref.expired() || ref.lock()==page;}),tabs.end());
			delete static_cast<TabPtr*>(token);
		},
		[](void* token,PageTextField field,HWND,PageTextReceiver receive,void* ctx) {
			auto page = retain(token);
			const auto& saved = page->saved;
			switch (field) {
			case PageTextField::type: receive(ctx,pageType); break;
			case PageTextField::title: receive(ctx,saved.title.c_str()); break;
			case PageTextField::identity: receive(ctx,saved.identity().c_str()); break;
			case PageTextField::directory:
				receive(ctx,!saved.directory.empty() ? saved.directory.c_str() :
					page->profile && !page->profile->ssh ? page->profile->directory.c_str() : L"");
				break;
			}
		},
		[](void* token, HWND editor, HWND parent)->HWND {
			HWND hwnd = nullptr;
			command([&]{ hwnd = retain(token)->show(editor,parent); });
			return hwnd;
		},
		[](void* token, HWND editor) {
			auto tab = retain(token);
			if (auto pane = tab->find(editor)) {
				if (pane->view) pane->view->visible(false);
				ShowWindow(pane->window,SW_HIDE);
			}
		},
		[](void* token, HWND editor)->BOOL {
			auto pane = retain(token)->find(editor);
			return pane && IsWindowVisible(pane->window);
		},
		[](void* token, HWND editor, HWND target)->BOOL { return retain(token)->contains(editor,target); },
		[](void* token, HWND editor){ retain(token)->detach(editor); },
		[](void* token, MSG* msg)->BOOL { return translateTab(*retain(token),*msg); },
		[](void* token){
			auto page = retain(token);
			for (auto& pane : page->panes) pane->applyAppearance();
		},
		[](void* token,HWND editor,int)->HWND { auto pane=retain(token)->find(editor); return pane ? pane->window : nullptr; },
		[](void*)->PageReturnFocus { return {}; },
		[](void*,PageDocumentReceiver,void*){},
		[](void*,void*)->void* { return nullptr; },
		[](void*,void*,int){},
		[](void*,void*){},
		[](void*)->BOOL { return FALSE; }
	};
	return api;
}

INT_PTR CALLBACK renameProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp)
{
	if (msg == WM_INITDIALOG) {
		auto& name = *reinterpret_cast<wstring*>(lp);
		SetWindowLongPtrW(hwnd,DWLP_USER,lp);
		host->themeTitleBar(hwnd);
		// The host also exposes the displayed label through MAX_PATH filename APIs.
		SendDlgItemMessageW(hwnd,nameEdit,EM_SETLIMITTEXT,MAX_PATH-1,0);
		SetDlgItemTextW(hwnd,nameEdit,name.c_str());
		SendDlgItemMessageW(hwnd,nameEdit,EM_SETSEL,0,-1);
		return TRUE;
	}
	if (msg == WM_COMMAND && LOWORD(wp)==IDOK) {
		auto& name = *reinterpret_cast<wstring*>(GetWindowLongPtrW(hwnd,DWLP_USER));
		wstring value(GetWindowTextLengthW(GetDlgItem(hwnd,nameEdit))+1,L'\0');
		const auto count=GetDlgItemTextW(hwnd,nameEdit,value.data(),static_cast<int>(value.size()));
		value.resize(count);
		if (value.find_first_not_of(L" \t")==wstring::npos) return TRUE;
		name = std::move(value);
		EndDialog(hwnd,IDOK);
		return TRUE;
	}
	if (msg == WM_COMMAND && LOWORD(wp)==IDCANCEL) { EndDialog(hwnd,IDCANCEL); return TRUE; }
	return FALSE;
}
void renameSession(TabPtr tab)
{
	if (!tab || !tab->live()) return;
	auto name = tab->saved.title;
	if (DialogBoxParamW(module,MAKEINTRESOURCEW(renameDialog),owner(),renameProc,reinterpret_cast<LPARAM>(&name))==IDOK && tab->live()) {
		tab->saved.title = std::move(name);
		if (tab->inPanel) panelRename(tab);
		else host->updateTitle(&provider(),tab->token);
	}
}

struct Popup
{
	HMENU menu = CreatePopupMenu();
	~Popup() { if (menu) DestroyMenu(menu); }
	static void append(HMENU target,UINT id,const wstring& text,bool checked=false)
	{
		wstring label;
		for (auto ch : text) {
			if (ch == L'&') label += L'&';
			label += ch;
		}
		AppendMenuW(target,MF_STRING | (checked ? MF_CHECKED : 0),id,label.c_str());
	}

	UINT choose(UINT firstSessionId=0)
	{
		struct InitialSelection
		{
			HMENU menu;
			UINT firstId;
			bool pending = true;

			void select(HWND popup)
			{
				// The native menu window supports selecting a position independently of activation.
				constexpr UINT getMenu = 0x01E1; // MN_GETHMENU
				constexpr UINT selectItem = 0x01E5; // MN_SELECTITEM
				wchar_t name[8]{};
				if (GetWindowThreadProcessId(popup,nullptr)!=GetCurrentThreadId() ||
					!GetClassNameW(popup,name,static_cast<int>(std::size(name))) || wcscmp(name,L"#32768") ||
					reinterpret_cast<HMENU>(SendMessageW(popup,getMenu,0,0))!=menu)
					return;

				pending = false;
				int first = -1;
				const int count = GetMenuItemCount(menu);
				for (int pos=0; pos<count; ++pos) {
					MENUITEMINFOW item{sizeof(item)};
					item.fMask = MIIM_ID | MIIM_STATE | MIIM_FTYPE;
					if (!GetMenuItemInfoW(menu,static_cast<UINT>(pos),TRUE,&item)) continue;
					if (item.fState & MFS_HILITE) return; // Keep a selection the user has already made.
					if (first<0 && item.wID>=firstId && !(item.fType & MFT_SEPARATOR) && !(item.fState & MFS_DISABLED))
						first = pos;
				}
				if (first>=0) SendMessageW(popup,selectItem,static_cast<WPARAM>(first),0);
			}

			static LRESULT CALLBACK watch(HWND window,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR data)
			{
				if (msg==WM_NCDESTROY) RemoveWindowSubclass(window,watch,id);
				else if (msg==WM_ENTERIDLE && wp==MSGF_MENU && lp) {
					auto& selection = *reinterpret_cast<InitialSelection*>(data);
					if (selection.pending) selection.select(reinterpret_cast<HWND>(lp));
				}
				return DefSubclassProc(window,msg,wp,lp);
			}
		};

		if (!menu) return 0;
		const auto ownerWindow = owner();
		HWND area = currentEditor();
		if (panelFocused()) area = panelWindow();
		else if (auto tab = active()) if (auto pane = tab->find(area)) area = pane->window;
		if (!IsWindowVisible(area)) {
			auto focus = GetFocus();
			area = focus && IsChild(ownerWindow,focus) ? focus : ownerWindow;
		}
		RECT rect{};
		GetClientRect(area,&rect);
		POINT center{rect.right/2,rect.bottom/2};
		ClientToScreen(area,&center);

		InitialSelection selection{menu,firstSessionId};
		const auto subclass = reinterpret_cast<UINT_PTR>(&selection);
		const bool watching = firstSessionId &&
			SetWindowSubclass(ownerWindow,InitialSelection::watch,subclass,subclass);
		const UINT result = TrackPopupMenuEx(menu,TPM_CENTERALIGN|TPM_VCENTERALIGN|TPM_RETURNCMD|TPM_NONOTIFY|TPM_RIGHTBUTTON,
			center.x,center.y,ownerWindow,nullptr);
		if (watching) RemoveWindowSubclass(ownerWindow,InitialSelection::watch,subclass);
		return result;
	}
};

void editSettings(bool ssh)
{
	if (!savePendingZoom() || !profiles().settings(owner(),ssh)) return;
	auto& settings = terminalSettings();
	const auto previous = settings.typeahead;
	settings = profiles().viewSettings();
	const auto typeahead = settings.typeahead;
	if (previous.enabled != typeahead.enabled || previous.latencyThresholdMs != typeahead.latencyThresholdMs) {
		const auto pages = tabs;
		for (const auto& ref : pages)
			if (auto tab = ref.lock())
				for (auto& pane : tab->panes)
					if (pane->view) pane->view->setTypeahead(typeahead.enabled,typeahead.latencyThresholdMs);
	}
	refreshVisibleTerminals();
}

void newSsh()
{
	if (auto profile = profiles().newSsh(owner())) launch(*profile);
}
// The keyboard menu uses local command numbers. The attached submenu uses
// IDs allocated by Notepad++ so selections cannot run another plugin's command.
template<class CommandId>
void populateProfiles(HMENU menu,const std::vector<Profile>& all,CommandId id)
{
	bool local = false;
	for (size_t i=0; i<all.size(); ++i) {
		if (all[i].ssh) continue;
		Popup::append(menu,id(i+1),all[i].name);
		local = true;
	}
	if (local) AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
	Popup::append(menu,id(0),L"New SSH Session...");
	for (size_t i=0; i<all.size(); ++i)
		if (all[i].ssh) Popup::append(menu,id(i+1),all[i].name);
}

void chooseProfile(const std::vector<Profile>& all,size_t index,bool bottom)
{
	if (index>all.size()) return;
	const auto profile = index ? std::optional<Profile>(all[index-1]) : profiles().newSsh(owner());
	if (profile) launch(*profile,nullptr,profile->ssh ? wstring{} : pageDirectory(),bottom);
}

template<class CommandId>
void populateDestinations(HMENU target,const std::vector<Profile>& all,CommandId id)
{
	populateProfiles(target,all,id);
	Popup submenu;
	if (!submenu.menu) return;
	populateProfiles(submenu.menu,all,[&](size_t i) { return id(all.size()+1+i); });
	AppendMenuW(target,MF_SEPARATOR,0,nullptr);
	if (AppendMenuW(target,MF_POPUP,reinterpret_cast<UINT_PTR>(submenu.menu),L"Open in New Tab"))
		submenu.menu = nullptr;
}

void selectProfile(const std::vector<Profile>& all,size_t slot)
{
	const size_t count = all.size()+1;
	if (slot < 2*count) chooseProfile(all,slot%count,slot<count);
}

void menu()
{
	const auto all = profiles().list();
	Popup popup;
	constexpr UINT terminalSettingsItem = 1, sshSettingsItem = 2, firstSlot = 3;
	populateDestinations(popup.menu,all,[](size_t slot) { return firstSlot+static_cast<UINT>(slot); });
	AppendMenuW(popup.menu,MF_SEPARATOR,0,nullptr);
	Popup::append(popup.menu,terminalSettingsItem,L"Terminal Settings...");
	Popup::append(popup.menu,sshSettingsItem,L"SSH Configurations...");
	const auto id = popup.choose(firstSlot);
	if (id == terminalSettingsItem || id == sshSettingsItem)
		editSettings(id == sshSettingsItem);
	else if (id >= firstSlot) selectProfile(all,id-firstSlot);
}

struct ProfileSubmenu
{
	HMENU handle{};
	std::vector<UINT> ids;
	std::vector<Profile> entries;

	void refresh()
	{
		entries.clear();
		while (GetMenuItemCount(handle)>0)
			if (!DeleteMenu(handle,0,MF_BYPOSITION)) return;

		auto all = profiles().list();
		// The host never recycles IDs. Only allocate the additional slots
		// needed when the largest observed profile list grows.
		const size_t count = 2*(all.size()+1);
		if (count>ids.size()) {
			int first = 0;
			const size_t extra = count-ids.size();
			ids.reserve(count);
			if (!SendMessageW(owner(),NPPM_ALLOCATECMDID,extra,reinterpret_cast<LPARAM>(&first))) {
				AppendMenuW(handle,MF_GRAYED,0,L"No menu command IDs available");
				return;
			}
			for (size_t i=0; i<extra; ++i) ids.push_back(static_cast<UINT>(first)+static_cast<UINT>(i));
		}
		entries = std::move(all);
		populateDestinations(handle,entries,[this](size_t index) { return ids[index]; });
	}

	void select(UINT id) const
	{
		const auto item = std::find(ids.begin(),ids.end(),id);
		if (item==ids.end()) return;
		const auto index = static_cast<size_t>(item-ids.begin());
		selectProfile(entries,index);
	}
};
ProfileSubmenu profileSubmenu;

LRESULT CALLBACK profileMenuProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR)
{
	if (msg==WM_INITMENUPOPUP && profileSubmenu.handle && reinterpret_cast<HMENU>(wp)==profileSubmenu.handle)
		command([] { profileSubmenu.refresh(); });
	else if (msg==WM_NCDESTROY)
		RemoveWindowSubclass(hwnd,profileMenuProc,id);
	return DefSubclassProc(hwnd,msg,wp,lp);
}

void attachProfiles(UINT commandId)
{
	if (!commandId || profileSubmenu.handle) return;
	const auto plugins = reinterpret_cast<HMENU>(SendMessageW(owner(),NPPM_GETMENUHANDLE,NPPPLUGINMENU,0));
	if (!plugins) return;
	Popup popup;
	if (!popup.menu || !SetWindowSubclass(owner(),profileMenuProc,1,0)) return;
	MENUITEMINFOW item{sizeof(item)};
	item.fMask = MIIM_SUBMENU | MIIM_ID;
	item.wID = commandId;
	item.hSubMenu = popup.menu;
	if (!SetMenuItemInfoW(plugins,commandId,FALSE,&item)) {
		RemoveWindowSubclass(owner(),profileMenuProc,1);
		return;
	}
	// The parent menu now owns the child. Keep the original command ID
	// for Shortcut Mapper and keyboard invocation.
	profileSubmenu.handle = std::exchange(popup.menu,nullptr);
}

std::optional<DocumentViewRequest> position(void* buffer,int preferredView)
{
	if (!buffer) return std::nullopt;
	DocumentViewRequest request{DocumentViewOp::Locate,buffer,preferredView};
	if (documentView(request)) return request;

	DocumentViewRequest current{DocumentViewOp::Current};
	if (documentView(current)) return std::nullopt;

	const auto pos = static_cast<int>(SendMessageW(owner(),NPPM_GETPOSFROMBUFFERID,
		reinterpret_cast<WPARAM>(buffer),preferredView));
	if (pos < 0) return std::nullopt;
	request.view = pos >> 30;
	request.index = pos & 0x3fffffff;
	request.editor = legacyEditor(request.view);
	return request;
}

bool selectPage(void* buffer,int preferredView)
{
	auto pos = position(buffer,preferredView);
	if (!pos) return false;
	const int view = pos->view;
	{
		// Switching views can activate that view's old tab before the target.
		TerminalPageChange selecting;
		if (view != currentView()) {
			host->editors->activateView(pos->editor);
			if (view != currentView()) return false;
			// View activation can run plugin callbacks that change tab positions.
			pos = position(buffer,view);
			if (!pos || pos->view != view) return false;
		}
		SendMessageW(owner(),NPPM_ACTIVATEDOC,view,pos->index);
	}
	if (!changingTerminalPage) {
		rememberCurrentPage();
		updateTerminalMenu();
	}
	return currentBuffer() == buffer && currentView() == view;
}

void selectTab(const TabPtr& tab)
{
	if (tab->inPanel) panelSelect(tab);
	else if (tab->token) selectPage(tab->buffer,currentView());
}

bool selectRecentPage(bool terminal)
{
	// Selecting a page can synchronously change the activation history.
	const auto history = recentPages;
	for (auto it=history.rbegin(); it!=history.rend(); ++it)
		if (static_cast<bool>(terminalFor(it->buffer)) == terminal && selectPage(it->buffer,it->view))
			return true;
	return false;
}

bool selectOpenNonTerminalPage()
{
	DocumentViewRequest current{DocumentViewOp::Current};
	if (documentView(current)) {
		const auto selectInGroup = [](int view) {
			for (int index=0;; ++index) {
				DocumentViewRequest item{DocumentViewOp::AtIndex,nullptr,view,index};
				if (!documentView(item) || !item.buffer) return false;
				if (!terminalFor(item.buffer) && selectPage(item.buffer,item.view)) return true;
			}
		};
		if (selectInGroup(current.view)) return true;
		DocumentViewRequest next{DocumentViewOp::NextGroup};
		while (documentView(next)) {
			if (next.view != current.view && selectInGroup(next.view)) return true;
		}
		return false;
	}

	const int view = currentView();
	for (const int candidateView : {view, view == MAIN_VIEW ? SUB_VIEW : MAIN_VIEW}) {
		if (SendMessageW(owner(),NPPM_GETCURRENTDOCINDEX,0,candidateView) < 0) continue;
		const auto count = SendMessageW(owner(),NPPM_GETNBOPENFILES,0,
			candidateView == MAIN_VIEW ? PRIMARY_VIEW : SECOND_VIEW);
		for (LRESULT index = 0; index < count; ++index) {
			auto buffer = reinterpret_cast<void*>(SendMessageW(owner(),NPPM_GETBUFFERIDFROMPOS,index,candidateView));
			if (buffer && !terminalFor(buffer) && selectPage(buffer,candidateView)) return true;
		}
	}
	return false;
}

void focusTerminal(const TabPtr& tab)
{
	if (!host->permitsFocus()) return;
	if (auto pane = tab->find(currentEditor()); pane && pane->window) {
		if (GetFocus() == pane->window && pane->view) pane->view->focus();
		else SetFocus(pane->window);
	}
}

void chooseTab(UINT action)
{
	const bool bottom = panelFocused();
	const auto current = bottom ? selectedPanelTab : active();
	const auto view = currentView();
	struct LocatedTab { TabPtr tab; int view; int index; };
	std::vector<LocatedTab> list;
	if (bottom) {
		for (auto& tab : panelTabs) list.push_back({tab,0,static_cast<int>(list.size())});
	}
	else for (auto& weak : tabs)
		if (auto tab = weak.lock(); tab && tab->token)
			if (const auto pos = position(tab->buffer,view))
				list.push_back({std::move(tab),pos->view,pos->index});
	if (list.size() < 2) return;
	std::sort(list.begin(),list.end(),[](const LocatedTab& a,const LocatedTab& b){
		return a.view != b.view ? a.view < b.view : a.index < b.index;
	});
	const size_t count = list.size();
	const auto index = static_cast<size_t>(std::find_if(list.begin(),list.end(),
		[&](const LocatedTab& item) { return item.tab == current; }) - list.begin());
	if (action==Next || action==Previous) {
		const auto destination = index==count ? (action==Next ? 0 : count-1) :
			(index + (action==Next ? 1 : count-1)) % count;
		selectTab(list[destination].tab);
	} else {
		Popup popup;
		for (size_t i=0; i<count; ++i) Popup::append(popup.menu,static_cast<UINT>(i+1),list[i].tab->saved.title,index==i);
		const UINT choice=popup.choose();
		if (choice && choice<=count) selectTab(list[choice-1].tab);
	}
}

void toggleTerminal()
{
	rememberCurrentPage();
	if (auto tab = active()) {
		const int view = currentView();
		if (!selectRecentPage(false) && !selectOpenNonTerminalPage() && tab->token) {
			if (currentBuffer() != tab->buffer) selectPage(tab->buffer,view);
			if (active() == tab) focusTerminal(tab);
		}
		return;
	}

	if (selectRecentPage(true)) {
		if (auto tab = active()) focusTerminal(tab);
		return;
	}
	const auto available = tabs;
	for (auto it=available.rbegin(); it!=available.rend(); ++it) {
		if (auto tab = it->lock(); tab && tab->token && selectPage(tab->buffer,currentView())) {
			focusTerminal(tab);
			return;
		}
	}
	launch(profiles().defaultLocal());
}

void runAction(UINT action)
{
	switch (action) {
	case NewTab: launch(profiles().defaultLocal(),nullptr,pageDirectory(),panelFocused()); break;
	case SwitchTab: case Previous: case Next: chooseTab(action); break;
	case Close:
		if (panelFocused()) panelClose(TabPtr(selectedPanelTab));
		else SendMessageW(owner(),WM_COMMAND,IDM_FILE_CLOSE,0);
		break;
	}
}

ShortcutKey activateKey{false,true,false,VK_F12};
// Positions in this table are persisted as the plugin command internal IDs.
constexpr size_t profileCommandIndex = 2, renameCommandIndex = 5, switchCommandIndex = 6;
FuncItem commands[] = {
	{L"Toggle Terminal / Editor", []{ command(toggleTerminal); },0,false,&activateKey},
	{L"New Local Terminal", []{ command([]{ launch(profiles().defaultLocal()); }); }},
	{L"New Terminal from Profile...", []{ command(menu); }},
	{L"New SSH Session...", []{ command(newSsh); }},
	{L"New Local Terminal in Other View", []{ command([]{
		if (const auto editor = otherEditor()) launch(profiles().defaultLocal(),editor);
	}); }},
	{L"Rename Current Terminal...", []{ command([]{ renameSession(panelFocused() ? selectedPanelTab : active()); }); }},
	{L"Switch to Another Terminal...", []{ command([]{ chooseTab(SwitchTab); }); }},
	{L"Terminal Settings...", []{ command([]{ editSettings(false); }); }},
	{L"SSH Configurations...", []{ command([]{ editSettings(true); }); }},
	{L"Toggle Terminal Window", []{ command(togglePanel); }}
};

void updateTerminalMenu()
{
	const auto menu = reinterpret_cast<HMENU>(SendMessageW(owner(),NPPM_GETMENUHANDLE,NPPPLUGINMENU,0));
	if (!menu) return;
	const int view = currentView();
	size_t liveTabs = 0;
	for (const auto& ref : tabs)
		if (auto tab = ref.lock(); tab && tab->token && position(tab->buffer,view) && ++liveTabs == 2)
			break;
	const auto enable = [menu](size_t index,bool enabled) {
		if (const auto id = commands[index]._cmdID)
			EnableMenuItem(menu,static_cast<UINT>(id),MF_BYCOMMAND | (enabled ? MF_ENABLED : MF_GRAYED));
	};
	const bool bottom = panelFocused();
	enable(renameCommandIndex,bottom || static_cast<bool>(active()));
	enable(switchCommandIndex,bottom ? panelTabs.size() >= 2 : liveTabs >= 2);
}

void trackTerminalMenu(const SCNotification& notification)
{
	if (!host || stopping) return;
	switch (notification.nmhdr.code) {
	case NPPN_READY:
		attachProfiles(commands[profileCommandIndex]._cmdID);
		command(restorePanelState);
		[[fallthrough]];
	case NPPN_BUFFERACTIVATED:
		if (!changingTerminalPage) {
			rememberCurrentPage();
			updateTerminalMenu();
		}
		break;
	case NPPN_FILECLOSED: {
		auto buffer = reinterpret_cast<void*>(notification.nmhdr.idFrom);
		if (!position(buffer,currentView())) forgetPage(buffer);
		if (!changingTerminalPage) updateTerminalMenu();
		break;
	}
	}
}

bool route(Tab& tab,UINT key,bool ctrl,bool alt,bool shift)
{
	if (!host || stopping || (ctrl && alt && GetKeyState(VK_RMENU)<0)) return false;
	const bool requiresModifier = (key>='A' && key<='Z') || (key>='0' && key<='9') ||
		key==VK_SPACE || key==VK_CAPITAL || key==VK_BACK || key==VK_RETURN;
	if (!ctrl && !alt && requiresModifier) return false;

	const PageShortcutKey chord{ctrl,alt,shift,key};
	constexpr UINT viewCommands[]{IDM_VIEW_GOTO_ANOTHER_VIEW,IDM_VIEW_CLONE_TO_ANOTHER_VIEW,IDM_FILE_OPEN_CMD};
	if (auto id=host->shortcuts->matchMenuShortcut(&chord,viewCommands,static_cast<UINT>(std::size(viewCommands)))) {
		PostMessageW(owner(),WM_COMMAND,id,0);
		return true;
	}
	if (!ctrl && !alt && key<VK_F1) return false;

	static constexpr UINT ids[]{NewTab,SwitchTab,Next,Previous,Close};
	auto i = host->shortcuts->matchPageShortcut(shortcutsGroup,&chord,ids,static_cast<UINT>(std::size(ids)));
	if (i < std::size(ids)) {
		PostMessageW(tab.receiver,actionMessage,ids[i],0);
		return true;
	}
	// Keep user-assigned plugin shortcuts ahead of shell editing keys.
	for (const auto& item : commands) {
		ShortcutKey binding{};
		if (item._cmdID && SendMessageW(owner(),NPPM_GETSHORTCUTBYCMDID,item._cmdID,reinterpret_cast<LPARAM>(&binding))
			&& binding._key==key && binding._isCtrl==ctrl && binding._isAlt==alt && binding._isShift==shift) {
			PostMessageW(owner(),WM_COMMAND,item._cmdID,0);
			return true;
		}
	}
	// Ctrl+W belongs to the shell (delete the previous word). Terminal close
	// is separately remappable, with Ctrl+F4 as the default.
	constexpr UINT pass[]{PageShortcutNextDocument,PageShortcutPreviousDocument,IDM_VIEW_SWITCHTO_OTHER_VIEW};
	if (auto id=host->shortcuts->matchMenuShortcut(&chord,pass,static_cast<UINT>(std::size(pass)))) {
		PostMessageW(owner(),WM_COMMAND,id,0);
		return true;
	}
	return false;
}
#include "TerminalPanel.h"

// Saved identities contain profile IDs, titles and local launch directories.
// Lengths allow punctuation in user titles. Never persist PTY output or commands.
bool restoringPanel = false;
void savePanelState()
{
	if (restoringPanel || stopping || quitting || !host) return;
	wstring value;
	if (!panelTabs.empty()) {
		const auto it = std::find(panelTabs.begin(),panelTabs.end(),selectedPanelTab);
		value = panelVisible() ? L"1" : L"0";
		value += std::to_wstring(it==panelTabs.end() ? 0 : it-panelTabs.begin()) + L":";
		for (const auto& tab : panelTabs) {
			const auto identity = tab->saved.identity();
			value += std::to_wstring(identity.size()) + L":" + identity;
		}
	}
	SendMessageW(owner(),NPPM_SETBOTTOMPANELSESSION,0,reinterpret_cast<LPARAM>(value.c_str()));
}

void restorePanelState()
{
	if (!panelTabs.empty() || stopping || quitting) return;
	const auto stored = reinterpret_cast<const wchar_t*>(SendMessageW(owner(),NPPM_GETBOTTOMPANELSESSION,0,0));
	if (!stored || (*stored!=L'0' && *stored!=L'1')) return;
	const wstring value(stored);
	size_t pos = 1;
	auto number = [&](size_t& n) {
		const auto start = pos;
		n = 0;
		while (pos<value.size() && value[pos]>=L'0' && value[pos]<=L'9') {
			const size_t digit = value[pos++]-L'0';
			if (n>value.size()/10 || n*10+digit>value.size()) return false;
			n = n*10+digit;
		}
		return pos>start && pos<value.size() && value[pos++]==L':';
	};
	size_t selected = 0;
	if (!number(selected)) return;
	std::vector<TabPtr> restored;
	while (pos < value.size()) {
		size_t length = 0;
		if (!number(length) || !length || length>value.size()-pos) return;
		auto tab = std::make_shared<Tab>();
		tab->saved = Saved::parse(value.substr(pos,length));
		if (tab->saved.profile.empty()) return;
		tab->inPanel = true;
		restored.push_back(tab);
		pos += length;
	}
	if (selected>=restored.size()) return;
	struct Restoring {
		Restoring() { restoringPanel = true; }
		~Restoring() { restoringPanel = false; }
	} guard;
	for (const auto& tab : restored) {
		tabs.emplace_back(tab);
		panelAdd(tab,false);
	}
	selectedPanelTab = restored[selected];
	if (value.front()==L'1') panelSelect(selectedPanelTab,false);
}
}

BOOL WINAPI DllMain(HINSTANCE instance,DWORD reason,LPVOID)
{
	if (reason==DLL_PROCESS_ATTACH) module=instance;
	return TRUE;
}

extern "C" __declspec(dllexport) BOOL __cdecl splitDocumentPage(UINT version,void* token,HWND editor)
{
	if (version!=DOCUMENT_PAGE_API_VERSION || !token || !IsWindow(editor)) return FALSE;
	command([&] {
		auto tab = retain(token);
		if (!tab || !tab->live()) return;
		auto profile = tab->profile;
		if (!profile) {
			for (const auto& item : profiles().list())
				if (item.id == tab->saved.profile) { profile = item; break; }
		}
		if (!profile) throw std::runtime_error("The terminal profile is no longer available.");
		auto directory = profile->ssh ? wstring{} : tab->saved.directory;
		if (!profile->ssh) {
			const auto source = tab->find(currentEditor());
			if (source && source->view) {
				auto current = source->view->directory();
				if (!current.empty()) directory = std::move(current);
			}
		}
		if (!launch(std::move(*profile),editor,std::move(directory)))
			throw std::runtime_error("Could not open the split terminal.");
	});
	return TRUE;
}

extern "C" __declspec(dllexport) BOOL __cdecl openDirectoryTerminal(UINT version,const wchar_t* directory)
{
	if (version!=DOCUMENT_PAGE_API_VERSION || !host || quitting || stopping) return FALSE;
	if (!directory || !*directory) {
		command([] { launch(profiles().defaultLocal()); });
		return TRUE;
	}

	DocumentViewRequest current{DocumentViewOp::Current};
	if (!documentView(current)) return FALSE;

	command([&] {
		const DWORD length = GetFullPathNameW(directory,0,nullptr,nullptr);
		if (!length) throw std::runtime_error("Could not resolve the terminal start directory.");
		wstring path(length,L'\0');
		const DWORD used = GetFullPathNameW(directory,length,path.data(),nullptr);
		if (!used || used>=length) throw std::runtime_error("Could not resolve the terminal start directory.");
		path.resize(used);
		const DWORD attributes = GetFileAttributesW(path.c_str());
		if (attributes==INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY))
			throw std::runtime_error("The terminal start directory is unavailable.");

		auto profile = profiles().defaultLocal();
		if (profile.command.empty())
			throw std::runtime_error("The default local terminal profile is unavailable.");
		if (!launch(std::move(profile),current.editor,std::move(path)))
			throw std::runtime_error("Could not open the terminal tab.");
	});
	return TRUE;
}

extern "C" __declspec(dllexport) const DocumentPageProvider* __cdecl getDocumentPageProvider(UINT version)
{
	return host && version==DOCUMENT_PAGE_API_VERSION ? &provider() : nullptr;
}
extern "C" __declspec(dllexport) BOOL __cdecl getDocumentPageTitle(UINT version,const wchar_t* type,const wchar_t* identity,PageTextReceiver emit,void* context)
{
	if (version!=DOCUMENT_PAGE_API_VERSION || !type || wcscmp(type,pageType) || !identity || !emit) return FALSE;
	auto saved = Saved::parse(identity);
	if (saved.profile.empty()) return FALSE;
	emit(context,saved.title.c_str());
	return TRUE;
}
extern "C" __declspec(dllexport) BOOL __cdecl isDocumentPageLoading(UINT version, void* token, HWND editor)
{
	if (version!=DOCUMENT_PAGE_API_VERSION || !token) return FALSE;
	auto pane = retain(token)->find(editor);
	return pane && pane->resolving;
}
extern "C" __declspec(dllexport) UINT __cdecl getDocumentPageTabCommand(UINT version,void* token)
{
	if (version!=DOCUMENT_PAGE_API_VERSION || !token || !host || quitting || stopping) return 0;
	const auto id = commands[profileCommandIndex]._cmdID;
	return id>0 ? static_cast<UINT>(id) : 0;
}
extern "C" __declspec(dllexport) void __cdecl renameDocumentPage(UINT version,void* token,HWND)
{
	if (version==DOCUMENT_PAGE_API_VERSION && token) command([&]{ renameSession(retain(token)); });
}

extern "C" __declspec(dllexport) void __cdecl enumerateSwitcherItems(UINT version, HWND focus, BOOL recentFirst,
	SwitcherItemReceiver emit, void* context)
{
	if (version != DOCUMENT_PAGE_API_VERSION || !emit || !host || stopping || quitting) return;
	try {
		auto items = panelTabs;
		const auto activeTab = panelVisible() && panelContains(focus) && IsWindowVisible(focus) ?
			selectedPanelTab : TabPtr{};
		if (recentFirst)
			std::stable_sort(items.begin(),items.end(),[](const TabPtr& a,const TabPtr& b) {
				return a->switcherVisit > b->switcherVisit;
			});
		for (const auto& tab : items)
			if (tab->inPanel && tab->switcherId)
				emit(context,tab->switcherId,tab->saved.title.c_str(),tab == activeTab);
	} catch (...) {}
}

extern "C" __declspec(dllexport) BOOL __cdecl activateSwitcherItem(UINT version, UINT_PTR id)
{
	if (version != DOCUMENT_PAGE_API_VERSION || !id || !host || stopping || quitting) return FALSE;
	try {
		const auto it = std::find_if(panelTabs.begin(),panelTabs.end(),[id](const TabPtr& tab) {
			return tab->inPanel && tab->switcherId == id;
		});
		if (it == panelTabs.end()) return FALSE;
		const auto tab = *it;
		panelSelect(tab,true);
		return tab->inPanel && panelVisible() && selectedPanelTab == tab;
	} catch (...) {
		return FALSE;
	}
}

extern "C" void setInfo(NppData data)
{
	npp=data;
	host=reinterpret_cast<const DocumentPageApi*>(SendMessageW(owner(),NPPM_GETDOCUMENTPAGEAPI,DOCUMENT_PAGE_API_VERSION,0));
	if (host) host->shortcuts->registerPageShortcuts(shortcutsGroup,localKeys,static_cast<UINT>(std::size(localKeys)));
}
extern "C" const TCHAR* getName() { return L"Terminal"; }
extern "C" BOOL isUnicode() { return TRUE; }
extern "C" FuncItem* getFuncsArray(int* count)
{
	*count=static_cast<int>(std::size(commands));
	return commands;
}
extern "C" void beNotified(SCNotification* notification)
{
	trackTerminalMenu(*notification);
	if (notification->nmhdr.code==NPPN_WORDSTYLESUPDATED && panelVisible()) refreshVisibleTerminals();
	if (notification->nmhdr.code==NPPN_BEFORESHUTDOWN) {
		quitting=true;
		savePendingZoom();
	} else if (notification->nmhdr.code==NPPN_CANCELSHUTDOWN && !stopping) {
		quitting=false;
		for (auto& ref : tabs) {
			if (auto tab=ref.lock(); tab && tab->receiver) PostMessageW(tab->receiver,outputMessage,0,0);
		}
	} else if (notification->nmhdr.code==NPPN_SHUTDOWN && !stopping) {
		savePendingZoom();
		stopping=true;
		panelShutdown();
		if (profileSubmenu.handle) {
			RemoveWindowSubclass(owner(),profileMenuProc,1);
			profileSubmenu = {};
		}
		const auto pending=tabs;
		for (auto& ref : pending) if (auto tab=ref.lock()) tab->shutdown();
	}
}
extern "C" LRESULT messageProc(UINT message,WPARAM wp,LPARAM)
{
	if (message==WM_COMMAND && profileSubmenu.handle && !stopping)
		command([&] { profileSubmenu.select(LOWORD(wp)); });
	return TRUE;
}
