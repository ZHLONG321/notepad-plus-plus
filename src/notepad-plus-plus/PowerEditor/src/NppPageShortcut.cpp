// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "MISC/PluginsManager/PageShortcutApi.h"
#include "MISC/PluginsManager/PluginsManager.h"
#include <algorithm>
#include <limits>
#include <unordered_set>

static_assert(PageShortcutPreviousDocument == IDC_PREV_DOC);
static_assert(PageShortcutNextDocument == IDC_NEXT_DOC);

namespace
{
	struct Registration
	{
		PluginInfo& plugin;
		const std::vector<PluginInfo*>& loaded;
		const std::vector<generic_string>& discovered;
	};
	thread_local const Registration* registration = nullptr;
	// These IDs identify mapper entries and never enter a WM_COMMAND or accelerator table.
	int nextPageShortcutId = 0x10000;

	BOOL __cdecl registerPageShortcuts(LPCWSTR moduleName, const PageShortcutEntry* entries, UINT count)
	{
		if (!registration || !moduleName || !*moduleName || !entries || !count)
			return FALSE;
		auto& plugin = registration->plugin;
		if (!plugin._shortcutModule.empty())
			return FALSE;

		for (const auto& module : registration->discovered)
			if (generic_stricmp(module.c_str(), plugin._moduleName.c_str()) != 0 &&
				generic_stricmp(module.c_str(), moduleName) == 0)
				return FALSE;
		for (const auto* loaded : registration->loaded)
			if (generic_stricmp(loaded->shortcutModule(), moduleName) == 0 ||
				generic_stricmp(loaded->_moduleName.c_str(), moduleName) == 0)
				return FALSE;
		if (count > static_cast<UINT>((std::numeric_limits<int>::max)() - nextPageShortcutId))
			return FALSE;

		std::unordered_set<WORD> ids;
		std::vector<PluginCmdShortcut> shortcuts;
		shortcuts.reserve(count);
		int shortcutId = nextPageShortcutId;
		for (UINT i = 0; i < count; ++i)
		{
			const auto& entry = entries[i];
			const auto& key = entry.binding;
			if (!entry.name || !*entry.name || key.key > 0xff || !ids.insert(entry.id).second)
				return FALSE;
			shortcuts.emplace_back(Shortcut(entry.name, key.control != FALSE, key.alt != FALSE,
				key.shift != FALSE, static_cast<UCHAR>(key.key)), shortcutId++, moduleName, entry.id,
				PluginCmdShortcut::Scope::Page);
		}
		plugin._shortcutModule = moduleName;
		plugin._pageShortcuts = std::move(shortcuts);
		nextPageShortcutId = shortcutId;
		return TRUE;
	}

	bool matches(const PageShortcutKey& key, const KeyCombo& binding)
	{
		return binding._key && key.key == binding._key && (key.control != FALSE) == binding._isCtrl &&
			(key.alt != FALSE) == binding._isAlt && (key.shift != FALSE) == binding._isShift;
	}

	bool isLocalShortcut(const PluginCmdShortcut& shortcut, LPCWSTR moduleName)
	{
		return shortcut.isPageShortcut() && generic_stricmp(shortcut.getModuleName(), moduleName) == 0;
	}

	UINT __cdecl matchPageShortcut(LPCWSTR moduleName, const PageShortcutKey* key, const UINT* preferredIds, UINT count)
	{
		if (!moduleName || !key || (count && !preferredIds))
			return count ? count : 1;
		UINT best = count;
		for (const auto& shortcut : NppParameters::getInstance().getPluginCommandList())
		{
			if (!isLocalShortcut(shortcut, moduleName) || !matches(*key, shortcut.getKeyCombo()))
				continue;
			if (count == 0)
				return 0;
			const auto* match = std::find(preferredIds, preferredIds + best, static_cast<UINT>(shortcut.getInternalID()));
			best = static_cast<UINT>(match - preferredIds);
			if (best == 0)
				break;
		}
		return count ? best : 1;
	}

	UINT __cdecl matchMenuShortcut(const PageShortcutKey* key, const UINT* commandIds, UINT count)
	{
		if (!key || !commandIds)
			return 0;
		for (const auto& shortcut : NppParameters::getInstance().getUserShortcuts())
		{
			const auto id = shortcut.getID();
			if (matches(*key, shortcut.getKeyCombo()) && std::find(commandIds, commandIds + count, id) != commandIds + count)
				return id;
		}
		return 0;
	}

	BOOL __cdecl matchesBinding(PageShortcutKind kind, UINT id, const PageShortcutKey* key)
	{
		if (!key)
			return FALSE;
		auto& params = NppParameters::getInstance();
		if (kind == PageShortcutMenu)
		{
			const auto& shortcuts = params.getUserShortcuts();
			const auto command = std::find_if(shortcuts.begin(), shortcuts.end(), [id](const auto& shortcut) { return shortcut.getID() == id; });
			return command != shortcuts.end() && matches(*key, command->getKeyCombo());
		}
		if (kind == PageShortcutEditor)
			for (const auto& shortcut : params.getScintillaKeyList())
			{
				if (shortcut.getScintillaKeyID() != id)
					continue;
				for (size_t i = 0; i < shortcut.getSize(); ++i)
					if (matches(*key, shortcut.getKeyComboByIndex(i)))
						return TRUE;
				break;
			}
		return FALSE;
	}

	UINT copyLabel(const generic_string& label, LPWSTR buffer, UINT capacity)
	{
		const auto required = static_cast<UINT>(label.size() + 1);
		if (buffer && capacity >= required)
			std::copy_n(label.c_str(), required, buffer);
		return required;
	}

	UINT __cdecl getLabel(PageShortcutKind kind, LPCWSTR moduleName, UINT id, LPWSTR buffer, UINT capacity)
	{
		auto& params = NppParameters::getInstance();
		switch (kind)
		{
		case PageShortcutMenu:
			for (const auto& shortcut : params.getUserShortcuts())
				if (shortcut.getID() == id)
					return copyLabel(shortcut.toString(), buffer, capacity);
			break;
		case PageShortcutEditor:
			for (const auto& shortcut : params.getScintillaKeyList())
				if (shortcut.getScintillaKeyID() == id)
					return copyLabel(shortcut.toString(), buffer, capacity);
			break;
		case PageShortcutLocal:
			if (!moduleName)
				break;
			for (const auto& shortcut : params.getPluginCommandList())
				if (isLocalShortcut(shortcut, moduleName) && static_cast<UINT>(shortcut.getInternalID()) == id)
					return copyLabel(shortcut.toString(), buffer, capacity);
			break;
		}
		return 0;
	}
}

void setPluginInfoWithPageShortcuts(PluginInfo& plugin, const NppData& nppData,
	const std::vector<PluginInfo*>& loaded, const std::vector<generic_string>& discovered)
{
	const Registration current{plugin, loaded, discovered};
	const auto* previous = std::exchange(registration, &current);
	struct RestoreRegistration
	{
		const Registration* previous;
		~RestoreRegistration() { registration = previous; }
	} restore{previous};
	plugin._pFuncSetInfo(nppData);
}

const PageShortcutApi& pageShortcutApi()
{
	static const PageShortcutApi api{registerPageShortcuts, matchPageShortcut, matchMenuShortcut, matchesBinding, getLabel};
	return api;
}
