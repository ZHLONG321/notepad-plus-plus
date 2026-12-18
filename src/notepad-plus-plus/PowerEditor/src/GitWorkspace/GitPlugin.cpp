// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "PluginHost.h"
#include "MISC/PluginsManager/PluginInterface.h"
#include "GitWorkspacePage.h"
#include "GitTabIdentity.h"
#include "GitDiffPage.h"
#include "GitKeymap.h"
#include "AsyncRead.h"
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


void clearGitAnnotations();

namespace
{
	using Page = std::shared_ptr<DocumentPage>;
	Page retain(void* token) { return *static_cast<Page*>(token); }
	const DocumentPageProvider& provider();

	void report(const std::exception& error)
	{
		MessageBoxW(pluginOwner, GitWorkspace::fromUtf8(error.what()).c_str(), L"Git Workspace", MB_OK | MB_ICONERROR);
	}

	struct OpenRequest
	{
		std::function<bool(DocumentPage&)> reuse;
		std::function<Page(HWND)> create;
		std::exception_ptr failure;

		void* open(HWND editor, bool activate, bool bothViews, bool focus, HWND* selected = nullptr)
		{
			PageOpenRequest request{&provider(), editor, activate, bothViews, focus, this,
				[](void* context, void* token) -> int {
					auto& self = *static_cast<OpenRequest*>(context);
					try { return self.reuse(*retain(token)) ? 1 : 0; }
					catch (...) { self.failure = std::current_exception(); return -1; }
				},
				[](void* context, HWND hostEditor) -> void* {
					auto& self = *static_cast<OpenRequest*>(context);
					try {
						auto page = self.create(hostEditor);
						if (!page) return nullptr;
						auto token = new Page(page);
						page->ownerToken = token;
						return token;
					} catch (...) { self.failure = std::current_exception(); return nullptr; }
				}
			};
			auto tab = pageHost->open(pageHost->host, &request, selected);
			if (failure) std::rethrow_exception(failure);
			return tab;
		}
	};

	void* openDiff(GitWorkspace::DiffSelection selection, HWND editor, bool activate,
		const std::vector<PageFileState>& restore = {}, PageFocusTarget origin = {})
	{
		OpenRequest request;
		request.reuse = [&](DocumentPage& page) { return reuseGitDiffPage(page, selection, origin); };
		request.create = [&](HWND hostEditor) -> Page {
			if (selection.preview && !activate) return {};
			return makeGitDiffPage(std::move(selection), hostEditor, pluginOwner, pluginInstance, restore, std::move(origin));
		};
		return request.open(editor, activate, false, true);
	}

	void* openWorkspace(const std::wstring& folder, HWND editor, bool activate,
		const std::wstring& base = {}, const std::wstring& target = {}, HWND* selected = nullptr)
	{
		const auto comparison = !base.empty() && !target.empty() ? branchPageIdentity(folder, base, target) : std::wstring{};
		OpenRequest request;
		request.reuse = [&](DocumentPage& page) {
			return comparison.empty() ? page.type() == L"git-workspace" && sameWorktree(page.identity(), folder) :
				page.type() == L"git-branches" && page.identity() == comparison;
		};
		request.create = [&](HWND) {
			auto origin = std::make_shared<std::weak_ptr<DocumentPage>>();
			auto page = makeGitWorkspacePage(folder, [origin](GitWorkspace::DiffSelection selection, HWND source, int control, bool show) {
				openDiff(std::move(selection), source, show, {}, {*origin, source, control});
			}, [](HWND source, const std::wstring& root, const std::wstring& from, const std::wstring& to) {
				HWND window = nullptr;
				openWorkspace(root, source, true, from, to, &window);
				return window;
			}, base, target);
			*origin = page;
			return page;
		};
		return request.open(editor, activate, activate, false, selected);
	}

	struct BranchComparison {
		std::wstring folder, base, target;
	};

	BranchComparison readBranchComparison(const std::wstring& value)
	{
		size_t offset = 0;
		BranchComparison comparison{GitWorkspace::readField(value, offset), GitWorkspace::readField(value, offset),
			GitWorkspace::readField(value, offset)};
		if (offset != value.size() || comparison.folder.empty() || comparison.base.empty() || comparison.target.empty())
			throw std::runtime_error("Invalid saved branch comparison.");
		return comparison;
	}

	void* restore(HWND editor, const wchar_t* pageType, const wchar_t* identity, const PageSavedFile* files, size_t count)
	{
		try {
			const std::wstring type(pageType);
			if (type == L"git-workspace") return openWorkspace(identity, editor, false);
			if (type == L"git-branches") {
				const auto comparison = readBranchComparison(identity);
				return openWorkspace(comparison.folder, editor, false, comparison.base, comparison.target);
			}
			if (type == L"git-diff") {
				std::vector<PageFileState> states;
				for (size_t i = 0; i < count; ++i) {
					const auto& file = files[i];
					states.push_back({file.path, file.backup, file.encoding, file.readOnly != FALSE, file.timestamp});
				}
				return openDiff(restoreGitDiffSelection(identity), editor, false, states);
			}
		} catch (const std::exception& error) { report(error); }
		return nullptr;
	}

