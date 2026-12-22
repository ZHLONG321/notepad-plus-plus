// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "Notepad_plus_Window.h"
#include "MISC/PluginsManager/DocumentPageApi.h"
#include "NppDarkMode.h"
#include "StartupNoActivate.h"
#include <algorithm>
#include <limits>
#include <shlwapi.h>
#include "SessionLoading.h"
#include "VerticalFileSwitcher.h"

void resolveLinkFile(generic_string& linkFilePath);

const PageEditorApi& pageEditorApi();

namespace
{
	class PluginPage final : public DocumentPage
	{
		const DocumentPageProvider* _provider;
		void* _token;
		std::shared_ptr<SessionLoading> _cover;
		IsDocumentPageLoading _loading = nullptr;
		RenameDocumentPage _rename = nullptr;
		GetDocumentPageTabCommand _tabCommand = nullptr;
		SplitDocumentPage _split = nullptr;
		HWND _coverEditor = nullptr;
		std::wstring read(PageTextField field, HWND editor = nullptr) const
		{
			std::wstring result;
			_provider->text(_token, field, editor, [](void* output, const wchar_t* text) {
				*static_cast<std::wstring*>(output) = text;
			}, &result);
			return result;
		}
	public:
		PluginPage(const DocumentPageProvider* provider, void* token) : _provider(provider), _token(token)
		{
			HMODULE module = nullptr;
			if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(_provider), &module))
			{
				_split = reinterpret_cast<SplitDocumentPage>(GetProcAddress(module, "splitDocumentPage"));
				_rename = reinterpret_cast<RenameDocumentPage>(GetProcAddress(module, "renameDocumentPage"));
				_tabCommand = reinterpret_cast<GetDocumentPageTabCommand>(GetProcAddress(module, "getDocumentPageTabCommand"));
			}
		}
		UINT tabCommand() const override { return _tabCommand ? _tabCommand(DOCUMENT_PAGE_API_VERSION, _token) : 0; }
		bool split(HWND editor) const { return _split && _split(DOCUMENT_PAGE_API_VERSION, _token, editor); }
		bool canRename() const override { return _rename != nullptr; }
		void rename(HWND owner) override { if (_rename) _rename(DOCUMENT_PAGE_API_VERSION, _token, owner); }
		~PluginPage() override { _cover.reset(); _provider->release(_token); }
		void* token(const DocumentPageProvider* provider) const { return _provider == provider ? _token : nullptr; }

		static Buffer* find(const DocumentPageProvider* provider, void* token)
		{
			if (!token) return nullptr;
			for (size_t i = 0; i < MainFileManager.getNbBuffers(); ++i) {
				auto buffer = MainFileManager.getBufferByIndex(i);
				auto page = dynamic_cast<PluginPage*>(buffer->page());
				if (page && page->token(provider) == token) return buffer;
			}
			return nullptr;
		}

		std::wstring title() const override { return read(PageTextField::title); }
		std::wstring type() const override { return read(PageTextField::type); }
		std::wstring identity() const override { return read(PageTextField::identity); }
		std::wstring containingDirectory(HWND editor) const override { return read(PageTextField::directory, editor); }
		HWND window(HWND editor, HWND parent, HINSTANCE) override { return _provider->window(_token, editor, parent); }
		void attachCover(std::shared_ptr<SessionLoading> cover, IsDocumentPageLoading loading, HWND editor)
		{
			_cover = std::move(cover);
			_loading = loading;
			_coverEditor = editor;
		}
		HWND loadingCover(HWND editor, HWND parent) override
		{
			if (!_cover || editor != _coverEditor) return nullptr;
			if (!_loading(DOCUMENT_PAGE_API_VERSION, _token, editor)) {
				_cover->hide();
				_cover.reset();
				return nullptr;
			}
			auto hwnd = _cover->window(parent);
			_cover->untilReady([this, editor] { return _loading(DOCUMENT_PAGE_API_VERSION, _token, editor) != FALSE; });
			return hwnd;
		}
		void hide(HWND editor) override
		{
			if (_cover && editor == _coverEditor) _cover->hide();
			_provider->hide(_token, editor);
		}
		bool visible(HWND editor) const override { return _provider->visible(_token, editor) != FALSE; }
		bool contains(HWND editor, HWND target) const override { return _provider->contains(_token, editor, target) != FALSE; }
		void detach(HWND editor) override { if (_cover && editor == _coverEditor) _cover.reset(); _provider->detach(_token, editor); }
		bool translate(MSG& message) override { return _provider->translate(_token, &message) != FALSE; }
		void themeChanged() override { if (_cover) _cover->themeChanged(); _provider->themeChanged(_token); }
		HWND focusControl(HWND editor, int id) const override { return _provider->focusControl(_token, editor, id); }
		PageFocusTarget closeFocusTarget() const override
		{
			const auto focus = _provider->returnFocus(_token);
			auto origin = find(_provider, focus.page);
			return origin ? PageFocusTarget{origin->pageHandle(), focus.editor, focus.controlId} : PageFocusTarget{};
		}
		std::vector<Buffer*> documents() const override
		{
			std::vector<Buffer*> result;
			_provider->documents(_token, [](void* context, void* document) {
				static_cast<std::vector<Buffer*>*>(context)->push_back(static_cast<Buffer*>(document));
			}, &result);
			return result;
		}
		ScintillaEditView* documentView(Buffer* document) const override
		{
			return static_cast<ScintillaEditView*>(_provider->documentView(_token, document));
		}
		void documentChanged(Buffer* document, int changes) override { _provider->documentChanged(_token, document, changes); }
		void documentSaved(Buffer* document) override { _provider->documentSaved(_token, document); }
		bool dirty() const override { return _provider->dirty(_token) != FALSE; }
	};
}

