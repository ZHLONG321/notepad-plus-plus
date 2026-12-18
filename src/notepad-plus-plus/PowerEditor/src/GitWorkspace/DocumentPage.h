// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include <windows.h>
#include <memory>
#include <string>
#include <vector>

#include "PluginEditor.h"
class DocumentPage;
void updatePluginPageTitle(const DocumentPage& page);

struct PageFocusTarget
{
	std::weak_ptr<DocumentPage> page;
	HWND editor = nullptr;
	int controlId = 0;
};
struct PageFileState {
	std::wstring path, backup;
	int encoding = -1;
	bool readOnly = false;
	FILETIME timestamp{};
};

// A document tab can present a child window while keeping its valid BufferID.
// The host owns tab/file lifecycle; implementations own their content and windows.
class DocumentPage
{
public:
	void* ownerToken = nullptr;
	virtual ~DocumentPage() = default;
	virtual std::wstring title() const = 0;
	virtual std::wstring type() const = 0;
	virtual std::wstring identity() const = 0;
	virtual std::wstring containingDirectory(HWND) const { return {}; }
	virtual HWND window(HWND editor, HWND parent, HINSTANCE instance) = 0;
	virtual bool initialContentLoading(HWND) const noexcept { return false; }
	virtual void hide(HWND editor) = 0;
	virtual bool visible(HWND editor) const = 0;
	virtual bool contains(HWND editor, HWND target) const = 0;
	virtual void detach(HWND editor) = 0;
	virtual bool translate(MSG& message) = 0;
	virtual void themeChanged() = 0;
	virtual HWND focusControl(HWND, int) const { return nullptr; }
	virtual PageFocusTarget closeFocusTarget() const { return {}; }
	// These are live host documents, not page-owned copies. Immutable history
	// inputs and unapplied merge results are deliberately absent from this list.
	virtual std::vector<void*> documents() const { return {}; }
	virtual void* documentView(void*) const { return nullptr; }
	virtual void documentChanged(void*, int) {}
	// Called after the host has finished saving, including files opened
	// outside this page. Only schedule work while FileManager is notifying.
	virtual void documentSaved(void*) {}
	virtual bool dirty() const { return false; }
};
