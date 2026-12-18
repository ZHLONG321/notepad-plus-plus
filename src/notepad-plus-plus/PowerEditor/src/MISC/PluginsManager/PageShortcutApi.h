// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include <windows.h>

struct PageShortcutKey
{
	BOOL control;
	BOOL alt;
	BOOL shift;
	UINT key;
};

struct PageShortcutEntry
{
	WORD id;
	LPCWSTR name;
	PageShortcutKey binding;
};

enum PageShortcutKind : UINT
{
	PageShortcutMenu,
	PageShortcutEditor,
	PageShortcutLocal
};

// These two commands use the editor's non-menu command IDs.
constexpr UINT PageShortcutPreviousDocument = 50003;
constexpr UINT PageShortcutNextDocument = 50004;

struct PageShortcutApi
{
	// Call from setInfo. The module name is also the persistent shortcut group.
	// Local IDs and the plugin's getFuncsArray indices share the same group.
	BOOL (__cdecl *registerPageShortcuts)(LPCWSTR moduleName, const PageShortcutEntry* entries, UINT count);
	// Return the lowest index in preferredIds that matches, or count. An empty
	// list asks whether any shortcut in the group matches and returns 0 or 1.
	UINT (__cdecl *matchPageShortcut)(LPCWSTR moduleName, const PageShortcutKey* key, const UINT* preferredIds, UINT count);
	UINT (__cdecl *matchMenuShortcut)(const PageShortcutKey* key, const UINT* commandIds, UINT count);
	BOOL (__cdecl *matchesBinding)(PageShortcutKind kind, UINT id, const PageShortcutKey* key);
	// Returns the size including the terminator. Pass null with zero capacity
	// to obtain the required size. Zero means the shortcut was not found.
	UINT (__cdecl *getLabel)(PageShortcutKind kind, LPCWSTR moduleName, UINT id, LPWSTR buffer, UINT capacity);
};

const PageShortcutApi& pageShortcutApi();