bool splitPluginPage(DocumentPage* page, HWND editor)
{
	const auto plugin = dynamic_cast<PluginPage*>(page);
	return plugin && plugin->split(editor);
}

const DocumentPageApi* Notepad_plus::documentPageApi()
{
	static const DocumentPageApi api{
		this, &pageEditorApi(), &pageShortcutApi(),
		[](void* host, const PageOpenRequest* request, HWND* selected) -> void* {
			if (!request || !request->provider || !request->create) return nullptr;
			return static_cast<Notepad_plus*>(host)->openDocumentPage(*request, selected);
		},
		[](const DocumentPageProvider* provider, void* page) {
			if (auto buffer = PluginPage::find(provider, page)) MainFileManager.updatePageTitle(*buffer->page());
		},
		[](int value) -> int { return NppParameters::getInstance()._dpiManager.scaleX(value); },
		[]() -> int { return NppParameters::getInstance()._dpiManager.getDPIY(); },
		[]() -> BOOL { return NppDarkMode::isEnabled(); },
		NppDarkMode::getDarkerTextColor, NppDarkMode::getHotBackgroundColor,
		NppDarkMode::getEdgeColor, NppDarkMode::getTextColor, NppDarkMode::setDarkTitleBar,
		[]() -> BOOL { return StartupNoActivate::permitsFocus(); },
		[]() -> void* { return new StartupNoActivate(true); },
		[](void* guard) { delete static_cast<StartupNoActivate*>(guard); }
	};
	return &api;
}

bool Notepad_plus::closeDocumentPage(const PageCloseRequest& request)
{
	const HWND owner = _pPublicInterface->getHSelf();
	if (_startupEditorOnly || _isAttemptingCloseOnQuit || !request.provider || !request.page)
		return false;

	const auto original = PluginPage::find(request.provider, request.page);
	if (!original)
		return false;
	const auto expectedPage = original->pageHandle();

	bool closed = false;
	auto views = visibleViews();
	const auto active = std::find(views.begin(), views.end(), currentView());
	if (active != views.end()) std::rotate(active, active + 1, views.end());
	for (const int view : views) {
		if (!IsWindowEnabled(owner) || _isAttemptingCloseOnQuit)
			break;
		if (!isViewKnown(view) || !viewVisible(view))
			continue;
		// Closing a view can notify plugins and detach the page. Resolve its
		// identity afresh before closing another copy.
		const auto buffer = PluginPage::find(request.provider, request.page);
		if (!buffer || buffer->page() != expectedPage.lock().get())
			break;
		auto& tabs = tabsForView(view);
		if (tabs.getIndexByBuffer(buffer) >= 0) {
			if (!fileClose(buffer, view))
				break;
			closed = true;
		}
	}
	if (closed && IsWindow(owner)) checkDocState();
	return closed;
}

