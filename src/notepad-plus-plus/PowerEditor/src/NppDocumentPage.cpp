// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "Notepad_plus_Window.h"
#include "GitWorkspace/GitWorkspacePage.h"
#include "GitWorkspace/GitTabIdentity.h"
#include "GitWorkspace/GitDiffPage.h"
#include <shobjidl.h>
#include <algorithm>

namespace
{
	bool sameWorktree(std::wstring left, std::wstring right)
	{
		std::replace(left.begin(), left.end(), L'/', L'\\');
		std::replace(right.begin(), right.end(), L'/', L'\\');
		return OrdinalIgnoreCaseCompareStrings(left.c_str(), right.c_str()) == 0;
	}
}

BufferID Notepad_plus::openGitWorkspace(const generic_string& folder, int view, bool activate,
	const generic_string& base, const generic_string& target)
{
	const auto comparison = !base.empty() && !target.empty() ? branchPageIdentity(folder, base, target) : std::wstring{};
	BufferID id = BUFFER_INVALID;
	for (auto candidateView : {view, otherFromView(view)})
	{
		// During session restore a workspace may belong to either tab strip.
		if (!activate && candidateView != view) break;
		DocTabView& tabs = candidateView == MAIN_VIEW ? _mainDocTab : _subDocTab;
		for (size_t index = 0; index < tabs.nbItem(); ++index)
		{
			BufferID candidate = tabs.getBufferByIndex(index);
			auto page = candidate->page();
			if (page && (comparison.empty() ? page->type() == L"git-workspace" && sameWorktree(page->identity(), folder) :
				page->type() == L"git-branches" && page->identity() == comparison))
			{
				id = candidate;
				view = candidateView;
				break;
			}
		}
		if (id) break;
	}
	if (!id)
	{
		id = MainFileManager.newEmptyDocument();
		id->setPage(makeGitWorkspacePage(folder, [this, id](GitWorkspace::DiffSelection selection, HWND editor, int controlId, bool activate) {
			int view = editor == _mainEditView.getHSelf() ? MAIN_VIEW : SUB_VIEW;
			openGitDiff(std::move(selection), view, activate, {}, {id->pageHandle(), editor, controlId});
		}, [this](HWND editor, const std::wstring& root, const std::wstring& from, const std::wstring& to) {
			const auto opened = openGitWorkspace(root, editor == _mainEditView.getHSelf() ? MAIN_VIEW : SUB_VIEW, true, from, to);
			return opened->page()->window(_pEditView->getHSelf(), _pPublicInterface->getHSelf(), _pPublicInterface->getHinst());
		}, base, target));
		loadBufferIntoView(id, view);
	}
	if (activate)
	{
		showView(view);
		switchEditViewTo(view);
		activateBuffer(id, view);
	}
	return id;
}

BufferID Notepad_plus::openGitDiff(GitWorkspace::DiffSelection selection, int view, bool activate,
	const std::vector<PageFileState>& restore, PageFocusTarget origin)
{
	ScintillaEditView& editor = view == MAIN_VIEW ? _mainEditView : _subEditView;
	DocTabView& tabs = view == MAIN_VIEW ? _mainDocTab : _subDocTab;
	BufferID id = BUFFER_INVALID;
	for (size_t i = 0; i < tabs.nbItem(); ++i)
	{
		auto candidate = tabs.getBufferByIndex(i);
		if (candidate->page() && reuseGitDiffPage(*candidate->page(), selection, origin))
		{
			id = candidate;
			if (selection.preview) tabs.bufferUpdated(id, BufferChangeFilename);
			break;
		}
	}
	if (!id)
	{
		if (selection.preview && !activate) return BUFFER_INVALID;
		auto page = makeGitDiffPage(std::move(selection), editor.getHSelf(), _pPublicInterface->getHSelf(),
			_pPublicInterface->getHinst(), restore, std::move(origin));
		id = MainFileManager.newEmptyDocument();
		id->setPage(std::move(page));
		loadBufferIntoView(id, view);
	}
	if (activate)
	{
		showView(view);
		switchEditViewTo(view);
		activateBuffer(id, view);
		editor.getFocus();
	}
	return id;
}

void Notepad_plus::restorePageFocus(const PageFocusTarget& target)
{
	auto page = target.page.lock();
	if (!page || !IsWindowEnabled(_pPublicInterface->getHSelf())) return;
	const int originView = target.editor == _subEditView.getHSelf() ? SUB_VIEW : MAIN_VIEW;
	for (int view : {originView, otherFromView(originView)})
	{
		auto& tabs = view == MAIN_VIEW ? _mainDocTab : _subDocTab;
		auto& editor = view == MAIN_VIEW ? _mainEditView : _subEditView;
		for (size_t i = 0; i < tabs.nbItem(); ++i)
		{
			auto id = tabs.getBufferByIndex(i);
			if (id->page() != page.get()) continue;
			showView(view);
			switchEditViewTo(view);
			activateBuffer(id, view);
			if (auto control = page->focusControl(editor.getHSelf(), target.controlId))
			{
				if (StartupNoActivate::permitsFocus()) SetFocus(control);
			}
			return;
		}
	}
}

