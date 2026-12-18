// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitControls.h"
#include <filesystem>
#include <shlobj.h>

namespace GitWorkspace
{
	inline bool copyText(HWND owner, const std::wstring& value)
	{
		if (value.empty() || !OpenClipboard(owner)) return false;
		bool copied = false;
		HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, (value.size() + 1) * sizeof(wchar_t));
		if (data) {
			void* pointer = GlobalLock(data);
			if (pointer) {
				memcpy(pointer, value.c_str(), (value.size() + 1) * sizeof(wchar_t));
				GlobalUnlock(data);
				if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data)) { copied = true; data = nullptr; }
			}
			if (data) GlobalFree(data);
		}
		CloseClipboard();
		return copied;
	}

	struct FileTarget {
		std::wstring root, path, original, revision;
		bool deleted = false, untracked = false, conflict = false;
		std::wstring fullPath() const {
			return (std::filesystem::path(root) / path).make_preferred().wstring();
		}
		bool onDisk() const {
			const auto attributes = GetFileAttributesW(fullPath().c_str());
			return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
		}
	};

	struct ShellApartment {
		HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
		~ShellApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
	};

	inline void showInExplorer(HWND owner, const FileTarget& file)
	{
		ShellApartment apartment;
		auto path = std::filesystem::path(file.fullPath());
		while (!path.empty() && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
			if (path == path.parent_path()) break;
			path = path.parent_path();
		}
		auto id = ILCreateFromPathW(path.c_str());
		const bool shown = id && SUCCEEDED(SHOpenFolderAndSelectItems(id, 0, nullptr, 0));
		if (id) ILFree(id);
		if (!shown) MessageBoxW(owner, path.c_str(), L"Cannot Show in Explorer", MB_OK | MB_ICONERROR);
	}

	inline void filePathActions(HWND owner, const std::vector<FileTarget>& targets, std::vector<Menu::Item>& items)
	{
		if (targets.empty()) return;
		auto selection = std::make_shared<const std::vector<FileTarget>>(targets);
		std::vector<Menu::Item> copy;
		const auto add = [&](const wchar_t* name, GitCommand id) {
			copy.emplace_back(name, true, [owner, selection, id] {
				std::wstring value;
				for (const auto& file : *selection) {
					if (!value.empty()) value += L"\r\n";
					if (id == GitCommand::CopyRelativePath) value += file.path;
					else if (id == GitCommand::CopyName) value += std::filesystem::path(file.path).filename().wstring();
					else if (id == GitCommand::CopyDirectory) value += std::filesystem::path(file.fullPath()).parent_path().wstring();
					else value += file.fullPath();
				}
				if (!copyText(owner, value)) MessageBoxW(owner, L"Cannot copy the paths to the clipboard.", L"Copy Path", MB_OK | MB_ICONWARNING);
			}, id);
		};
		add(L"Absolute Path", GitCommand::CopyFullPath);
		add(L"Path from Repository Root", GitCommand::CopyRelativePath);
		add(L"File Name", GitCommand::CopyName);
		add(L"Directory Path", GitCommand::CopyDirectory);
		items.push_back(Menu::Item::group(L"Copy Path/Reference", std::move(copy)));
		if (targets.size() == 1)
			items.emplace_back(L"Show in Explorer", true, [owner, file = targets.front()] { showInExplorer(owner, file); }, GitCommand::ShowInExplorer);
	}
}
