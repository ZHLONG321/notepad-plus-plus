// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitControls.h"
#include "PluginEditor.h"

namespace GitWorkspace
{
	class GitCodeEditor
	{
	public:
		GitCodeEditor() = default;
		GitCodeEditor(const GitCodeEditor&) = delete;
		GitCodeEditor& operator=(const GitCodeEditor&) = delete;


		HWND create(HWND parent, HINSTANCE instance, int id, const wchar_t* name)
		{
			destroy();
			_editor.init(instance, parent, name);
			const auto window = _editor.getHSelf();
			SetWindowLongPtrW(window, GWLP_ID, id);
			SetWindowLongPtrW(window, GWL_STYLE, GetWindowLongPtrW(window, GWL_STYLE) | WS_TABSTOP | WS_CLIPSIBLINGS);
			_editor.execute(SCI_USEPOPUP, SC_POPUP_NEVER);
			_editor.execute(SCI_SETCODEPAGE, SC_CP_UTF8);
			_editor.execute(SCI_SETWRAPMODE, SC_WRAP_NONE);
			hideEditorScrollbars(window);
			for (int margin = 0; margin < 3; ++margin)
				_editor.execute(SCI_SETMARGINWIDTHN, margin, 0);
			_editor.execute(SCI_SETSCROLLWIDTH, 1);
			_editor.execute(SCI_SETSCROLLWIDTHTRACKING, TRUE);
			language(L"");
			theme();
			ShowWindow(window, SW_SHOWNA);
			return window;
		}

		void destroy()
		{
			_editor.destroy();
		}

		void language(const std::wstring& path)
		{
			setCodeLanguage(_editor, path);
		}

		void theme()
		{
			styleCodeEditor(_editor);
		}

	private:
		PluginEditor _editor;
	};
}