BufferID Notepad_plus::restoreDocumentPage(const sessionFileInfo& info, int view, bool snapshot)
{
	try {
		if (info._pageType == L"git-workspace") return openGitWorkspace(info._fileName, view, false);
		if (info._pageType == L"git-branches") {
			size_t offset = 0;
			const auto folder = GitWorkspace::readField(info._fileName, offset);
			const auto base = GitWorkspace::readField(info._fileName, offset);
			const auto target = GitWorkspace::readField(info._fileName, offset);
			if (offset != info._fileName.size() || folder.empty() || base.empty() || target.empty())
				throw std::runtime_error("Invalid saved branch comparison.");
			return openGitWorkspace(folder, view, false, base, target);
		}
		if (info._pageType == L"git-diff") {
			auto files = info._pageFiles;
			if (!snapshot) for (auto& file : files) file.backup.clear();
			return openGitDiff(restoreGitDiffSelection(info._fileName), view, false, files);
		}
	} catch (const std::exception& error) {
		MessageBoxW(_pPublicInterface->getHSelf(), GitWorkspace::fromUtf8(error.what()).c_str(), L"Restore Git Tab", MB_OK | MB_ICONERROR);
	}
	return BUFFER_INVALID;
}

void Notepad_plus::notifyPageDocuments(Buffer* buffer, int mask)
{
	if (!buffer->hasPageDocumentReferences()) return;
	for (size_t i = 0; i < MainFileManager.getNbBuffers(); ++i) {
		auto pageBuffer = MainFileManager.getBufferByIndex(i);
		if (!pageBuffer->page() || !pageBuffer->page()->documentView(buffer)) continue;
		pageBuffer->page()->documentChanged(buffer, mask);
		if (mask & (BufferChangeDirty | BufferChangeFilename | BufferChangeReadonly)) {
			_mainDocTab.bufferUpdated(pageBuffer, BufferChangeDirty);
			_subDocTab.bufferUpdated(pageBuffer, BufferChangeDirty);
		}
	}
	if (mask & (BufferChangeDirty | BufferChangeReadonly)) checkDocState();
}

bool Notepad_plus::confirmPageClose(BufferID id, bool snapshot, bool& noSaveToAll, bool& saveToAll, std::unordered_set<BufferID>& checked)
{
	for (auto buffer : id->page()->documents()) {
		if (noSaveToAll || !buffer->isDirty() || !checked.insert(buffer).second) continue;
		// Ordinary file tabs already own the prompt and keep the shared
		// document alive. Only documents held solely by pages need it here.
		if (_mainDocTab.getIndexByBuffer(buffer) >= 0 || _subDocTab.getIndexByBuffer(buffer) >= 0) continue;
		if (snapshot && !buffer->getBackupFileName().empty() && PathFileExists(buffer->getBackupFileName().c_str())) continue;
		int answer = saveToAll ? IDYES : doSaveOrNot(buffer->getFullPathName(), MainFileManager.getNbDirtyBuffers() > 1);
		if (answer == IDCANCEL) return false;
		if ((answer == IDYES || answer == IDRETRY) && !fileSave(buffer)) return false;
		if (answer == IDRETRY) saveToAll = true;
		if (answer == IDIGNORE) noSaveToAll = true;
	}
	return true;
}

void Notepad_plus::closePagesForDocument(Buffer* buffer)
{
	std::vector<std::pair<BufferID, int>> pages;
	for (int view : {otherView(), currentView()}) {
		auto& tabs = view == MAIN_VIEW ? _mainDocTab : _subDocTab;
		for (size_t i = 0; i < tabs.nbItem(); ++i) {
			auto candidate = tabs.getBufferByIndex(i);
			if (candidate->page() && candidate->page()->documentView(buffer)) pages.emplace_back(candidate, view);
		}
	}
	for (const auto& page : pages) doClose(page.first, page.second, NppParameters::getInstance().getNppGUI().isSnapshotMode());
}

std::wstring chooseGitFolder(HWND owner, const wchar_t* title)
{
	IFileOpenDialog* dialog = nullptr;
	if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
	DWORD options = 0;
	dialog->GetOptions(&options);
	dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
	dialog->SetTitle(title);
	std::wstring folder;
	if (SUCCEEDED(dialog->Show(owner)))
	{
		IShellItem* item = nullptr;
		if (SUCCEEDED(dialog->GetResult(&item)))
		{
			PWSTR path = nullptr;
			if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
			{
				folder = path;
				CoTaskMemFree(path);
			}
			item->Release();
		}
	}
	dialog->Release();
	return folder;
}

void Notepad_plus::chooseGitWorkspace()
{
	const auto folder = chooseGitFolder(_pPublicInterface->getHSelf(), L"Open Git Folder");
	if (folder.empty()) return;
	try
	{
		std::atomic_bool cancelled{false};
		const auto mappings = folder + L"\\.idea\\vcs.xml";
		// A project opened below a worktree can have its own mapped roots.
		openGitWorkspace(GetFileAttributesW(mappings.c_str()) != INVALID_FILE_ATTRIBUTES ?
			folder : GitWorkspace::worktreeRoot(folder, cancelled), currentView());
	}
	catch (const std::exception& error)
	{
		MessageBoxW(_pPublicInterface->getHSelf(), GitWorkspace::fromUtf8(error.what()).c_str(), L"Open Git Folder", MB_OK | MB_ICONERROR);
	}
}

bool Notepad_plus::translatePageMessage(MSG& message) const
{
	// Search both visible contexts: focus can move into the other view before
	// the host has updated its active-view pointers.
	for (const ScintillaEditView* editor : {&_mainEditView, &_subEditView})
	{
		Buffer* buffer = MainFileManager.getBufferByID(editor->getCurrentBufferID());
		if (buffer && buffer->page() && buffer->page()->translate(message)) return true;
	}
	return false;
}
