// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitControls.h"
#include <optional>

namespace GitWorkspace
{
	inline void styleCodeEditor(ScintillaEditView& editor)
	{
		if (!editor.getHSelf() || !editor.getCurrentBuffer()) return;
		auto& params = NppParameters::getInstance();
		const auto& view = params.getSVP();
		editor.defineDocType(editor.getCurrentBuffer()->getLangType(), true);
		editor.performGlobalStyles(true);
		editor.showWSAndTab(view._whiteSpaceShow);
		editor.showEOL(view._eolShow);
		editor.showIndentGuideLine(view._indentGuideLineShow);
		editor.execute(SCI_SETFONTQUALITY, view._doSmoothFont ? SC_EFF_QUALITY_LCD_OPTIMIZED : SC_EFF_QUALITY_DEFAULT);
		editor.execute(SCI_SETCARETLINEVISIBLE, view._currentLineHilitingShow);
		editor.execute(SCI_SETCARETLINEVISIBLEALWAYS, TRUE);
		editor.execute(SCI_SETMULTIPLESELECTION, params.getNppGUI()._enableMultiSelection);
		editor.execute(SCI_SETADDITIONALSELECTIONTYPING, TRUE);
		editor.execute(SCI_SETMULTIPASTE, SC_MULTIPASTE_EACH);
	}

	inline void setCodeLanguage(ScintillaEditView& editor, const std::wstring& path)
	{
		if (!editor.getHSelf()) return;
		const auto file = editor.getCurrentBuffer();
		if (!file || !file->setPageInputLanguage(path)) return;
		editor.defineDocType(file->getLangType(), true);
		if (file->getLangType() == L_TEXT)
		{
			// The null lexer only styles the last byte. Clear old lexer styles
			// without resetting line visibility or deleting indicators.
			editor.execute(SCI_STARTSTYLING, 0);
			editor.execute(SCI_SETSTYLING, editor.execute(SCI_GETLENGTH), 0);
		}
		else
		{
			editor.execute(SCI_COLOURISE, 0, -1);
		}
	}

	class GitCodeEditor
	{
	public:
		GitCodeEditor() = default;
		GitCodeEditor(const GitCodeEditor&) = delete;
		GitCodeEditor& operator=(const GitCodeEditor&) = delete;
		~GitCodeEditor() { destroy(); }

		HWND create(HWND parent, HINSTANCE instance, int id, const wchar_t* name)
		{
			destroy();
			_editor.emplace();
			try
			{
				auto& editor = *_editor;
				editor.init(instance, parent, false, name);
				_buffer = editor.getCurrentBufferID();
				_buffer->setPageInput();
				const auto window = editor.getHSelf();
				SetWindowLongPtrW(window, GWLP_ID, id);
				SetWindowLongPtrW(window, GWL_STYLE, GetWindowLongPtrW(window, GWL_STYLE) | WS_TABSTOP | WS_CLIPSIBLINGS);
				editor.execute(SCI_USEPOPUP, SC_POPUP_NEVER);
				editor.execute(SCI_SETCODEPAGE, SC_CP_UTF8);
				editor.execute(SCI_SETWRAPMODE, SC_WRAP_NONE);
				hideEditorScrollbars(window);
				for (int margin = 0; margin < 3; ++margin)
					editor.execute(SCI_SETMARGINWIDTHN, margin, 0);
				editor.execute(SCI_SETSCROLLWIDTH, 1);
				editor.execute(SCI_SETSCROLLWIDTHTRACKING, TRUE);
				language(L"");
				theme();
				ShowWindow(window, SW_SHOWNA);
				return editor.getHSelf();
			}
			catch (...)
			{
				if (_editor && !_buffer) _buffer = _editor->getCurrentBufferID();
				destroy();
				throw;
			}
		}

		void destroy()
		{
			if (!_editor) return;
			// WM_NCDESTROY clears the native handle even when the parent went first.
			_editor->destroy();
			if (_buffer) MainFileManager.closeBuffer(_buffer, &*_editor);
			_buffer = nullptr;
			_editor.reset();
		}

		void language(const std::wstring& path)
		{
			if (_editor) setCodeLanguage(*_editor, path);
		}

		void theme()
		{
			if (_editor) styleCodeEditor(*_editor);
		}

	private:
		std::optional<ScintillaEditView> _editor;
		BufferID _buffer = nullptr;
	};
}
