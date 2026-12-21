// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "Notepad_plus_Window.h"
#include "MISC/PluginsManager/DocumentPageApi.h"
#include "NppDarkMode.h"
#include <algorithm>
#include <sstream>
#include <set>
#include <functional>

bool Notepad_plus::isViewKnown(int view) const
{
	return view == MAIN_VIEW || view == SUB_VIEW || _extraGroups.count(view) != 0;
}

bool Notepad_plus::viewVisible(int view) const
{
	if (view == MAIN_VIEW) return (_mainWindowStatus & WindowMainActive) != 0;
	if (view == SUB_VIEW) return (_mainWindowStatus & WindowSubActive) != 0;
	auto it = _extraGroups.find(view);
	return it != _extraGroups.end() && it->second->visible;
}

std::vector<int> Notepad_plus::visibleViews() const
{
	std::vector<int> result;
	if (viewVisible(MAIN_VIEW)) result.push_back(MAIN_VIEW);
	if (viewVisible(SUB_VIEW)) result.push_back(SUB_VIEW);
	for (auto& entry : _extraGroups)
		if (entry.second->visible) result.push_back(entry.first);
	return result;
}

ScintillaEditView& Notepad_plus::editorForView(int view)
{
	return view == MAIN_VIEW ? _mainEditView : view == SUB_VIEW ? _subEditView : _extraGroups.at(view)->editor;
}

const ScintillaEditView& Notepad_plus::editorForView(int view) const
{
	return view == MAIN_VIEW ? _mainEditView : view == SUB_VIEW ? _subEditView : _extraGroups.at(view)->editor;
}

DocTabView& Notepad_plus::tabsForView(int view)
{
	return view == MAIN_VIEW ? _mainDocTab : view == SUB_VIEW ? _subDocTab : _extraGroups.at(view)->tabs;
}

AutoCompletion* Notepad_plus::autoCompleteForView(int view)
{
	return view == MAIN_VIEW ? &_autoCompleteMain : view == SUB_VIEW ? &_autoCompleteSub : &_extraGroups.at(view)->completion;
}

int Notepad_plus::viewForWindow(HWND window) const
{
	if (!window) return -1;
	const auto owns = [&](const ScintillaEditView& editor,const DocTabView& tabs) {
		return window == editor.getHSelf() || window == tabs.getHSelf();
	};
	if (owns(_mainEditView,_mainDocTab)) return MAIN_VIEW;
	if (owns(_subEditView,_subDocTab)) return SUB_VIEW;
	for (const auto& entry : _extraGroups)
		if (owns(entry.second->editor,entry.second->tabs)) return entry.first;
	for (int id : visibleViews()) {
		const auto& editor = editorForView(id);
		auto buffer = editor.getCurrentBuffer();
		if (buffer && buffer->page() && buffer->page()->contains(editor.getHSelf(),window)) return id;
	}
	return -1;
}

SplitterContainer* Notepad_plus::parentSplit(Window* child) const
{
	for (auto& split : _splits)
		if (split->first() == child || split->second() == child) return split.get();
	return nullptr;
}

int Notepad_plus::otherFromView(int view) const
{
	if (!_splits.empty() && isViewKnown(view)) {
		Window* tabs = &const_cast<Notepad_plus*>(this)->tabsForView(view);
		if (auto parent = parentSplit(tabs)) {
			auto sibling = parent->first() == tabs ? parent->second() : parent->first();
			while (auto branch = dynamic_cast<SplitterContainer*>(sibling)) sibling = branch->first();
			const auto id = viewForWindow(sibling->getHSelf());
			if (id >= 0) return id;
		}
	}
	return view == MAIN_VIEW ? SUB_VIEW : MAIN_VIEW;
}

int Notepad_plus::availableGroup() const
{
	int id = 0;
	while (viewVisible(id)) ++id;
	return id;
}

void Notepad_plus::ensureGroup(int id)
{
	if (isViewKnown(id)) return;
	auto group = std::make_unique<EditorGroup>();
	const auto instance = _pPublicInterface->getHinst();
	const auto owner = _pPublicInterface->getHSelf();
	group->editor.init(instance,owner);
	auto& params = NppParameters::getInstance();
	const auto icons = NppDarkMode::isEnabled() ? 2 : (params.getNppGUI()._tabStatus & TAB_ALTICONS ? 1 : 0);
	auto& tabs = group->tabs;
	tabs.init(instance,owner,&group->editor,{&_docTabIconList,&_docTabIconListAlt,&_docTabIconListDarkMode},static_cast<unsigned char>(icons));
	if (_toReduceTabBar) {
		SendMessage(tabs.getHSelf(),WM_SETFONT,SendMessage(_mainDocTab.getHSelf(),WM_GETFONT,0,0),FALSE);
		TabCtrl_SetItemSize(tabs.getHSelf(),params._dpiManager.scaleX(45),params._dpiManager.scaleY(22));
	}
	// init attached the empty document and already registered this editor.
	tabs.addBuffer(group->editor.getCurrentBufferID());
	configureGroupEditor(group->editor,params.getSVP()._zoom2);
	group->editor.execute(SCI_USEPOPUP,FALSE);
	group->editor.execute(SCI_SETCARETWIDTH,_mainEditView.execute(SCI_GETCARETWIDTH));
	group->editor.execute(SCI_SETCARETPERIOD,_mainEditView.execute(SCI_GETCARETPERIOD));
	group->editor.execute(SCI_SETMULTIPLESELECTION,_mainEditView.execute(SCI_GETMULTIPLESELECTION));
	_extraGroups.emplace(id,std::move(group));
}

