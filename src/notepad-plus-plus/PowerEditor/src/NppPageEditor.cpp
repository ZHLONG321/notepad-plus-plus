// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "MISC/PluginsManager/PageEditorApi.h"
#include "ScintillaEditView.h"
#include "resource.h"
#include <shlwapi.h>

namespace
{
	ScintillaEditView& view(PageEditorHandle editor)
	{
		return *static_cast<ScintillaEditView*>(editor);
	}

	Buffer& buffer(PageDocumentHandle document)
	{
		return *static_cast<Buffer*>(document);
	}

	static_assert(int(PageDocumentChangedUnicode) == int(BufferChangeUnicode));
	static_assert(int(PageDocumentChangedReadOnly) == int(BufferChangeReadonly));
	static_assert(int(PageDocumentChangedTimestamp) == int(BufferChangeTimestamp));
	static_assert(int(PageDocumentChangedFilename) == int(BufferChangeFilename));
	static_assert(int(PageDocumentChangedContent) == int(BufferChangeContent));

	void releaseEditor(ScintillaEditView& editor)
	{
		const auto document = editor.getCurrentBufferID();
		if (document && document->hasPageDocumentReferences() && !document->isPageInput())
			document->removePageDocumentReference();
		editor.destroy();
		if (document) MainFileManager.closeBuffer(document, &editor);
	}

	PageEditorHandle createEditor(HINSTANCE, HWND parent, const wchar_t* name)
	{
		std::unique_ptr<ScintillaEditView> editor;
		try {
			editor = std::make_unique<ScintillaEditView>();
			editor->init(GetModuleHandleW(nullptr), parent, false, name);
			editor->getCurrentBuffer()->setPageInput();
			return editor.release();
		} catch (...) {
			if (editor) releaseEditor(*editor);
			return nullptr;
		}
	}

	void destroyEditor(PageEditorHandle handle)
	{
		std::unique_ptr<ScintillaEditView> editor(static_cast<ScintillaEditView*>(handle));
		if (editor) releaseEditor(*editor);
	}

	PageDocumentHandle attachDocument(PageEditorHandle handle, const wchar_t* path, const PageDocumentRestore* restore)
	{
		auto& editor = view(handle);
		const auto previous = editor.getCurrentBufferID();
		auto document = MainFileManager.getBufferFromName(path, true);
		try {
			if (!document) {
				const bool saved = restore && restore->backup && *restore->backup && PathFileExistsW(restore->backup);
				document = MainFileManager.loadFile(path, 0, restore ? restore->encoding : -1,
					saved ? restore->backup : nullptr, restore ? restore->timestamp : FILETIME{});
				if (!document) return nullptr;
				if (restore) document->setUserReadOnly(restore->readOnly != FALSE);
				if (saved) {
					document->setLoadedDirty(true);
					document->setDirty(true);
				}
			}
			if (document == previous) return document;
			MainFileManager.addBufferReference(document, &editor);
			try {
				editor.activateBuffer(document);
			} catch (...) {
				if (editor.getCurrentBufferID() == document) editor.activateBuffer(previous);
				MainFileManager.closeBuffer(document, &editor);
				throw;
			}
			if (!previous->isPageInput()) previous->removePageDocumentReference();
			MainFileManager.closeBuffer(previous, &editor);
			document->addPageDocumentReference();
			return document;
		} catch (...) {
			return nullptr;
		}
	}

	void styleEditor(PageEditorHandle handle)
	{
		auto& editor = view(handle);
		if (!editor.getHSelf() || !editor.getCurrentBuffer()) return;
		auto& params = NppParameters::getInstance();
		const auto& settings = params.getSVP();
		editor.defineDocType(editor.getCurrentBuffer()->getLangType(), true);
		editor.performGlobalStyles(true);
		editor.showWSAndTab(settings._whiteSpaceShow);
		editor.showEOL(settings._eolShow);
		editor.showIndentGuideLine(settings._indentGuideLineShow);
		editor.execute(SCI_SETFONTQUALITY, settings._doSmoothFont ? SC_EFF_QUALITY_LCD_OPTIMIZED : SC_EFF_QUALITY_DEFAULT);
		editor.execute(SCI_SETCARETLINEVISIBLE, settings._currentLineHilitingShow);
		editor.execute(SCI_SETCARETLINEVISIBLEALWAYS, TRUE);
		editor.execute(SCI_SETMULTIPLESELECTION, params.getNppGUI()._enableMultiSelection);
		editor.execute(SCI_SETADDITIONALSELECTIONTYPING, TRUE);
		editor.execute(SCI_SETMULTIPASTE, SC_MULTIPASTE_EACH);
	}