BufferID Notepad_plus::openDocumentPage(const PageOpenRequest& request, HWND* selected)
{
	int view = request.editor ? viewForWindow(request.editor) : currentView();
	if (!isViewKnown(view)) return BUFFER_INVALID;

	BufferID id = BUFFER_INVALID;
	if (request.reuse) {
		std::vector<int> candidates{view};
		if (request.searchOtherView) {
			for (const int candidate : visibleViews())
				if (candidate != view) candidates.push_back(candidate);
		}
		for (const int candidateView : candidates) {
			for (size_t index = 0; isViewKnown(candidateView) && index < tabsForView(candidateView).nbItem(); ++index) {
				auto candidate = tabsForView(candidateView).getBufferByIndex(index);
				auto keepAlive = candidate->pageHandle().lock();
				auto page = dynamic_cast<PluginPage*>(keepAlive.get());
				auto token = page ? page->token(request.provider) : nullptr;
				if (!token) continue;
				const int match = request.reuse(request.request, token);
				if (match < 0) return BUFFER_INVALID;
				if (match && isViewKnown(candidateView) && tabsForView(candidateView).getIndexByBuffer(candidate) >= 0 &&
					candidate->page() == page) {
					id = candidate;
					view = candidateView;
					break;
				}
			}
			if (id) break;
		}
	}
	if (!isViewKnown(view)) return BUFFER_INVALID;
	const HWND editor = editorForView(view).getHSelf();
	if (!id) {
		auto token = request.create(request.request, editor);
		if (!token) return BUFFER_INVALID;
		auto page = std::make_shared<PluginPage>(request.provider, token);
		if (!isViewKnown(view) || editorForView(view).getHSelf() != editor) return BUFFER_INVALID;
		id = MainFileManager.newEmptyDocument();
		if (!id) return BUFFER_INVALID;
		id->setPage(std::move(page));
		if (!_openingSessionPage || request.activate) loadBufferIntoView(id, view);
	}
	if (request.activate) {
		if (!isViewKnown(view) || tabsForView(view).getIndexByBuffer(id) < 0) return BUFFER_INVALID;
		showView(view);
		switchEditViewTo(view);
		if (!activateBuffer(id, view)) return BUFFER_INVALID;
		if (request.focus && isViewKnown(view)) editorForView(view).getFocus();
	}
	if (selected) {
		if (!isViewKnown(view) || tabsForView(view).getIndexByBuffer(id) < 0) return BUFFER_INVALID;
		auto page = id->pageHandle().lock();
		if (!page) return BUFFER_INVALID;
		*selected = page->window(editor, _pPublicInterface->getHSelf(), _pPublicInterface->getHinst());
	}
	return id;
}

BufferID Notepad_plus::restoreDocumentPage(const sessionFileInfo& info, int view, bool snapshot)
{
	if (!isViewKnown(view)) return BUFFER_INVALID;
	const auto editor = editorForView(view).getHSelf();
	std::vector<PageSavedFile> files;
	for (const auto& file : info._pageFiles)
		files.push_back({file.path.c_str(), snapshot ? file.backup.c_str() : L"", file.encoding, file.readOnly, file.timestamp});

	for (size_t i = 0; i < _pluginsManager.pluginCount(); ++i) {
		const auto module = _pluginsManager.pluginModule(i);
		if (!module) continue;
		const auto query = reinterpret_cast<GetDocumentPageProvider>(GetProcAddress(module, "getDocumentPageProvider"));
		const auto provider = query ? query(DOCUMENT_PAGE_API_VERSION) : nullptr;
		if (!provider || !provider->restore) continue;
		auto tab = provider->restore(editor, info._pageType.c_str(), info._fileName.c_str(), files.data(), files.size());
		if (tab) return static_cast<BufferID>(tab);
	}
	return BUFFER_INVALID;
}

