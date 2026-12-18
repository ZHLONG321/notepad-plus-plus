// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include <windows.h>
#include <stddef.h>

// All calls run on the UI thread. The host owns the editor and document
// objects. Document handles and returned strings are borrowed for immediate use.
using PageEditorHandle = void*;
using PageDocumentHandle = void*;

enum PageDocumentFlag : unsigned {
	PageDocumentDirty = 1 << 0,
	PageDocumentLoadedDirty = 1 << 1,
	PageDocumentReadOnly = 1 << 2,
	PageDocumentUserReadOnly = 1 << 3,
	PageDocumentUntitled = 1 << 4,
	PageDocumentMonitored = 1 << 5,
	PageDocumentHasBackup = 1 << 6,
};

enum PageDocumentChange : int {
	PageDocumentChangedUnicode = 0x008,
	PageDocumentChangedReadOnly = 0x010,
	PageDocumentChangedTimestamp = 0x040,
	PageDocumentChangedFilename = 0x080,
	PageDocumentChangedContent = 0x400,
};

enum PageTextEncoding : unsigned {
	PageTextEncodingOther,
	PageTextEncodingUtf8,
	PageTextEncodingUtf8Bom,
	PageTextEncodingUtf16LE,
	PageTextEncodingUtf16BE,
};

struct PageDocumentInfo {
	const wchar_t* path;
	unsigned flags;
	int codePage;
	PageTextEncoding encoding;
};

struct PageDocumentRestore {
	const wchar_t* backup;
	int encoding;
	BOOL readOnly;
	FILETIME timestamp;
};

enum PageMarginEvent : unsigned {
	PageMarginContextMenu,
	PageMarginReleased,
};

// The UI receives the editor and line for context menus. On release it may
// dispose of its context. A released context is never passed back to it again.
using PageMarginCallback = BOOL (CALLBACK*)(void*, PageMarginEvent, HWND, size_t);

struct PageEditorApi {
	size_t size;
	PageEditorHandle (*create)(HINSTANCE instance, HWND parent, const wchar_t* name);
	void (*destroy)(PageEditorHandle editor);
	HWND (*window)(PageEditorHandle editor);
	LRESULT (*send)(PageEditorHandle editor, UINT message, WPARAM wParam, LPARAM lParam);
	PageDocumentHandle (*currentDocument)(PageEditorHandle editor);
	PageDocumentHandle (*attachDocument)(PageEditorHandle editor, const wchar_t* path, const PageDocumentRestore* restore);
	void (*updateEditor)(PageEditorHandle editor, PageDocumentHandle document, int changes);
	void (*restorePositionAfterPaint)(PageEditorHandle editor);
	void (*styleEditor)(PageEditorHandle editor);
	void (*setLanguageFromPath)(PageEditorHandle editor, const wchar_t* path);
	void (*applyTextAppearance)(HWND editor);
	size_t (*documentCount)();
	PageDocumentHandle (*documentAt)(size_t index);
	PageDocumentHandle (*findDocument)(const wchar_t* path, BOOL includeHidden);
	PageDocumentInfo (*documentInfo)(PageDocumentHandle document);
	void (*setDirty)(PageDocumentHandle document, BOOL dirty);
	void (*setUserReadOnly)(PageDocumentHandle document, BOOL readOnly);
	void (*markTextChanged)(PageDocumentHandle document);
	void (*activateView)(HWND editor);
	BOOL (*isActivePage)(HWND editor, HWND child);
	BOOL (*setMargin)(PageDocumentHandle document, const char* const* labels, size_t count, PageMarginCallback callback, void* context);
	BOOL (*hasMargin)(PageDocumentHandle document, PageMarginCallback callback);
	void (*clearMargin)(PageDocumentHandle document, PageMarginCallback callback);
	void (*clearMargins)(PageMarginCallback callback);
};
