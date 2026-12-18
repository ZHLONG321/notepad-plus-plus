// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "PluginHost.h"
#include <stdexcept>
#include <string>

namespace GitWorkspace
{
	inline const PageEditorApi& editorApi()
	{
		return *pageHost->editors;
	}

	inline bool documentHas(PageDocumentHandle document, unsigned flags)
	{
		return (editorApi().documentInfo(document).flags & flags) != 0;
	}

	class PluginEditor
	{
	public:
		PluginEditor() = default;
		PluginEditor(const PluginEditor&) = delete;
		PluginEditor& operator=(const PluginEditor&) = delete;
		~PluginEditor() { destroy(); }

		void init(HINSTANCE instance, HWND parent, const wchar_t* name = L"Notepad++")
		{
			_editor = editorApi().create(instance, parent, name);
			if (!_editor) throw std::runtime_error("Cannot create the editor window.");
		}

		void destroy()
		{
			if (!_editor) return;
			editorApi().destroy(_editor);
			_editor = nullptr;
		}

		HWND getHSelf() const { return _editor ? editorApi().window(_editor) : nullptr; }
		PageEditorHandle handle() const { return _editor; }
		PageDocumentHandle document() const { return _editor ? editorApi().currentDocument(_editor) : nullptr; }

		LRESULT execute(UINT message, WPARAM wParam = 0, LPARAM lParam = 0) const
		{
			return _editor ? editorApi().send(_editor, message, wParam, lParam) : -1;
		}

	private:
		PageEditorHandle _editor = nullptr;
	};

	inline void styleCodeEditor(const PluginEditor& editor)
	{
		if (editor.handle()) editorApi().styleEditor(editor.handle());
	}

	inline void setCodeLanguage(const PluginEditor& editor, const std::wstring& path)
	{
		if (editor.handle()) editorApi().setLanguageFromPath(editor.handle(), path.c_str());
	}
}