void Notepad_plus::setGroupVisible(int id,bool visible)
{
	if (id == MAIN_VIEW || id == SUB_VIEW) {
		const auto bit = id == MAIN_VIEW ? WindowMainActive : WindowSubActive;
		if (visible) _mainWindowStatus |= bit;
		else _mainWindowStatus &= ~bit;
	} else _extraGroups.at(id)->visible = visible;
	auto& editor = editorForView(id);
	auto& tabs = tabsForView(id);
	tabs.display(visible);
	editor.display(visible);
	if (editor.getCurrentBuffer() && editor.getCurrentBuffer()->page()) tabs.syncPage(visible);
}

SplitterContainer* Notepad_plus::createSplit(Window* first,Window* second,bool vertical,int ratio)
{
	auto split = std::make_unique<SplitterContainer>();
	split->init(_pPublicInterface->getHinst(),_pPublicInterface->getHSelf());
	split->create(first,second,NppParameters::getInstance()._dpiManager.scaleX(splitterSize),
		SplitterMode::DYNAMIC,ratio,vertical);
	_splits.push_back(std::move(split));
	return _splits.back().get();
}

void Notepad_plus::layoutGroups()
{
	if (_mainWindowStatus & WindowUserActive) {
		_pMainSplitter->setWin0(_groupRoot);
		_pMainWindow = _pMainSplitter;
	} else _pMainWindow = _groupRoot;
	_pMainWindow->display(true);
	auto other = otherView();
	_pNonDocTab = &tabsForView(other);
	_pNonEditView = &editorForView(other);
	SendMessage(_pPublicInterface->getHSelf(),WM_SIZE,0,0);
}

void Notepad_plus::insertGroup(int id,Window* target,bool vertical,int ratio)
{
	ensureGroup(id);
	auto parent = parentSplit(target);
	auto split = createSplit(target,&tabsForView(id),vertical,ratio);
	if (!parent) _groupRoot = split;
	else if (parent->first() == target) parent->setWin0(split);
	else parent->setWin1(split);
	setGroupVisible(id,true);
	layoutGroups();
}

void Notepad_plus::showView(int id)
{
	if (viewVisible(id) || !isViewKnown(id)) return;
	insertGroup(id,_groupRoot,NppParameters::getInstance().getNppGUI()._splitterPos == POS_VERTICAL,50);
}

void Notepad_plus::hideCurrentView() { hideView(currentView()); }

void Notepad_plus::hideView(int id)
{
	if (!viewVisible(id) || !bothActive()) return;
	Window* leaf = &tabsForView(id);
	auto parent = parentSplit(leaf);
	if (!parent) return;
	const int next = otherFromView(id);
	auto sibling = parent->first() == leaf ? parent->second() : parent->first();
	auto ancestor = parentSplit(parent);
	if (!ancestor) {
		// Focus changes can synchronously request a layout during destruction.
		_groupRoot = sibling;
		if (_mainWindowStatus & WindowUserActive) _pMainSplitter->setWin0(sibling);
		else _pMainWindow = sibling;
	}
	else if (ancestor->first() == parent) ancestor->setWin0(sibling);
	else ancestor->setWin1(sibling);
	if (_terminalGroup == id) _terminalGroup = -1;
	setGroupVisible(id,false);
	parent->destroy();
	_splits.erase(std::find_if(_splits.begin(),_splits.end(),[parent](const auto& p){return p.get() == parent;}));
	// A tab control can still be handling WM_NOTIFY. Keep empty controls for reuse.
	if (currentView() == id) switchEditViewTo(next);
	layoutGroups();
}

void Notepad_plus::splitCurrentView(bool vertical)
{
	const auto buffer = resolvePendingClose(_pEditView->getCurrentBufferID());
	if (!buffer || buffer != _pEditView->getCurrentBufferID()) return;
	const int dest = availableGroup();
	const auto mode = _pDocTab->nbItem() > 1 ? TransferMove : TransferClone;
	insertGroup(dest,_pDocTab,vertical,50);
	transferToView(dest,mode);
}

