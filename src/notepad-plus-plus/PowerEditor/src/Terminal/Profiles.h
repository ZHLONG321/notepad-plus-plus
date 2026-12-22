// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include <windows.h>
#include <optional>
#include <string>
#include <vector>

namespace terminal
{
	struct TerminalFontSettings
	{
		std::wstring font;
		std::wstring fallback;
		std::wstring fallback2;
		int size100 = 1200;
		bool ligatures = true;
		int lineSpacing100 = 110;
		int columnSpacing100 = 100;
	};

	struct TerminalTypeaheadSettings
	{
		bool enabled = true;
		int latencyThresholdMs = 100;
	};

	struct TerminalViewSettings
	{
		TerminalFontSettings font;
		TerminalTypeaheadSettings typeahead;
	};

	struct Profile
	{
		std::wstring id;
		std::wstring name;
		std::wstring command;
		std::wstring directory;
		std::vector<std::wstring> environment;
		bool ssh = false;
		bool closeOnExit = true;
		bool copyOnSelect = false;
		bool middlePaste = false;
	};

	class Profiles
	{
	public:
		Profiles(HINSTANCE module, const std::wstring& configDir);

		std::vector<Profile> list() const;
		Profile defaultLocal() const;
		std::optional<Profile> newSsh(HWND owner);
		TerminalViewSettings viewSettings() const;
		bool saveFontSize(int size100) const;
		bool settings(HWND owner, bool ssh);

	private:
		HINSTANCE _module;
		std::wstring _file;
	};
}