	const DocumentPageProvider& provider()
	{
		static const DocumentPageProvider table{
			restore,
			[](void* token) {
				auto page = static_cast<Page*>(token);
				(*page)->ownerToken = nullptr;
				delete page;
			},
			[](void* token, PageTextField field, HWND editor, PageTextReceiver receive, void* context) {
				auto page = retain(token);
				switch (field) {
					case PageTextField::title: receive(context, page->title().c_str()); break;
					case PageTextField::type: receive(context, page->type().c_str()); break;
					case PageTextField::identity: receive(context, page->identity().c_str()); break;
					case PageTextField::directory: receive(context, page->containingDirectory(editor).c_str()); break;
				}
			},
			[](void* token, HWND editor, HWND parent) -> HWND {
				try { return retain(token)->window(editor, parent, pluginInstance); }
				catch (const std::exception& error) { report(error); return nullptr; }
			},
			[](void* token, HWND editor) { retain(token)->hide(editor); },
			[](void* token, HWND editor) -> BOOL { return retain(token)->visible(editor); },
			[](void* token, HWND editor, HWND target) -> BOOL { return retain(token)->contains(editor, target); },
			[](void* token, HWND editor) { retain(token)->detach(editor); },
			[](void* token, MSG* message) -> BOOL { return retain(token)->translate(*message); },
			[](void* token) { retain(token)->themeChanged(); },
			[](void* token, HWND editor, int id) { return retain(token)->focusControl(editor, id); },
			[](void* token) -> PageReturnFocus {
				auto origin = retain(token)->closeFocusTarget();
				auto page = origin.page.lock();
				return {page ? page->ownerToken : nullptr, origin.editor, origin.controlId};
			},
			[](void* token, PageDocumentReceiver receive, void* context) {
				for (auto document : retain(token)->documents()) receive(context, document);
			},
			[](void* token, void* document) { return retain(token)->documentView(document); },
			[](void* token, void* document, int changes) { retain(token)->documentChanged(document, changes); },
			[](void* token, void* document) { retain(token)->documentSaved(document); },
			[](void* token) -> BOOL { return retain(token)->dirty(); }
		};
		return table;
	}

	void chooseWorkspace()
	{
		if (!pageHost) {
			MessageBoxW(pluginOwner, L"This plugin requires a compatible Notepad++ document page API.", L"Git Workspace", MB_ICONERROR);
			return;
		}
		const auto folder = chooseGitFolder(pluginOwner, L"Open Git Folder");
		if (folder.empty()) return;
		try {
			std::atomic_bool cancelled{false};
			const auto mappings = folder + L"\\.idea\\vcs.xml";
			openWorkspace(GetFileAttributesW(mappings.c_str()) != INVALID_FILE_ATTRIBUTES ?
				folder : GitWorkspace::worktreeRoot(folder, cancelled), nullptr, true);
		} catch (const std::exception& error) { report(error); }
	}
}

void updatePluginPageTitle(const DocumentPage& page)
{
	if (page.ownerToken) pageHost->updateTitle(&provider(), page.ownerToken);
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH) pluginInstance = instance;
	return TRUE;
}

extern "C" __declspec(dllexport) const DocumentPageProvider* __cdecl getDocumentPageProvider(UINT version)
{
	return pageHost && version == DOCUMENT_PAGE_API_VERSION ? &provider() : nullptr;
}

extern "C" __declspec(dllexport) BOOL __cdecl getDocumentPageTitle(UINT version, const wchar_t* pageType,
	const wchar_t* identity, PageTextReceiver receive, void* context)
{
	if (version != DOCUMENT_PAGE_API_VERSION || !pageType || !identity || !*identity || !receive) return FALSE;
	try {
		const std::wstring type(pageType);
		std::wstring title;
		if (type == L"git-workspace") title = gitWorkspacePageTitle(identity);
		else if (type == L"git-branches") {
			const auto comparison = readBranchComparison(identity);
			title = gitWorkspacePageTitle(comparison.folder, comparison.base, comparison.target);
		} else if (type == L"git-diff") title = gitDiffPageTitle(restoreGitDiffSelection(identity));
		else return FALSE;
		receive(context, title.c_str());
		return TRUE;
	} catch (...) { return FALSE; }
}

extern "C" __declspec(dllexport) BOOL __cdecl isDocumentPageLoading(UINT version, void* token, HWND editor)
{
	return version == DOCUMENT_PAGE_API_VERSION && token && editor && retain(token)->initialContentLoading(editor);
}

extern "C" void setInfo(NppData data)
{
	pluginOwner = data._nppHandle;
	pageHost = reinterpret_cast<const DocumentPageApi*>(SendMessageW(pluginOwner,
		NPPM_GETDOCUMENTPAGEAPI, DOCUMENT_PAGE_API_VERSION, 0));
	if (!pageHost) return;
	GitWorkspace::registerShortcuts();
	BufferedPaintInit();
}

extern "C" const TCHAR* getName() { return L"IntelliJ Git"; }
extern "C" BOOL isUnicode() { return TRUE; }
extern "C" FuncItem* getFuncsArray(int* count)
{
	static FuncItem commands[] = {{L"Open Folder...", chooseWorkspace, 0, false, nullptr}};
	*count = static_cast<int>(std::size(commands));
	return commands;
}

extern "C" void beNotified(SCNotification* notification)
{
	if (pageHost && notification->nmhdr.code == NPPN_SHUTDOWN) {
		clearGitAnnotations();
		GitWorkspace::joinWorkers();
		BufferedPaintUnInit();
	}
}

extern "C" LRESULT messageProc(UINT, WPARAM, LPARAM) { return TRUE; }