void Notepad_plus::restorePageFocus(const PageFocusTarget& target)
{
	auto page = target.page.lock();
	if (!page || !IsWindowEnabled(_pPublicInterface->getHSelf())) return;
	const int originView = viewForWindow(target.editor);
	auto views = visibleViews();
	if (const auto origin = std::find(views.begin(), views.end(), originView); origin != views.end())
		std::rotate(views.begin(), origin, origin + 1);
	else if (isViewKnown(originView))
		views.insert(views.begin(), originView);
	for (const int view : views)
	{
		if (!isViewKnown(view)) continue;
		auto& tabs = tabsForView(view);
		const HWND editor = editorForView(view).getHSelf();
		for (size_t i = 0; i < tabs.nbItem(); ++i)
		{
			auto id = tabs.getBufferByIndex(i);
			if (id->page() != page.get()) continue;
			showView(view);
			switchEditViewTo(view);
			if (!activateBuffer(id, view) || !isViewKnown(view)) return;
			if (auto control = page->focusControl(editor, target.controlId))
			{
				if (StartupNoActivate::permitsFocus()) SetFocus(control);
			}
			return;
		}
	}
}

void Notepad_plus::notifyPageDocuments(Buffer* buffer, int mask)
{
	if (!buffer->hasPageDocumentReferences()) return;
	for (size_t i = 0; i < MainFileManager.getNbBuffers(); ++i) {
		auto pageBuffer = MainFileManager.getBufferByIndex(i);
		if (!pageBuffer->page() || !pageBuffer->page()->documentView(buffer)) continue;
		pageBuffer->page()->documentChanged(buffer, mask);
		if (mask & (BufferChangeDirty | BufferChangeFilename | BufferChangeReadonly)) {
			for (const int view : visibleViews())
				if (isViewKnown(view)) tabsForView(view).bufferUpdated(pageBuffer, BufferChangeDirty);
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
		const auto views = visibleViews();
		if (std::any_of(views.begin(), views.end(), [&](int view) { return tabsForView(view).getIndexByBuffer(buffer) >= 0; }))
			continue;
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
	struct OpenPage
	{
		BufferID buffer;
		int view;
		std::weak_ptr<DocumentPage> identity;
	};
	std::vector<OpenPage> pages;
	auto views = visibleViews();
	const auto active = std::find(views.begin(), views.end(), currentView());
	if (active != views.end()) std::rotate(active, active + 1, views.end());
	for (const int view : views) {
		auto& tabs = tabsForView(view);
		for (size_t i = 0; i < tabs.nbItem(); ++i) {
			auto candidate = tabs.getBufferByIndex(i);
			if (auto page = candidate->pageHandle().lock(); page && page->documentView(buffer))
				pages.push_back({candidate, view, page});
		}
	}
	const bool snapshot = NppParameters::getInstance().getNppGUI().isSnapshotMode();
	for (const auto& [id, view, identity] : pages) {
		if (auto page = identity.lock(); page && isViewKnown(view) && viewVisible(view) &&
			tabsForView(view).getIndexByBuffer(id) >= 0 && id->page() == page.get() && page->documentView(buffer))
			doClose(id, view, snapshot);
	}
}

bool Notepad_plus::translatePageMessage(MSG& message) const
{
	if (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN)
	{
		const HWND panel = _dockingManager.bottomPanel();
		if (panel && (message.hwnd == panel || ::IsChild(panel, message.hwnd)) &&
			::SendMessageW(panel, NPPM_BOTTOMPANELKEY, 0, reinterpret_cast<LPARAM>(&message)))
			return true;
	}

	// Resolve user bindings before embedded controls consume their function keys.
	// A page without a working directory can still toggle the local terminal.
	if (_pEditView && (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN))
	{
		auto buffer = _pEditView->getCurrentBuffer();
		auto page = buffer ? buffer->page() : nullptr;
		const HWND editor = _pEditView->getHSelf();
		if (message.hwnd == editor || (page && page->contains(editor,message.hwnd)))
		{
			const PageShortcutKey key{GetKeyState(VK_CONTROL)<0,GetKeyState(VK_MENU)<0,
				GetKeyState(VK_SHIFT)<0,static_cast<UINT>(message.wParam)};
			constexpr UINT commands[]{IDM_FILE_OPEN_CMD, IDM_VIEW_GOTO_ANOTHER_VIEW, IDM_VIEW_CLONE_TO_ANOTHER_VIEW};
			if (key.control || key.alt || key.shift || key.key >= VK_F1)
				if (auto id = pageShortcutApi().matchMenuShortcut(&key,commands,page ? 3 : 1))
				{
					if (!(message.lParam & (1L << 30)))
						PostMessageW(_pPublicInterface->getHSelf(),WM_COMMAND,id,0);
					return true;
				}
		}
	}
	// Search visible groups because focus can move before the active view is updated.
	for (const int view : visibleViews())
	{
		if (!isViewKnown(view) || !viewVisible(view)) continue;
		const auto& editor = editorForView(view);
		Buffer* buffer = MainFileManager.getBufferByID(editor.getCurrentBufferID());
		auto page = buffer ? buffer->pageHandle().lock() : nullptr;
		if (page && page->translate(message)) return true;
	}
	return false;
}

// A pending tab owns only its saved metadata and the themed child, never the
// document that will replace it. The tab control is free to reorder it.
class Notepad_plus::SessionTab final : public DocumentPage
{
public:
	SessionTab(const sessionFileInfo& info, int pane, int source, size_t ordinal)
		: saved(info), view(pane), sessionView(source), index(ordinal) {}

	sessionFileInfo saved;
	int view;
	int sessionView;
	size_t index;
	std::wstring label, path;
	BufferID placeholder = BUFFER_INVALID;
	BufferID restored = BUFFER_INVALID;
	IsDocumentPageLoading loading = nullptr;
	std::shared_ptr<SessionLoading> cover = std::make_shared<SessionLoading>();
	bool handedOff = false;
	bool backup = false;

	const sessionFileInfo* pendingSession() const override { return &saved; }
	std::wstring title() const override { return label; }
	std::wstring identity() const override { return saved._fileName; }
	std::wstring type() const override { return saved._pageType; }
	HWND window(HWND, HWND parent, HINSTANCE) override { return cover->window(parent); }
	void hide(HWND) override { if (!handedOff) cover->hide(); }
	void detach(HWND editor) override { hide(editor); }
	bool visible(HWND) const override { return cover->visible(); }
	bool contains(HWND, HWND target) const override { return target && target == cover->handle(); }
	bool translate(MSG&) override { return false; }
	void themeChanged() override { cover->themeChanged(); }

	void trace(const char* event) const
	{
		wchar_t detail[64];
		swprintf_s(detail, L"view=%d index=%zu", view, index);
		startupTrace(event, detail);
	}
	BufferID existing() const
	{
		auto id = MainFileManager.getBufferFromName(path.c_str(), true);
		if (id && backup && OrdinalIgnoreCaseCompareStrings(id->getBackupFileName().c_str(), saved._backupFilePath.c_str()) != 0)
			return BUFFER_INVALID;
		return id;
	}
};

bool Notepad_plus::prepareSessionTabs()
{
	const auto& session = NppParameters::getInstance().getSession();
	const bool restoredLayout = !session._splitLayout.empty() && restoreSplitLayout(session);
	struct PendingView
	{
		int view;
		BufferID active = BUFFER_INVALID;
	};
	std::vector<PendingView> pendingViews;

	for (const int sessionView : {MAIN_VIEW, SUB_VIEW})
	{
		const auto& entries = sessionView == MAIN_VIEW ? session._mainViewFiles : session._subViewFiles;
		const size_t selected = sessionView == MAIN_VIEW ? session._activeMainIndex : session._activeSubIndex;
		for (size_t i = 0; i < entries.size(); ++i)
		{
			const auto& entry = entries[i];
			const bool extra = restoredLayout && entry._group > SUB_VIEW && isViewKnown(entry._group) && viewVisible(entry._group);
			const int view = restoredLayout && viewVisible(entry._group) ? entry._group : sessionView;
			auto tab = std::make_shared<SessionTab>(entry, view, sessionView, i);
			if (!extra && entry._group > SUB_VIEW) {
				tab->saved._group = -1;
				tab->saved._groupSelected = false;
			}
			if (entry._pageType.empty())
			{
				const auto* path = entry._fileName.c_str();
				if (!*path || isFileSession(path) || isFileWorkspace(path)) continue;
				tab->label = PathFindFileNameW(path);
				// A recovery copy for a plugin document becomes an ordinary
				// tab only if its owner failed to restore the same document.
				if (entry._pageDocument) {
					_sessionTabs.push_back(tab);
					continue;
				}
			}
			else
			{
				for (size_t j = 0; j < _pluginsManager.pluginCount(); ++j)
				{
					auto module = _pluginsManager.pluginModule(j);
					if (!module) continue;
					auto query = reinterpret_cast<GetDocumentPageProvider>(GetProcAddress(module, "getDocumentPageProvider"));
					auto provider = query ? query(DOCUMENT_PAGE_API_VERSION) : nullptr;
					if (!provider || !provider->restore) continue;
					auto getTitle = reinterpret_cast<GetDocumentPageTitle>(GetProcAddress(module, "getDocumentPageTitle"));
					if (!getTitle) {
						tab->label = entry._pageType;
						continue;
					}
					if (getTitle(DOCUMENT_PAGE_API_VERSION, entry._pageType.c_str(), entry._fileName.c_str(),
						[](void* out, const wchar_t* value) { if (value) *static_cast<std::wstring*>(out) = value; }, &tab->label))
					{
						tab->loading = reinterpret_cast<IsDocumentPageLoading>(GetProcAddress(module, "isDocumentPageLoading"));
						break;
					}
				}
				if (tab->label.empty()) {
					_unopenedPages[sessionView].emplace_back(i, tab->saved);
					continue;
				}
			}
			auto group = std::find_if(pendingViews.begin(), pendingViews.end(),
				[view](const PendingView& candidate) { return candidate.view == view; });
			if (group == pendingViews.end()) {
				showView(view);
				pendingViews.push_back({view});
				group = pendingViews.end() - 1;
			}
			tab->placeholder = MainFileManager.newEmptyDocument();
			tab->placeholder->setPage(tab);
			_sessionTabs.push_back(tab);
			loadBufferIntoView(tab->placeholder, view);
			if (!group->active || (restoredLayout ? entry._groupSelected : i <= selected))
				group->active = tab->placeholder;
		}
	}
	for (const auto& group : pendingViews)
		if (group.active && isViewKnown(group.view)) activateBuffer(group.active, group.view);

	// Process recovery copies last, including in sessions with split views.
	std::stable_partition(_sessionTabs.begin(), _sessionTabs.end(), [](const auto& tab) { return !tab->saved._pageDocument; });
	const auto views = visibleViews();
	const int savedView = session._activeView <= static_cast<size_t>((std::numeric_limits<int>::max)())
		? static_cast<int>(session._activeView) : MAIN_VIEW;
	const bool useSaved = (restoredLayout || savedView <= SUB_VIEW) && isViewKnown(savedView) && viewVisible(savedView);
	const int fallbackView = viewVisible(MAIN_VIEW) || views.empty() ? MAIN_VIEW : views.front();
	switchEditViewTo(useSaved ? savedView : fallbackView);
	if (!restoredLayout) {
		if (canHideView(otherView())) hideView(otherView());
		else if (canHideView(currentView())) hideView(currentView());
	}
	startupTrace("session.tabs.prepared");
	return true;
}

BufferID Notepad_plus::resolvePendingClose(BufferID id)
{
	if (!id || !id->page()) return id;
	auto tab = std::dynamic_pointer_cast<SessionTab>(id->pageHandle().lock());
	if (!tab) return id;
	// A pending backup must go through the real document's close prompt.
	if (_restoringTab) return BUFFER_INVALID;
	while (!tab->restored && std::find(_sessionTabs.begin(), _sessionTabs.end(), tab) != _sessionTabs.end())
		restoreNextTab(true);
	return tab->restored;
}

bool Notepad_plus::restoreNextTab(bool wait)
{
	if (_restoringTab) return false;
	_restoringTab = true;
	struct Reset { bool& flag; ~Reset() { flag = false; } } reset{_restoringTab};
	if (!_startupSessionProgress.started) {
		_startupSessionProgress.started = true;
		startupTrace("session.restore.begin");
	}
	if (_sessionTabs.empty()) {
		if (_pDocumentListPanel) _pDocumentListPanel->reload();
		startupTrace("session.restore.end");
		return true;
	}

	// Re-evaluate visible selections after each yield, current group first.
	// An outstanding worker finishes even if the selection has changed.
	auto tab = _sessionRead;
	if (!tab) {
		auto views = visibleViews();
		if (const auto active = std::find(views.begin(), views.end(), currentView()); active != views.end())
			std::rotate(views.begin(), active, active + 1);
		for (const int view : views) {
			auto id = editorForView(view).getCurrentBufferID();
			if (id && id->page() && id->page()->pendingSession()) {
				tab = std::dynamic_pointer_cast<SessionTab>(id->pageHandle().lock());
				if (tab && std::find(_sessionTabs.begin(), _sessionTabs.end(), tab) != _sessionTabs.end()) break;
				tab.reset();
			}
		}
	}
	if (!tab) tab = _sessionTabs.front();
	auto& saved = tab->saved;
	const bool snapshot = NppParameters::getInstance().getNppGUI().isSnapshotMode();
	if (!isViewKnown(tab->view) || (tab->placeholder && (tabsForView(tab->view).getIndexByBuffer(tab->placeholder) < 0 ||
		tab->placeholder->page() != tab.get())))
	{
		if (_sessionRead) {
			MainFileManager.discardSessionRead();
			_sessionRead.reset();
		}
		_sessionTabs.erase(std::find(_sessionTabs.begin(), _sessionTabs.end(), tab));
		return false;
	}
	if (_sessionRead) {
		if (!wait && !MainFileManager.sessionReadReady()) return false;
		_sessionRead.reset();
		if (auto shared = tab->existing()) {
			MainFileManager.discardSessionRead();
			finishSessionTab(tab, shared, false);
		} else {
			finishSessionTab(tab, MainFileManager.takeSessionRead(), true);
		}
		return false;
	}
	tab->trace("session.tab.read.begin");
	if (!saved._pageType.empty())
	{
		_openingSessionPage = true;
		auto id = restoreDocumentPage(saved, tab->view, snapshot);
		_openingSessionPage = false;
		finishSessionTab(tab, id, false);
		return false;
	}

	tab->path = saved._fileName;
	if (!_wcsicmp(PathFindExtensionW(tab->path.c_str()), L".lnk")) resolveLinkFile(tab->path);
	tab->backup = snapshot && !saved._backupFilePath.empty() && PathFileExistsW(saved._backupFilePath.c_str());
	auto existing = tab->existing();
	if (!tab->placeholder)
	{
		if (existing) {
			_sessionTabs.erase(_sessionTabs.begin());
			return false;
		}
		showView(tab->view);
		tab->placeholder = MainFileManager.newEmptyDocument();
		tab->placeholder->setPage(tab);
		loadBufferIntoView(tab->placeholder, tab->view);
	}
	const auto* path = tab->path.c_str();
	if (existing || tab->path.size() >= MAX_PATH - 1 || (!tab->backup && !PathFileExistsW(path))) {
		finishSessionTab(tab, existing, false);
		return false;
	}
	_lastRecentFileList.remove(path);
	SCNotification notification{};
	notification.nmhdr.hwndFrom = _pPublicInterface->getHSelf();
	notification.nmhdr.code = NPPN_FILEBEFORELOAD;
	_pluginsManager.notify(&notification);
	const auto encoding = saved._encoding == -1 ? getHtmlXmlEncoding(path) : saved._encoding;
	const auto* backup = tab->backup ? saved._backupFilePath.c_str() : nullptr;
	const auto stamp = tab->backup ? saved._originalFileLastModifTimestamp : FILETIME{};
	if (MainFileManager.beginSessionRead(path, encoding, backup, stamp))
		_sessionRead = tab;
	else
		finishSessionTab(tab, MainFileManager.loadFile(path, NULL, encoding, backup, stamp), true);
	return false;
}

void Notepad_plus::finishSessionTab(const std::shared_ptr<SessionTab>& tab, BufferID actual, bool newlyRead)
{
	const int view = tab->view;
	auto& editor = editorForView(view);
	auto& tabs = tabsForView(view);
	const auto& saved = tab->saved;
	_sessionTabs.erase(std::find(_sessionTabs.begin(), _sessionTabs.end(), tab));
	SCNotification notification{};
	notification.nmhdr.hwndFrom = _pPublicInterface->getHSelf();
	if (!actual) {
		if (!saved._pageType.empty()) {
			auto& unopened = _unopenedPages[tab->sessionView];
			auto pos = std::lower_bound(unopened.begin(), unopened.end(), tab->index,
				[](const auto& item, size_t index) { return item.first < index; });
			unopened.emplace(pos, tab->index, saved);
		}
		removeBufferFromView(tab->placeholder, view);
		if (newlyRead) {
			_nativeLangSpeaker.messageBox("OpenFileError", _pPublicInterface->getHSelf(),
				L"Can not open file \"$STR_REPLACE$\".", L"ERROR", MB_OK, 0, tab->path.c_str());
			notification.nmhdr.code = NPPN_FILELOADFAILED;
			_pluginsManager.notify(&notification);
		}
		tab->trace("session.tab.unavailable");
		return;
	}
	tab->restored = actual;
	if (tabs.getIndexByBuffer(actual) >= 0) {
		if (editor.getCurrentBufferID() == tab->placeholder) activateBuffer(actual, view);
		removeBufferFromView(tab->placeholder, view);
		tab->trace("session.tab.ready");
		return;
	}
	if (newlyRead)
	{
		notification.nmhdr.idFrom = reinterpret_cast<uptr_t>(actual);
		if (tab->backup) {
			auto dirty = notification;
			dirty.nmhdr.hwndFrom = nullptr;
			dirty.nmhdr.code = NPPN_SNAPSHOTDIRTYFILELOADED;
			_pluginsManager.notify(&dirty);
			actual->setLoadedDirty(true);
		}
		_isFileOpening = true;
		notification.nmhdr.code = NPPN_FILEBEFOREOPEN;
		_pluginsManager.notify(&notification);
	}

	MainFileManager.addBufferReference(actual, &editor);
	if (!actual->page()) {
		actual->setPosition(saved, &editor);
		actual->setMapPosition(saved._mapPos);
		if (!saved._foldStates.empty()) actual->setHeaderLineState(saved._foldStates, &editor);
		if (newlyRead)
		{
			const auto* name = saved._langName.c_str();
			int id = getLangFromMenuName(name);
			LangType type = id && id != IDM_LANG_USER ? menuID2LangType(id) : L_TEXT;
			if (type == L_EXTERNAL) type = static_cast<LangType>(id - IDM_LANG_EXTERNAL + L_EXTERNAL);
			actual->setLangType(type, name);
			if (saved._encoding != -1) actual->setEncoding(saved._encoding);
			actual->setUserReadOnly(saved._isUserReadOnly);
			if (tab->backup) actual->setDirty(true);
			if (!saved._marks.empty()) {
				const auto previous = _invisibleEditView.execute(SCI_GETDOCPOINTER);
				_invisibleEditView.execute(SCI_SETDOCPOINTER, 0, actual->getDocument());
				for (auto line : saved._marks) _invisibleEditView.execute(SCI_MARKERADD, line, MARK_BOOKMARK);
				_invisibleEditView.execute(SCI_SETDOCPOINTER, 0, previous);
			}
		}
	} else if (tab->loading) {
		if (auto page = dynamic_cast<PluginPage*>(actual->page())) {
			page->attachCover(tab->cover, tab->loading, editor.getHSelf());
			tab->handedOff = true;
		}
	}

	const auto slot = tabs.getIndexByBuffer(tab->placeholder);
	const bool selected = editor.getCurrentBufferID() == tab->placeholder;
	tabs.setBuffer(slot, actual);
	if (selected) activateBuffer(actual, view);
	MainFileManager.closeBuffer(tab->placeholder, &editor);
	if (newlyRead)
	{
		_linkTriggered = true;
		_isFileOpening = false;
		notification.nmhdr.code = NPPN_FILEOPENED;
		_pluginsManager.notify(&notification);
	}
	tab->trace("session.tab.ready");
}