LRESULT Notepad_plus::documentViewRequest(WPARAM version,LPARAM data)
{
	if (!data || version != DOCUMENT_PAGE_API_VERSION || !_pEditView) return FALSE;
	auto& request = *reinterpret_cast<DocumentViewRequest*>(data);
	int id = currentView();
	switch (request.operation) {
	case DocumentViewOp::Current:
		request.buffer = _pEditView->getCurrentBufferID();
		request.index = _pDocTab->getCurrentTabIndex();
		break;
	case DocumentViewOp::Other: id = otherView(); break;
	case DocumentViewOp::Bottom:
		if (!viewVisible(_terminalGroup)) {
			const int dest = availableGroup();
			insertGroup(dest,_groupRoot,false,68);
			_terminalGroup = dest;
		}
		id = _terminalGroup;
		break;
	case DocumentViewOp::NextGroup:
		id = -1;
		for (int candidate : visibleViews())
			if (candidate > request.view) { id = candidate; break; }
		if (id < 0) return FALSE;
		break;
	case DocumentViewOp::AtIndex:
		if (request.view >= 0) id = request.view;
		if (!viewVisible(id) || static_cast<size_t>(request.index) >= tabsForView(id).nbItem()) return FALSE;
		request.buffer = tabsForView(id).getBufferByIndex(request.index);
		break;
	case DocumentViewOp::Locate: {
		if (!request.buffer) return FALSE;
		auto buffer = static_cast<BufferID>(request.buffer);
		id = request.view;
		if (!viewVisible(id) || tabsForView(id).getIndexByBuffer(buffer) < 0) {
			id = -1;
			for (int group : visibleViews())
				if (tabsForView(group).getIndexByBuffer(buffer) >= 0) { id = group; break; }
		}
		if (id < 0) return FALSE;
		request.index = tabsForView(id).getIndexByBuffer(buffer);
		break;
	}
	default: return FALSE;
	}
	request.view = id;
	request.editor = editorForView(id).getHSelf();
	return TRUE;
}

std::wstring Notepad_plus::splitLayout() const
{
	if (!_groupRoot || (!bothActive() && currentView() < 2)) return {};
	std::wostringstream out;
	std::function<void(Window*)> visit = [&](Window* node) {
		if (auto split = dynamic_cast<SplitterContainer*>(node)) {
			visit(split->first());
			visit(split->second());
			out << (split->isVertical() ? L'V' : L'H') << std::clamp(split->ratio(),1,99) << L' ';
		} else {
			const int id = viewForWindow(node->getHSelf());
			out << (id == _terminalGroup ? L'T' : L'G') << id << L' ';
		}
	};
	visit(_groupRoot);
	return out.str();
}

bool Notepad_plus::restoreSplitLayout(const Session& session)
{
	if (session._splitLayout.empty() || _splits.size() > 1) return false;
	// Validate the complete postfix tree before touching any editor windows.
	std::wistringstream input(session._splitLayout);
	std::vector<std::pair<wchar_t,int>> nodes;
	std::set<int> groups;
	int depth = 0, terminal = -1;
	wchar_t kind;
	int value;
	while (input >> kind) {
		if (!(input >> value)) return false;
		if (kind == L'G' || kind == L'T') {
			if (value < 0 || !groups.insert(value).second) return false;
			if (kind == L'T') {
				if (terminal >= 0) return false;
				terminal = value;
			}
			++depth;
		} else if ((kind != L'H' && kind != L'V') || value < 1 || value > 99 || --depth < 1) return false;
		nodes.emplace_back(kind,value);
	}
	if (depth != 1) return false;
	for (const auto* list : {&session._mainViewFiles,&session._subViewFiles})
		for (auto& file : *list)
			if (!groups.count(file._group)) return false;
	for (int id : visibleViews()) {
		const auto buffer = editorForView(id).getCurrentBuffer();
		if (!groups.count(id) && (tabsForView(id).nbItem()>1 || buffer->page() || buffer->isDirty() || !buffer->isUntitled()))
			return false;
	}
	for (int id : groups) ensureGroup(id);
	// Explicit Load Session can have a temporary Main/Sub split. Replace
	// only the separator after validation, retaining both native tab controls.
	if (!_splits.empty()) {
		_groupRoot = _pDocTab;
		if (_mainWindowStatus & WindowUserActive) _pMainSplitter->setWin0(_groupRoot);
		else _pMainWindow = _groupRoot;
		_splits.front()->destroy();
		_splits.clear();
	}
	std::vector<Window*> stack;
	for (const auto& item : nodes) {
		if (item.first == L'G' || item.first == L'T') stack.push_back(&tabsForView(item.second));
		else {
			auto second = stack.back();
			stack.pop_back();
			stack.back() = createSplit(stack.back(),second,item.first == L'V',item.second);
		}
	}
	_groupRoot = stack.back();
	_terminalGroup = terminal;
	for (int id : visibleViews()) if (!groups.count(id)) setGroupVisible(id,false);
	for (int id : groups) setGroupVisible(id,true);
	if (!viewVisible(currentView())) switchEditViewTo(*groups.begin());
	layoutGroups();
	return true;
}