	void setLanguageFromPath(PageEditorHandle handle, const wchar_t* path)
	{
		auto& editor = view(handle);
		if (!editor.getHSelf()) return;
		const auto document = editor.getCurrentBuffer();
		if (!document || !document->setPageInputLanguage(path)) return;
		editor.defineDocType(document->getLangType(), true);
		if (document->getLangType() == L_TEXT) {
			// The null lexer styles only the last byte. Keep indicators and
			// line visibility when removing the old lexer styles.
			editor.execute(SCI_STARTSTYLING, 0);
			editor.execute(SCI_SETSTYLING, editor.execute(SCI_GETLENGTH), 0);
		} else {
			editor.execute(SCI_COLOURISE, 0, -1);
		}
	}

	PageTextEncoding encoding(const Buffer& document)
	{
		if (document.getEncoding() != -1) return PageTextEncodingOther;
		switch (document.getUnicodeMode()) {
		case uniCookie: case uni7Bit: case uni8Bit: return PageTextEncodingUtf8;
		case uniUTF8: return PageTextEncodingUtf8Bom;
		case uni16LE: return PageTextEncodingUtf16LE;
		case uni16BE: return PageTextEncodingUtf16BE;
		default: return PageTextEncodingOther;
		}
	}

	PageDocumentInfo documentInfo(PageDocumentHandle handle)
	{
		const auto& document = buffer(handle);
		unsigned flags = 0;
		if (document.isDirty()) flags |= PageDocumentDirty;
		if (document.isLoadedDirty()) flags |= PageDocumentLoadedDirty;
		if (document.isReadOnly()) flags |= PageDocumentReadOnly;
		if (document.getUserReadOnly()) flags |= PageDocumentUserReadOnly;
		if (document.isUntitled()) flags |= PageDocumentUntitled;
		if (document.isMonitoringOn()) flags |= PageDocumentMonitored;
		if (!document.getBackupFileName().empty()) flags |= PageDocumentHasBackup;
		return {document.getFullPathName(), flags, document.getEncoding(), encoding(document)};
	}

	void activateView(HWND editor)
	{
		SendMessageW(GetAncestor(editor, GA_ROOT), NPPM_INTERNAL_SWITCHVIEWFROMHWND, 0, reinterpret_cast<LPARAM>(editor));
	}

	BOOL isActivePage(HWND editor, HWND child)
	{
		const auto document = reinterpret_cast<Buffer*>(SendMessageW(GetAncestor(editor, GA_ROOT), NPPM_GETCURRENTBUFFERID, 0, 0));
		return document && document->page() && document->page()->contains(editor, child);
	}
}

const PageEditorApi& pageEditorApi()
{
	static const PageEditorApi api{
		sizeof(PageEditorApi),
		createEditor,
		destroyEditor,
		[](PageEditorHandle editor) { return view(editor).getHSelf(); },
		[](PageEditorHandle editor, UINT message, WPARAM wParam, LPARAM lParam) { return view(editor).execute(message, wParam, lParam); },
		[](PageEditorHandle editor) -> PageDocumentHandle { return view(editor).getCurrentBufferID(); },
		attachDocument,
		[](PageEditorHandle editor, PageDocumentHandle document, int mask) { view(editor).bufferUpdated(&buffer(document), mask); },
		[](PageEditorHandle editor) { view(editor).restoreCurrentPosPostStep(); },
		styleEditor,
		setLanguageFromPath,
		ScintillaEditView::applyTextAppearance,
		[] { return MainFileManager.getNbBuffers(); },
		[](size_t index) -> PageDocumentHandle { return MainFileManager.getBufferByIndex(index); },
		[](const wchar_t* path, BOOL includeHidden) -> PageDocumentHandle { return MainFileManager.getBufferFromName(path, includeHidden != FALSE); },
		documentInfo,
		[](PageDocumentHandle document, BOOL dirty) { buffer(document).setDirty(dirty != FALSE); },
		[](PageDocumentHandle document, BOOL readOnly) { buffer(document).setUserReadOnly(readOnly != FALSE); },
		[](PageDocumentHandle document) {
			auto& file = buffer(document);
			file.clearPageMargin();
			file.setModifiedStatus(true);
		},
		activateView,
		isActivePage,
		[](PageDocumentHandle document, const char* const* labels, size_t count, PageMarginCallback callback, void* context) -> BOOL {
			return buffer(document).setPageMargin(labels, count, callback, context);
		},
		[](PageDocumentHandle document, PageMarginCallback callback) -> BOOL { return buffer(document).hasPageMargin(callback); },
		[](PageDocumentHandle document, PageMarginCallback callback) {
			if (buffer(document).hasPageMargin(callback)) buffer(document).clearPageMargin();
		},
		[](PageMarginCallback callback) {
			for (size_t index = 0; index < MainFileManager.getNbBuffers(); ++index) {
				auto document = MainFileManager.getBufferByIndex(index);
				if (document->hasPageMargin(callback)) document->clearPageMargin();
			}
		},
	};
	return api;
}
