// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once
#include <windows.h>
#include "PageEditorApi.h"
#include "PageShortcutApi.h"

// Query from setInfo with wParam = DOCUMENT_PAGE_API_VERSION and lParam = 0.
// The result is a borrowed DocumentPageApi*, or null on an incompatible host.
// All calls are synchronous. Objects stay on their allocating side of the DLL.
constexpr UINT NPPM_GETDOCUMENTPAGEAPI = WM_USER + 1280;
constexpr UINT DOCUMENT_PAGE_API_VERSION = 1;

// Synchronous opt-in request. wParam is DOCUMENT_PAGE_CLOSE_VERSION.
// lParam points to a PageCloseRequest borrowed for the call. Returns TRUE
// if at least one view of this exact page closed, or FALSE if unsupported.
constexpr UINT NPPM_CLOSEDOCUMENTPAGE = WM_USER + 1281;
constexpr UINT DOCUMENT_PAGE_CLOSE_VERSION = 1;

// Native page plugins can address groups beyond the two legacy Scintilla handles.
constexpr UINT NPPM_DOCUMENTVIEW = WM_USER + 1282;
enum class DocumentViewOp : UINT { Current, Locate, Bottom, Other, AtIndex, NextGroup };
struct DocumentViewRequest {
	DocumentViewOp operation;
	void* buffer = nullptr;
	int view = -1;
	int index = -1;
	HWND editor = nullptr;
};
using OpenDirectoryTerminal = BOOL (__cdecl *)(UINT version, const wchar_t* directory);

// A plugin owns its child HWND. Show or hide it below the editor area
// (wParam is BOOL, lParam is HWND). Show leaves focus with the caller.
constexpr UINT NPPM_SHOWBOTTOMPANEL = WM_USER + 1283;
// The host sends a borrowed MSG* in lParam before translating key accelerators.
constexpr UINT NPPM_BOTTOMPANELKEY = WM_USER + 1284;
// wParam is the buffer capacity in wchar_t and lParam is the output buffer.
// Returns TRUE when the current page has a usable directory that fits.
constexpr UINT NPPM_GETPAGEDIRECTORY = WM_USER + 1285;
// Get returns a borrowed string or null. Set copies the string in lParam
// (null clears it). Both calls use wParam = 0.
constexpr UINT NPPM_GETBOTTOMPANELSESSION = WM_USER + 1286;
constexpr UINT NPPM_SETBOTTOMPANELSESSION = WM_USER + 1287;

// Pass the plugin panel HWND in lParam, wParam = 0. Returns a native child
// tab strip, or null on failure. The panel owns its items and forwards
// WM_DRAWITEM for this strip to the returned HWND.
constexpr UINT NPPM_CREATEPANELTABBAR = WM_USER + 1288;
// Sent synchronously to the panel. wParam = item index, lParam = strip HWND.
// The panel decides whether to close the item and updates the strip itself.
constexpr UINT NPPM_PANELTABCLOSE = WM_USER + 1289;

// Optional UI-thread exports for a plugin's non-document switcher group.
// enumerateSwitcherItems emits borrowed titles in display order, without
// showing a window. IDs are nonzero, stable for the item's lifetime and
// never recycled. activateSwitcherItem must reject a closed item.
using SwitcherItemReceiver = void (__cdecl *)(void* context, UINT_PTR id, const wchar_t* title, BOOL active);
using EnumerateSwitcherItems = void (__cdecl *)(UINT version, HWND focus, BOOL recentFirst,
	SwitcherItemReceiver emit, void* context);
using ActivateSwitcherItem = BOOL (__cdecl *)(UINT version, UINT_PTR id);

struct PageSavedFile
{
	const wchar_t* path;
	const wchar_t* backup;
	int encoding;
	BOOL readOnly;
	FILETIME timestamp;
};

enum class PageTextField : UINT { title, type, identity, directory };
using PageTextReceiver = void (*)(void*, const wchar_t*);
using PageDocumentReceiver = void (*)(void*, void*);

struct PageReturnFocus
{
	void* page;
	HWND editor;
	int controlId;
};

// Embed NPP_DOCUMENT_PAGES RCDATA { 1 } to load before session restore. Export
// getDocumentPageProvider(version) to return this immutable table for that
// version. Keep the module loaded through SHUTDOWN. Page and document tokens
// are opaque. Text, arrays and request data are borrowed only for the call.
struct DocumentPageProvider
{
	// Return the host tab token from open(), or null for an unhandled record.
	void* (*restore)(HWND, const wchar_t*, const wchar_t*, const PageSavedFile*, size_t);
	void (*release)(void*);
	void (*text)(void*, PageTextField, HWND, PageTextReceiver, void*);
	HWND (*window)(void*, HWND editor, HWND parent);
	void (*hide)(void*, HWND);
	BOOL (*visible)(void*, HWND);
	BOOL (*contains)(void*, HWND, HWND);
	void (*detach)(void*, HWND);
	BOOL (*translate)(void*, MSG*);
	void (*themeChanged)(void*);
	HWND (*focusControl)(void*, HWND, int);
	PageReturnFocus (*returnFocus)(void*);
	void (*documents)(void*, PageDocumentReceiver, void*);
	void* (*documentView)(void*, void*);
	void (*documentChanged)(void*, void*, int);
	void (*documentSaved)(void*, void*);
	BOOL (*dirty)(void*);
};
using GetDocumentPageProvider = const DocumentPageProvider* (__cdecl *)(UINT);

struct PageCloseRequest
{
	const DocumentPageProvider* provider;
	void* page;
};

// Optional exports for staged session restoration. Title lookup must only
// decode the saved identity. Loading refers to the first usable view.
using GetDocumentPageTitle = BOOL (__cdecl *)(UINT, const wchar_t*, const wchar_t*, PageTextReceiver, void*);
// Optional. Rename only this page label, never the backing file.
using RenameDocumentPage = void (__cdecl *)(UINT version, void* token, HWND owner);
// Optional. Open a separate page for a split command. Explicit clones still
// display the same BufferID. Return TRUE if handled, including a reported error.
using SplitDocumentPage = BOOL (__cdecl *)(UINT version, void* token, HWND destinationEditor);
// Optional. Return an existing plugin command ID for this tab's context menu, or zero.
using GetDocumentPageTabCommand = UINT (__cdecl *)(UINT version, void* token);
using IsDocumentPageLoading = BOOL (__cdecl *)(UINT, void*, HWND);

struct PageOpenRequest
{
	const DocumentPageProvider* provider;
	HWND editor; // null selects the current view
	BOOL activate;
	BOOL searchOtherView;
	BOOL focus;
	void* request;
	// Called only for pages of this provider. A positive result reuses the tab,
	// zero continues the search, and a negative result aborts opening.
	int (*reuse)(void* request, void* page);
	// On success the host owes exactly one release(), including failed opens.
	void* (*create)(void* request, HWND editor);
};

struct DocumentPageApi
{
	void* host;
	const PageEditorApi* editors;
	const PageShortcutApi* shortcuts;
	void* (*open)(void* host, const PageOpenRequest*, HWND* selectedWindow);
	void (*updateTitle)(const DocumentPageProvider*, void* page);
	int (*scaleX)(int);
	int (*dpiY)();
	BOOL (*darkMode)();
	COLORREF (*mutedText)();
	COLORREF (*hotBackground)();
	COLORREF (*edge)();
	COLORREF (*text)();
	void (*themeTitleBar)(HWND);
	BOOL (*permitsFocus)();
	void* (*suppressActivation)();
	void (*restoreActivation)(void*);
};
