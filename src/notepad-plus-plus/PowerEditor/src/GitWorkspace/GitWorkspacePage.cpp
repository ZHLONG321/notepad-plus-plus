// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "GitWorkspacePage.h"
#include "GitRepository.h"
#include "GitWorktree.h"
#include "GitKeymap.h"
#include "GitLog.h"
#include "GitGraphCell.h"
#include "GitLogFilterPopup.h"
#include "GitLogPathPicker.h"
#include "GitRepositoriesDialog.h"
#include "GitLogPeriod.h"
#include "GitControls.h"
#include "GitDialog.h"
#include "GitFileMenu.h"
#include <wrl/client.h>
#include "GitChanges.h"
#include "GitMergeDialog.h"
#include "GitStashDialog.h"
#include "GitHistoryDialog.h"
#include "GitTree.h"
#include "GitAutoRefresh.h"
#include "GitRemote.h"
#include "GitBranches.h"
#include "GitBranchPopup.h"
#include "GitTabIdentity.h"
#include <filesystem>
#include "menuCmdID.h"
#include "GitDiffPage.h"
#include "AsyncRead.h"
#include "MISC/PluginsManager/Notepad_plus_msgs.h"
#include <imm.h>
#include <shlwapi.h>
#include <map>
#include <mutex>
#include <thread>
#include <algorithm>
#include <stdexcept>
#include <sstream>
#include <array>
#include <set>
#include <cwctype>

namespace
{
	constexpr UINT showRelatedArea = WM_APP + 22;
	struct Annotations {
		PageDocumentHandle document;
		std::vector<std::string> revisions;
	};

	BOOL CALLBACK annotationMargin(void* context, PageMarginEvent event, HWND editor, size_t line)
	{
		auto& annotations = *static_cast<Annotations*>(context);
		if (event == PageMarginReleased) {
			delete &annotations;
			return TRUE;
		}
		if (line >= annotations.revisions.size()) return FALSE;
		try {
			const auto document = annotations.document;
			const auto hash = annotations.revisions[line];
			const auto& editors = GitWorkspace::editorApi();
			const std::wstring path = editors.documentInfo(document).path;
			POINT point{};
			GetCursorPos(&point);
			const auto popup = CreatePopupMenu();
			if (!popup) return FALSE;
			AppendMenuW(popup, hash.empty() ? MF_GRAYED : MF_STRING, 1, L"Copy Revision Number");
			AppendMenuW(popup, MF_STRING, 2, L"Close Annotations");
			const auto choice = TrackPopupMenu(popup, TPM_RETURNCMD | TPM_NONOTIFY, point.x, point.y, 0,
				GetAncestor(editor, GA_ROOT), nullptr);
			DestroyMenu(popup);
			if (choice == 1 && IsWindow(editor))
				SendMessageW(editor, SCI_COPYTEXT, hash.size(), reinterpret_cast<LPARAM>(hash.c_str()));
			if (choice == 2 && document == editors.findDocument(path.c_str(), TRUE))
				editors.clearMargin(document, annotationMargin);
			return TRUE;
		} catch (...) {
			return FALSE;
		}
	}
	using GitWorkspace::Pending;
	using GitWorkspace::GitCommand;
	using GitWorkspace::start;
	using GitWorkspace::cancel;
	namespace Appearance = GitWorkspace::Appearance;

	using GitWorkspace::Rows;
	using GitWorkspace::focus;

	using GitWorkspace::Tree;
	using GitWorkspace::Icon;
	using GitWorkspace::Caption;
	using GitWorkspace::Menu;
	using GitWorkspace::drawIcon;
	using GitWorkspace::marked;

	using GitWorkspace::copyText;

	struct RepositoryState
	{
		GitWorkspace::Snapshot snapshot;
		GitWorkspace::Changelists changelists;
		GitWorkspace::BranchDisplay branchDisplay;
		std::wstring displayError, savedChanges, rootLabel;
		std::vector<std::wstring> recent;
		std::set<std::wstring> mine;
		bool ownedRebase = false;
	};

	struct View : RepositoryState
	{
		// The active repository supplies the existing single-repository commands.
		// Rows retain a stable slot for their origin, independent of focus.
		GitWorkspace::ProjectRoots project;
		std::vector<RepositoryState> repositories{1};
		size_t activeRoot = 0;
		std::optional<std::set<std::wstring>> rootFilter;
		using BranchRoots = std::map<std::wstring, std::set<std::wstring>>;
		BranchRoots branchRoots, treeSelection;
		std::wstring amendRoot;
		std::set<std::pair<std::wstring, std::wstring>> expandedChanges;
		size_t relatedRoot = 0;
		bool multiple() const { return repositories.size() > 1; }
		RepositoryState& repository(size_t index) {
			return index == activeRoot ? static_cast<RepositoryState&>(*this) : repositories.at(index);
		}
		const RepositoryState& repository(size_t index) const {
			return index == activeRoot ? static_cast<const RepositoryState&>(*this) : repositories.at(index);
		}
		size_t findRoot(const std::wstring& path) const {
			for (size_t i = 0; i < repositories.size(); ++i) if (repository(i).snapshot.root == path) return i;
			return SIZE_MAX;
		}
		size_t pathOwner(const std::wstring& path) const {
			size_t best = SIZE_MAX, length = 0;
			for (size_t i = 0; i < repositories.size(); ++i) {
				const auto& root = repository(i).snapshot.root;
				if (root.size() <= length || root.size() > path.size()) continue;
				const auto n = static_cast<int>(root.size());
				if ((root.size() == path.size() || path[root.size()] == L'/') &&
					CompareStringOrdinal(root.data(), n, path.data(), n, TRUE) == CSTR_EQUAL) {
					best = i;
					length = root.size();
				}
			}
			return best;
		}
		bool visibleRoot(size_t index) const {
			if (index >= repositories.size()) return false;
			if (!multiple()) return true;
			if (rootFilter) return rootFilter->count(repository(index).snapshot.root) != 0;
			return filter.paths.empty() || std::any_of(filter.paths.begin(), filter.paths.end(),
				[&](const auto& path) { return pathOwner(path) == index; });
		}
		std::vector<std::wstring> logRoots(bool all = false) const {
			std::vector<std::wstring> result(repositories.size());
			for (size_t i = 0; i < result.size(); ++i) {
				const auto& path = repository(i).snapshot.root;
				if (all || (visibleRoot(i) && (branchRoots.empty() || branchRoots.count(path)))) result[i] = path;
			}
			return result;
		}
		std::wstring currentBranch() const {
			if (snapshot.branch != L"(detached)") return snapshot.branch;
			for (const auto& ref : snapshot.refs) if (ref.tag() && ref.hash == snapshot.head) return ref.shortName();
			return snapshot.head.substr(0, 8);
		}
		void showCurrentRoot() {
			auto caption = currentBranch();
			if (multiple()) caption = rootLabel + L"  " + caption;
			branchPopupButton.setContent(Caption(caption, Icon::Down));
		}
		void useRoot(size_t index) {
			if (index >= repositories.size() || index == activeRoot) return;
			branchPicker.close(false);
			repositories[activeRoot] = std::move(static_cast<RepositoryState&>(*this));
			static_cast<RepositoryState&>(*this) = std::move(repositories[index]);
			activeRoot = index;
			showCurrentRoot();
			shelves.clear();
			cancel(shelfLoading);
			if (shelfShown) { populateShelfRows(); loadShelf(); }
			if (!loading && !historyLoading) ready();
		}
		HWND hwnd = nullptr, editor = nullptr, details = nullptr, search = nullptr;
		Rows changes, branches, log, files;
		enum class Area { Log, Worktrees, Local };
		Area area = Area::Log;
		bool worktreesShown = false, localGrouping = true, localFirst = true;
		std::vector<GitWorkspace::CommitFile> localDisplay;
		GitWorkspace::Ref comparisonRef;
		Rows related;
		Tree localTree;
		GitWorkspace::Button logTab, worktreesTab, comparisonTab, closeComparison, swapBranches, closeTrees, clearBranch;
		std::array<GitWorkspace::Button, 7> relatedTools;
		std::vector<GitWorkspace::Menu::Item> relatedActions;
		RECT relatedCaption{}, directionCaption{};
		std::wstring relatedStatus;
		struct RelatedData {
			std::vector<GitWorkspace::Worktree> worktrees;
			std::vector<GitWorkspace::CommitFile> files;
		};
		RelatedData relatedData;
		std::shared_ptr<Pending<RelatedData>> relatedLoading;

		GitWorkspace::Hint hint;
		GitWorkspace::EditorScroll detailsScroll{true};
		GitWorkspace::Button regex, matchCase, expandFiles, collapseFiles, groupFiles, fileDiff, fileSource, refreshLog, previewButton;
		GitWorkspace::Button graphButton, viewButton, jumpButton, cherryButton;
		std::array<GitWorkspace::Button, 4> filters;
		HWND branchSearch = nullptr, commitMessage = nullptr;
		GitWorkspace::EditorScroll commitScroll{true};
		GitWorkspace::Button commitTab, shelfTab, commitButton, commitPush, commitOptions;
		GitWorkspace::Button amendButton, historyButton, refreshChanges, rollbackButton, showChangesDiff, shelveButton, expandChanges, collapseButton, groupChanges;
		struct ChangeRow { int file; GitWorkspace::ChangeSide side; std::wstring group; size_t repository = 0; };
		Tree sideTree;
		bool changeGrouping = true, shelfGrouping = true;
		std::vector<GitWorkspace::CommitFile> sideFiles;
		std::vector<ChangeRow> changeRows;
		std::set<std::wstring> collapsedGroups;
		std::vector<std::wstring> messageHistory;
		std::wstring commitAuthor, previousAmendDraft, previousAmendAuthor;
		std::optional<GitWorkspace::AmendDetails> amend;
		bool stagingMode = false, shelfShown = false, signOff = false, runHooks = true;
		bool commitTemplateRead = false;
		std::vector<GitWorkspace::ShelfEntry> shelves;
		std::vector<std::pair<size_t, size_t>> shelfRows;
		std::set<std::wstring> foldedShelves;
		std::shared_ptr<Pending<std::vector<GitWorkspace::ShelfEntry>>> shelfLoading;
		bool showShelfHistory = false, removeAfterUnshelve = true;
		RECT messageFrame{};
		RECT branchSearchFrame{};
		bool folderGrouping = true, affectedOnly = false, inlinePreview = false;
		std::shared_ptr<DocumentPage> preview;
		HWND previewWindow = nullptr;
		GitWorkspace::Menu menu;
		Tree branchTree, fileTree;
		RECT searchFrame{}, statusRect{}, changesCaption{}, filesCaption{}, filterDivider{};
		int detailsSplit = 0;
		std::wstring statusText;
		HFONT font = nullptr;
		bool activating = false, updating = false, historyMore = false, historyFailed = false, replaceHistory = false, showParents = false;
		std::wstring folder, excludeRef, pendingNavigation;
		enum class BranchClick { Filter, Navigate, None };
		BranchClick branchClick = BranchClick::Filter;
		std::set<std::wstring> selectedRefs, highlightedRefs;
		GitWorkspace::BranchPopup branchPicker;
		bool onlyMine = false, branchesHidden = false;
		GitWorkspace::Button hideBranches, newBranch, checkoutBranch, deleteBranch, compareBranch, myBranch, fetchBranches, favoriteBranch, branchOptions, updateBranches, branchPopupButton;
		OpenWorkspaceDiff openDiff;
		OpenGitWorkspace openWorkspace;
		std::wstring rangeBase, rangeTarget;
		View* otherLog = nullptr;
		bool lowerLog = false;
		GitWorkspace::Keymap keymap;
		GitWorkspace::LogFilter filter;
		std::vector<GitWorkspace::HistorySource> historySources;
		GitWorkspace::LogRows commits;
		GitWorkspace::GraphTarget graphHover;
		GitWorkspace::LogPresentation style;
		GitWorkspace::CommitPopup commitPopup;
		std::optional<bool> pendingMessage;
		GitWorkspace::CommitDetails commitDetails;
		std::vector<GitWorkspace::CommitFile> visibleFiles;
		struct WorkspaceRead {
			GitWorkspace::Snapshot snapshot;
			GitWorkspace::Changelists lists;
			std::wstring review;
			std::set<std::wstring> mine;
			std::vector<std::wstring> recent;
			GitWorkspace::BranchDisplay display;
			std::wstring displayError;
			size_t generation = 0;
		};
		size_t listGeneration = 0;
		std::vector<std::unique_ptr<GitWorkspace::RepositoryWatch>> watches;
		std::shared_ptr<Pending<std::vector<GitWorkspace::WorkingRead>>> workingRead;
		std::set<std::wstring> savedRoots;
		size_t readGeneration = 0;
		bool checkingSaved = false;
		ULONGLONG nextCheck = 0;
		struct ProjectRead {
			GitWorkspace::ProjectRoots mapping;
			std::vector<WorkspaceRead> roots;
			size_t generation = 0;
		};
		bool initialContentPending = true;
		std::shared_ptr<Pending<ProjectRead>> loading;
		std::shared_ptr<Pending<GitWorkspace::ProjectHistory>> historyLoading;
		std::shared_ptr<Pending<GitWorkspace::CommitDetails>> detailLoading;

		~View()
		{
			filterPopup.close(false);
			if (hwnd) { SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0); KillTimer(hwnd, 1); }
			pauseWatching();
			cancel(loading); cancel(historyLoading); cancel(detailLoading);
			cancel(shelfLoading); cancel(relatedLoading);
			closePreview();
			if (hwnd) DestroyWindow(hwnd);
			if (font) DeleteObject(font);
		}

		int scale(int value) const { return pageHost->scaleX(value); }
		HWND owner() const { return GetAncestor(hwnd, GA_ROOT); }
		void status(const std::wstring& text) {
			statusText = text;
			InvalidateRect(hwnd, &statusRect, FALSE);
		}
		void ready()
		{
			const auto text = otherLog ? L"Commits in " + branchName(rangeTarget) + L" missing from " + branchName(rangeBase) :
				std::filesystem::path(snapshot.root).filename().wstring() + L"  [" + snapshot.branch + L"]";
			if (!project.unavailable.empty()) status(L"Unavailable Git mapping: " + project.unavailable.front());
			else status(!displayError.empty() ? displayError : text);
		}

		void activateContext()
		{
			if (activating) return;
			activating = true;
			HWND focus = GetFocus();
			GitWorkspace::editorApi().activateView(editor);
			if (focus && (focus == hwnd || IsChild(hwnd, focus))) GitWorkspace::focus(focus);
			activating = false;
		}

		void theme()
		{
			GitWorkspace::textStyle(search, font);
			GitWorkspace::textStyle(branchSearch, font);
			SendMessageW(branchSearch, SCI_STYLESETFORE, 1, Appearance::muted());
			if (preview) preview->themeChanged();
			SendMessageW(search, SCI_STYLESETFORE, 1, Appearance::muted());
			GitWorkspace::textStyle(details, font);
			GitWorkspace::textStyle(commitMessage, font);
			SendMessageW(commitMessage, SCI_STYLESETFORE, 1, Appearance::muted());
			SendMessageW(details, SCI_STYLESETBOLD, 1, TRUE);
			SendMessageW(details, SCI_STYLESETFORE, 2, Appearance::muted());
			RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
		}

		void resize()
		{
			using GitWorkspace::place;
			RECT rect{}; GetClientRect(hwnd, &rect);
			const int width = rect.right, height = rect.bottom, padding = scale(6), top = scale(28);
			const int left = width * 24 / 100, branchWidth = branchesHidden ? scale(25) : width * 16 / 100;
			const int contentLeft = otherLog ? padding : left + branchWidth + padding;
			const int contentWidth = (std::max)(0, width - contentLeft - padding);
			const int logWidth = otherLog ? contentWidth / 2 - padding : contentWidth;
			const int selectedFilters = int(filters[1].checked) + int(filters[2].checked) + int(filters[3].checked);
			const int extraFilters = (std::min)(scale((otherLog ? 365 : 540) + selectedFilters * 72),
				(std::max)(0, logWidth * (selectedFilters ? 77 : 68) / 100));
			const int filterWidth = (std::max)(0, (std::min)(scale(250), logWidth - extraFilters));
			const int buttonWidth = (std::min)(scale(27), filterWidth / 3);
			const int iconWidth = filterWidth >= scale(80) ? scale(20) : 1;
			const int filterHeight = scale(27), caption = scale(23);
			statusRect = {padding * 2, 0, width - padding, top};
			if (!otherLog) {
				changesCaption = {padding * 2, top, left, top + caption};
				const int sideWidth = left - padding * 2;
				const int tabWidth = (std::min)(scale(70), sideWidth / 3);
				place(commitTab.window(), padding, top, tabWidth, caption);
				place(shelfTab.window(), padding + tabWidth, top, tabWidth, caption);
				place(commitOptions.window(), left - padding - scale(27), top, scale(27), caption);
				const int actionY = height - scale(33);
				const int messageHeight = (std::min)(scale(103), (std::max)(0, height - top) / 4);
				const int messageTop = actionY - padding - messageHeight;
				const int sideListBottom = shelfShown ? height - padding : messageTop - padding - caption;
				const int toolsTop = top + caption;
				const int separator = scale(7);
				const int toolWidth = (std::max)(0, (std::min)(scale(26), (sideWidth - separator) / 7));
				int toolX = scale(5);
				for (auto* tool : {&refreshChanges, &rollbackButton, &showChangesDiff, &shelveButton, &groupChanges, &expandChanges, &collapseButton}) {
					if ((shelfShown && (tool == &rollbackButton || tool == &shelveButton || tool == &showChangesDiff)) || (stagingMode && tool == &rollbackButton)) {
						ShowWindow(tool->window(), SW_HIDE);
						continue;
					}
					if (tool == &expandChanges) toolX += separator;
					place(tool->window(), toolX, toolsTop, toolWidth, caption);
					ShowWindow(tool->window(), SW_SHOWNA);
					toolX += toolWidth;
				}
				place(changes.window(), scale(7), toolsTop + caption, sideWidth, sideListBottom - toolsTop - caption);
				const int amendWidth = (std::min)(scale(148), sideWidth - scale(26));
				place(amendButton.window(), padding, sideListBottom, amendWidth, caption);
				place(historyButton.window(), padding + amendWidth, sideListBottom, scale(26), caption);
				const int messageBar = scale(10);
				messageFrame = {padding, messageTop, left - padding, messageTop + messageHeight};
				place(commitMessage, padding + scale(4), messageTop + 2, sideWidth - scale(6) - messageBar, messageHeight - 4);
				place(commitScroll.window(), left - padding - messageBar - 1, messageTop + 2, messageBar, messageHeight - 4);
				const int commitWidth = (std::min)(scale(74), sideWidth * 2 / 5);
				place(commitButton.window(), padding, actionY, commitWidth, scale(25));
				place(commitPush.window(), padding + commitWidth + scale(4), actionY,
					(std::min)(scale(136), sideWidth - commitWidth - scale(4)), scale(25));
				for (const auto control : {commitMessage, commitScroll.window(), commitButton.window(), commitPush.window(), amendButton.window(), historyButton.window()})
					if (control) ShowWindow(control, shelfShown ? SW_HIDE : SW_SHOWNA);
				const int railWidth = (std::min)(scale(25), branchWidth);
				int toolY = top;
				for (auto* tool : {&hideBranches, &newBranch, &updateBranches, &deleteBranch, &compareBranch,
					&myBranch, &fetchBranches, &favoriteBranch, &checkoutBranch, &branchOptions}) {
					const bool visible = area == Area::Log && (tool == &hideBranches || !branchesHidden);
					ShowWindow(tool->window(), visible ? SW_SHOWNA : SW_HIDE);
					if (visible) place(tool->window(), left + 1, toolY, railWidth, scale(24));
					toolY += scale(24);
				}
				const int branchLeft = left + railWidth + scale(2);
				branchSearchFrame = {branchLeft, top, contentLeft - padding, top + filterHeight - 2};
				place(branches.window(), branchLeft, top + filterHeight, left + branchWidth - branchLeft, height - top - filterHeight - padding);
				const int branchHeight = static_cast<int>(SendMessageW(branchSearch, SCI_TEXTHEIGHT, 0, 0));
				place(branchSearch, branchLeft + padding, top + (filterHeight - branchHeight) / 2,
					left + branchWidth - branchLeft - padding * 2, branchHeight);
				for (auto control : {branches.window(), branchSearch})
					ShowWindow(control, area == Area::Log && !branchesHidden ? SW_SHOWNA : SW_HIDE);
				const int popupWidth = multiple() ? left - 2 * padding : (std::min)(scale(174), left - 2 * padding);
				place(branchPopupButton.window(), padding, scale(2), popupWidth, top - scale(4));
				int tabX = left + padding;
				auto tab = [&](GitWorkspace::Button& button, bool visible, int size) {
					ShowWindow(button.window(), visible ? SW_SHOWNA : SW_HIDE);
					if (!visible) return;
					const int space = (std::min)(scale(size), (std::max)(0, width - tabX - padding));
					place(button.window(), tabX, scale(2), space, top - scale(4));
					tabX += space + scale(1);
				};
				const int logSpace = (std::max)(0, width - tabX - padding - scale((activeLog ? 23 : 0) +
					(worktreesShown ? 110 : 0) + (comparisonRef.name.empty() ? 0 : 368)));
				const int slot = extraLogs.empty() ? 110 : MulDiv(logSpace, 96, scale(96)) / (1 + static_cast<int>(extraLogs.size())) - 1;
				tab(logTab, true, (std::min)(110, (std::max)(slot, 55)));
				if (!activeLog) ShowWindow(closeExtraLog.window(), SW_HIDE);
				for (const auto& item : extraLogs) {
					tab(item->tab, true, (std::min)(95, (std::max)(slot, 50)));
					if (item.get() == activeLog) tab(closeExtraLog, true, 22);
				}
				tab(worktreesTab, worktreesShown, 86);
				tab(closeTrees, worktreesShown, 22);
				tab(comparisonTab, !comparisonRef.name.empty(), 344);
				tab(closeComparison, !comparisonRef.name.empty(), 22);
				statusRect.left = tabX + padding;
				const bool history = area == Area::Log;
				for (auto control : {log.window(), search, regex.window(), matchCase.window(), refreshLog.window(),
					previewButton.window(), graphButton.window(), viewButton.window(), jumpButton.window(), cherryButton.window(),
					fileDiff.window(), fileSource.window(), expandFiles.window(), collapseFiles.window(),
					groupFiles.window(), files.window()}) ShowWindow(control, history ? SW_SHOWNA : SW_HIDE);
				for (auto& filterButton : filters) ShowWindow(filterButton.window(), history ? SW_SHOWNA : SW_HIDE);
				for (auto control : {details, detailsScroll.window()}) ShowWindow(control, history && style.showDetails && !previewWindow ? SW_SHOWNA : SW_HIDE);
				if (previewWindow) ShowWindow(previewWindow, history ? SW_SHOWNA : SW_HIDE);
				ShowWindow(related.window(), history ? SW_HIDE : SW_SHOWNA);
				const bool trees = area == Area::Worktrees;
				ShowWindow(swapBranches.window(), area == Area::Local ? SW_SHOWNA : SW_HIDE);
				ShowWindow(clearBranch.window(), history && !selectedRefs.empty() ? SW_SHOWNA : SW_HIDE);
				int x = left + padding;
				int right = width - padding;
				for (size_t i = 0; i < relatedTools.size(); ++i) {
					auto control = relatedTools[i].window();
					const bool visible = !history && i < relatedActions.size() && (!trees || (i != 1 && i != 2));
					ShowWindow(control, visible ? SW_SHOWNA : SW_HIDE);
					if (!visible) continue;
					if (trees) {
						const int offset = i == 0 ? 0 : i == 5 ? 1 : i == 3 ? 2 : 3;
						place(control, left + 1, top + offset * scale(25), scale(25), scale(25));
					} else if (i == 3 || i == 4) {
						place(control, width - padding - (i == 3 ? 2 : 1) * scale(26), top + caption, scale(26), caption);
						right -= scale(26);
					} else {
						place(control, x, top + caption, scale(26), caption);
						x += scale(26);
					}
				}
				if (!history) {
					relatedCaption = {x + padding, top + caption, right - padding, top + 2 * caption};
					const int listLeft = trees ? left + scale(28) : left + padding;
					const int listTop = trees ? top : top + 2 * caption;
					if (trees && !relatedStatus.empty()) relatedCaption = {listLeft, top, width - padding, top + caption};
					if (!trees) {
						const int end = (std::min)(width - scale(115), listLeft + scale(490));
						directionCaption = {listLeft + padding, top, end, top + caption};
						place(swapBranches.window(), end + padding, top, scale(104), caption);
					}
					place(related.window(), listLeft, listTop, width - listLeft - padding, height - listTop - padding);
					menu.close(); hint.hide();
					InvalidateRect(hwnd, nullptr, FALSE);
					return;
				}
			} else {
				for (const auto control : {changes.window(), commitTab.window(), shelfTab.window(), commitOptions.window(),
					commitButton.window(), commitPush.window(), commitMessage, commitScroll.window(), amendButton.window(),
					historyButton.window(), refreshChanges.window(), rollbackButton.window(), showChangesDiff.window(), shelveButton.window(),
					hideBranches.window(), newBranch.window(), checkoutBranch.window(), deleteBranch.window(), compareBranch.window(),
					myBranch.window(), fetchBranches.window(), favoriteBranch.window(), branchOptions.window(), updateBranches.window(),
					branchPopupButton.window(), logTab.window(), closeExtraLog.window(), worktreesTab.window(), comparisonTab.window(), closeComparison.window(),
					swapBranches.window(), closeTrees.window(), clearBranch.window(),
					expandChanges.window(), collapseButton.window(), groupChanges.window(), branches.window(), branchSearch, filters[0].window()})
					ShowWindow(control, SW_HIDE);
			}
			if (otherLog) {
				for (auto& tool : relatedTools) ShowWindow(tool.window(), SW_HIDE);
				for (auto control : {details, detailsScroll.window()}) ShowWindow(control, style.showDetails && !previewWindow ? SW_SHOWNA : SW_HIDE);
			}
			const int textWidth = filterWidth - 2 * buttonWidth;
			const int textHeight = static_cast<int>(SendMessageW(search, SCI_TEXTHEIGHT, 0, 0));
			searchFrame = {contentLeft, top, contentLeft + filterWidth, top + filterHeight - 2};
			const int inputTop = top + (filterHeight - textHeight) / 2;
			place(search, contentLeft + iconWidth, inputTop, textWidth - iconWidth, textHeight);
			place(regex.window(), contentLeft + textWidth, top + 1, buttonWidth - 1, filterHeight - 4);
			place(matchCase.window(), contentLeft + textWidth + buttonWidth - 1, top + 1, buttonWidth, filterHeight - 4);
			const int gap = (std::min)(scale(13), extraFilters / 24);
			const int actionWidth = (std::min)(scale(25), (extraFilters - gap) / (otherLog ? 13 : 16));
			const int available = (std::max)(0, extraFilters - 6 * actionWidth - gap);
			const int reserved = (std::min)(scale(70) * 3, available * 2 / 3);
			const int branchSlot = otherLog ? 0 : (std::min)(scale(selectedRefs.empty() ? 89 : 172), available - reserved);
			const int baseSlot = (std::min)(scale(70), (available - branchSlot) / 3);
			const int spare = available - branchSlot - 3 * baseSlot;
			const int adjusted = spare / (selectedFilters ? selectedFilters : 3);
			int logTools = contentLeft + filterWidth;
			if (!otherLog) {
				const int clear = selectedRefs.empty() ? 0 : (std::min)(scale(20), branchSlot / 3);
				place(filters[0].window(), logTools + scale(3), top + 1, branchSlot - clear - scale(3), filterHeight - 4);
				place(clearBranch.window(), logTools + branchSlot - clear, top + 1, clear, filterHeight - 4);
				logTools += branchSlot;
			}
			for (size_t i = 1; i < filters.size(); ++i) {
				const int filterSlot = baseSlot + ((!selectedFilters || filters[i].checked) ? adjusted : 0);
				place(filters[i].window(), logTools, top + 1, filterSlot, filterHeight - 4);
				logTools += filterSlot;
			}
			const int divider = logTools + gap / 2;
			filterDivider = {divider, top + scale(5), divider + 1, top + filterHeight - scale(6)};
			logTools += gap;
			for (auto button : {&graphButton, &refreshLog, &cherryButton, &viewButton, &jumpButton, &previewButton}) {
				place(button->window(), logTools, top + 1, actionWidth, filterHeight - 4);
				logTools += actionWidth;
			}
			const bool rightSide = multiple() && !otherLog && contentWidth >= scale(700) && height >= scale(320);
			const bool withDetails = style.showDetails || previewWindow;
			const int detailTop = otherLog ? 0 : top + filterHeight +
				(rightSide ? 0 : (std::max)(0, height - top - filterHeight) * 2 / 3);
			const int sideWidth = otherLog ? contentWidth / 2 : rightSide ? contentWidth * 32 / 100 : contentWidth;
			const int filesWidth = !rightSide && withDetails ? sideWidth / 2 : sideWidth;
			const int fileLeft = contentLeft + contentWidth - sideWidth;
			if (otherLog) statusRect.right = fileLeft - padding;
			place(log.window(), contentLeft, top + filterHeight, otherLog || rightSide ? fileLeft - contentLeft - padding : contentWidth,
				(otherLog || rightSide ? height - padding : detailTop) - top - filterHeight);
			filesCaption = {fileLeft + padding, detailTop, fileLeft + filesWidth, detailTop + caption};
			const int fileActionWidth = (std::min)(scale(23), filesWidth / 9);
			int actionX = fileLeft + filesWidth - 5 * fileActionWidth;
			for (auto* button : {&fileDiff, &fileSource, &expandFiles, &collapseFiles, &groupFiles}) {
				place(button->window(), actionX, detailTop + 1, fileActionWidth, caption - 2);
				actionX += fileActionWidth;
			}
			detailsSplit = rightSide ? (withDetails ? detailTop + (height - detailTop) * 57 / 100 : height) : 0;
			place(files.window(), fileLeft, detailTop + caption, filesWidth - padding,
				(rightSide ? detailsSplit : height) - detailTop - caption - padding);
			const int scrollWidth = scale(10);
			const int textLeft = rightSide ? fileLeft + padding : fileLeft + filesWidth + padding;
			const int textTop = rightSide ? detailsSplit + padding : detailTop + caption;
			place(details, textLeft, textTop, width - textLeft - padding - scrollWidth, height - textTop - padding);
			place(detailsScroll.window(), width - padding - scrollWidth, textTop, scrollWidth, height - textTop - padding);
			if (previewWindow) {
				const int previewTop = rightSide ? detailsSplit + 1 : detailTop + 1;
				place(previewWindow, rightSide ? fileLeft : fileLeft + filesWidth + 1, previewTop,
					rightSide ? sideWidth : sideWidth - filesWidth - 1, height - previewTop);
			}
			menu.closeCommands();
			hint.hide();
			layoutJump();
			InvalidateRect(hwnd, nullptr, FALSE);
		}

		void updateFont()
		{
			const auto replacement = Appearance::createFont(pageHost->dpiY());
			if (!replacement) return;
			menu.close();
			branchPicker.close(false);
			filterPopup.close(false);
			for (auto list : {&changes, &branches, &log, &files}) list->font(replacement);
			regex.font(replacement);
			matchCase.font(replacement);
			for (auto* button : {&commitTab, &shelfTab, &commitButton, &commitPush, &commitOptions, &amendButton,
				&historyButton, &refreshChanges, &rollbackButton, &showChangesDiff, &shelveButton, &expandChanges, &collapseButton, &groupChanges}) button->font(replacement);
			for (auto* button : {&expandFiles, &collapseFiles, &groupFiles, &fileDiff, &fileSource, &refreshLog, &previewButton,
				&graphButton, &viewButton, &jumpButton, &cherryButton})
				button->font(replacement);
			jumpNotice.font(replacement);
			for (auto* button : {&clearJump, &newLogJump, &closeJump, &closeExtraLog}) button->font(replacement);
			for (const auto& item : extraLogs) item->tab.font(replacement);
			for (auto& button : filters) button.font(replacement);
			for (auto* button : {&hideBranches, &newBranch, &checkoutBranch, &deleteBranch, &compareBranch, &myBranch,
				&fetchBranches, &favoriteBranch, &branchOptions, &updateBranches, &branchPopupButton, &logTab,
				&worktreesTab, &comparisonTab, &closeComparison, &swapBranches, &closeTrees, &clearBranch}) button->font(replacement);
			for (auto& tool : relatedTools) tool.font(replacement);
			related.font(replacement);
			if (font) DeleteObject(font);
			font = replacement;
			style.useFont(font);
			theme();
		}

		void drawBackground(HDC dc)
		{
			RECT rect{}; GetClientRect(hwnd, &rect);
			Appearance::fill(dc, rect, Appearance::background());
			const auto previous = SelectObject(dc, font ? font : GetStockObject(DEFAULT_GUI_FONT));
			Appearance::label(dc, statusRect, statusText, Appearance::muted());
			if (!shelfShown && !otherLog) {
				const auto brush = CreateSolidBrush(Appearance::border());
				FrameRect(dc, &messageFrame, brush);
				DeleteObject(brush);
			}
			if (area != Area::Log) {
				if (area == Area::Local) {
					const auto current = L"working tree on " + snapshot.branch;
					const auto target = L"files in " + comparisonRef.shortName();
					Appearance::label(dc, directionCaption, L"Difference between " + (localFirst ? current : target) +
						L" and " + (localFirst ? target : current), Appearance::text());
				}
				Appearance::label(dc, relatedCaption, relatedStatus, Appearance::muted());
				Appearance::fill(dc, {changesCaption.right, changesCaption.top, changesCaption.right + 1, rect.bottom}, Appearance::border());
				SelectObject(dc, previous);
				return;
			}
			Appearance::fill(dc, filterDivider, Appearance::border());
			auto fileTitle = filesCaption;
			fileTitle.right -= 5 * (std::min)(scale(23), static_cast<int>(fileTitle.right - fileTitle.left + scale(6)) / 9);
			Appearance::label(dc, fileTitle, L"Changed Files", Appearance::text());
			if (searchFrame.right - searchFrame.left >= scale(80)) {
				drawIcon(dc, {searchFrame.left + scale(2), searchFrame.top, searchFrame.left + scale(18), searchFrame.bottom},
					Icon::Search);
			}
			const auto border = CreateSolidBrush(Appearance::border());
			FrameRect(dc, &searchFrame, border);
			if (!otherLog && !branchesHidden) FrameRect(dc, &branchSearchFrame, border);
			DeleteObject(border);
			const LONG boundary = filesCaption.right;
			const auto divider = Appearance::blend(Appearance::background(), Appearance::text(), 16);
			if (detailsSplit) {
				const LONG edge = filesCaption.left - scale(9);
				Appearance::fill(dc, {edge, filesCaption.top, edge + 1, rect.bottom}, divider);
				Appearance::fill(dc, {edge, detailsSplit, rect.right - scale(6), detailsSplit + 1}, divider);
			} else {
				Appearance::fill(dc, {searchFrame.left, filesCaption.top, rect.right - scale(6), filesCaption.top + 1}, divider);
				Appearance::fill(dc, {boundary, filesCaption.top + 1, boundary + 1, rect.bottom}, divider);
			}
			const LONG left = otherLog ? filesCaption.left - scale(9) : changesCaption.right;
			Appearance::fill(dc, {left, changesCaption.top, left + 1, rect.bottom}, divider);
			Appearance::fill(dc, {searchFrame.left - scale(4), changesCaption.top, searchFrame.left - scale(4) + 1, rect.bottom}, divider);
			SelectObject(dc, previous);
		}

		void setDetails(const std::wstring& text)
		{
			SendMessageW(details, SCI_SETREADONLY, FALSE, 0);
			GitWorkspace::editorText(details, text);
			SendMessageW(details, SCI_SETREADONLY, TRUE, 0);
			SendMessageW(details, SCI_GOTOPOS, 0, 0);
			detailsScroll.repaint();
		}

		void displayDetails(const GitWorkspace::Commit& commit)
		{
			const auto& info = commitDetails;
			auto message = info.message;
			while (!message.empty() && (message.back() == L'\n' || message.back() == L'\r')) message.pop_back();
			const auto text = message + L"\n\n" + commit.hash.substr(0, 8) + L"  " + info.author + L" <" +
				info.authorEmail + L">\n" + info.authoredAt;
			auto full = multiple() ? repository(commit.repository).rootLabel + L"  " + text : text;
			if (info.committer != info.author || info.committerEmail != info.authorEmail || info.committedAt != info.authoredAt)
				full += L"\nCommitted by " + info.committer + L" <" + info.committerEmail + L"> on " + info.committedAt;
			if (!commit.refs.empty()) full += L"\n\n" + commit.refs;
			setDetails(full);
			SendMessageW(details, SCI_STARTSTYLING, 0, 0);
			SendMessageW(details, SCI_SETSTYLING, SendMessageW(details, SCI_GETLINEENDPOSITION, 0, 0), 1);
			const auto metadata = SendMessageW(details, SCI_POSITIONFROMLINE,
				std::count(message.begin(), message.end(), L'\n') + 2, 0);
			SendMessageW(details, SCI_STARTSTYLING, metadata, 0);
			SendMessageW(details, SCI_SETSTYLING, SendMessageW(details, SCI_GETLENGTH, 0, 0) - metadata, 2);
		}

		static WorkspaceRead readWorkspace(const std::wstring& target, GitWorkspace::Changelists lists, size_t generation,
			bool mineOnly, bool comparison, const std::atomic_bool& stopped, GitWorkspace::Changelists* draft = nullptr)
		{
			WorkspaceRead result;
			result.snapshot = GitWorkspace::readRepository(target, stopped);
			result.recent = GitWorkspace::recentBranches(result.snapshot, stopped);
			try { result.display = GitWorkspace::readBranchDisplay(result.snapshot); }
			catch (const std::exception& error) { result.displayError = GitWorkspace::fromUtf8(error.what()); }
			if (mineOnly) result.mine = GitWorkspace::myBranches(result.snapshot, stopped);
			result.lists = std::move(lists);
			result.generation = generation;
			if (!comparison) result.review = result.lists.reconcile(result.snapshot, stopped, draft);
			return result;
		}

		void refresh()
		{
			dismissJump();
			if (lowerLog) { otherLog->refresh(); return; }
			pauseWatching();
			savedRoots.clear();
			cancel(loading); cancel(historyLoading); cancel(detailLoading);
			std::map<std::wstring, GitWorkspace::Changelists> saved;
			for (size_t i = 0; i < repositories.size(); ++i) {
				const auto& state = repository(i);
				if (!state.snapshot.root.empty()) saved.emplace(state.snapshot.root, state.changelists);
			}
			loading = start<ProjectRead>([target = folder, saved = std::move(saved), generation = listGeneration,
				mineOnly = onlyMine, comparison = otherLog != nullptr](const std::atomic_bool& stopped) mutable {
				ProjectRead result;
				result.generation = generation;
				result.mapping = GitWorkspace::readProjectRoots(target, comparison, stopped);
				const auto& paths = result.mapping.paths;
				for (const auto& path : paths) {
					if (stopped) throw std::runtime_error("Cancelled");
					auto& lists = saved[path];
					lists.checkByDefault = paths.size() == 1;
					auto data = readWorkspace(path, std::move(lists), generation, mineOnly, comparison, stopped);
					// Git reports an untracked embedded repository as a single directory.
					// Never turn it into a gitlink when committing its parent's files.
					GitWorkspace::excludeEmbeddedRepositories(data.snapshot);
					result.roots.push_back(std::move(data));
				}
				return result;
			});
			status(L"Loading Git repository...");
		}

		static std::wstring hashOf(const GitWorkspace::Snapshot& source, const std::wstring& name)
		{
			if (name == L"HEAD") return source.head;
			if ((name.size() == 40 || name.size() == 64) && name.find_first_not_of(L"0123456789abcdef") == std::wstring::npos)
				return name;
			for (const auto& ref : source.refs) if (ref.name == name) return ref.hash;
			return {};
		}

		std::wstring refHash(const std::wstring& name) const { return hashOf(snapshot, name); }

		std::wstring lookupRef(const std::wstring& name) const
		{
			if (name == L"HEAD") return name;
			std::wstring result;
			for (size_t i = 0; i < repositories.size(); ++i) if (visibleRoot(i)) {
				for (const auto& ref : repository(i).snapshot.refs) {
					if (ref.name == name) return name;
					if (ref.shortName() != name) continue;
					if (!result.empty() && result != ref.name)
						throw std::runtime_error("The name matches more than one reference. Specify its full name.");
					result = ref.name;
				}
			}
			if (result.empty()) throw std::runtime_error("Unknown branch or tag.");
			return result;
		}

		std::vector<GitWorkspace::HistorySource> historyQueries() const
		{
			std::vector<GitWorkspace::HistorySource> queries(repositories.size());
			for (size_t i = 0; i < queries.size(); ++i) {
				const auto& state = repository(i).snapshot;
				auto& query = queries[i];
				query.root = state.root;
				query.head = state.head;
				if (!visibleRoot(i)) continue;
				query.filter = filter;
				if (multiple() && !filter.paths.empty()) {
					query.filter.paths.clear();
					for (const auto& path : filter.paths) if (pathOwner(path) == i) {
						if (path.size() == state.root.size()) { query.filter.paths.clear(); break; }
						query.filter.paths.push_back(path.substr(state.root.size() + 1));
					}
				}
				query.filtered = otherLog || !selectedRefs.empty() || filter.filtered() ||
					filter.noMerges || filter.order == GitWorkspace::LogOrder::FirstParent;
				auto& tips = query.tips;
				if (otherLog) {
					const auto from = hashOf(state, rangeBase), to = hashOf(state, rangeTarget);
					if (!from.empty() && !to.empty()) {
						tips = {to, L"^" + from};
						if (style.compareBranch) { query.base = from; query.tip = to; }
					}
				} else if (selectedRefs.empty()) {
					for (const auto& ref : state.refs) tips.push_back(ref.hash);
					if (!state.head.empty()) tips.push_back(state.head);
				} else {
					const auto selection = branchRoots.find(state.root);
					if (!branchRoots.empty() && selection == branchRoots.end()) continue;
					const auto& names = branchRoots.empty() ? selectedRefs : selection->second;
					for (const auto& ref : names) {
						const auto hash = hashOf(state, ref);
						if (!hash.empty()) tips.push_back(hash);
					}
					if (tips.empty()) continue;
					const auto base = excludeRef.empty() ? state.head : hashOf(state, excludeRef);
					if (!excludeRef.empty() && base.empty()) { tips.clear(); continue; }
					if (style.compareBranch && tips.size() == 1 && base != tips.front()) {
						query.base = base; query.tip = tips.front();
					}
					if (!excludeRef.empty()) tips.push_back(L"^" + base);
				}
			}
			return queries;
		}

		void updateBranchCaption()
		{
			filters[0].checked = !selectedRefs.empty();
			const auto name = selectedRefs.empty() ? L"Branch" : (excludeRef.empty() ? L"" : branchName(excludeRef) + L"..") +
				(selectedRefs.size() == 1 ? branchName(*selectedRefs.begin()) : std::to_wstring(selectedRefs.size()) + L" branches");
			filters[0].setContent((selectedRefs.empty() ? name : L"Branch: " + name).c_str());
			if (!activeLog) logTab.setContent(multiple() && selectedRefs.empty() ? L"Log" : (L"Log: " + (selectedRefs.empty() ? snapshot.branch : name)).c_str());
		}

		void setBranchFilter(std::set<std::wstring> selection, std::wstring exclude = {}, bool sync = true, BranchRoots scope = {})
		{
			if (otherLog) return;
			const bool changed = selection != selectedRefs || exclude != excludeRef || branchRoots != scope;
			branchRoots = std::move(scope);
			if (changed) style.compareBranch = false;
			selectedRefs = std::move(selection);
			excludeRef = std::move(exclude);
			if (sync) {
				highlightedRefs = selectedRefs;
				treeSelection = branchRoots;
				populateBranches();
			}
			updateBranchCaption();
			if (changed) { resize(); loadHistory(true); }
		}

		using FilterValues = GitWorkspace::LogFilterPopup::Values;
		std::array<std::vector<FilterValues>, 4> recentFilters;
		std::array<std::wstring, 4> filterDescriptions;
		GitWorkspace::LogFilterPopup filterPopup;
		bool currentAuthor = false;
		GitWorkspace::Surface jumpNotice;
		GitWorkspace::Button clearJump, newLogJump, closeJump, closeExtraLog;
		std::wstring jumpMessage, jumpTarget;

		// The repository, changes and commit draft belong to the workspace.
		// Inactive log tabs only need their query and the commit to reveal.
		struct SavedLog {
			GitWorkspace::LogFilter filter;
			std::optional<std::set<std::wstring>> roots;
			BranchRoots branches, selection;
			std::set<std::wstring> refs, highlights;
			std::wstring exclude, target;
			std::array<std::wstring, 4> labels;
			bool compare = false;
			void resetProject() {
				roots.reset(); branches.clear(); selection.clear(); refs.clear(); highlights.clear();
				exclude.clear(); target.clear(); filter.paths.clear(); labels[3].clear(); compare = false;
			}
		};
		struct ExtraLog { GitWorkspace::Button tab; SavedLog saved; };
		SavedLog primaryLog;
		std::vector<std::unique_ptr<ExtraLog>> extraLogs;
		ExtraLog* activeLog = nullptr;
		int logNumber = 1;

		static std::wstring joined(const FilterValues& values, const wchar_t* separator)
		{
			std::wstring result;
			for (const auto& item : values) {
				if (!result.empty()) result += separator;
				result += item;
			}
			return result;
		}

		static FilterValues parseValues(const std::wstring& text, size_t index)
		{
			const auto separators = index == 3 ? L"\r\n" : index == 1 ? L"|\r\n" : L"|\r\n \t";
			FilterValues values;
			for (size_t i = 0; i < text.size();) {
				const auto end = text.find_first_of(separators, i);
				auto value = text.substr(i, end - i);
				const auto begin = value.find_first_not_of(L" \t");
				if (begin != std::wstring::npos) {
					value = value.substr(begin, value.find_last_not_of(L" \t") - begin + 1);
					if (std::find(values.begin(), values.end(), value) == values.end()) values.push_back(std::move(value));
				}
				if (end == std::wstring::npos) break;
				i = end + 1;
			}
			return values;
		}

		using RefLabels = std::map<std::wstring, std::wstring>;
		RefLabels refLabels(bool all = false) const
		{
			RefLabels labels;
			std::map<std::wstring, unsigned> occurrences;
			for (size_t i = 0; i < repositories.size(); ++i) if (all || visibleRoot(i)) {
				const auto& source = repository(i).snapshot;
				if (!source.head.empty() && labels.emplace(L"HEAD", L"HEAD").second) ++occurrences[L"HEAD"];
				for (const auto& ref : source.refs) {
					const auto name = ref.shortName();
					if (labels.emplace(ref.name, name).second) ++occurrences[name];
				}
			}
			for (auto& item : labels)
				if (item.first != L"HEAD" && occurrences[item.second] > 1) item.second = item.first;
			return labels;
		}

		static FilterValues refVariants(const RefLabels& labels, bool includeTags)
		{
			FilterValues values;
			for (const auto& entry : labels)
				if (includeTags || entry.first.compare(0, 10, L"refs/tags/") != 0) values.push_back(entry.second);
			return values;
		}

		// Keep full ref names in history. A new tag with the same short name
		// must not change the meaning of an earlier selection.
		static FilterValues branchLabels(const RefLabels& labels, const FilterValues& values)
		{
			FilterValues result;
			for (const auto& value : values) {
				const auto split = value.find(L"..");
				const auto first = labels.find(value.substr(0, split));
				if (first == labels.end()) return {};
				result.push_back(first->second);
				if (split != std::wstring::npos) {
					const auto last = labels.find(value.substr(split + 2));
					if (last == labels.end()) return {};
					result.back() += L".." + last->second;
				}
			}
			return result;
		}

		FilterValues branchValues() const
		{
			FilterValues result;
			for (const auto& ref : selectedRefs)
				result.push_back(excludeRef.empty() ? ref : excludeRef + L".." + ref);
			return result;
		}

		void rememberFilter(size_t index, const FilterValues& values)
		{
			if (values.empty()) return;
			auto& groups = recentFilters[index];
			groups.erase(std::remove(groups.begin(), groups.end(), values), groups.end());
			groups.insert(groups.begin(), values);
			// Same number of recent groups as VcsLogProjectTabsProperties.
			if (groups.size() > 10) groups.pop_back();
		}

		void chooseBranches(const FilterValues& values)
		{
			std::set<std::wstring> selected;
			std::wstring base;
			for (const auto& value : values) {
				const auto range = value.find(L"..");
				if (range == std::wstring::npos) selected.insert(lookupRef(value));
				else {
					if (values.size() != 1) throw std::runtime_error("Enter a single range or a list of branches.");
					base = range == 0 ? L"HEAD" : lookupRef(value.substr(0, range));
					selected.insert(range + 2 == value.size() ? L"HEAD" : lookupRef(value.substr(range + 2)));
				}
			}
			setBranchFilter(std::move(selected), std::move(base));
			rememberFilter(0, branchValues());
		}

		void dismissJump()
		{
			if (jumpMessage.empty()) return;
			jumpMessage.clear();
			jumpTarget.clear();
			if (IsChild(jumpNotice.window(), GetFocus())) focus(log.window());
			ShowWindow(jumpNotice.window(), SW_HIDE);
		}

		void layoutJump()
		{
			if (jumpMessage.empty()) return;
			using GitWorkspace::place;
			RECT rect{};
			GetClientRect(hwnd, &rect);
			const int gap = scale(10);
			const int width = (std::min)(scale(460), (std::max)(0, static_cast<int>(rect.right) - 2 * gap));
			const bool actions = !jumpTarget.empty();
			const bool stacked = actions && !otherLog && width < scale(360);
			const int height = scale(actions ? (stacked ? 101 : 73) : 41);
			auto panel = jumpNotice.window();
			place(closeJump.window(), width - scale(32), scale(6), scale(25), scale(25));
			ShowWindow(clearJump.window(), actions ? SW_SHOWNA : SW_HIDE);
			ShowWindow(newLogJump.window(), actions && !otherLog ? SW_SHOWNA : SW_HIDE);
			if (actions) {
				place(clearJump.window(), gap, scale(36), stacked ? width - 2 * gap : scale(160), scale(26));
				if (!otherLog) place(newLogJump.window(), stacked ? gap : scale(176), scale(stacked ? 64 : 36),
					width - gap - (stacked ? gap : scale(176)), scale(26));
			}
			SetWindowPos(panel, HWND_TOP, rect.right - width - gap, (std::max)(0L, rect.bottom - height - gap),
				width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
			jumpNotice.repaint();
		}

		void notifyJump(std::wstring message, std::wstring target = {})
		{
			jumpMessage = std::move(message);
			jumpTarget = std::move(target);
			SetWindowTextW(jumpNotice.window(), jumpMessage.c_str());
			layoutJump();
		}

		void createJumpNotice(HINSTANCE instance)
		{
			jumpNotice.create(hwnd, instance, 70, L"Git log notification", WS_CLIPCHILDREN);
			const auto panel = jumpNotice.window();
			jumpNotice.draw = [this](HDC dc, const RECT& bounds) {
				Appearance::fill(dc, bounds, Appearance::background());
				SetDCBrushColor(dc, Appearance::border());
				FrameRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
				Appearance::label(dc, {scale(12), scale(4), bounds.right - scale(35), scale(35)}, jumpMessage, Appearance::text());
			};
			clearJump.create(panel, instance, 71, L"Clear Filters and Jump", L"Clear Filters and Jump");
			newLogJump.create(panel, instance, 72, L"Open in New Log Tab", L"Open in New Log Tab");
			closeJump.create(panel, instance, 73, L"Dismiss", Icon::Close);
			clearJump.link = newLogJump.link = true;
			clearJump.action = [this] { retryJump(false); };
			newLogJump.action = [this] { retryJump(true); };
			closeJump.action = [this] { dismissJump(); };
			filterPopup.jumpFailed = [this](const std::wstring& error) { notifyJump(error); };
		}

		bool jumpKey(HWND current, const GitWorkspace::KeyStroke& key)
		{
			if (jumpMessage.empty() || key.control || key.alt) return false;
			const bool inside = IsChild(jumpNotice.window(), current);
			if (!inside && current != log.window()) return false;
			if (key.key == VK_ESCAPE) { dismissJump(); return true; }
			if (key.key != VK_TAB) return false;
			std::vector<HWND> cycle{log.window()};
			if (!jumpTarget.empty()) {
				cycle.push_back(clearJump.window());
				if (!otherLog) cycle.push_back(newLogJump.window());
			}
			cycle.push_back(closeJump.window());
			const auto pos = std::find(cycle.begin(), cycle.end(), current) - cycle.begin();
			focus(cycle[(pos + (key.shift ? cycle.size() - 1 : 1)) % cycle.size()]);
			return true;
		}

		void restoreLog(SavedLog state)
		{
			filterPopup.close(false);
			dismissJump();
			filter = std::move(state.filter);
			rootFilter = std::move(state.roots);
			branchRoots = std::move(state.branches);
			treeSelection = std::move(state.selection);
			selectedRefs = std::move(state.refs);
			highlightedRefs = std::move(state.highlights);
			excludeRef = std::move(state.exclude);
			filterDescriptions = std::move(state.labels);
			style.compareBranch = state.compare;
			GitWorkspace::editorText(search, filter.text);
			SendMessageW(search, SCI_EMPTYUNDOBUFFER, 0, 0);
			updateSearchCue();
			regex.checked = filter.regex; regex.repaint();
			matchCase.checked = filter.matchCase; matchCase.repaint();
			const wchar_t* names[]{L"Branch", L"User", L"Date", L"Paths"};
			for (size_t i = 1; i < filters.size(); ++i) {
				filters[i].checked = !filterDescriptions[i].empty();
				filters[i].setContent(filters[i].checked ? filterDescriptions[i] : names[i]);
			}
			updateBranchCaption();
			if (!otherLog) populateBranches();
			log.setCount(0);
			commits.clear();
			clearDetails();
			loadHistory(true);
			pendingNavigation = std::move(state.target);
			if (otherLog) { resize(); focus(log.window()); }
			else showArea(Area::Log);
		}

		void switchLog(ExtraLog* next)
		{
			if (next == activeLog) { showArea(Area::Log); return; }
			auto target = pendingNavigation;
			const int row = selectedCommit();
			if (target.empty() && row >= 0 && static_cast<size_t>(row) < commits.size()) target = commits[row].key();
			auto& previous = activeLog ? activeLog->saved : primaryLog;
			previous = {filter, rootFilter, branchRoots, treeSelection, selectedRefs, highlightedRefs, excludeRef,
				std::move(target), filterDescriptions, style.compareBranch};
			activeLog = next;
			restoreLog(std::move(next ? next->saved : primaryLog));
		}

		void closeActiveLog()
		{
			const auto it = std::find_if(extraLogs.begin(), extraLogs.end(),
				[this](const auto& item) { return item.get() == activeLog; });
			if (it == extraLogs.end()) return;
			auto closing = std::move(*it);
			auto previous = it == extraLogs.begin() ? nullptr : (it - 1)->get();
			extraLogs.erase(it);
			switchLog(previous);
		}

		void retryJump(bool newTab)
		{
			if (jumpTarget.empty()) return;
			SavedLog clean;
			clean.target = jumpTarget;
			clean.filter.matchCase = filter.matchCase;
			clean.filter.regex = filter.regex;
			if (filter.order == GitWorkspace::LogOrder::Topological) clean.filter.order = filter.order;
			if (!newTab) { restoreLog(std::move(clean)); return; }
			openLogTab(std::move(clean));
		}

		void openLogTab(SavedLog clean)
		{
			try {
				auto tab = std::make_unique<ExtraLog>();
				const auto label = L"Log (" + std::to_wstring(++logNumber) + L")";
				auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
				tab->tab.create(hwnd, instance, 78 + logNumber, label.c_str(), label.c_str());
				tab->tab.font(font);
				tab->tab.action = [this, item = tab.get()] { switchLog(item); };
				tab->saved = std::move(clean);
				extraLogs.push_back(std::move(tab));
				switchLog(extraLogs.back().get());
			} catch (const std::exception& error) { issue(L"Open Log Tab", error); }
		}

		void goToRef()
		{
			if (filterPopup.anchoredAt(jumpButton.window())) { filterPopup.close(true); return; }
			dismissJump();
			// Prefer the current view for duplicate refs, but also resolve excluded roots.
			std::vector<size_t> order;
			const auto visible = logRoots();
			if (!visible[activeRoot].empty()) order.push_back(activeRoot);
			for (size_t i = 0; i < visible.size(); ++i)
				if (i != activeRoot && !visible[i].empty()) order.push_back(i);
			for (size_t i = 0; i < visible.size(); ++i)
				if (visible[i].empty()) order.push_back(i);
			filterPopup.open(jumpButton.window(), font, {}, {}, {},
				[this](const std::wstring& hash) { selectHash(hash); }, refVariants(refLabels(true), true),
				logRoots(true), log.window(), std::move(order));
		}

		void loadHistory(bool replace)
		{
			if (snapshot.root.empty()) return;
			if (replace) { dismissJump(); cancel(historyLoading); pendingNavigation.clear(); }
			else if (historyLoading || !historyMore || historyFailed) return;
			replaceHistory = replace; historyFailed = false;
			auto sources = replace ? historyQueries() : historySources;
			if (replace && (otherLog || !selectedRefs.empty()) && std::none_of(sources.begin(), sources.end(),
				[](const auto& source) { return !source.tips.empty(); })) {
				historyMore = false;
				historyFailed = true;
				log.setCount(0); commits.clear(); clearDetails();
				status(L"No selected branch in the visible repositories. Check Branch and Paths.");
				return;
			}
			const size_t skip = replace ? 0 : commits.loaded();
			graphButton.checked = filter.noMerges || filter.order != GitWorkspace::LogOrder::Date;
			graphButton.repaint();

			// A collapsed chain can span many fetches. Grow the request while the
			// viewport is still empty to avoid reprojecting each 500-commit prefix.
			const auto batch = commits.folding() && commits.size() <= static_cast<size_t>(log.page()) ?
				(std::max)(GitWorkspace::History::pageSize, skip) : GitWorkspace::History::pageSize;
			historyLoading = start<GitWorkspace::ProjectHistory>([sources = std::move(sources), batch](const std::atomic_bool& stopped) mutable {
				return GitWorkspace::readProjectHistory(std::move(sources), batch, stopped);
			});
			if (!initialContentPending || otherLog) status(L"Loading commit history...");
		}

		void applyFilter()
		{
			auto text = GitWorkspace::editorText(search);
			const bool useRegex = regex.checked, useCase = matchCase.checked;
			if (text == filter.text && useRegex == filter.regex && useCase == filter.matchCase) return;
			filter.text = std::move(text); filter.regex = useRegex; filter.matchCase = useCase;
			loadHistory(true);
		}

		void showRoots(std::set<std::wstring> roots)
		{
			if (roots.size() == repositories.size()) rootFilter.reset();
			else rootFilter = std::move(roots);
			filter.paths.clear();
			FilterValues names;
			if (rootFilter) for (size_t i = 0; i < repositories.size(); ++i)
				if (visibleRoot(i)) names.push_back(repository(i).rootLabel);
			filterDescriptions[3] = !rootFilter ? std::wstring{} : names.empty() ? L"Paths: None" : L"Paths: " + joined(names, L", ");
			filters[3].checked = rootFilter.has_value();
			filters[3].setContent(rootFilter ? filterDescriptions[3] : L"Paths");
			resize();
			loadHistory(true);
		}

		void toggleRoot(size_t index, bool exclusive)
		{
			const auto path = repository(index).snapshot.root;
			std::set<std::wstring> selected;
			if (filter.paths.empty() && !exclusive) {
				for (size_t i = 0; i < repositories.size(); ++i)
					if (visibleRoot(i)) selected.insert(repository(i).snapshot.root);
				if (!selected.erase(path)) selected.insert(path);
			} else selected.insert(path);
			if (selected.size() == 1) useRoot(findRoot(*selected.begin()));
			showRoots(std::move(selected));
		}

		void applyLogFilter(size_t index, GitWorkspace::LogFilter next)
		{
			if (next == filter && !(index == 3 && rootFilter)) return;
			if (index == 3) rootFilter.reset();
			filter = std::move(next);
			std::wstring caption;
			const auto name = index == 1 ? L"User" : index == 2 ? L"Date" : L"Paths";
			if (index == 2) {
				if (!filter.after.empty() && !filter.before.empty())
					caption = filter.after.substr(0, 10) + L" - " + filter.before.substr(0, 10);
				else if (!filter.after.empty()) caption = L"Since " + filter.after.substr(0, 10);
				else if (!filter.before.empty()) caption = L"Until " + filter.before.substr(0, 10);
			} else {
				const auto& selected = index == 1 ? filter.authors : filter.paths;
				rememberFilter(index, selected);
				if (!selected.empty()) caption = std::wstring(name) + L": " + joined(selected, L", ");
			}
			filterDescriptions[index] = caption;
			filters[index].checked = !caption.empty();
			filters[index].setContent(caption.empty() ? std::wstring(name) : caption);
			resize();
			loadHistory(true);
		}

		void clearFilter(size_t index)
		{
			filterPopup.close(false);
			if (!index) { setBranchFilter({}); return; }
			auto next = filter;
			if (index == 1) next.authors.clear();
			if (index == 2) { next.after.clear(); next.before.clear(); }
			if (index == 3) next.paths.clear();
			applyLogFilter(index, std::move(next));
		}

		void chooseValues(size_t index, FilterValues values)
		{
			if (!index) { chooseBranches(values); return; }
			auto next = filter;
			if (index == 1) next.authors = std::move(values);
			else {
				const auto root = std::filesystem::path(snapshot.root).lexically_normal().generic_wstring();
				next.paths.clear();
				for (auto& item : values) {
					auto path = std::filesystem::path(item).lexically_normal().generic_wstring();
					if (multiple()) {
						if (!std::filesystem::path(path).is_absolute())
							path = (std::filesystem::path(root) / path).lexically_normal().generic_wstring();
						while (!path.empty() && path.back() == L'/') path.pop_back();
						if (pathOwner(path) == SIZE_MAX) throw std::runtime_error("Choose paths inside the project repositories.");
					} else {
						if (std::filesystem::path(path).is_absolute()) {
							auto prefix = root;
							if (!prefix.empty() && prefix.back() != L'/') prefix += L'/';
							if (path.size() < prefix.size() || CompareStringOrdinal(path.data(), static_cast<int>(prefix.size()),
								prefix.data(), static_cast<int>(prefix.size()), TRUE) != CSTR_EQUAL)
								throw std::runtime_error("Choose paths inside this repository.");
							path.erase(0, prefix.size());
						}
						while (!path.empty() && path.back() == L'/') path.pop_back();
						if (path.empty() || path == L".." || path.compare(0, 3, L"../") == 0)
							throw std::runtime_error("Choose paths inside this repository.");
					}
					if (std::find(next.paths.begin(), next.paths.end(), path) == next.paths.end()) next.paths.push_back(std::move(path));
				}
			}
			applyLogFilter(index, std::move(next));
		}

		void editFilter(size_t index)
		{
			if (index == 2) {
				auto next = filter;
				if (GitWorkspace::chooseLogPeriod(owner(), next.after, next.before)) applyLogFilter(index, std::move(next));
				return;
			}
			FilterValues values, variants;
			if (!index) {
				const auto labels = refLabels();
				const auto selected = branchValues();
				values = branchLabels(labels, selected);
				if (values.empty()) values = selected;
				variants = refVariants(labels, false);
			} else if (index == 1) {
				values = filter.authors;
				if (currentAuthor) variants.push_back(L"me");
			} else values = filter.paths;
			filterPopup.open(filters[index].window(), font, {}, {}, joined(values, L"\n"),
				[this, index](const std::wstring& text) { chooseValues(index, parseValues(text, index)); },
				std::move(variants), index == 1 ? logRoots() : FilterValues{});
		}

		using FilterChoice = GitWorkspace::LogFilterPopup::Choice;

		void appendRecent(std::vector<FilterChoice>& items, size_t index, const RefLabels& labels = {})
		{
			FilterChoice section{L"Recent", {}};
			section.inlineSection = index != 0;
			for (const auto& values : recentFilters[index]) {
				if (index == 1 && values.size() == 1 && values.front() == L"me") continue;
				const auto names = index ? values : branchLabels(labels, values);
				if (names.empty()) continue;
				FilterChoice entry{joined(names, L", "), [this, index, values] {
					try { chooseValues(index, values); }
					catch (const std::exception& error) { status(GitWorkspace::fromUtf8(error.what())); }
				}};
				// Single authors are already in the live search results.
				entry.menuOnly = index == 1 && values.size() == 1;
				section.children.push_back(std::move(entry));
			}
			if (!section.children.empty()) items.push_back(std::move(section));
		}

		bool favoriteRef(const std::wstring& name) const
		{
			if (name == L"HEAD") return true;
			for (size_t i = 0; i < repositories.size(); ++i)
				if (visibleRoot(i) && repository(i).branchDisplay.favorites.count(name) &&
					!hashOf(repository(i).snapshot, name).empty()) return true;
			return false;
		}

		void appendBranchChoices(std::vector<FilterChoice>& items)
		{
			const auto labels = refLabels();
			appendRecent(items, 0, labels);
			std::vector<FilterChoice> favorites;
			std::map<std::wstring, std::vector<FilterChoice>> groups;
			std::set<std::wstring> seen;
			if (labels.count(L"HEAD")) favorites.push_back(FilterChoice::branch(L"HEAD", L"HEAD"));
			for (size_t i = 0; i < repositories.size(); ++i) if (visibleRoot(i)) {
				const auto& source = repository(i).snapshot;
				for (const auto& ref : source.refs) {
					if ((!ref.local() && !ref.remote()) || !seen.insert(ref.name).second) continue;
					std::wstring group = L"Local";
					if (ref.remote()) {
						auto server = GitWorkspace::remoteBranch(source, ref).first;
						// Remote-tracking refs can outlive a remote configuration.
						if (server.empty()) {
							const auto name = ref.shortName();
							const auto slash = name.find(L'/');
							if (slash != std::wstring::npos) server = name.substr(0, slash);
						}
						group = server.empty() ? L"Remote" : server + L"/...";
					}
					auto entry = FilterChoice::branch(ref.shortName(), ref.name);
					if (favoriteRef(ref.name)) favorites.push_back(entry);
					groups[group].push_back(std::move(entry));
				}
			}
			if (favorites.size() > 1) items.push_back({L"Favorites", [this] {
				std::set<std::wstring> selected;
				if (refLabels().count(L"HEAD")) selected.insert(L"HEAD");
				for (size_t i = 0; i < repositories.size(); ++i) if (visibleRoot(i))
					for (const auto& ref : repository(i).snapshot.refs)
						if (!ref.tag() && favoriteRef(ref.name)) selected.insert(ref.name);
				if (!selected.empty()) setBranchFilter(std::move(selected));
			}});
			std::sort(favorites.begin(), favorites.end(), [](const auto& a, const auto& b) { return a.label < b.label; });
			for (auto& entry : favorites) items.push_back(std::move(entry));
			bool first = true;
			for (auto& group : groups) {
				std::sort(group.second.begin(), group.second.end(), [](const auto& a, const auto& b) {
					const auto order = StrCmpLogicalW(a.label.c_str(), b.label.c_str());
					return order ? order < 0 : a.label < b.label;
				});
				FilterChoice parent{group.first, {}};
				parent.divider = std::exchange(first, false);
				parent.children = std::move(group.second);
				items.push_back(std::move(parent));
			}
		}

		void filterButton(size_t index)
		{
			const auto anchor = filters[index].window();
			if (filterPopup.anchoredAt(anchor)) { filterPopup.close(true); return; }
			std::vector<FilterChoice> items;
			items.push_back({L"Select\u2026", [this, index] { editFilter(index); }});
			if (!index) {
				if (!excludeRef.empty() && selectedRefs.size() == 1) items.push_back({L"Swap Branches",
					[this] { setBranchFilter({excludeRef}, *selectedRefs.begin()); }});
				appendBranchChoices(items);
			} else if (index == 1) {
				if (currentAuthor) items.push_back({L"me", [this] { chooseValues(1, {L"me"}); }});
			} else if (index == 2) {
				auto since = [this](int days) {
					auto next = filter;
					next.after = GitWorkspace::logDate(days); next.before.clear();
					applyLogFilter(2, std::move(next));
				};
				items.push_back({L"Last 24 hours", [since] { since(1); }});
				items.push_back({L"Last 7 days", [since] { since(7); }});
			} else {
				items.push_back({L"Select in Tree\u2026", [this] {
					auto next = filter;
					if (rootFilter) next.paths.assign(rootFilter->begin(), rootFilter->end());
					if (GitWorkspace::chooseLogPaths(owner(), logRoots(true), next.paths)) {
						applyLogFilter(3, std::move(next));
					}
				}});
				if (multiple()) {
					FilterChoice roots{L"Roots", {}};
					roots.inlineSection = true;
					for (size_t i = 0; i < repositories.size(); ++i) {
						FilterChoice item{repository(i).rootLabel, {}};
						item.repository = i;
						roots.children.push_back(std::move(item));
					}
					std::sort(roots.children.begin(), roots.children.end(), [](const auto& a, const auto& b) { return a.label < b.label; });
					items.push_back(std::move(roots));
				}
			}
			if (index == 1 || index == 3) appendRecent(items, index);
			filterPopup.open(anchor, font, std::move(items), [this, index] { clearFilter(index); focus(filters[index].window()); }, {},
				[this, index](const std::wstring& value) { chooseValues(index, {value}); }, {},
				index == 1 ? logRoots() : FilterValues{});
		}

		bool projectLog(const std::function<bool()>& change)
		{
			const auto rows = log.selection();
			std::set<std::wstring> selected;
			for (int i : rows) selected.insert(commits[i].key());
			const int first = log.first(), cursor = log.cursor();
			const auto at = [&](int i) {
				return i >= 0 && static_cast<size_t>(i) < commits.size() ? commits[i].key() : std::wstring{};
			};
			const bool cursorVisible = cursor >= first && cursor < first + log.page();
			const auto top = at(first), active = at(cursor), anchor = at(log.anchor());
			if (!change()) return false;
			std::vector<int> retained;
			int start = first, current = -1, pivot = -1;
			for (int i = 0; i < static_cast<int>(commits.size()); ++i) {
				const auto& id = commits[i].key();
				if (id == top) start = i;
				if (id == active) current = i;
				if (id == anchor) pivot = i;
				if (selected.count(id)) retained.push_back(i);
			}
			log.setCount(static_cast<int>(commits.size()));
			if (current < 0 && !retained.empty()) current = retained.front();
			log.restoreSelection(retained, current, pivot < 0 ? current : pivot, start, cursorVisible);
			if (retained.size() != rows.size()) selectCommit();
			log.repaint();
			return true;
		}

		Rows::PointerHit graphPointer(int index, RECT cell, POINT point)
		{
			GitWorkspace::GraphTarget target;
			if (index >= 0 && static_cast<size_t>(index) < commits.size()) {
				const GitWorkspace::GraphCell graph(commits, index, cell, style.longEdges);
				target = graph.hit(point);
			}
			const bool changed = !(target == graphHover);
			if (changed) {
				if (target.actionable() || graphHover.actionable()) {
					RECT dirty{};
					GetClientRect(log.window(), &dirty);
					dirty.right = (std::min)(dirty.right, static_cast<LONG>(scale(static_cast<int>(commits.width()) * 14 + 10)));
					InvalidateRect(log.window(), &dirty, FALSE);
				}
				graphHover = std::move(target);
			}
			return {graphHover.element, graphHover.actionable(), changed};
		}

		void graphClick()
		{
			if (!graphHover.actionable()) return;
			const auto target = graphHover;
			log.clearPointer();
			if (!target.jump.empty()) selectHash(target.jump);
			else projectLog([&] { return commits.toggleChain(target.chain); });
		}

		void showMessage(bool compact)
		{
			const int index = selectedCommit();
			if (index < 0 || static_cast<size_t>(index) >= commits.size()) return;
			if (detailLoading) { pendingMessage = compact; return; }
			const auto text = log.selection().size() == 1 ? GitWorkspace::editorText(details) : commitDetails.message;
			if (!text.empty()) commitPopup.show(hwnd, log.window(), font, text, compact);
		}


		std::vector<GitWorkspace::Menu::Item> graphOptions()
		{
			using namespace GitWorkspace;
			const auto order = [this](LogOrder value) {
				if (filter.order == value && value == LogOrder::FirstParent) value = LogOrder::Date;
				if (filter.order == value) return;
				filter.order = value; loadHistory(true);
			};
			auto fold = [this](bool collapse) {
				projectLog([&] { commits.foldAll(collapse); return true; });
			};
			return {
				{Menu::Toggle{L"By Commit Date", filter.order == LogOrder::Date}, true, [order] { order(LogOrder::Date); }},
				{Menu::Toggle{L"Topologically", filter.order == LogOrder::Topological}, true, [order] { order(LogOrder::Topological); }},
				{Menu::Toggle{L"First Parent", filter.order == LogOrder::FirstParent}, true, [order] { order(LogOrder::FirstParent); }},
				{Menu::Toggle{L"No Merges", filter.noMerges}, true, [this] { filter.noMerges = !filter.noMerges; loadHistory(true); }},
				{L"Collapse Linear Branches", commits.size() != 0, [fold] { fold(true); }, GitCommand::CollapseGraph},
				{L"Expand Linear Branches", commits.size() != 0, [fold] { fold(false); }, GitCommand::ExpandGraph}
			};
		}

		std::pair<std::wstring, std::wstring> cherryRange() const
		{
			if (otherLog) return {refHash(rangeBase), refHash(rangeTarget)};
			if (selectedRefs.size() != 1) return {};
			return {excludeRef.empty() ? snapshot.head : refHash(excludeRef), refHash(*selectedRefs.begin())};
		}

		GitWorkspace::Menu::Item displayOption(const wchar_t* name, bool& setting, GitCommand id = GitCommand::None)
		{
			return {Menu::Toggle{name, setting}, true, [this, &setting] {
				setting = !setting;
				log.clearPointer();
				log.repaint();
			}, id};
		}

		std::vector<GitWorkspace::Menu::Item> logOptions()
		{
			using namespace GitWorkspace;
			const auto [base, tip] = cherryRange();
			std::vector<Menu::Item> items{
				displayOption(L"Compact References View", style.compact, GitCommand::CompactRefs),
				displayOption(L"Tag Names", style.showTags, GitCommand::ShowTagNames),
				displayOption(L"Long Edges", style.longEdges, GitCommand::LongEdges),
				displayOption(L"Commit Timestamp", style.commitDate, GitCommand::UseCommitDate),
				displayOption(L"References on the Left", style.left, GitCommand::AlignLabels),
				{Caption(L"Columns", Icon::Right), true, [this] {
					menu.openOptions(viewButton.window(), font, [this] {
						return std::vector<Menu::Item>{
							displayOption(L"Author", style.showAuthor), displayOption(L"Date", style.showDate),
							displayOption(L"Hash", style.showHash)};
					});
				}, GitCommand::Columns},
				{L"Highlight", false, {}},
				displayOption(L"My Commits", style.highlightMine),
				displayOption(L"Merge Commits", style.highlightMerge),
				displayOption(L"Current Branch", style.highlightCurrent),
				{Menu::Toggle{L"Not Cherry-Picked Commits", style.compareBranch}, !base.empty() && !tip.empty() && base != tip,
					[this] { style.compareBranch = !style.compareBranch; loadHistory(true); }, GitCommand::HighlightUnpicked}
			};
			return items;
		}

		void appendParentOption(std::vector<GitWorkspace::Menu::Item>& items)
		{
			if (commitDetails.parents.size() > 1)
				items.push_back({Menu::Toggle{L"Show Changes to Parents", showParents}, true,
					[this] { showParents = !showParents; populateFiles(); }, GitCommand::ChangesFromParents});
		}

		std::vector<GitWorkspace::Menu::Item> fileOptions()
		{
			using namespace GitWorkspace;
			std::vector<Menu::Item> items{
				{Menu::Toggle{L"Directory", folderGrouping}, true, [this] { folderGrouping = !folderGrouping; populateFiles(); }},
				{Menu::Toggle{L"Show Only Affected Changes", affectedOnly}, !filter.paths.empty(),
					[this] { affectedOnly = !affectedOnly; populateFiles(); }, GitCommand::AffectedFiles},
				{Menu::Toggle{L"Show Details", style.showDetails}, true, [this] { style.showDetails = !style.showDetails; resize(); },
					GitCommand::Details}
			};
			appendParentOption(items);
			return items;
		}

		void logShortcutItems(std::vector<GitWorkspace::Menu::Item>& items)
		{
			using namespace GitWorkspace;
			for (auto group : {graphOptions(), logOptions(), fileOptions()})
				for (auto& item : group) if (item.id != GitCommand::None) items.push_back(std::move(item));
			items.push_back({L"Show Commit Tooltip", selectedCommit() >= 0, [this] { showMessage(true); }, GitCommand::ShowTooltip});
			items.push_back({L"View Options", true, viewButton.action, GitCommand::LogOptions});
			items.push_back({L"Graph Options", true, graphButton.action, GitCommand::GraphOptions});
			items.push_back({L"Show Diff Preview", true, previewButton.action, GitCommand::PreviewDiff});
			items.push_back({L"Match Case", true, matchCase.action, GitCommand::MatchCase});
			items.push_back({L"Regex", true, regex.action, GitCommand::Regex});
		}

		int selectedCommit() const {
			const auto selected = log.selection();
			return selected.empty() ? -1 : selected.front();
		}

		void clearDetails()
		{
			cancel(detailLoading);
			files.setCount(0);
			pendingMessage.reset();
			commitPopup.close(false);
			EnableWindow(cherryButton.window(), FALSE);
			fileTree = {};
			visibleFiles.clear();
			commitDetails = {};
			closePreview();
			enableFileActions();
			setDetails(L"");
		}

		void selectCommit()
		{
			clearDetails();
			const int index = selectedCommit();
			if (index < 0 || static_cast<size_t>(index) >= commits.size()) return;
			useRoot(commits[index].repository);
			EnableWindow(cherryButton.window(), canCherryPick());
			const auto roots = logRoots(true);
			std::map<size_t, std::vector<GitWorkspace::Commit>> selected;
			for (const int row : log.selection()) selected[commits[row].repository].push_back(commits[row]);
			setDetails(L"Loading commit details...");
			detailLoading = start<GitWorkspace::CommitDetails>([roots, selected = std::move(selected)](const std::atomic_bool& stopped) {
				GitWorkspace::CommitDetails result;
				for (const auto& batch : selected) {
					const auto& root = roots[batch.first];
					auto info = GitWorkspace::readSelectedCommits(root, batch.second, stopped);
					for (auto& file : info.files) file.repository = batch.first;
					for (auto& file : info.combinedFiles) file.repository = batch.first;
					if (selected.size() == 1) return info;
					if (!result.message.empty()) result.message += L"\n\n";
					result.message += root + L"\n" + info.message;
					for (auto& file : info.combinedFiles) result.combinedFiles.push_back(std::move(file));
				}
				return result;
			});
		}

		void selectHash(const std::wstring& hash)
		{
			if (historyLoading && replaceHistory) { pendingNavigation = hash; return; }
			if (commits.folding()) projectLog([&] { return commits.reveal(hash); });
			for (size_t i = 0; i < commits.size(); ++i) if (commits[i].key() == hash) {
				log.select(static_cast<int>(i));
				pendingNavigation.clear(); return;
			}
			if (historyMore && !historyFailed) { pendingNavigation = hash; loadHistory(false); }
			else {
				pendingNavigation.clear();
				const bool filtered = rootFilter || !selectedRefs.empty() || filter.filtered() || filter.noMerges ||
					filter.order == GitWorkspace::LogOrder::FirstParent;
				if (filtered) notifyJump(L"The commit is outside the current log filters.", hash);
				else notifyJump(L"The commit is not in this log.");
			}
		}

		void navigateGraph(bool parent)
		{
			int selected = selectedCommit();
			if (selected < 0 || static_cast<size_t>(selected) >= commits.size()) return;
			const auto& commit = commits[selected];
			std::vector<std::wstring> candidates;
			if (parent) {
				for (const auto& ancestor : commits.parents(selected)) candidates.push_back(ancestor.hash);
			} else {
				for (int i = selected - 1; i >= 0; --i) {
					for (const auto& ancestor : commits.parents(i)) if (commits[i].repository == commit.repository && ancestor.hash == commit.hash) { candidates.push_back(commits[i].hash); break; }
				}
			}
			if (candidates.size() == 1) { selectHash(commit.parentKey(candidates[0])); return; }
			if (candidates.empty()) return;
			std::vector<GitWorkspace::Menu::Item> items;
			for (const auto& hash : candidates) {
				std::wstring label = hash.substr(0, 10);
				for (const auto& candidate : commits.all()) if (candidate.repository == commit.repository && candidate.hash == hash) { label += L"  " + candidate.subject; break; }
				items.push_back({std::move(label), true, [this, key = commit.parentKey(hash)] { selectHash(key); }});
			}
			menu.open(log.anchorPoint(), log.window(), std::move(items), font);
		}

		std::vector<int> selectedFiles() const
		{
			std::vector<bool> seen(visibleFiles.size());
			std::vector<int> result;
			for (int row : files.selection()) fileTree.addFiles(fileTree.rows[row].node, seen, result);
			return result;
		}

		std::vector<GitWorkspace::FileTarget> fileTargets(HWND list) const
		{
			std::vector<GitWorkspace::FileTarget> targets;
			std::set<std::pair<size_t, std::wstring>> seen;
			if (list == changes.window()) {
				for (const auto& entry : chosenRows()) {
					const auto& file = changedFile(entry);
					if (!seen.emplace(entry.repository, file.path).second) continue;
					targets.push_back({repository(entry.repository).snapshot.root, file.path, file.originalPath, {},
						file.worktree == 'D' || file.index == 'D', file.index == '?', file.conflict});
				}
			} else if (list == related.window()) {
				for (int index : localSelection()) {
					const auto& file = relatedData.files[index];
					targets.push_back({repository(relatedRoot).snapshot.root, file.path, file.originalPath, {}, file.status == L"D"});
				}
			} else if (list == files.window()) {
				for (int index : selectedFiles()) {
					const auto& file = visibleFiles[index];
					if (!seen.emplace(file.repository, file.path).second) continue;
					targets.push_back({repository(file.repository).snapshot.root, file.path, file.originalPath, file.revision, file.status == L"D"});
				}
			}
			return targets;
		}

		std::vector<std::wstring> selectedPaths(HWND list) const
		{
			std::vector<std::wstring> paths;
			for (const auto& file : fileTargets(list)) paths.push_back(file.fullPath());
			return paths;
		}
		void editSource(HWND list)
		{
			auto paths = selectedPaths(list);
			activateContext(); HWND rootWindow = owner();
			for (const auto& path : paths) {
				DWORD attributes = GetFileAttributesW(path.c_str());
				if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY))
					SendMessageW(rootWindow, NPPM_DOOPEN, 0, reinterpret_cast<LPARAM>(path.c_str()));
			}
		}

		GitWorkspace::DiffSelection diffSelection(HWND list, bool threeVersions = false)
		{
			GitWorkspace::DiffSelection selection;
			if (list == changes.window()) {
				auto selected = chosenRows();
				const int focused = sideTree.fileAt(changes.cursor());
				if (selected.size() == 1 && focused >= 0) {
					const auto current = selected.front();
					selected.clear();
					for (const auto& row : changeRows) {
						if (row.file < 0 || changedFile(row).conflict) continue;
						if (stagingMode ? (threeVersions || row.side == current.side) : row.group == current.group) selected.push_back(row);
					}
				}
				std::set<std::tuple<size_t, int, GitWorkspace::ChangeSide, std::wstring>> seen;
				for (const auto& row : selected) {
					if (!seen.emplace(row.repository, row.file, row.side, row.group).second) continue;
					const auto& source = repository(row.repository).snapshot;
					const auto& change = source.changes[row.file];
					if (change.conflict) continue;
					GitWorkspace::DiffRequest request;
					request.root = source.root;
					request.left = {change.index == '?' || change.index == 'A' ? L"" : source.head,
						change.originalPath.empty() ? change.path : change.originalPath, L"HEAD"};
					request.right = {L"", change.path, L"Local"};
					if (row.side == GitWorkspace::ChangeSide::Unstaged)
						request.left = {change.index == '?' || change.index == 'D' ? L"" : L":", change.path, L"Staged"};
					if (row.side == GitWorkspace::ChangeSide::Staged)
						request.right = {change.index == 'D' ? L"" : L":", change.path, L"Staged"};
					if (row.side != GitWorkspace::ChangeSide::Working)
						request.staging = GitWorkspace::StagingDiff{source.head, change, row.side};
					if (row.side != GitWorkspace::ChangeSide::Staged && change.worktree != 'D' &&
						(change.index != 'D' || row.side == GitWorkspace::ChangeSide::Unstaged))
						request.workingFile = source.root + L"\\" + change.path;
					if (!stagingMode && change.index != '?' && !request.workingFile.empty())
						request.changelist = row.group;
					if (threeVersions && request.staging && !source.head.empty() &&
						change.index != '?' && change.index != 'A' && change.index != 'D' && change.worktree != 'D') {
						request.staging->threeWay = true;
						request.left = {source.head, change.originalPath.empty() ? change.path : change.originalPath, L"HEAD"};
						request.right = {L"", change.path, L"Local"};
						request.workingFile = source.root + L"\\" + change.path;
					}
					std::replace(request.workingFile.begin(), request.workingFile.end(), L'/', L'\\');
					if (focused >= 0 && changeRows[focused].repository == row.repository && changeRows[focused].file == row.file &&
						changeRows[focused].side == row.side && changeRows[focused].group == row.group) selection.index = selection.files.size();
					selection.files.push_back(std::move(request));
				}
			} else if (list == related.window()) {
				auto selected = localSelection();
				const int focused = localTree.fileAt(related.cursor());
				if (selected.size() == 1 && focused >= 0) {
					selected.clear();
					for (size_t i = 0; i < relatedData.files.size(); ++i) selected.push_back(static_cast<int>(i));
				}
				for (int i : selected) {
					const auto& file = relatedData.files[i];
					auto request = GitWorkspace::commitDiff(repository(relatedRoot).snapshot.root, file);
					request.localFirst = localFirst;
					request.left.label = comparisonRef.shortName();
					request.right.label = L"Local";
					if (!file.status.empty() && file.status.front() != L'D') {
						request.workingFile = repository(relatedRoot).snapshot.root + L"\\" + file.path;
						std::replace(request.workingFile.begin(), request.workingFile.end(), L'/', L'\\');
					}
					if (i == focused) selection.index = selection.files.size();
					selection.files.push_back(std::move(request));
				}
			} else if (list == files.window()) {
				const int focused = files.cursor() < 0 ? -1 : fileTree.nodes[fileTree.rows[files.cursor()].node].index;
				for (int i : selectedFiles()) {
					const auto& file = visibleFiles[i];
					if (file.status.empty()) continue;
					if (i == focused) selection.index = selection.files.size();
					selection.files.push_back(GitWorkspace::commitDiff(repository(file.repository).snapshot.root, file));
				}
			}
			return selection;
		}

		void closePreview()
		{
			const bool relayout = previewWindow && !style.showDetails && hwnd;
			preview.reset(); previewWindow = nullptr;
			if (area == Area::Log && style.showDetails && details) ShowWindow(details, SW_SHOWNA);
			if (area == Area::Log && style.showDetails && detailsScroll.window()) ShowWindow(detailsScroll.window(), SW_SHOWNA);
			if (relayout && IsWindow(hwnd)) resize();
		}

		void previewFiles()
		{
			if (!inlinePreview || area != Area::Log) { closePreview(); return; }
			auto selection = diffSelection(files.window());
			if (selection.files.empty()) { closePreview(); return; }
			try {
				if (preview && reuseGitDiffPage(*preview, selection, {})) return;
				closePreview();
				const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
				preview = makeGitDiffPage(std::move(selection), editor, hwnd, instance, {}, {});
				previewWindow = preview->window(editor, hwnd, instance);
				ShowWindow(details, SW_HIDE);
				ShowWindow(detailsScroll.window(), SW_HIDE);
				resize();
				ShowWindow(previewWindow, SW_SHOWNA);
			} catch (const std::exception& error) { status(GitWorkspace::fromUtf8(error.what())); }
		}

		void enableFileActions()
		{
			const bool selected = !selectedFiles().empty();
			EnableWindow(fileDiff.window(), selected);
			EnableWindow(fileSource.window(), selected);
			EnableWindow(expandFiles.window(), !visibleFiles.empty());
			EnableWindow(collapseFiles.window(), !visibleFiles.empty());
		}

		void expandFileTree(bool expand)
		{
			for (auto& node : fileTree.nodes) node.expanded = expand;
			fileTree.rebuild(files);
			enableFileActions();
			previewFiles();
		}

		void updateEditorPreview(HWND list = nullptr)
		{
			if (!list) list = files.window();
			auto selection = diffSelection(list);
			if (selection.files.empty()) return;
			selection.preview = true;
			try { openDiff(std::move(selection), editor, GetDlgCtrlID(list), false); }
			catch (const std::exception& error) { status(GitWorkspace::fromUtf8(error.what())); }
		}

		void showDiff(HWND list, bool threeVersions = false, bool standalone = false)
		{
			if (list == changes.window()) {
				if (shelfShown) { showShelfPatch(); return; }
				const int row = sideTree.fileAt(changes.cursor());
				if (row >= 0 && changedFile(changeRows[row]).conflict) {
					useRoot(changeRows[row].repository);
					resolveConflicts({changedFile(changeRows[row]).path}, GitWorkspace::ConflictAction::Merge);
					return;
				}
			}
			auto selection = diffSelection(list, threeVersions);
			if (selection.files.empty()) return;

			activateContext();
			try {
				selection.preview = !standalone && !threeVersions;
				if (standalone && selection.index < selection.files.size())
					std::rotate(selection.files.begin(), selection.files.begin() + selection.index, selection.files.end());
				if (standalone) selection.index = 0;
				openDiff(std::move(selection), editor, GetDlgCtrlID(list), true);
			} catch (const std::exception& error) {
				status(GitWorkspace::fromUtf8(error.what()));
			}
		}

		bool translate(MSG& message)
		{
			if (message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN) return false;
			const auto stroke = GitWorkspace::KeyStroke::current(message.wParam);
			if (stroke.key == VK_CONTROL || stroke.key == VK_SHIFT || stroke.key == VK_MENU) return false;
			if (!IsWindowEnabled(owner())) return false;
			HWND current = GetFocus();
			if (keymap.hostCommand(stroke)) { activateContext(); return false; }
			if (filterPopup.translate(message)) return true;
			if (jumpKey(current, stroke)) return true;
			if (!stroke.alt && !stroke.control && !stroke.shift && (stroke.key == VK_DOWN || stroke.key == VK_DELETE)) {
				for (size_t i = 0; i < filters.size(); ++i) if (current == filters[i].window()) {
					if (stroke.key == VK_DELETE) clearFilter(i);
					else filterButton(i);
					return true;
				}
			}
			if (branchPicker.translate(message) || commitPopup.translate(message)) return true;
			const bool inPreview = preview && preview->contains(editor, current);
			if (inPreview) {
				if (stroke.key == VK_ESCAPE && !stroke.control && !stroke.alt && !stroke.shift) {
					inlinePreview = false; previewButton.checked = false; previewButton.repaint();
					closePreview(); focus(files.window()); return true;
				}
				if (preview->translate(message)) return true;
			}
			if (menu.visible() && menu.contains(current)) {
				DispatchMessageW(&message);
				return true;
			}
			const bool inCommit = !shelfShown && IsWindowVisible(commitButton.window()) &&
				(current == changes.window() || current == commitMessage || current == commitOptions.window() ||
				 current == commitButton.window() || current == commitPush.window() || current == amendButton.window() ||
				 current == historyButton.window() || current == commitTab.window());
			if (!inPreview && !stroke.alt) {
				if ((stroke.key == VK_RETURN || stroke.key == VK_TAB) && GitWorkspace::composingText(current)) {
					TranslateMessage(&message);
					DispatchMessageW(&message);
					return true;
				}
				if (stroke.key == VK_TAB && !stroke.control) {
					focus(GetNextDlgTabItem(hwnd, current, stroke.shift));
					return true;
				}
				if (current == search && stroke.key == VK_RETURN && !stroke.control && !stroke.shift) {
					applyFilter();
					return true;
				}
				const bool edit = current == details || current == search || current == branchSearch || current == commitMessage;
				const bool navigation = stroke.key >= VK_PRIOR && stroke.key <= VK_DOWN;
				const bool textKey = edit && (navigation || stroke.key == VK_BACK || stroke.key == VK_DELETE ||
					(stroke.control && (stroke.key == 'A' || stroke.key == 'C' || stroke.key == 'X' || stroke.key == 'V' ||
						stroke.key == 'Z' || stroke.key == 'Y' || stroke.key == VK_INSERT)));
				const bool graphKey = current == log.window() && !stroke.control && !stroke.shift &&
					(stroke.key == VK_LEFT || stroke.key == VK_RIGHT);
				const bool listKey = !edit && !graphKey && (navigation || (stroke.key == VK_SPACE && !stroke.control) ||
					(stroke.key == VK_RETURN && !stroke.control && !stroke.shift) ||
					(stroke.control && stroke.key == 'A'));
				if (textKey || listKey) {
					TranslateMessage(&message);
					DispatchMessageW(&message);
					return true;
				}
			}
			std::vector<GitWorkspace::Menu::Item> contextual;
			std::vector<GitCommand> actions;
			const bool changesFocus = current == changes.window();
			const bool list = changesFocus || current == files.window() || current == log.window() || current == branches.window() || current == related.window();
			const bool logContext = area == Area::Log && (current == log.window() || current == files.window() ||
				current == details || current == branches.window() || current == search || current == branchSearch);
			if ((list || logContext) && keymap.startsShortcut(stroke)) {
				if (list) {
					contextual = contextActions(current);
					for (size_t i = 0; i < contextual.size(); ++i) {
						auto children = std::move(contextual[i].children);
						for (auto& child : children) contextual.push_back(std::move(child));
					}
				}
				if (logContext) {
					logShortcutItems(contextual);
					if (!list) contextual.push_back({L"Refresh", true, [this] { refresh(); }, GitCommand::Refresh});
				}
				if (current == branches.window()) {
					for (auto& item : branchSettings()) contextual.push_back(std::move(item));
					if (IsWindowEnabled(newBranch.window())) contextual.push_back({L"New Branch", true, newBranch.action, GitCommand::NewBranch});
					if (IsWindowEnabled(compareBranch.window())) contextual.push_back({L"Compare with Current", true, compareBranch.action, GitCommand::ShowDiff});
				}
				for (const auto& item : contextual) if (item.enabled && item.id != GitCommand::None) actions.emplace_back(item.id);
				if (changesFocus) actions.push_back(GitCommand::GroupFiles);
				if (changesFocus || current == files.window()) {
					actions.push_back(GitCommand::ExpandFiles);
					actions.push_back(GitCommand::CollapseFiles);
				}
				if (current == log.window()) actions.push_back(GitCommand::Copy);
			}
			if (snapshot.operation != GitWorkspace::Operation::None && current != branches.window()) {
				std::vector<GitWorkspace::Menu::Item> active;
				operationActions(active);
				for (const auto& item : active) if (item.enabled && item.id != GitCommand::None) actions.emplace_back(item.id);
			}
			if (!changesFocus && area == Area::Log) actions.push_back(GitCommand::FocusLogFilter);
			if (!otherLog) actions.insert(actions.end(), {GitCommand::Worktrees, GitCommand::NewWorktree, GitCommand::ToggleBranches});
			if (current == log.window() || current == branches.window() || current == files.window())
				actions.insert(actions.end(), {GitCommand::GoToRef, GitCommand::Find});
			if (!snapshot.branch.empty() && snapshot.branch != L"(detached)") actions.push_back(GitCommand::CopyBranchName);
			if (inCommit)
				actions.insert(actions.end(), {GitCommand::SubmitCommit, GitCommand::CommitOptions, GitCommand::CommitAndPush});
			actions.insert(actions.end(), {GitCommand::OpenCommit, GitCommand::Push, GitCommand::UpdateProject,
				GitCommand::Branches, GitCommand::CheckoutRevision, GitCommand::QuickActions, GitCommand::Stash,
				GitCommand::Unstash, GitCommand::Fetch, GitCommand::Pull, GitCommand::Remotes, GitCommand::ResolveConflicts});
			bool consumed = false;
			const auto action = keymap.action(stroke, actions, (message.lParam & (1LL << 30)) != 0, consumed);
			if (action == GitCommand::None) return consumed;
			for (const auto& item : contextual) if (item.enabled && action == item.id) {
				item.action();
				return true;
			}
			if (action == GitCommand::OpenCommit) openCommit();
			else if (action == GitCommand::SubmitCommit) {
				if (IsWindowEnabled(commitButton.window())) performCommit(false);
			}
			else if (action == GitCommand::CommitAndPush) performCommit(true);
			else if (action == GitCommand::CommitOptions) optionsMenu();
			else if (action == GitCommand::Push) pushProject();
			else if (action == GitCommand::UpdateProject) updateProject();
			else if (action == GitCommand::Branches) branchPopup();
			else if (action == GitCommand::CheckoutRevision) checkoutRevision();
			else if (action == GitCommand::ToggleBranches) toggleBranches();
			else if (action == GitCommand::Worktrees) showWorktrees();
			else if (action == GitCommand::NewWorktree) createWorktree(headRef());
			else if (action == GitCommand::QuickActions) quickList();
			else if (action == GitCommand::GroupFiles) groupSideFiles();
			else if (action == GitCommand::ExpandFiles || action == GitCommand::CollapseFiles) {
				if (changesFocus) expandGroups(action == GitCommand::ExpandFiles);
				else expandFileTree(action == GitCommand::ExpandFiles);
			}
			else if (action == GitCommand::Copy) {
				const int index = selectedCommit();
				if (index >= 0 && static_cast<size_t>(index) < commits.size()) copyText(hwnd, commits[index].hash);
			}
			else if (action == GitCommand::FocusLogFilter) focus(search);
			else if (action == GitCommand::GoToRef || action == GitCommand::Find) goToRef();
			else if (action == GitCommand::CopyBranchName) copyText(hwnd, snapshot.branch);
			else {
				for (const auto& item : gitActions()) if (item.enabled && action == item.id) {
					item.action();
					break;
				}
			}
			return consumed;
		}

		std::vector<GitWorkspace::Ref> selectedBranches() const
		{
			std::vector<GitWorkspace::Ref> refs;
			for (int row : branches.selection()) {
				const auto& node = branchTree.nodes[branchTree.rows[row].node];
				if (node.kind != Tree::Kind::Reference) continue;
				if (node.repository != activeRoot || static_cast<size_t>(node.index) >= snapshot.refs.size()) return {};
				refs.push_back(snapshot.refs[node.index]);
			}
			return refs;
		}

		void navigateBranch()
		{
			if (highlightedRefs.size() != 1 || treeSelection.size() > 1) return;
			if (!treeSelection.empty()) useRoot(findRoot(treeSelection.begin()->first));
			const auto hash = refHash(*highlightedRefs.begin());
			if (!hash.empty()) selectHash(GitWorkspace::Commit::key(activeRoot, hash));
		}

		void branchSelection()
		{
			if (updating) return;
			highlightedRefs.clear();
			treeSelection.clear();
			std::set<std::wstring> folders;
			for (int row : branches.selection()) {
				const auto& item = branchTree.nodes[branchTree.rows[row].node];
				if (item.kind == Tree::Kind::Head) highlightedRefs.insert(L"HEAD");
				else if (item.kind == Tree::Kind::Repository) folders.insert(repository(item.repository).snapshot.root);
				else if (item.kind == Tree::Kind::Reference) {
					const auto& source = repository(item.repository).snapshot;
					const auto& ref = source.refs[item.index];
					highlightedRefs.insert(ref.name);
					if (multiple()) treeSelection[source.root].insert(ref.name);
				}
			}
			useContextRoot(branches.window());
			enableBranchActions();
			if (branchClick == BranchClick::Filter && !folders.empty() && highlightedRefs.empty()) {
				if (!branchRoots.empty()) setBranchFilter({}, {}, false);
				showRoots(std::move(folders));
				return;
			}
			if (highlightedRefs.empty()) return;
			if (branchClick == BranchClick::Filter) filterSelectedBranches();
			else if (branchClick == BranchClick::Navigate) navigateBranch();
		}

		void filterSelectedBranches()
		{
			for (const auto& selection : treeSelection) if (!visibleRoot(findRoot(selection.first))) {
				rootFilter.reset();
				filter.paths.clear();
				filterDescriptions[3].clear();
				filters[3].checked = false;
				filters[3].setContent(L"Paths");
				branchRoots.clear();
				break;
			}
			setBranchFilter(highlightedRefs, {}, false, treeSelection);
		}

		void populateBranches()
		{
			const bool previous = std::exchange(updating, true);
			branchTree = {};
			const auto head = branchTree.add(0, L"HEAD (Current Branch)", Tree::Kind::Head);
			const auto local = branchTree.add(0, L"Local", Tree::Kind::Folder);
			const auto remote = branchTree.add(0, L"Remote", Tree::Kind::Folder);
			const auto tags = branchDisplay.tags ? branchTree.add(0, L"Tags", Tree::Kind::Folder, -1, multiple()) : -1;
			std::map<std::pair<int, std::wstring>, int> directories;
			std::vector<int> selected;
			if (highlightedRefs.count(L"HEAD")) selected.push_back(head);
			auto lowercase = [](std::wstring value) {
				for (auto& ch : value) ch = static_cast<wchar_t>(std::towlower(ch));
				return value;
			};
			const auto pattern = lowercase(GitWorkspace::editorText(branchSearch));
			std::vector<size_t> sources;
			for (size_t i = 0; i < repositories.size(); ++i) sources.push_back(i);
			std::sort(sources.begin(), sources.end(), [this](size_t a, size_t b) {
				return repository(a).rootLabel < repository(b).rootLabel;
			});
			for (const size_t source : sources) {
				const auto& state = repository(source);
				const auto& repo = state.snapshot;
				const auto scope = treeSelection.find(repo.root);
				std::map<int, int> parents;
				std::vector<int> order;
				for (size_t i = 0; i < repo.refs.size(); ++i) {
					const auto& ref = repo.refs[i];
					if (ref.tag() && tags < 0) continue;
					if (onlyMine && !state.mine.count(ref.name)) continue;
					if (!pattern.empty() && lowercase(ref.shortName()).find(pattern) == std::wstring::npos) continue;
					order.push_back(static_cast<int>(i));
				}
				const auto favorite = [&](int i) { return state.branchDisplay.favorites.count(repo.refs[i].name) != 0; };
				std::stable_partition(order.begin(), order.end(), favorite);
				for (int i : order) {
					const auto& ref = repo.refs[i];
					int parent = ref.local() ? local : ref.remote() ? remote : tags;
					if (multiple()) {
						auto& group = parents[parent];
						if (!group) {
							group = branchTree.add(parent, state.rootLabel, Tree::Kind::Repository, -1,
								source == activeRoot || parent == remote || !pattern.empty());
							branchTree.nodes[group].repository = source;
						}
						parent = group;
					}
					const auto name = ref.shortName();
					const auto id = branchDisplay.group ? addPath(branchTree, directories, parent, name, Tree::Kind::Reference, i) :
						branchTree.add(parent, name, Tree::Kind::Reference, i);
					auto& branchNode = branchTree.nodes[id];
					branchNode.repository = source;
					const bool current = ref.local() && name == repo.branch;
					branchNode.icon = current ? (favorite(i) ? Icon::CurrentFavorite : Icon::CurrentBranch) :
						favorite(i) ? Icon::Favorite : ref.tag() ? Icon::Tag : Icon::Branch;
					if (!current && !ref.worktree.empty()) branchNode.badge = Icon::Worktree;
					const bool highlight = highlightedRefs.count(ref.name) != 0 &&
						(treeSelection.empty() || (scope != treeSelection.end() && scope->second.count(ref.name)));
					if (highlight) selected.push_back(id);
					if (highlight || !pattern.empty()) for (int node = id; node != 0; node = branchTree.nodes[node].parent)
						branchTree.nodes[node].expanded = true;
				}
			}
			const auto rows = branchTree.rebuild(branches);
			bool extend = false;
			for (int id : selected) {
				branches.select(rows[id], false, extend);
				extend = true;
			}
			updating = previous;
			enableBranchActions();
		}

		void showArea(Area next)
		{
			if (otherLog) return;
			if (area != next) {
				dismissJump();
				cancel(relatedLoading);
				related.setCount(0);
				relatedData = {};
				localTree = {};
				filterPopup.close(false);
			area = next;
				related.twoLines = area == Area::Worktrees;
			}
			logTab.checked = area == Area::Log && !activeLog; logTab.repaint();
			for (const auto& item : extraLogs) {
				item->tab.checked = area == Area::Log && item.get() == activeLog;
				item->tab.repaint();
			}
			worktreesTab.checked = area == Area::Worktrees; worktreesTab.repaint();
			comparisonTab.checked = area == Area::Local; comparisonTab.repaint();
			if (area != Area::Log) loadRelated();
			else if (inlinePreview) previewFiles();
			resize();
			focus(area == Area::Log ? log.window() : related.window());
		}

		void showWorkingDiff(const GitWorkspace::Ref& ref)
		{
			if (otherLog) {
				auto workspace = openWorkspace(editor, folder, {}, {});
				SendMessageW(workspace, showRelatedArea, 0, reinterpret_cast<LPARAM>(&ref));
				return;
			}
			comparisonRef = ref;
			relatedRoot = activeRoot;
			comparisonTab.setContent((L"Changes Between " + ref.shortName() + L" and Current Working Tree").c_str());
			showArea(Area::Local);
		}

		void showWorktrees()
		{
			if (otherLog) {
				auto workspace = openWorkspace(editor, folder, {}, {});
				SendMessageW(workspace, showRelatedArea, 0, 0);
				return;
			}
			worktreesShown = true;
			showArea(Area::Worktrees);
		}

		void loadRelated()
		{
			if (area == Area::Log || snapshot.root.empty()) return;
			if (area == Area::Local) useRoot(relatedRoot);
			else relatedRoot = activeRoot;
			cancel(relatedLoading);
			related.setCount(0);
			relatedData = {};
			localTree = {};
			const bool trees = area == Area::Worktrees;
			relatedStatus = trees ? L"Loading worktrees..." : L"Loading differences...";
			const auto hash = trees ? std::wstring{} : refHash(comparisonRef.name);
			if (!trees && hash.empty()) {
				relatedStatus = L"This branch or tag no longer exists.";
				enableRelatedActions();
				return;
			}
			if (!trees) comparisonRef.hash = hash;
			relatedLoading = start<RelatedData>([root = snapshot.root, trees, hash](const std::atomic_bool& stop) {
				RelatedData data;
				if (trees) data.worktrees = GitWorkspace::readWorktrees(root, stop);
				else data.files = GitWorkspace::compareToWorkingTree(root, hash, stop);
				return data;
			});
			enableRelatedActions();
		}

		void populateLocal()
		{
			const auto selection = localSelection();
			localDisplay = relatedData.files;
			if (localFirst) for (auto& file : localDisplay) {
				if (!file.originalPath.empty()) file.originalPath.swap(file.path);
				if (!file.status.empty() && (file.status.front() == L'A' || file.status.front() == L'D'))
					file.status.front() = file.status.front() == L'A' ? L'D' : L'A';
			}
			if (localGrouping) {
				const auto root = std::filesystem::path(snapshot.root).filename().wstring();
				GitWorkspace::populateTree(localTree, related, localDisplay, root + L"  " + std::to_wstring(localDisplay.size()) +
					(localDisplay.size() == 1 ? L" file" : L" files"));
			} else {
				localTree = {};
				for (size_t i = 0; i < localDisplay.size(); ++i)
					localTree.add(0, localDisplay[i].path, Tree::Kind::File, static_cast<int>(i));
				localTree.rebuild(related);
			}
			const std::set<int> selected(selection.begin(), selection.end());
			std::vector<int> visible;
			for (int row = 0; row < related.size(); ++row) {
				const int file = localTree.fileAt(row);
				if (file < 0) continue;
				if (selected.count(file) || (selected.empty() && visible.empty())) visible.push_back(row);
			}
			if (!visible.empty()) {
				related.restoreSelection(visible, visible.front(), visible.front(), 0);
				updateEditorPreview(related.window());
			}
			enableRelatedActions();
		}

		void pollRelated()
		{
			if (!relatedLoading) return;
			auto state = relatedLoading;
			std::unique_lock<std::mutex> guard(state->mutex, std::try_to_lock);
			if (!guard.owns_lock() || !state->done) return;
			relatedLoading.reset();
			relatedStatus = state->error;
			if (state->error.empty()) {
				relatedData = std::move(state->value);
				if (area == Area::Worktrees) {
					related.setCount(static_cast<int>(relatedData.worktrees.size()));
					for (int row = 0; row < related.size(); ++row)
						if (relatedData.worktrees[row].current) { related.select(row); break; }
				} else {
					populateLocal();
					relatedStatus = relatedData.files.empty() ? L"No differences" :
						std::to_wstring(relatedData.files.size()) + L" changed files";
				}
			}
			enableRelatedActions();
		}

		void drawRelated(HDC dc, int row, RECT rect, COLORREF fg, COLORREF bg)
		{
			if (area == Area::Local) {
				drawTree(localTree, localDisplay, dc, row, rect, fg, bg);
				return;
			}
			const auto& tree = relatedData.worktrees[row];
			const auto branch = tree.bare ? L"Bare" : tree.ref.empty() ? tree.hash.substr(0, 10) : branchName(tree.ref);
			const auto name = std::filesystem::path(tree.path).filename().wstring();
			const auto info = tree.locked ? L"   Locked  " + tree.lockReason : tree.prunable ? L"   Prunable  " + tree.pruneReason :
				tree.main ? std::wstring(L"   Main") : std::wstring{};
			const auto muted = bg == Appearance::selection() ? fg : Appearance::muted();
			const int left = rect.left + scale(24), middle = rect.top + scale(21);
			if (tree.current) drawIcon(dc, {rect.left, rect.top, left, middle}, Icon::Check);
			Appearance::label(dc, {left, rect.top, rect.right, middle}, name + info, fg);
			const int split = left + (rect.right - left) / 3;
			drawIcon(dc, {left, middle, left + scale(16), rect.bottom}, Icon::Branch);
			Appearance::label(dc, {left + scale(20), middle, split - scale(4), rect.bottom}, branch, fg);
			Appearance::label(dc, {split, middle, rect.right - scale(5), rect.bottom}, tree.path, muted);
		}

		void worktreeAction(const std::wstring& verb, const std::vector<GitWorkspace::Worktree>& trees)
		{
			using namespace GitWorkspace;
			const bool remove = verb == L"remove", prune = verb == L"prune";
			const std::wstring title = remove ? L"Remove Worktrees" : prune ? L"Prune Worktrees" :
				verb == L"lock" ? L"Lock Worktrees" : L"Unlock Worktrees";
			try {
				if (remove || prune) {
					std::wstring message = remove ? L"Remove the selected worktrees and their files?" :
						L"Remove Git records for missing worktrees?";
					for (const auto& tree : trees) {
						if (remove) checkSaved({}, true, tree.path);
						message += L"\n" + tree.path;
					}
					if (!confirm(owner(), title, message, remove ? L"Remove" : L"Prune")) return;
				}
				gitOperation(title, [root = snapshot.root, trees, verb, prune](const std::atomic_bool& stop) {
					const auto fresh = readWorktrees(root, stop);
					for (const auto& tree : trees) {
						const auto item = std::find_if(fresh.begin(), fresh.end(), [&](const auto& candidate) { return candidate.path == tree.path; });
						if (item == fresh.end() || item->current || item->main || item->hash != tree.hash ||
							item->ref != tree.ref || item->locked != tree.locked || item->prunable != tree.prunable)
							throw std::runtime_error("A worktree changed. Refresh before retrying.");
					}
					if (prune) {
						if (static_cast<size_t>(std::count_if(fresh.begin(), fresh.end(), [](const auto& tree) { return tree.prunable; })) != trees.size())
							throw std::runtime_error("The list of missing worktrees changed.");
						return gitCommand(root, {L"worktree", L"prune", L"--verbose"}, stop);
					}
					std::string result;
					for (const auto& tree : trees) result += gitCommand(root, {L"worktree", verb, L"--", tree.path}, stop);
					return result;
				}, false, false);
			} catch (const std::exception& error) { issue(title.c_str(), error); }
		}

		std::vector<int> localSelection() const
		{
			std::vector<bool> seen(relatedData.files.size());
			std::vector<int> indices;
			for (int row : related.selection()) localTree.addFiles(localTree.rows[row].node, seen, indices);
			return indices;
		}

		void getFromBranch()
		{
			using namespace GitWorkspace;
			try {
				std::set<std::wstring> filesToReplace;
				for (const auto index : localSelection()) {
					const auto& file = relatedData.files[index];
					filesToReplace.insert(file.path);
					if (!file.originalPath.empty()) filesToReplace.insert(file.originalPath);
				}
				if (filesToReplace.empty()) return;
				const std::vector<std::wstring> paths(filesToReplace.begin(), filesToReplace.end());
				checkSaved(paths);
				const auto title = L"Get from Branch '" + comparisonRef.shortName() + L"'";
				auto message = std::wstring(L"Replace the working files and staged versions with the versions from this branch? Files missing from the branch will be removed.");
				for (const auto& path : paths) message += L"\n" + path;
				if (!confirm(owner(), title, message, L"Get")) return;
				gitOperation(title, [root = snapshot.root, ref = comparisonRef, paths](const std::atomic_bool& stop) {
					if (resolveCommit(root, ref.name, stop) != ref.hash)
						throw std::runtime_error("The reference changed. Review the comparison again.");
					restoreFromBranch(root, ref.hash, paths, stop);
					return std::string{};
				}, false, false);
			} catch (const std::exception& error) { issue(L"Get from Branch", error); }
		}

		std::vector<GitWorkspace::Menu::Item> relatedMenu()
		{
			using namespace GitWorkspace;
			if (area == Area::Worktrees) {
				std::vector<Worktree> chosen, missing;
				for (int row : related.selection()) chosen.push_back(relatedData.worktrees[row]);
				for (const auto& tree : relatedData.worktrees) if (tree.prunable) missing.push_back(tree);
				const bool canOpen = chosen.size() == 1 && !chosen.front().current && !chosen.front().bare && !chosen.front().prunable;
				const bool editable = !chosen.empty() && std::none_of(chosen.begin(), chosen.end(),
					[](const auto& tree) { return tree.main || tree.current; });
				const bool locked = !chosen.empty() && chosen.front().locked;
				const bool same = editable && std::all_of(chosen.begin(), chosen.end(), [&](const auto& tree) { return tree.locked == locked; });
				return {
					{L"New Worktree...", !snapshot.head.empty(), [this] { createWorktree(headRef()); }, GitCommand::NewWorktree},
					{L"Open Worktree", canOpen, [this, chosen] { openWorkspace(editor, chosen.front().path, {}, {}); }, GitCommand::OpenWorktree},
					{Caption(locked ? Icon::Unlock : Icon::Lock, locked ? L"Unlock" : L"Lock"), same, [this, chosen, locked] { worktreeAction(locked ? L"unlock" : L"lock", chosen); }, GitCommand::LockWorktree},
					{L"Remove...", editable && same && !locked, [this, chosen] { worktreeAction(L"remove", chosen); }, GitCommand::RemoveWorktree},
					{L"Prune...", !missing.empty(), [this, missing] { worktreeAction(L"prune", missing); }, GitCommand::PruneWorktrees},
					{L"Refresh", true, [this] { refresh(); }, GitCommand::RefreshWorktrees}
				};
			}
			const bool selected = !localSelection().empty();
			const auto expand = [this](bool open) {
				for (auto& node : localTree.nodes) node.expanded = open;
				localTree.rebuild(related);
				enableRelatedActions();
			};
			return {
				{L"Show Diff", selected, [this] { showDiff(related.window()); }, GitCommand::ShowDiff},
				{L"Jump to Source", selected, [this] { editSource(related.window()); }, GitCommand::EditSource},
				{L"Get from Branch...", selected, [this] { getFromBranch(); }, GitCommand::RestoreVersion},
				{L"Expand All", !relatedData.files.empty(), [expand] { expand(true); }, GitCommand::ExpandFiles},
				{L"Collapse All", !relatedData.files.empty(), [expand] { expand(false); }, GitCommand::CollapseFiles},
				{L"Group by Directory", true, [this] { localGrouping = !localGrouping; populateLocal(); enableRelatedActions(); }},
				{L"Refresh", true, [this] { refresh(); }, GitCommand::Refresh}
			};
		}

		void enableRelatedActions()
		{
			if (area == Area::Log) return;
			relatedActions = relatedMenu();
			const Icon trees[]{Icon::Add, Icon::BranchOpen, relatedActions[2].leading, Icon::Remove, Icon::Prune, Icon::Refresh};
			const Icon local[]{Icon::Diff, Icon::Edit, Icon::Update, Icon::ExpandAll, Icon::CollapseAll, Icon::Group, Icon::Refresh};
			for (size_t i = 0; i < relatedActions.size(); ++i) {
				auto& button = relatedTools[i];
				button.checked = area == Area::Local && i == 5 && localGrouping;
				button.setContent(area == Area::Local ? local[i] : trees[i]);
				SetWindowTextW(button.window(), relatedActions[i].label.c_str());
				EnableWindow(button.window(), relatedActions[i].enabled);
			}
			InvalidateRect(hwnd, &relatedCaption, FALSE);
		}

		void invokeRelated(size_t index)
		{
			if (index >= relatedActions.size() || !relatedActions[index].enabled) return;
			useRoot(relatedRoot);
			auto invoke = relatedActions[index].action;
			try { invoke(); }
			catch (const std::exception& error) { issue(L"Git", error); }
		}

		void useBranchDisplay(const WorkspaceRead& data)
		{
			recent = data.recent;
			displayError = data.displayError;
			if (displayError.empty()) branchDisplay = data.display;
		}

		void applyProject(ProjectRead data)
		{
			using namespace GitWorkspace;
			menu.close();
			filterPopup.close(false);
			branchPicker.close(false);
			const auto current = snapshot.root;
			std::vector<RepositoryState> next;
			std::wstring review;
			size_t selected = 0;
			for (auto& loaded : data.roots) {
				auto& state = next.emplace_back();
				const auto& path = loaded.snapshot.root;
				if (current == path) selected = next.size() - 1;
				const auto prev = findRoot(path);
				if (prev != SIZE_MAX) {
					auto& before = repository(prev);
					state.savedChanges = std::move(before.savedChanges);
					state.ownedRebase = before.ownedRebase;
				}
				state.rootLabel = std::filesystem::path(path).filename().wstring();
				if (!loaded.review.empty()) review += path + L"\n" + loaded.review + L"\n";
				state.snapshot = std::move(loaded.snapshot);
				state.changelists = std::move(loaded.lists);
				state.mine = std::move(loaded.mine);
				state.recent = std::move(loaded.recent);
				state.displayError = std::move(loaded.displayError);
				state.branchDisplay = std::move(loaded.display);
			}
			std::map<std::wstring, int> labels;
			for (const auto& state : next) ++labels[state.rootLabel];
			for (auto& state : next) if (labels[state.rootLabel] > 1) state.rootLabel = state.snapshot.root;
			const bool structureChanged = project.paths != data.mapping.paths;
			project = std::move(data.mapping);
			repositories = std::move(next);
			activeRoot = selected;
			static_cast<RepositoryState&>(*this) = std::move(repositories[activeRoot]);
			if (structureChanged) {
				primaryLog.resetProject();
				for (auto& item : extraLogs) item->saved.resetProject();
				cancel(shelfLoading);
				shelves.clear();
				expandedChanges.clear();
				if (area != Area::Log) clearDetails();
				comparisonRef = {};
				relatedRoot = activeRoot;
				rootFilter.reset(); branchRoots.clear(); treeSelection.clear();
				filter.paths.clear(); selectedRefs.clear(); highlightedRefs.clear(); excludeRef.clear();
				filters[0].checked = filters[3].checked = false;
				filters[0].setContent(L"Branch"); filters[3].setContent(L"Paths");
				filterDescriptions[3].clear();
				recentFilters[0].clear(); recentFilters[3].clear();
				if (multiple()) style.showHash = true;
				if (area != Area::Log) showArea(Area::Log);
			}
			std::optional<ChangesPosition> position;
			if (!structureChanged && !otherLog && !shelfShown) position.emplace(sideTree, changes);
			++listGeneration;
			applyRepository(std::move(snapshot));
			if (position) {
				position->restore(sideTree, changes);
				enableChangeActions();
			}
			if (otherLog) {
				otherLog->branchDisplay = branchDisplay;
				otherLog->recent = recent;
				otherLog->displayError = displayError;
				otherLog->applyRepository(snapshot);
			}
			if (!review.empty()) GitWorkspace::showDetails(owner(), L"Review Changelists",
				L"Some changed lines no longer match a single changelist. Review these files before committing.", review);
		}

		void applyRepository(GitWorkspace::Snapshot next)
		{
			pauseWatching();
			branchPicker.close(false);
			filterPopup.close(false);
			updating = true;
			changes.setCount(0);
			log.setCount(0);
			clearDetails();
			commits.clear();
			snapshot = std::move(next);
			style.labels.clear();
			for (size_t i = 0; i < repositories.size(); ++i) style.addReferences(repository(i).snapshot, i);
			historySources.clear();
			if (!otherLog) {
				if (!activeLog && selectedRefs.empty()) logTab.setContent(multiple() ? L"Log" : (L"Log: " + snapshot.branch).c_str());
				showCurrentRoot();
				populateChanges();
				if (shelfShown) loadShelf();
				populateBranches();
				loadRelated();
			}
			updating = false;
			if (initialContentPending && !otherLog) ready();
			loadHistory(true);
			if (!otherLog || !historyLoading) initialContentPending = false;
		}

		bool activeWorkspace() const
		{
			if (lowerLog || !IsWindowVisible(hwnd)) return false;
			const HWND host = owner();
			if (GetActiveWindow() != host || IsIconic(host) || !IsWindowEnabled(host)) return false;
			// Both panes can be visible in a split window. Only the current page
			// in the focused view should initiate background reads.
			return GitWorkspace::editorApi().isActivePage(editor, hwnd);
		}

		void pauseWatching()
		{
			cancel(workingRead);
			watches.clear();
			nextCheck = 0;
		}

		bool interacting() const
		{
			return menu.visible() || branchPicker.visible() || filterPopup.visible() ||
				commitPopup.visible() || GetCapture() != nullptr;
		}

		void applyWorkingRead(std::vector<GitWorkspace::WorkingRead> results)
		{
			using namespace GitWorkspace;
			if (readGeneration != listGeneration) {
				// A checkbox or a changelist changed while the worker owned its copy.
				// Re-read from the current selection instead of applying stale choices.
				for (const auto& item : results) {
					const auto index = findRoot(item.before.root);
					if (index < watches.size()) watches[index].reset();
				}
				return;
			}
			for (const auto& item : results)
				if (item.reload) { refresh(); return; }

			bool rebuild = false, relatedChanged = false;
			std::wstring reviews, error;
			for (auto& item : results) {
				const auto index = findRoot(item.before.root);
				if (index == SIZE_MAX) continue;
				if (item.initialWatch) watches[index] = std::move(item.initialWatch);
				if (!item.error.empty()) {
					error = item.before.root + L": " + item.error;
					continue;
				}
				if (!watches[index] || !watches[index]->available())
					error = L"Directory notifications unavailable: " + item.before.root;
				if (!item.changed) continue;
				auto& state = repository(index);
				state.snapshot.changes = std::move(item.before.changes);
				state.changelists = std::move(item.lists);
				rebuild = true;
				if (index == relatedRoot) relatedChanged = true;
				if (!item.review.empty()) reviews += item.before.root + L"\n" + item.review + L"\n";
			}
			if (rebuild) {
				++listGeneration;
				if (!shelfShown) {
					const ChangesPosition position(sideTree, changes);
					populateChanges();
					position.restore(sideTree, changes);
					enableChangeActions();
				}
				if (area == Area::Local && relatedChanged) loadRelated();
			}
			if (!error.empty()) status(error);
			if (!reviews.empty()) showDetails(owner(), L"Review Changelists",
				L"Some changed lines no longer match a single changelist. Review these files before committing.", reviews);
		}

		void pollWorkingTree()
		{
			using namespace GitWorkspace;
			if (loading || snapshot.root.empty() || interacting()) return;
			if (workingRead) {
				auto result = workingRead;
				std::unique_lock<std::mutex> lock(result->mutex, std::try_to_lock);
				if (!lock.owns_lock() || !result->done) return;
				workingRead.reset();
				lock.unlock();
				if (!result->error.empty()) { status(result->error); return; }
				applyWorkingRead(std::move(result->value));
				return;
			}
			const auto now = GetTickCount64();
			if (now < nextCheck) return;
			nextCheck = now + 3000;
			watches.resize(repositories.size());
			std::vector<WorkingRead> batch;
			for (size_t i = 0; i < watches.size(); ++i) {
				const auto& state = repository(i);
				const auto& source = state.snapshot;
				auto& watch = watches[i];
				const bool metadata = !watch || watch->takeMetadata();
				const bool work = !watch || watch->work.take();
				if (!metadata && !work && !savedRoots.count(source.root)) continue;
				auto& item = batch.emplace_back();
				item.before.root = source.root;
				item.before.gitDirectory = source.gitDirectory;
				item.before.commonDirectory = source.commonDirectory;
				item.before.head = source.head;
				item.before.branch = source.branch;
				item.before.operation = source.operation;
				item.before.mergeHead = source.mergeHead;
				item.before.resolved = source.resolved;
				item.before.changes = source.changes;
				item.checkRefs = metadata;
				if (item.checkRefs) item.before.refs = source.refs;
				item.lists = state.changelists;
				item.activate = !watch;
			}
			if (batch.empty()) return;
			readGeneration = listGeneration;
			checkingSaved = !savedRoots.empty();
			savedRoots.clear();
			workingRead = start<std::vector<WorkingRead>>([items = std::move(batch)](const std::atomic_bool& stop) mutable {
				for (auto& item : items) {
					if (stop) break;
					try { item.read(stop); }
					catch (const std::exception& e) { item.error = fromUtf8(e.what()); }
					if (item.reload) break;
				}
				return std::move(items);
			});
		}

		void poll()
		{
			const bool active = activeWorkspace();
			if (!active && (workingRead || !watches.empty())) pauseWatching();
			if (!IsWindowEnabled(owner())) return;
			// Command handlers use the selected rows and active repository. Let
			// workers finish, but publish their results after the menu closes.
			if (menu.visible() && !menu.showingOptions()) return;
			if (active) pollWorkingTree();
			pollRelated();
			if (loading) {
				auto state = loading;
				std::unique_lock<std::mutex> guard(state->mutex, std::try_to_lock);
				if (guard.owns_lock() && state->done) {
					loading.reset();
					if (!state->error.empty()) {
						status(state->error);
						initialContentPending = false;
						if (otherLog) otherLog->initialContentPending = false;
						return;
					}
					if (state->value.generation != listGeneration) { refresh(); return; }
					guard.unlock();
					applyProject(std::move(state->value));
				}
			}
			if (historyLoading) {
				auto state = historyLoading;
				std::unique_lock<std::mutex> guard(state->mutex, std::try_to_lock);
				if (guard.owns_lock() && state->done) {
					historyLoading.reset();
					if (!state->error.empty()) {
						historyFailed = true;
						status(state->error);
						initialContentPending = false;
						return;
					}
					updating = true;
					std::wstring selection;
					int selected = selectedCommit();
					if (selected >= 0 && static_cast<size_t>(selected) < commits.size()) selection = commits[selected].key();
					historySources = std::move(state->value.sources);
					if (replaceHistory) {
						log.setCount(0); clearDetails();
						commits.clear();
						currentAuthor = std::any_of(historySources.begin(), historySources.end(), [](const auto& source) {
							return source.highlights && !source.highlights->myEmail.empty();
						});
					}
					auto append = [&] {
						commits.append(state->value.page, historySources);
						return true;
					};
					if (!replaceHistory && commits.folding()) projectLog(append);
					else { append(); log.setCount(static_cast<int>(commits.size()), true); }
					historyMore = state->value.page.more;
					updating = false; resize(); ready();
					initialContentPending = false;
					if (!pendingNavigation.empty()) { auto target = pendingNavigation; selectHash(target); }
					else if (replaceHistory && !selection.empty()) {
						for (size_t i = 0; i < commits.size(); ++i) if (commits[i].key() == selection) { selectHash(selection); break; }
					}
				}
			}
			if (detailLoading) {
				auto state = detailLoading;
				std::unique_lock<std::mutex> guard(state->mutex, std::try_to_lock);
				if (guard.owns_lock() && state->done) {
					detailLoading.reset();
					if (state->error.empty()) {
						commitDetails = std::move(state->value);
						populateFiles();
						const int index = selectedCommit();
						if (index >= 0 && log.selection().size() == 1) displayDetails(commits[index]);
						else setDetails(std::to_wstring(log.selection().size()) + L" commits selected");
						if (pendingMessage) {
							const bool compact = *pendingMessage;
							pendingMessage.reset();
							showMessage(compact);
						}
					} else setDetails(state->error);
				}
			}
			if (shelfLoading) {
				auto state = shelfLoading;
				std::unique_lock<std::mutex> lock(state->mutex, std::try_to_lock);
				if (lock.owns_lock() && state->done) {
					shelfLoading.reset();
					if (!state->error.empty()) status(state->error);
					else {
						shelves = std::move(state->value);
						if (shelfShown) populateShelfRows();
					}
				}
			}
			if (area == Area::Log && !loading && !historyLoading && historyMore && !historyFailed && IsWindowVisible(hwnd) &&
				log.first() + log.page() >= static_cast<int>(commits.size()) - 1)
				loadHistory(false);
		}

		void populateFiles()
		{
			fileTree = {};
			visibleFiles = commitDetails.combinedFiles;
			if (showParents && commitDetails.parents.size() > 1)
				visibleFiles.insert(visibleFiles.end(), commitDetails.files.begin(), commitDetails.files.end());
			if (affectedOnly && !filter.paths.empty()) {
				const auto matches = [this](const std::wstring& path) {
					return std::any_of(filter.paths.begin(), filter.paths.end(), [&](const auto& prefix) {
						return prefix == L"." || path == prefix || (path.size() > prefix.size() && path[prefix.size()] == L'/' &&
							path.compare(0, prefix.size(), prefix) == 0);
					});
				};
				visibleFiles.erase(std::remove_if(visibleFiles.begin(), visibleFiles.end(), [&](const auto& file) {
					const auto basePath = multiple() ? repository(file.repository).snapshot.root + L"/" : std::wstring{};
					return !matches(basePath + file.path) && (file.originalPath.empty() || !matches(basePath + file.originalPath));
				}), visibleFiles.end());
			}
			std::map<std::pair<int, std::wstring>, int> directories;
			std::map<std::wstring, int> parents;
			std::map<size_t, int> roots;
			const bool mixed = std::any_of(visibleFiles.begin(), visibleFiles.end(), [&](const auto& file) {
				return file.repository != visibleFiles.front().repository;
			});
			for (size_t i = 0; i < visibleFiles.size(); ++i) {
				const auto& file = visibleFiles[i];
				int parent = 0;
				if (mixed) {
					auto& group = roots[file.repository];
					if (!group) {
						group = fileTree.add(0, repository(file.repository).rootLabel, Tree::Kind::Repository);
						fileTree.nodes[group].repository = file.repository;
					}
					parent = group;
				}
				if (!file.parent.empty() && showParents && commitDetails.parents.size() > 1 && !file.combined) {
					const auto position = parents.emplace(file.parent, 0);
					if (position.second) position.first->second = fileTree.add(parent, L"Changes to " + file.parent.substr(0, 8), Tree::Kind::Folder);
					parent = position.first->second;
				}
				if (folderGrouping) addPath(fileTree, directories, parent, file.path, Tree::Kind::File, static_cast<int>(i));
				else fileTree.add(parent, file.path, Tree::Kind::File, static_cast<int>(i));
			}
			fileTree.sortFiles();
			fileTree.rebuild(files);
			enableFileActions();
			previewFiles();
		}

		void drawLog(HDC dc, int row, RECT rect, COLORREF fg, COLORREF bg)
		{
			const auto& commit = commits[row];
			const auto& state = repository(commit.repository).snapshot;
			const bool selected = log.selected(row);
			const bool onlyCurrent = selectedRefs.size() == 1 && (*selectedRefs.begin() == L"HEAD" ||
				*selectedRefs.begin() == L"refs/heads/" + state.branch);
			if (!selected && style.highlightCurrent && !onlyCurrent && commit.onCurrentBranch && state.branch != L"(detached)") {
				bg = Appearance::blend(bg, Appearance::changeColor(L'M'), NppDarkMode::isEnabled() ? 13 : 9);
				Appearance::fill(dc, rect, bg);
			}
			const GitWorkspace::GraphCell graph(commits, row, rect, style.longEdges);
			RECT subject = rect;
			subject.left = graph.right();
			graph.draw(dc, graphHover);
			if (multiple()) {
				GitWorkspace::repositoryMark(dc, subject, commit.repository);
				subject.left += scale(19);
			}
			style.drawText(dc, commit, subject, fg, bg, selected, historySources[commit.repository].highlights.get());
		}

		std::vector<ChangeRow> chosenRows() const
		{
			std::vector<ChangeRow> result;
			if (!shelfShown) for (int index : sideTree.filesUnder(changes.selection(), changeRows.size()))
				result.push_back(changeRows[index]);
			return result;
		}

		const GitWorkspace::Change& changedFile(const ChangeRow& row) const
		{
			return repository(row.repository).snapshot.changes.at(row.file);
		}

		GitWorkspace::Changelists::Key changeKey(const ChangeRow& row) const
		{
			return {row.side, changedFile(row).path, row.group};
		}

		static bool oneRepository(const std::vector<ChangeRow>& rows)
		{
			return !rows.empty() && std::all_of(rows.begin(), rows.end(), [&](const auto& row) {
				return row.repository == rows.front().repository;
			});
		}

		std::map<std::wstring, std::vector<ChangeRow>> groupedChanges(size_t source = SIZE_MAX) const
		{
			using GitWorkspace::ChangeSide;
			if (source == SIZE_MAX) source = activeRoot;
			const auto& state = repository(source);
			std::map<std::wstring, std::vector<ChangeRow>> groups;
			if (!stagingMode) for (const auto& name : state.changelists.names) groups.try_emplace(name);
			auto add = [&](int file, ChangeSide side, const std::wstring& title) {
				groups[title].push_back({file, side, title, source});
			};
			for (size_t i = 0; i < state.snapshot.changes.size(); ++i) {
				const auto& item = state.snapshot.changes[i];
				const auto file = static_cast<int>(i);
				if (item.conflict) {
					add(file, ChangeSide::Working, L"Merge Conflicts");
				} else if (item.index == '?') {
					add(file, stagingMode ? ChangeSide::Unstaged : ChangeSide::Working, L"Unversioned Files");
				} else if (stagingMode) {
					if (item.index != '.') add(file, ChangeSide::Staged, L"Staged");
					if (item.worktree != '.') add(file, ChangeSide::Unstaged, L"Unstaged");
				} else {
					const auto found = state.changelists.fragments.find(item.path);
					if (found == state.changelists.fragments.end()) add(file, ChangeSide::Working, state.changelists.group(item));
					else for (const auto& group : found->second.groups) add(file, ChangeSide::Working, group.first);
				}
			}
			return groups;
		}

		std::map<std::wstring, std::vector<ChangeRow>> combinedChanges() const
		{
			auto groups = groupedChanges(0);
			for (size_t i = 1; i < repositories.size(); ++i) for (auto& group : groupedChanges(i)) {
				auto& rows = groups[group.first];
				rows.insert(rows.end(), group.second.begin(), group.second.end());
			}
			return groups;
		}

		void enableChangeActions()
		{
			const auto selected = chosenRows();
			const bool canEdit = oneRepository(selected) && std::none_of(selected.begin(), selected.end(),
				[this](const ChangeRow& row) { return changedFile(row).conflict; });
			EnableWindow(rollbackButton.window(), canEdit);
			EnableWindow(showChangesDiff.window(), !selected.empty());
			EnableWindow(shelveButton.window(), stagingMode ? (selected.empty() || oneRepository(selected)) && !snapshot.head.empty() && !snapshot.changes.empty() &&
				std::none_of(snapshot.changes.begin(), snapshot.changes.end(), [](const auto& file) { return file.conflict; }) :
				canEdit && std::none_of(selected.begin(), selected.end(), [this](const auto& row) { return changedFile(row).index == '?'; }));
			EnableWindow(amendButton.window(), amend || !snapshot.head.empty());
			EnableWindow(historyButton.window(), !messageHistory.empty());
			amendButton.checked = amend.has_value();
			amendButton.repaint();
		}

		bool groupByDirectory() const { return shelfShown ? shelfGrouping : changeGrouping; }

		void addSideFile(int root, std::map<std::pair<int, std::wstring>, int>& directories, GitWorkspace::CommitFile file)
		{
			const int index = static_cast<int>(sideFiles.size());
			if (groupByDirectory()) addPath(sideTree, directories, root, file.path, Tree::Kind::File, index);
			else sideTree.add(root, file.path, Tree::Kind::File, index);
			sideFiles.push_back(std::move(file));
		}

		void finishSideTree()
		{
			if (groupByDirectory()) sideTree.sortFiles(false);
			sideTree.rebuild(changes);
			groupChanges.checked = groupByDirectory();
			groupChanges.repaint();
			enableChangeActions();
		}

		void groupSideFiles()
		{
			const auto selected = sideTree.filesUnder(changes.selection(), sideFiles.size());
			const auto current = sideTree.fileAt(changes.cursor());
			auto& grouping = shelfShown ? shelfGrouping : changeGrouping;
			grouping = !grouping;
			populateChanges();
			std::vector<bool> wanted(sideFiles.size());
			for (int i : selected) if (static_cast<size_t>(i) < wanted.size()) wanted[i] = true;
			std::vector<int> restored;
			int cursor = -1;
			for (int row = 0; row < changes.size(); ++row) {
				const auto index = sideTree.fileAt(row);
				if (index < 0 || !wanted[index]) continue;
				if (current == index) cursor = row;
				restored.push_back(row);
			}
			if (cursor < 0 && !restored.empty()) cursor = restored.front();
			changes.restoreSelection(restored, cursor, cursor, 0);
			enableChangeActions();
		}

		void expandGroups(bool expand)
		{
			auto& folded = shelfShown ? foldedShelves : collapsedGroups;
			folded.clear();
			if (!expand) for (int root : sideTree.nodes.front().children) folded.insert(sideTree.nodes[root].name);
			if (!shelfShown) expandedChanges.clear();
			for (auto& node : sideTree.nodes) {
				node.expanded = expand;
				if (expand && node.kind == Tree::Kind::Repository)
					expandedChanges.emplace(sideTree.nodes[node.parent].name, repository(node.repository).snapshot.root);
			}
			sideTree.rebuild(changes);
			enableChangeActions();
		}


		int sideCheckState(int row) const
		{
			if (shelfShown || stagingMode) return -1;
			const int id = sideTree.rows[row].node;
			const auto& node = sideTree.nodes[id];
			const size_t total = node.kind == Tree::Kind::File ? 1 : node.fileCount;
			if (!total) return -1;
			size_t included = 0;
			bool partial = false, conflict = false;
			sideTree.visitFiles(id, [&](int index) {
				const auto& item = changeRows[index];
				const auto& file = changedFile(item);
				const auto& lists = repository(item.repository).changelists;
				if (file.conflict) { conflict = true; return; }
				const auto key = changeKey(item);
				if (!lists.includes(key, file)) return;
				++included;
				if (lists.checkedLines.count(key) ||
					(node.kind == Tree::Kind::File && lists.fragments.count(file.path))) partial = true;
			});
			if (conflict) return -1;
			return !included ? 0 : included == total && !partial ? 2 : 1;
		}

		bool discloseSide(int row, int keyOrX, bool keyboard)
		{
			if (!changes.valid(row) || sideTree.nodeAt(row) < 0) return false;
			const auto entry = sideTree.rows[row];
			const bool before = sideTree.nodes[entry.node].expanded;
			if (!sideTree.disclosure(changes, row, keyOrX, keyboard)) return false;
			const auto& target = sideTree.nodes[entry.node];
			if (target.kind == Tree::Kind::Repository && target.expanded != before) {
				auto key = std::make_pair(sideTree.nodes[target.parent].name, repository(target.repository).snapshot.root);
				if (target.expanded) expandedChanges.insert(std::move(key));
				else expandedChanges.erase(key);
			}
			if (!entry.depth && sideTree.nodeAt(row) == entry.node) {
				const auto& node = sideTree.nodes[entry.node];
				if (node.expanded != before) {
					auto& folded = shelfShown ? foldedShelves : collapsedGroups;
					if (node.expanded) folded.erase(node.name);
					else folded.insert(node.name);
				}
			}
			enableChangeActions();
			return true;
		}

		void openSideRow(int row)
		{
			const auto& node = sideTree.nodes[sideTree.rows[row].node];
			if (node.kind == Tree::Kind::File) {
				if (shelfShown) showShelfPatch();
				else showDiff(changes.window());
			} else if (!shelfShown && node.parent == 0 && node.name == L"Merge Conflicts") resolveConflicts();
			else if (!node.children.empty()) discloseSide(row, node.expanded ? VK_LEFT : VK_RIGHT, true);
		}

		void populateChanges()
		{
			if (shelfShown) { populateShelfRows(); return; }
			using namespace GitWorkspace;
			const auto groups = combinedChanges();
			sideTree = {};
			sideFiles.clear();
			changeRows.clear();
			std::map<std::pair<int, std::wstring>, int> directories;
			auto order = stagingMode ? std::vector<std::wstring>{L"Staged", L"Unstaged"} : changelists.names;
			if (!stagingMode) for (size_t i = 0; i < repositories.size(); ++i)
				for (const auto& name : repository(i).changelists.names)
					if (std::find(order.begin(), order.end(), name) == order.end()) order.push_back(name);
			order.insert(order.begin(), L"Merge Conflicts");
			order.push_back(L"Unversioned Files");
			for (const auto& name : order) {
				const auto found = groups.find(name);
				if (found == groups.end()) continue;
				const int root = sideTree.add(0, name, Tree::Kind::Folder, -1, !collapsedGroups.count(name));
				int parent = root;
				size_t previous = SIZE_MAX;
				for (const auto& row : found->second) {
					if (multiple() && previous != row.repository) {
						previous = row.repository;
						const auto& state = repository(previous);
						parent = sideTree.add(root, state.rootLabel, Tree::Kind::Repository, -1,
							expandedChanges.count({name, state.snapshot.root}) != 0);
						sideTree.nodes[parent].repository = previous;
					}
					const auto& file = changedFile(row);
					const auto status = file.conflict ? 'U' : row.side == ChangeSide::Staged || file.worktree == '.' ? file.index : file.worktree;
					addSideFile(parent, directories, {std::wstring(1, static_cast<wchar_t>(status)), file.path,
						row.side == ChangeSide::Unstaged ? std::wstring{} : file.originalPath});
					changeRows.push_back(row);
				}
			}
			finishSideTree();
		}

		void drawRepository(const Tree& tree, HDC dc, int row, RECT rect, COLORREF fg, bool withCheck, bool withBranch)
		{
			using namespace GitWorkspace;
			const auto entry = tree.rows[row];
			const auto& node = tree.nodes[entry.node];
			const TreeLayout layout(entry.depth, withCheck, rect.left);
			if (!node.children.empty()) chevron(dc, layout.arrow, (rect.top + rect.bottom) / 2, node.expanded);
			rect.left = layout.content + scale(2);
			repositoryMark(dc, rect, node.repository);
			rect.left += scale(17);
			rect.right -= scale(4);
			treeLabel(dc, rect, node.name, fg, node.fileCount);
			if (!withBranch) return;
			auto title = node.name;
			if (node.fileCount) title += L" " + std::to_wstring(node.fileCount) + (node.fileCount == 1 ? L" file" : L" files");
			SIZE extent{};
			GetTextExtentPoint32W(dc, title.c_str(), static_cast<int>(title.size()), &extent);
			rect.left += extent.cx + scale(12);
			if (rect.left >= rect.right) return;
			const auto& repo = repository(node.repository).snapshot;
			auto branch = repo.branch;
			if (branch == L"(detached)") {
				branch = repo.head.substr(0, 8);
				for (const auto& ref : repo.refs) if (ref.tag() && ref.hash == repo.head) { branch = ref.shortName(); break; }
			}
			Appearance::label(dc, rect, branch, RGB(118, 124, 134));
		}

		void drawChange(HDC dc, int row, RECT rect, COLORREF fg, COLORREF bg)
		{
			using namespace GitWorkspace;
			const auto entry = sideTree.rows[row];
			const auto& node = sideTree.nodes[entry.node];
			const int state = sideCheckState(row);
			const TreeLayout layout(entry.depth, state >= 0, rect.left);
			const int middle = (rect.top + rect.bottom) / 2;
			if (state >= 0) drawCheckBox(dc, layout.check, middle, state);
			if (node.kind == Tree::Kind::Repository) {
				drawRepository(sideTree, dc, row, rect, fg, state >= 0, true);
				return;
			}
			if (entry.depth) {
				drawTree(sideTree, sideFiles, dc, row, rect, fg, bg, state >= 0, true);
				return;
			}
			if (!node.children.empty()) chevron(dc, layout.arrow, middle, node.expanded);
			rect.left = layout.content;
			rect.right -= scale(4);
			if (shelfShown) {
				const auto& shelf = shelves[node.index];
				const auto status = shelf.deleted ? L" (Deleted)" : shelf.restored ? L" (Already Unshelved)" : L"";
				Appearance::label(dc, rect, shelf.name + status, fg);
			} else {
				const bool active = !stagingMode && node.name == changelists.active;
				treeLabel(dc, rect, multiple() && node.name == L"Default Changelist" ? L"Changes" : node.name,
					fg, node.fileCount, active ? style.bold : nullptr);
			}
		}

		void toggleChange(int row, bool useSelection)
		{
			using namespace GitWorkspace;
			if (shelfShown || stagingMode || row < 0 || row >= changes.size()) return;
			auto rows = useSelection ? changes.selection() : std::vector<int>{};
			if (rows.empty()) rows.push_back(row);
			const auto items = sideTree.filesUnder(rows, changeRows.size());
			const bool next = std::any_of(items.begin(), items.end(), [&](int index) {
				const auto& item = changeRows[index];
				auto& lists = repository(item.repository).changelists;
				const auto& file = changedFile(item);
				const auto key = changeKey(item);
				return !file.conflict && (!lists.includes(key, file) || lists.checkedLines.count(key));
			});
			++listGeneration;
			for (int index : items) {
				const auto& item = changeRows[index];
				auto& lists = repository(item.repository).changelists;
				if (changedFile(item).conflict) continue;
				const auto key = changeKey(item);
				lists.inclusion[key] = next;
				lists.checkedLines.erase(key);
			}
			changes.repaint();
		}

		void checkSaved(const std::vector<std::wstring>& paths, bool entireRepository = false, const std::wstring& root = {})
		{
			auto normalize = [](std::wstring name) {
				std::replace(name.begin(), name.end(), L'/', L'\\');
				for (auto& ch : name) ch = static_cast<wchar_t>(std::towlower(ch));
				return name;
			};
			const auto prefix = normalize(root.empty() ? snapshot.root : root) + L"\\";
			std::set<std::wstring> targets;
			for (const auto& path : paths) targets.insert(prefix + normalize(path));
			const auto& editors = GitWorkspace::editorApi();
			for (size_t i = 0; i < editors.documentCount(); ++i) {
				const auto buffer = editors.documentInfo(editors.documentAt(i));
				if (!(buffer.flags & PageDocumentDirty) || (buffer.flags & PageDocumentUntitled)) continue;
				const auto matches = [&](const std::wstring& path) {
					return targets.count(path) || (entireRepository && path.compare(0, prefix.size(), prefix) == 0);
				};
				// A module can be opened through a junction while Git reports its real location.
				const auto path = std::filesystem::path(buffer.path);
				bool affected = matches(normalize(path.wstring()));
				if (!affected && multiple()) {
					std::error_code error;
					const auto actual = std::filesystem::weakly_canonical(path, error);
					affected = !error && matches(normalize(actual.wstring()));
				}
				if (affected)
					throw std::runtime_error(GitWorkspace::wideToBytes(
						L"Save the open file before running this Git action:\n" + std::wstring(buffer.path), CP_UTF8));
			}
		}

		void issue(const wchar_t* name, const std::exception& error)
		{
			const auto message = GitWorkspace::fromUtf8(error.what());
			status(message);
			GitWorkspace::confirm(owner(), name, message, L"OK");
		}

		void showSide(bool shelf)
		{
			if (shelfShown == shelf) return;
			shelfShown = shelf;
			commitTab.checked = !shelf;
			shelfTab.checked = shelf;
			commitTab.repaint(); shelfTab.repaint();
			populateChanges(); resize();
			if (shelf) loadShelf();
		}

		void openCommit()
		{
			if (otherLog) { openWorkspace(editor, folder, {}, {}); return; }
			showSide(false);
			if (!commitTemplateRead && !snapshot.root.empty()) {
				commitTemplateRead = true;
				if (GitWorkspace::editorText(commitMessage).empty()) try {
					const auto root = snapshot.root;
					auto text = GitWorkspace::runOperation<std::wstring>(owner(), L"Load Commit Template", [root](const std::atomic_bool& stop) {
						return GitWorkspace::readCommitTemplate(root, stop);
					});
					if (!text.empty()) GitWorkspace::editorText(commitMessage, text);
				} catch (const std::exception& error) { issue(L"Commit Template", error); }
			}
			focus(commitMessage);
		}

		void toggleAmend()
		{
			using namespace GitWorkspace;
			try {
				const auto message = editorText(commitMessage);
				if (amend) {
					if (message == amend->message) editorText(commitMessage, previousAmendDraft);
					if (commitAuthor == amend->author) commitAuthor = previousAmendAuthor;
					amend.reset();
				} else {
					const auto source = snapshot;
					auto amendDetails = runOperation<AmendDetails>(owner(), L"Load Commit Message",
						[source](const std::atomic_bool& stop) { return readAmendDetails(source, stop); });
					previousAmendDraft = message;
					previousAmendAuthor = commitAuthor;
					if (message != amendDetails.message) {
						if (message.find_first_not_of(L" \t\r\n") != std::wstring::npos &&
							(messageHistory.empty() || messageHistory.back() != message)) messageHistory.push_back(message);
						editorText(commitMessage, amendDetails.message);
					}
					commitAuthor = amendDetails.author;
					amendRoot = source.root;
					amend = std::move(amendDetails);
				}
				enableChangeActions();
				focus(commitMessage);
			} catch (const std::exception& error) { issue(L"Amend", error); }
		}

		void quickList()
		{
			using namespace GitWorkspace;
			const auto point = below(commitTab.window());
			std::vector<Menu::Item> items{
				{L"Commit", !snapshot.root.empty(), [this] { openCommit(); }, GitCommand::OpenCommit},
				{L"Update Project", !snapshot.root.empty(), [this] { updateProject(); }, GitCommand::UpdateProject},
				{L"Branches", !snapshot.root.empty(), [this] { branchPopup(); }, GitCommand::Branches}
			};
			for (const auto& item : gitActions()) {
				const auto id = item.id;
				if (id == GitCommand::Push || id == GitCommand::Stash || id == GitCommand::Unstash || id == GitCommand::ResolveConflicts)
					items.push_back(item);
			}
			operationActions(items);
			if (!snapshot.branch.empty() && snapshot.branch != L"(detached)") items.push_back({L"Copy Branch Name", true,
				[this] { copyText(hwnd, snapshot.branch); }, GitCommand::CopyBranchName});
			menu.open(point, GetFocus(), std::move(items), font);
		}

		void optionsMenu()
		{
			if (shelfShown) { contextMenu(changes.window(), GitWorkspace::below(commitOptions.window())); return; }
			menu.openOptions(commitOptions.window(), font, [this] {
				std::vector<Menu::Item> items{
					{Menu::Toggle{L"Enable Staging Area", stagingMode}, true, [this] {
						stagingMode = !stagingMode; populateChanges(); resize();
					}},
					{marked(L"Amend", amend.has_value()), amend || !snapshot.head.empty(), [this] { toggleAmend(); }},
					{L"Author", true, [this] {
						std::vector<std::pair<std::wstring, std::wstring>> fields{{L"Author Name <email>", commitAuthor}};
						if (GitWorkspace::prompt(owner(), L"Commit Author", L"", fields)) commitAuthor = fields[0].second;
					}},
					{Menu::Toggle{L"Sign-off", signOff}, true, [this] { signOff = !signOff; }},
					{Menu::Toggle{L"Run Git hooks", runHooks}, true, [this] { runHooks = !runHooks; }},
					{L"Commit Message History", !messageHistory.empty(), [this] { showMessageHistory(); }}
				};
				if (stagingMode)
					items.push_back({L"Commit All", !changeRows.empty(), [this] { performCommit(false, true); }});
				return items;
			});
		}

		void showMessageHistory()
		{
			std::vector<GitWorkspace::Menu::Item> items;
			for (auto at = messageHistory.rbegin(); at != messageHistory.rend(); ++at) {
				auto title = at->substr(0, at->find_first_of(L"\r\n"));
				items.push_back({std::move(title), true, [this, value = *at] { GitWorkspace::editorText(commitMessage, value); }});
			}
			menu.open(GitWorkspace::below(historyButton.window()), historyButton.window(), std::move(items), font);
		}

		GitWorkspace::LineSelection* part(const ChangeRow& entry)
		{
			const auto& file = changedFile(entry);
			auto& lists = repository(entry.repository).changelists;
			if (entry.side != GitWorkspace::ChangeSide::Working) return nullptr;
			const auto fragments = lists.fragments.find(file.path);
			if (fragments == lists.fragments.end()) return nullptr;
			const auto member = fragments->second.groups.find(entry.group);
			return member == fragments->second.groups.end() ? nullptr : &member->second;
		}

		void editLines(const ChangeRow& entry, const GitWorkspace::ChangelistDraft* target = nullptr)
		{
			using namespace GitWorkspace;
			useRoot(entry.repository);
			const auto file = changedFile(entry);
			const auto key = changeKey(entry);
			const auto source = snapshot;
			const bool staging = entry.side != ChangeSide::Working;
			const bool moving = target != nullptr;
			try {
				checkSaved({file.path});
				auto content = runOperation<FileContents>(owner(), L"Read Changes", [source, file, side = entry.side](const std::atomic_bool& stop) {
					return readChange(source, file, side, stop);
				});
				LineSelection selection;
				if (!staging && !moving) {
					auto checked = changelists.checkedLines.find(key);
					if (checked != changelists.checkedLines.end()) selection = checked->second;
					else if (auto owned = part(entry)) selection = *owned;
				}
				const bool unstage = entry.side == ChangeSide::Staged;
				const wchar_t* action = moving ? L"Move" : staging ? (unstage ? L"Unstage Lines" : L"Stage Lines") : L"OK";
				if (!chooseLines(owner(), file, content, selection, !moving && !staging && changelists.includes(key, file),
					action, entry.side, keymap, staging ? nullptr : part(entry))) return;
				if (moving && selection.any() && target->name != entry.group) {
					++listGeneration;
					changelists.moveLines(file, target->name, selection);
					changelists.save(*target);
					populateChanges();
				} else if (staging && selection.any()) {
					auto choice = selection.change(unstage);
					runOperation<bool>(owner(), action, [source, file, choice, unstage](const std::atomic_bool& stop) {
						updateStaging(source, {{file, choice}}, unstage, stop);
						return true;
					});
					refresh();
				} else if (!moving && !staging) {
					++listGeneration;
					changelists.inclusion[key] = selection.any();
					changelists.checkedLines[key] = std::move(selection);
					changes.repaint();
				}
			} catch (const std::exception& error) { issue(L"Select Lines", error); }
		}

		std::vector<GitWorkspace::FileChoice> choices(const std::vector<ChangeRow>& rows, bool fromChecked,
			GitWorkspace::Changelists::Assignments* remaining = nullptr,
			const std::map<GitWorkspace::Changelists::Key, GitWorkspace::LineSelection>* dialogLines = nullptr, bool keepUnselected = false)
		{
			using namespace GitWorkspace;
			struct Accumulated {
				Change file;
				bool whole = false;
				LineSelection lines;
			};
			if (rows.empty()) return {};
			if (!oneRepository(rows)) throw std::runtime_error("Select files from one repository for this action.");
			const auto& lists = repository(rows.front().repository).changelists;
			std::map<std::wstring, Accumulated> selected;
			for (const auto& row : rows) {
				const auto& file = changedFile(row);
				const auto key = changeKey(row);
				if (file.conflict || (fromChecked && !lists.includes(key, file))) continue;
				auto membership = part(row);
				auto checked = lists.checkedLines.find(key);
				const LineSelection* requested = fromChecked && checked != lists.checkedLines.end() ? &checked->second : membership;
				if (dialogLines) {
					const auto override = dialogLines->find(key);
					if (override != dialogLines->end()) requested = &override->second;
				}
				auto& filePlan = selected[file.path];
				filePlan.file = file;
				if (!requested) { filePlan.whole = true; continue; }
				if (filePlan.lines.removed.empty() && filePlan.lines.added.empty()) {
					filePlan.lines = *requested;
					filePlan.lines.removed.assign(requested->removed.size(), false);
					filePlan.lines.added.assign(requested->added.size(), false);
				}
				if (!requested->matches(filePlan.lines.file) || (membership && !membership->matches(filePlan.lines.file)))
					throw std::runtime_error("The selected text changed. Review the line selection.");
				for (size_t i = 0; i < requested->removed.size(); ++i)
					if (requested->removed[i] && (!membership || membership->removed[i])) filePlan.lines.removed[i] = true;
				for (size_t i = 0; i < requested->added.size(); ++i)
					if (requested->added[i] && (!membership || membership->added[i])) filePlan.lines.added[i] = true;
			}
			std::vector<FileChoice> result;
			for (const auto& item : selected) {
				const auto& plan = item.second;
				if (plan.whole) result.push_back({plan.file, {}});
				else if (plan.lines.any()) {
					result.push_back({plan.file, plan.lines.change()});
					auto& choice = result.back();
					if (keepUnselected && choice.partial->result != choice.partial->after)
						choice.remainder = encodeText(selectText(plan.lines.file, plan.lines.removed, plan.lines.added, true),
							plan.lines.file.afterEncoding);
					const auto assigned = lists.fragments.find(plan.file.path);
					if (remaining && assigned != lists.fragments.end())
						remaining->emplace(plan.file.path, assigned->second.remaining(plan.lines, result.back().partial->result));
				}
			}
			return result;
		}

		bool stageRows(const std::vector<ChangeRow>& rows, bool undo, bool reload = true)
		{
			using namespace GitWorkspace;
			if (!oneRepository(rows)) return false;
			useRoot(rows.front().repository);
			auto choicesToStage = choices(rows, false);
			if (choicesToStage.empty()) return false;
			try {
				std::vector<std::wstring> paths;
				for (const auto& file : choicesToStage) paths.push_back(file.change.path);
				if (!undo) checkSaved(paths);
				runOperation<bool>(owner(), undo ? L"Unstage" : L"Stage", [source = snapshot, choicesToStage, undo](const std::atomic_bool& stop) {
					updateStaging(source, choicesToStage, undo, stop);
					return true;
				});
				if (reload) refresh();
				return true;
			} catch (const std::exception& error) { issue(undo ? L"Unstage" : L"Stage", error); return false; }
		}

		struct CommitDraft {
			std::wstring message, target;
			std::vector<ChangeRow> rows;
			std::map<GitWorkspace::Changelists::Key, GitWorkspace::LineSelection> lines;
		};

		struct CommitBatch {
			size_t repository;
			GitWorkspace::Snapshot source;
			std::vector<GitWorkspace::FileChoice> files;
			std::vector<std::wstring> paths;
			GitWorkspace::Changelists::Assignments remaining;
			std::wstring error;
		};

		void finishBatch(CommitBatch& batch)
		{
			auto& lists = repository(batch.repository).changelists;
			for (auto& entry : batch.remaining) {
				auto& groups = entry.second.groups;
				if (groups.size() > 1) lists.fragments[entry.first] = std::move(entry.second);
				else {
					lists.fragments.erase(entry.first);
					if (groups.empty()) lists.whole.erase(entry.first);
					else lists.whole[entry.first] = groups.begin()->first;
				}
			}
			if (!stagingMode) {
				std::set<std::wstring> submitted(batch.paths.begin(), batch.paths.end());
				const auto forget = [&](auto& selections) {
					for (auto it = selections.begin(); it != selections.end();) {
						if (submitted.count(it->first.path)) it = selections.erase(it);
						else ++it;
					}
				};
				forget(lists.checkedLines);
				forget(lists.inclusion);
			}
		}

		bool performCommit(bool withPush, bool all = false, const CommitDraft* draft = nullptr)
		{
			using namespace GitWorkspace;
			if (snapshot.root.empty() || loading || !savedRoots.empty() || (workingRead && checkingSaved)) return false;
			const auto message = draft ? draft->message : editorText(commitMessage);
			if (message.find_first_not_of(L" \t\r\n") == std::wstring::npos) { focus(commitMessage); status(L"Enter a commit message."); return false; }
			try {
				std::map<size_t, std::vector<ChangeRow>> rows;
				if (draft) rows[activeRoot] = draft->rows;
				else for (const auto& group : combinedChanges()) for (const auto& entry : group.second) {
					const auto& file = changedFile(entry);
					if (stagingMode ? (all || entry.side == ChangeSide::Staged) :
						(!file.conflict && repository(entry.repository).changelists.includes(changeKey(entry), file)))
						rows[entry.repository].push_back(entry);
				}
				if (!draft && amend) {
					const auto source = findRoot(amendRoot);
					if (source == SIZE_MAX || repository(source).snapshot.head != amend->head)
						throw std::runtime_error("HEAD changed. Turn Amend off and review the new commit before amending.");
					if (rows.size() > 1 || (!rows.empty() && !rows.count(source)) || (rows.empty() && source != activeRoot))
						throw std::runtime_error("Amend applies only to the original repository. Review the selection or turn Amend off.");
					rows.try_emplace(source);
				}
				if (stagingMode && !all && snapshot.operation == Operation::Merge && rows.empty()) rows.try_emplace(activeRoot);
				std::vector<CommitBatch> batches;
				for (auto& group : rows) {
					auto& batch = batches.emplace_back();
					batch.repository = group.first;
					batch.source = repository(group.first).snapshot;
					if (!stagingMode || all) {
						batch.files = choices(group.second, !stagingMode && !draft, stagingMode ? nullptr : &batch.remaining,
							draft ? &draft->lines : nullptr);
						if (batch.files.empty() && (draft || !amend)) { batches.pop_back(); continue; }
						for (const auto& file : batch.files) {
							batch.paths.push_back(file.change.path);
							if (!file.change.originalPath.empty()) batch.paths.push_back(file.change.originalPath);
						}
						checkSaved(batch.paths, false, batch.source.root);
					}
				}
				if (batches.empty()) { status(stagingMode ? L"Stage changes to commit." : L"Select changes to commit."); return false; }
				// Git preserves the original author on --amend unless the user overrides it.
				const auto author = amend && commitAuthor == amend->author ? std::wstring{} : commitAuthor;
				const auto target = draft ? draft->target : std::wstring{};
				CommitOptions options{message, author, !draft && amend.has_value(), signOff, stagingMode && !all, runHooks};
				auto results = runOperation<std::vector<CommitBatch>>(owner(), L"Commit",
					[work = std::move(batches), options, all, target](const std::atomic_bool& stop) mutable {
						for (auto& batch : work) {
							try {
								if (!target.empty()) checkHistoryTarget(batch.source, target, stop);
								for (auto& entry : batch.remaining) {
									auto& groups = entry.second.groups;
									if (groups.size() < 2) continue;
									const auto& file = groups.begin()->second.file;
									const auto blocks = compareLines(file.before, file.after, stop);
									for (auto& group : groups) group.second.file.blocks = blocks;
								}
								auto chosenOptions = options;
								if (all) {
									updateStaging(batch.source, batch.files, false, stop);
									chosenOptions.staged = true;
								}
								commitChanges(batch.source, batch.files, chosenOptions, stop);
							} catch (const std::exception& error) { batch.error = fromUtf8(error.what()); }
						}
						return std::move(work);
					});
				std::vector<size_t> completed;
				std::wstring report;
				const auto original = activeRoot;
				for (auto& batch : results) {
					report += batch.source.root + L"\n";
					if (!batch.error.empty()) { report += batch.error + L"\n\n"; continue; }
					report += L"Committed\n\n";
					completed.push_back(batch.repository);
					finishBatch(batch);
					if (batch.source.operation == Operation::Merge && !repository(batch.repository).savedChanges.empty()) {
						useRoot(batch.repository);
						restoreSavedChanges(batch.source.root);
					}
				}
				useRoot(original);
				++listGeneration;
				if (completed.size() != results.size()) {
					showDetails(owner(), L"Commit", completed.empty() ? L"Commit failed." :
						L"Some repositories could not be committed. Successful commits were kept.", report);
					refresh();
					return false;
				}
				messageHistory.push_back(message);
				if (!draft) {
					editorText(commitMessage, L"");
					if (amend && commitAuthor == amend->author) commitAuthor = previousAmendAuthor;
					amend.reset();
					amendRoot.clear();
				}
				enableChangeActions();
				if (withPush) pushRepositories(completed);
				else if (!draft) refresh();
				return true;
			} catch (const std::exception& error) { issue(L"Commit", error); refresh(); return false; }
		}

		GitWorkspace::RemoteTarget remoteTarget(bool pushing, const std::wstring& local = {}, const std::wstring& revision = {})
		{
			using namespace GitWorkspace;
			return runOperation<RemoteTarget>(owner(), L"Read Remote Branches", [root = snapshot.root, local, revision, pushing](const std::atomic_bool& stop) {
				return readTarget(root, local, revision, pushing, stop);
			});
		}

		static GitWorkspace::Snapshot checkUpdateSource(const GitWorkspace::RemoteTarget& target, const std::atomic_bool& stop)
		{
			using namespace GitWorkspace;
			auto state = readRepository(target.root, stop);
			if (state.head != target.hash || state.branch != (target.current.empty() ? L"(detached)" : target.current))
				throw std::runtime_error("The checked-out branch changed. Review the update again.");
			if (state.operation != Operation::None || std::any_of(state.changes.begin(), state.changes.end(), [](const auto& f) { return f.conflict; }))
				throw std::runtime_error(std::filesystem::path(target.root).u8string() + "\nFinish the current Git operation before updating.");
			return state;
		}

		bool syncBranch(GitWorkspace::RemoteTarget& target, GitWorkspace::UpdateMethod method, const std::wstring& title,
			const std::wstring& fetchedTip = {})
		{
			using namespace GitWorkspace;
			const auto root = target.root;
			checkSaved({}, true, root);
			const auto source = runOperation<Snapshot>(owner(), L"Check Working Tree", [target](const std::atomic_bool& stop) {
				validateTarget(target, stop);
				return checkUpdateSource(target, stop);
			});
			const bool reset = method == UpdateMethod::Reset;
			if (!reset && !source.head.empty() && std::any_of(source.changes.begin(), source.changes.end(),
				[](const auto& change) { return change.index != '?'; })) {
				if (!confirm(owner(), L"Local Changes",
					(fetchedTip.empty() ? std::wstring{} : rootLabel + L"\n") +
					L"Save tracked changes in Git Stash and restore them with their staging state after updating?", L"Stash and Update")) return false;
				savedChanges = runOperation<std::wstring>(owner(), L"Save Local Changes", [source](const std::atomic_bool& stop) {
					return saveLocalChanges(source, {}, stop);
				});
			}
			return gitOperation(title, [root, target, method, reset, fetchedTip](const std::atomic_bool& stop) {
				const auto ensureSource = [&] {
					const auto current = readTarget(root, {}, {}, false, stop);
					if (current.current != target.current || current.hash != target.hash)
						throw std::runtime_error("The checked-out branch changed while updating.");
					if (!fetchedTip.empty() && (current.trackingRemote != target.trackingRemote || current.trackingBranch != target.trackingBranch))
						throw std::runtime_error("The upstream changed. Review the project update again.");
				};
				if (reset) {
					const auto tip = fetchBranch(target, stop);
					ensureSource();
					return gitCommand(root, {L"switch", L"-C", target.current, tip}, stop);
				}
				ensureSource();
				if (!fetchedTip.empty()) {
					if (method == UpdateMethod::Rebase) return gitCommand(root, {L"rebase", L"--no-autostash", fetchedTip}, stop);
					return gitCommand(root, {L"merge", L"--ff", L"--no-edit", L"--no-autostash", fetchedTip}, stop);
				}
				std::vector<std::wstring> args{L"pull", L"--no-edit", L"--no-autostash"};
				if (method == UpdateMethod::Rebase) args.push_back(L"--rebase");
				else if (method == UpdateMethod::Merge) args.insert(args.end(), {L"--no-rebase", L"--ff"});
				else {
					const auto& opts = target.pullOptions;
					if (std::any_of(opts.begin(), opts.end(), [](const auto& option) {
						return option != L"--rebase" && option != L"--no-verify";
					})) args.push_back(L"--no-rebase");
					args.insert(args.end(), opts.begin(), opts.end());
				}
				args.insert(args.end(), {L"--", target.remote, L"refs/heads/" + target.branch});
				return gitCommand(root, args, stop);
			}, true, true, &target.hash, fetchedTip.empty());
		}

		bool showPush(GitWorkspace::RemoteTarget target)
		{
			using namespace GitWorkspace;
			if (!remoteDialog(owner(), editor, keymap, target, RemoteAction::Push)) return false;
			const auto send = [&] {
				return runOperation<PushResult>(owner(), L"Push", [target](const std::atomic_bool& stop) {
					return pushCommits(target, stop);
				});
			};
			auto result = send();
			if (result.rejected && target.tracking() && target.branchSource() && target.local == target.current && !target.force) {
				const bool canForce = !target.protectedBranch() && !target.tip().empty() && !target.lease.empty();
				const auto method = updateDialog(owner(), target, true, canForce);
				if (method == UpdateMethod::Cancel) return false;
				if (method == UpdateMethod::Force) target.force = true;
				else if (!syncBranch(target, method, L"Update Project")) return false;
				result = send();
			}
			if (result.rejected) showDetails(owner(), L"Push Rejected", L"The remote branch did not accept the push.", result.output);
			return !result.rejected;
		}

		void pushRepositories(const std::vector<size_t>& sources)
		{
			const auto original = activeRoot;
			try {
				for (const auto source : sources) {
					useRoot(source);
					if (!showPush(remoteTarget(true))) break;
				}
			} catch (const std::exception& error) { issue(L"Push", error); }
			useRoot(original);
			refresh();
		}

		void pushProject()
		{
			if (!multiple()) { push(); return; }
			std::vector<size_t> targets;
			std::vector<GitWorkspace::Menu::Item> items;
			for (size_t i = 0; i < repositories.size(); ++i) {
				const auto& source = repository(i);
				const bool enabled = !source.snapshot.head.empty();
				if (enabled) targets.push_back(i);
				items.push_back({source.rootLabel + L"  " + source.snapshot.branch, enabled, [this, i] { pushRepositories({i}); }});
			}
			items.push_back({L"Push All...", !targets.empty(), [this, targets] { pushRepositories(targets); }});
			menu.open(GitWorkspace::below(branchPopupButton.window()), branchPopupButton.window(), std::move(items), font);
		}

		void push(const std::wstring& local = {}, const std::wstring& revision = {})
		{
			if (snapshot.root.empty()) return;
			try { showPush(remoteTarget(true, local, revision)); refresh(); }
			catch (const std::exception& error) { issue(L"Push", error); refresh(); }
		}

		void pushSelection(const std::vector<std::wstring>& hashes, bool addToBranch)
		{
			using namespace GitWorkspace;
			try {
				auto target = remoteTarget(false);
				if ((addToBranch || !target.tracking() || target.tip().empty()) &&
					!remoteDialog(owner(), editor, keymap, target, RemoteAction::Choose)) return;
				const auto result = runOperation<RemoteTarget>(owner(), L"Prepare Selected Commits",
					[target, hashes, addToBranch](const std::atomic_bool& stop) {
						const auto tip = applySelectedCommits(target, hashes, addToBranch, stop);
						auto next = readTarget(target.root, target.local, tip, true, stop);
						next.remote = target.remote;
						next.branch = target.branch;
						return next;
					});
				showPush(result);
				refresh();
			} catch (const std::exception& error) { issue(L"Push Selected Commits", error); refresh(); }
		}

		void changeActions(std::vector<GitWorkspace::Menu::Item>& items)
		{
			using namespace GitWorkspace;
			auto selected = chosenRows();
			if (selected.empty()) return;
			if (!oneRepository(selected)) {
				if (!stagingMode) items.push_back({L"Commit Files...", !loading, [this, selected] { commitSelection(selected); }, GitCommand::CommitFiles});
				return;
			}
			useRoot(selected.front().repository);
			const auto focused = selected.front();
			const auto& file = snapshot.changes[focused.file];
			std::vector<std::wstring> conflicted, resolved;
			std::set<std::wstring> seen;
			for (const auto& row : selected) {
				const auto& item = snapshot.changes[row.file];
				if (!seen.insert(item.path).second) continue;
				if (item.conflict) conflicted.push_back(item.path);
				else if (snapshot.resolved.count(item.path) && item.index != 'D') resolved.push_back(item.path);
			}
			if (!conflicted.empty()) {
				items.push_back({L"Merge", true, [this, conflicted] { resolveConflicts(conflicted, ConflictAction::Merge); },
					GitCommand::ResolveManually});
				items.push_back({L"Accept Yours", true, [this, conflicted] { resolveConflicts(conflicted, ConflictAction::Yours); },
					GitCommand::AcceptOurs});
				items.push_back({L"Accept Theirs", true, [this, conflicted] { resolveConflicts(conflicted, ConflictAction::Theirs); },
					GitCommand::AcceptTheirs});
				return;
			}
			if (resolved.size() == seen.size())
				items.push_back({L"Revert Conflict Resolution", true, [this, resolved] { revertResolved(resolved); }, GitCommand::Unresolve});
			if (stagingMode) {
				items.push_back({L"Compare HEAD, Staged and Local Versions", true,
					[this] { showDiff(changes.window(), true); }, GitCommand::ThreeWayDiff});
				for (const bool unstage : {false, true}) {
					std::vector<ChangeRow> eligible;
					for (const auto& row : selected)
						if (row.side == (unstage ? ChangeSide::Staged : ChangeSide::Unstaged)) eligible.push_back(row);
					if (eligible.empty()) continue;
					items.push_back({unstage ? L"Unstage" : L"Stage", true, [this, eligible, unstage] { stageRows(eligible, unstage); }, unstage ? GitCommand::Unstage : GitCommand::Stage});
					items.push_back({unstage ? L"Unstage Selected Lines" : L"Stage Selected Lines", eligible.size() == 1,
						[this, eligible] { editLines(eligible.front()); }});
				}
			} else {
				items.push_back({L"Select Changes", selected.size() == 1, [this, focused] { editLines(focused); }});
				items.push_back({L"Move to Another Changelist", true, [this, selected] { moveChanges(selected, false); }, GitCommand::MoveChanges});
				items.push_back({L"Move Selected Lines to Another Changelist", selected.size() == 1 && file.index != '?', [this, selected] { moveChanges(selected, true); }, GitCommand::MoveLines});
			}
			if (stagingMode) {
				std::set<std::wstring> paths, untracked, unstaged;
				for (const auto& row : selected) {
					const auto& change = snapshot.changes[row.file];
					if (change.conflict) continue;
					paths.insert(change.path);
					if (!change.originalPath.empty()) paths.insert(change.originalPath);
					if (change.index == '?') untracked.insert(change.path);
					else if (row.side == ChangeSide::Unstaged) unstaged.insert(change.path);
				}
				if (!untracked.empty()) items.push_back({L"Add without Content", true, [this, untracked] {
					std::vector<std::wstring> args{L"--literal-pathspecs", L"add", L"--intent-to-add", L"--"};
					args.insert(args.end(), untracked.begin(), untracked.end());
					runGitAction(L"Add without Content", args, false);
				}, GitCommand::IntentToAdd});
				if (!paths.empty()) items.push_back({L"Stash Files", !snapshot.head.empty(), [this, paths] {
					std::vector<std::wstring> args{L"--literal-pathspecs", L"stash", L"push", L"--include-untracked", L"--"};
					args.insert(args.end(), paths.begin(), paths.end());
					runGitAction(L"Stash Files", args, true);
				}, GitCommand::StashFiles});
				if (!unstaged.empty()) items.push_back({L"Rollback Unstaged Changes", true, [this, unstaged] {
					if (!confirm(owner(), L"Rollback Changes", L"Discard unstaged changes in the selected files?", L"Rollback")) return;
					std::vector<std::wstring> args{L"--literal-pathspecs", L"restore", L"--worktree", L"--"};
					args.insert(args.end(), unstaged.begin(), unstaged.end());
					runGitAction(L"Rollback Changes", args, true);
				}, GitCommand::RevertUnstaged});
			} else if (std::all_of(selected.begin(), selected.end(), [this](const ChangeRow& row) {
				const auto& change = snapshot.changes[row.file];
				return !change.conflict && change.index != '?';
			})) {
				items.push_back({L"Shelve Changes", true, [this, selected] { createShelf(selected, false); }, GitCommand::Shelve});
				items.push_back({L"Shelve Silently", true, [this, selected] { createShelf(selected, false, true); }, GitCommand::ShelveSilently});
				items.push_back({L"Save to Shelf", true, [this, selected] { createShelf(selected, true, true); }, GitCommand::SaveToShelf});
				items.push_back({L"Create Patch", true, [this, selected] { createPatch(selected); }, GitCommand::CreatePatch});
				items.push_back({L"Rollback", true, [this, selected] { rollbackChanges(selected); }, GitCommand::Rollback});
				items.push_back({L"Create Patch to Clipboard", true, [this, selected] { createPatch(selected, true); }, GitCommand::CopyPatch});
			}
			if (!stagingMode) items.push_back({L"Commit Files...", !loading, [this, selected] { commitSelection(selected); }, GitCommand::CommitFiles});
		}

		void commitSelection(const std::vector<ChangeRow>& rows)
		{
			if (rows.empty() || stagingMode || loading) return;
			std::set<std::pair<size_t, GitWorkspace::Changelists::Key>> included;
			for (const auto& row : rows) included.emplace(row.repository, changeKey(row));
			++listGeneration;
			for (const auto& group : combinedChanges()) for (const auto& row : group.second) {
				const auto key = changeKey(row);
				repository(row.repository).changelists.inclusion[key] = included.count({row.repository, key}) != 0;
			}
			changes.repaint();
			if (GitWorkspace::editorText(commitMessage).empty()) {
				auto text = repository(rows.front().repository).changelists.description(rows.front().group);
				if (!text.empty()) GitWorkspace::editorText(commitMessage, text);
			}
			openCommit();
		}

		void selectList(const std::wstring& name)
		{
			populateChanges();
			for (int row = 0; row < changes.size(); ++row) {
				const auto& node = sideTree.nodes[sideTree.rows[row].node];
				if (!node.parent && node.name == name) { changes.select(row); break; }
			}
		}

		void editList(const std::wstring& name)
		{
			using namespace GitWorkspace;
			ChangelistDraft draft{name, changelists.description(name), name.empty() ? changelists.activateNew : name == changelists.active};
			if (!editChangelist(owner(), changelists, draft, false)) return;
			++listGeneration;
			if (collapsedGroups.erase(name)) collapsedGroups.insert(draft.name);
			changelists.save(draft, name);
			selectList(draft.name);
		}

		void removeLists(const std::set<std::wstring>& selected, const std::wstring& destination = {})
		{
			using namespace GitWorkspace;
			if (selected.empty()) return;
			std::vector<std::wstring> remaining;
			for (const auto& name : changelists.names) if (!selected.count(name)) remaining.push_back(name);
			const bool removesActive = selected.count(changelists.active) != 0;
			if (removesActive && remaining.size() > 1 && destination.empty()) {
				std::vector<Menu::Item> targets;
				for (const auto& name : remaining) targets.push_back({L"Set Active: " + name, true,
					[this, selected, name] { removeLists(selected, name); }});
				menu.open(changes.anchorPoint(), changes.window(), std::move(targets), font);
				return;
			}
			const bool reset = remaining.empty();
			if (reset) remaining.emplace_back(L"Default Changelist");
			const auto target = !destination.empty() ? destination : removesActive ? remaining.front() : changelists.active;
			const auto members = groupedChanges();
			const bool hasChanges = std::any_of(selected.begin(), selected.end(), [&](const auto& name) {
				const auto it = members.find(name);
				return it != members.end() && !it->second.empty();
			});
			if (hasChanges || removesActive) {
				auto message = reset ? std::wstring(L"Reset the changelists to Default Changelist?") :
					L"Remove " + (selected.size() == 1 ? *selected.begin() : std::to_wstring(selected.size()) + L" changelists") + L"?";
				if (hasChanges) message += L"\nMove the changes to " + target + L".";
				else if (removesActive) message += L"\nSet " + target + L" active.";
				if (!confirm(owner(), L"Remove Changelist", message, L"Remove")) return;
			}
			++listGeneration;
			for (const auto& name : selected) {
				changelists.redirect(name, target);
				changelists.descriptions.erase(name);
				collapsedGroups.erase(name);
			}
			changelists.names = std::move(remaining);
			changelists.active = target;
			selectList(target);
		}

		void listActions(std::vector<GitWorkspace::Menu::Item>& items)
		{
			if (stagingMode) return;
			std::set<std::wstring> lists;
			for (int row : changes.selection()) {
				const auto& node = sideTree.nodes[sideTree.rows[row].node];
				if (!node.parent && changelists.has(node.name)) lists.insert(node.name);
			}
			if (lists.size() == 1) {
				const auto name = *lists.begin();
				items.push_back({L"Set Active Changelist", name != changelists.active, [this, name] {
					++listGeneration; changelists.active = name; changes.repaint();
				}, GitCommand::DefaultList});
				items.push_back({L"Rename Changelist", true, [this, name] { editList(name); }, GitCommand::RenameList});
			}
			if (!lists.empty()) items.push_back({lists.size() == 1 ? L"Remove Changelist" : L"Remove Changelists", true,
				[this, lists] { removeLists(lists); }, GitCommand::RemoveList});
			items.push_back({L"New Changelist", !snapshot.root.empty(), [this] { editList({}); }, GitCommand::NewList});
		}

		void moveChanges(const std::vector<ChangeRow>& rows, bool partial)
		{
			using namespace GitWorkspace;
			if (rows.empty() || loading) return;
			ChangelistDraft draft{L"", L"", changelists.activateNew};
			if (!editChangelist(owner(), changelists, draft, true)) return;
			if (partial) {
				editLines(rows.front(), &draft);
				return;
			}
			std::vector<ChangeRow> untracked;
			for (const auto& row : rows) if (snapshot.changes[row.file].index == '?') untracked.push_back(row);
			if (!untracked.empty() && !stageRows(untracked, false, false)) return;
			++listGeneration;
			for (const auto& row : rows) {
				const auto& file = snapshot.changes[row.file];
				if (row.group == draft.name) continue;
				if (auto lines = part(row)) {
					auto selected = *lines;
					changelists.moveLines(file, draft.name, selected);
				} else changelists.moveAll(file, draft.name);
			}
			changelists.save(draft);
			collapsedGroups.erase(draft.name);
			if (!untracked.empty()) refresh();
			else selectList(draft.name);
		}

		void loadShelf()
		{
			cancel(shelfLoading);
			if (snapshot.root.empty()) return;
			shelfLoading = start<std::vector<GitWorkspace::ShelfEntry>>([source = snapshot](const std::atomic_bool& stop) {
				return GitWorkspace::readShelf(source, stop);
			});
		}

		void populateShelfRows()
		{
			sideTree = {};
			sideFiles.clear();
			shelfRows.clear();
			std::map<std::pair<int, std::wstring>, int> directories;
			for (size_t i = 0; i < shelves.size(); ++i) {
				const auto& entry = shelves[i];
				if ((entry.deleted || entry.restored) && !showShelfHistory) continue;
				const int root = sideTree.add(0, entry.id, Tree::Kind::Folder, static_cast<int>(i), !foldedShelves.count(entry.id));
				for (size_t j = 0; j < entry.files.size(); ++j) {
					const auto& file = entry.files[j];
					addSideFile(root, directories, {L"M", file.path, file.originalPath});
					shelfRows.emplace_back(i, j);
				}
			}
			finishSideTree();
		}

		std::map<size_t, std::set<size_t>> chosenShelfFiles() const
		{
			std::map<size_t, std::set<size_t>> selected;
			if (shelfShown) for (int i : sideTree.filesUnder(changes.selection(), shelfRows.size())) {
				const auto& position = shelfRows[i];
				selected[position.first].insert(position.second);
			}
			return selected;
		}

		GitWorkspace::DiffRequest shelfRequest(const GitWorkspace::ShelfEntry& entry, const GitWorkspace::ShelfFile& file, bool local = false) const
		{
			GitWorkspace::DiffRequest request;
			request.root = snapshot.root;
			request.left = {L"", file.originalPath.empty() ? file.path : file.originalPath, local ? L"Local" : L"Base"};
			request.right = {L"", file.path, L"Shelved Version"};
			request.shelf = GitWorkspace::ShelfDiff{entry.id, file.ordinal, local};
			return request;
		}

		std::vector<GitWorkspace::ShelfEntry> shelfSelection(const std::map<size_t, std::set<size_t>>& selection) const
		{
			std::vector<GitWorkspace::ShelfEntry> selected;
			for (const auto& row : selection) {
				const auto& entry = shelves[row.first];
				GitWorkspace::ShelfEntry part{entry.id, entry.name, {}, entry.restored, entry.deleted};
				for (size_t index : row.second) part.files.push_back(entry.files[index]);
				selected.push_back(std::move(part));
			}
			return selected;
		}

		void showShelfPatch(bool local = false, bool standalone = false)
		{
			using namespace GitWorkspace;
			try {
				auto selected = chosenShelfFiles();
				if (selected.empty()) return;
				DiffSelection selection;
				if (selected.size() == 1 && selected.begin()->second.size() == 1) {
					const auto& entry = shelves[selected.begin()->first];
					selection.index = *selected.begin()->second.begin();
					for (const auto& file : entry.files) selection.files.push_back(shelfRequest(entry, file, local));
				} else for (const auto& row : selected) {
					const auto& entry = shelves[row.first];
					for (size_t file : row.second) selection.files.push_back(shelfRequest(entry, entry.files[file], local));
				}
				if (standalone) viewPatch(owner(), editor, shelves[selected.begin()->first].name, std::move(selection));
				else {
					activateContext();
					openDiff(std::move(selection), editor, GetDlgCtrlID(changes.window()), true);
				}
			} catch (const std::exception& error) { issue(L"Show Diff", error); }
		}

		bool selectForDialog(const std::vector<ChangeRow>& rows, std::vector<ChangeRow>& result,
			std::map<GitWorkspace::Changelists::Key, GitWorkspace::LineSelection>& lines, std::wstring& message,
			const wchar_t* title, const wchar_t* action, bool* rebaseAfter = nullptr)
		{
			using namespace GitWorkspace;
			std::vector<ChangeOption> options;
			std::vector<ChangeRow> available;
			auto populate = [&](const Changelists& draft) {
				options.clear();
				available.clear();
				for (const auto& group : groupedChanges()) for (const auto& row : group.second) {
					const auto& file = snapshot.changes[row.file];
					if (file.conflict || file.index == '?') continue;
					const auto key = changeKey(row);
					const auto tick = draft.inclusion.find(key);
					ChangeOption choice{file, row.group, tick != draft.inclusion.end() && tick->second ? 2 : 0};
					if (const auto* member = part(row)) choice.membership = *member;
					const auto selection = draft.checkedLines.find(key);
					if (selection != draft.checkedLines.end() && choice.state) {
						choice.selection = selection->second;
						choice.state = 1;
					}
					available.push_back(row);
					options.push_back(std::move(choice));
				}
			};
			Changelists initial;
			for (const auto& row : rows) initial.inclusion[changeKey(row)] = true;
			populate(initial);
			const auto originalHead = snapshot.head;
			auto reload = [&](HWND dialog, const std::vector<int>& rollback) {
				std::vector<ChangeRow> targets;
				for (int index : rollback) {
					const auto& row = available.at(index);
					if (snapshot.changes.at(row.file).path != options.at(index).change.path)
						throw std::runtime_error("The change list was updated. Refresh before rolling back.");
					targets.push_back(row);
				}
				if (!targets.empty() && !rollbackSelected(dialog, targets)) return false;
				auto draft = changelists;
				draft.checkedLines.clear();
				draft.inclusion.clear();
				for (const auto& option : options) {
					const Changelists::Key key{ChangeSide::Working, option.change.path, option.group};
					draft.inclusion[key] = option.state != 0;
					if (option.state == 1 && option.selection) draft.checkedLines[key] = *option.selection;
				}
				cancel(loading);
				auto updated = runOperation<std::pair<WorkspaceRead, Changelists>>(dialog, L"Refresh Changes",
					[target = snapshot.root, lists = changelists, draft = std::move(draft), generation = listGeneration,
						mineOnly = onlyMine](const std::atomic_bool& stop) mutable {
						auto data = readWorkspace(target, std::move(lists), generation, mineOnly, false, stop, &draft);
						return std::make_pair(std::move(data), std::move(draft));
					});
				auto& data = updated.first;
				changelists = std::move(data.lists);
				mine = std::move(data.mine);
				useBranchDisplay(data);
				applyRepository(std::move(data.snapshot));
				populate(updated.second);
				if (!data.review.empty()) showDetails(dialog, L"Review Changelists",
					L"Some changed lines no longer match a single changelist. Review these files.", data.review);
				return true;
			};
			if (!selectLocalChanges(owner(), snapshot, options, message, keymap, messageHistory, title, action, rebaseAfter, reload)) return false;
			if (rebaseAfter && originalHead != snapshot.head)
				throw std::runtime_error("HEAD changed. Select the target commit again.");
			for (size_t i = 0; i < options.size(); ++i) {
				if (!options[i].state) continue;
				const auto& row = available[i];
				if (static_cast<size_t>(row.file) >= snapshot.changes.size() || snapshot.changes[row.file].path != options[i].change.path)
					throw std::runtime_error("The change list was refreshed. Select the files again.");
				result.push_back(row);
				if (options[i].selection) lines.emplace(changeKey(row), std::move(*options[i].selection));
			}
			return !result.empty();
		}

		void createShelf(const std::vector<ChangeRow>& rows, bool keep, bool silent = false)
		{
			using namespace GitWorkspace;
			if (stagingMode || !oneRepository(rows) || loading) return;
			useRoot(rows.front().repository);
			try {
				std::map<std::wstring, std::vector<FileChoice>> shelvesToSave;
				std::vector<FileChoice> selected;
				if (silent || keep) {
					std::map<std::wstring, std::vector<ChangeRow>> byGroup;
					for (const auto& row : rows)
						if (snapshot.changes[row.file].index != '?') byGroup[row.group].push_back(row);
					std::vector<ChangeRow> combined;
					for (const auto& group : byGroup) {
						shelvesToSave.emplace(group.first, choices(group.second, false, nullptr, nullptr, !keep && byGroup.size() == 1));
						combined.insert(combined.end(), group.second.begin(), group.second.end());
					}
					if (byGroup.size() > 1 && !keep) selected = choices(combined, false, nullptr, nullptr, true);
				} else {
					auto text = editorText(commitMessage);
					if (text.empty()) text = changelists.description(rows.front().group);
					if (text.empty()) text = rows.front().group;
					std::map<Changelists::Key, LineSelection> lines;
					std::vector<ChangeRow> included;
					if (!selectForDialog(rows, included, lines, text, L"Shelve Changes", L"Shelve Changes")) return;
					shelvesToSave.emplace(text, choices(included, false, nullptr, &lines, true));
				}
				if (shelvesToSave.empty()) return;
				std::vector<std::wstring> paths;
				for (const auto& batch : shelvesToSave) for (const auto& file : batch.second) {
					paths.push_back(file.change.path);
					if (!file.change.originalPath.empty()) paths.push_back(file.change.originalPath);
				}
				checkSaved(paths);
				runOperation<bool>(owner(), L"Shelve Changes", [source = snapshot, batches = std::move(shelvesToSave),
					selected = std::move(selected), keep](const std::atomic_bool& stop) {
					shelve(source, batches, selected, keep, stop);
					return true;
				});
				if (!silent && !keep) showSide(true);
				refresh();
			} catch (const std::exception& error) { issue(L"Shelve Changes", error); loadShelf(); refresh(); }
		}

		void savePatch(bool clipboard, std::function<std::string(const std::atomic_bool&)> produce)
		{
			using namespace GitWorkspace;
			std::wstring path;
			if (!clipboard) {
				std::vector<std::pair<std::wstring, std::wstring>> fields{{L"Save patch as", L""}};
				if (!prompt(owner(), L"Create Patch", L"", fields, L"Save") || fields[0].second.empty()) return;
				path = fields[0].second;
				if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES &&
					!confirm(owner(), L"Replace Patch", L"Replace " + path + L"?", L"Replace")) return;
			}
			const auto contents = runOperation<std::string>(owner(), L"Create Patch",
				[produce = std::move(produce), path](const std::atomic_bool& stop) {
					auto result = produce(stop);
					if (result.empty()) throw std::runtime_error("The selected files have no patch.");
					if (!path.empty()) exportPatch(path, result);
					return result;
				});
			if (clipboard && !copyText(hwnd, fromUtf8(contents))) throw std::runtime_error("Could not copy the patch to the clipboard.");
		}

		void createPatch(const std::vector<ChangeRow>& rows, bool clipboard = false)
		{
			using namespace GitWorkspace;
			try {
				const auto patchFiles = choices(rows, false);
				if (patchFiles.empty()) return;
				savePatch(clipboard, [source = snapshot, patchFiles](const std::atomic_bool& stop) {
					return patchContents(source, patchFiles, stop);
				});
			} catch (const std::exception& error) { issue(L"Create Patch", error); }
		}

		void exportShelf(bool clipboard)
		{
			using namespace GitWorkspace;
			try {
				auto selected = shelfSelection(chosenShelfFiles());
				if (selected.empty()) return;
				savePatch(clipboard, [source = snapshot, selected = std::move(selected)](const std::atomic_bool& stop) {
					return shelfPatchContents(source, selected, stop);
				});
			} catch (const std::exception& error) { issue(L"Create Patch", error); }
		}

		bool rollbackSelected(HWND parent, const std::vector<ChangeRow>& rows)
		{
			using namespace GitWorkspace;
			if (!oneRepository(rows)) return false;
			useRoot(rows.front().repository);
			const auto rollbackChoices = choices(rows, false, nullptr, nullptr, true);
			if (rollbackChoices.empty()) return false;
			std::vector<std::wstring> paths;
			for (const auto& file : rollbackChoices) {
				paths.push_back(file.change.path);
				if (!file.change.originalPath.empty()) paths.push_back(file.change.originalPath);
			}
			checkSaved(paths);
			if (!confirm(parent, L"Rollback Changes", L"Discard the selected local changes in " + std::to_wstring(rollbackChoices.size()) + L" file(s)?", L"Rollback")) return false;
			runOperation<bool>(parent, L"Rollback Changes", [source = snapshot, rollbackChoices](const std::atomic_bool& stop) {
				rollbackFiles(source, rollbackChoices, stop);
				return true;
			});
			return true;
		}

		void rollbackChanges(const std::vector<ChangeRow>& rows)
		{
			try {
				if (rollbackSelected(owner(), rows)) refresh();
			} catch (const std::exception& error) { issue(L"Rollback Changes", error); refresh(); }
		}

		enum class PatchChoice { Apply, Skip, Abort };

		PatchChoice resolveShelfFile(const GitWorkspace::Snapshot& source, GitWorkspace::ShelfApplication& item)
		{
			using namespace GitWorkspace;
			const auto& conflict = *item.conflict;
			PatchChoice choice = PatchChoice::Apply;
			auto abort = [&](HWND window) {
				const int result = chooseAction(window, L"Abort Applying Patch",
					L"Roll back the changes applied in this batch, or skip only this file?",
					L"Abort and Rollback", L"Skip", L"Continue Resolve");
				if (result == IDCANCEL) return false;
				choice = result == IDYES ? PatchChoice::Abort : PatchChoice::Skip;
				return true;
			};
			auto& target = item.edits.front().after;
			if (conflict.text) {
				auto output = mergeDialog(owner(), keymap, conflict, L"Local", L"Shelved", nullptr, abort);
				if (!output) return choice == PatchChoice::Apply ? PatchChoice::Skip : choice;
				target.present = true;
				target.bytes = std::move(*output);
			} else {
				for (;;) {
					const int result = chooseAction(owner(), L"Resolve Patch Conflict", conflict.path,
						conflict.hasTheirs ? L"Accept Shelved" : L"Delete File",
						conflict.hasOurs ? L"Accept Local" : L"Keep Deleted", L"Abort");
					if (result == IDCANCEL) {
						if (abort(owner())) return choice;
						continue;
					}
					if (result == IDNO) {
						item.edits.clear();
						return PatchChoice::Apply;
					}
					target.present = conflict.hasTheirs;
					target.bytes = std::move(item.conflict->theirs);
					break;
				}
			}
			item.conflict.reset();
			item.edits = runOperation<std::vector<WorkingEdit>>(owner(), L"Apply Patch Result",
				[source, edits = std::move(item.edits)](const std::atomic_bool&) mutable {
					writeWorkingFiles(source, edits, false);
					return std::move(edits);
				});
			return PatchChoice::Apply;
		}

		void unshelve(bool silent)
		{
			using namespace GitWorkspace;
			// The Shelf may refresh while a modal dialog is open. Keep the
			// selected identities and ordinals, not indices into the live tree.
			const auto selection = chosenShelfFiles();
			auto selected = shelfSelection(selection);
			if (selected.empty()) return;
			Snapshot source;
			source.root = snapshot.root;
			source.head = snapshot.head;
			std::wstring group = changelists.active;
			bool remove = removeAfterUnshelve;
			if (!silent) {
				std::optional<ShelfEntry> single;
				if (selection.size() == 1) {
					single = shelves[selection.begin()->first];
					group = single->name.substr(0, single->name.find_first_of(L"\r\n"));
				}
				if (!unshelveOptions(selected, single ? &*single : nullptr, group, remove)) return;
				removeAfterUnshelve = remove;
			}
			if (group == L"Merge Conflicts" || group == L"Unversioned Files") return;
			try {
				std::vector<std::wstring> paths;
				for (const auto& batch : selected) for (const auto& file : batch.files) {
					paths.push_back(file.path);
					if (!file.originalPath.empty()) paths.push_back(file.originalPath);
				}
				checkSaved(paths);
				std::map<size_t, std::vector<size_t>> applied;
				std::vector<std::vector<WorkingEdit>> undo;
				bool aborted = false;
				std::wstring errors;
				for (size_t i = 0; !aborted && i < selected.size(); ++i) {
					const auto& entry = selected[i];
					for (const auto& file : entry.files) {
						try {
							auto item = runOperation<ShelfApplication>(owner(), L"Unshelve",
								[source, id = entry.id, file](const std::atomic_bool& stop) {
									ShelfEntry target;
									target.id = id;
									return restoreShelfFile(source, target, file, stop);
								});
							if (item.conflict) {
								const auto decision = resolveShelfFile(source, item);
								if (decision == PatchChoice::Skip) continue;
								if (decision == PatchChoice::Abort) { aborted = true; break; }
							}
							applied[i].push_back(file.ordinal);
							if (!item.edits.empty()) undo.push_back(std::move(item.edits));
						} catch (const std::exception& error) {
							errors += file.title + L"\n" + fromUtf8(error.what()) + L"\n\n";
						}
					}
				}
				if (!errors.empty()) {
					const bool ask = !aborted && !applied.empty();
					const auto note = ask ? L"These files failed. Roll back the other changes applied in this batch?" :
						L"These files could not be restored. Their patches remain on the Shelf.";
					if (showDetails(owner(), L"Failed to Apply Patch", note, errors, ask ? L"Rollback" : nullptr, L"Keep Changes") && ask)
						aborted = true;
				}
				if (aborted) {
					// Revert in reverse order so several shelves can change one file.
					// Keep the patches available even if a newer edit blocks a rollback.
					applied.clear();
					if (!undo.empty()) {
						const auto failed = runOperation<std::wstring>(owner(), L"Rollback Applied Changes",
							[source, undo = std::move(undo)](const std::atomic_bool&) {
								std::wstring report;
								for (auto it = undo.rbegin(); it != undo.rend(); ++it) {
									try { writeWorkingFiles(source, *it, true); }
									catch (const std::exception& error) {
										report += it->front().before.path + L"\n" + fromUtf8(error.what()) + L"\n\n";
									}
								}
								return report;
							});
						if (!failed.empty()) showDetails(owner(), L"Rollback Failed",
							L"These files could not be rolled back. The patches remain on the Shelf.", failed);
					}
				}
				if (!applied.empty() && std::find(changelists.names.begin(), changelists.names.end(), group) == changelists.names.end())
					changelists.names.push_back(group);
				for (const auto& item : applied) {
					const auto& entry = selected[item.first];
					for (const auto& file : entry.files)
						if (std::find(item.second.begin(), item.second.end(), file.ordinal) != item.second.end())
							changelists.whole[file.path] = group;
					if (remove && !entry.restored && !entry.deleted) {
						try {
							runOperation<bool>(owner(), L"Update Shelf", [source, entry, numbers = item.second](const std::atomic_bool& stop) {
								finishUnshelve(source, entry, numbers, stop);
								return true;
							});
						} catch (const std::exception& error) { issue(L"Update Shelf", error); }
					}
				}
				loadShelf(); refresh();
			} catch (const std::exception& error) { issue(L"Unshelve", error); loadShelf(); refresh(); }
		}

		bool unshelveOptions(std::vector<GitWorkspace::ShelfEntry>& selected, const GitWorkspace::ShelfEntry* single, std::wstring& group, bool& remove)
		{
			using namespace GitWorkspace;
			Modal dialog;
			FileSelector selector;
			auto& list = selector.rows;
			Button apply, cancel, keep, choose, diff;
			Menu options;
			options.keymap = &keymap;
			RECT master{};
			HWND target = nullptr;
			RECT frame{};
			std::vector<bool> included;
			if (single) {
				std::set<size_t> ordinals;
				for (const auto& file : selected.front().files) ordinals.insert(file.ordinal);
				for (const auto& file : single->files) included.push_back(ordinals.count(file.ordinal) != 0);
			}
			auto update = [&] {
				const auto name = editorText(target);
				if (single) InvalidateRect(dialog.window, &master, FALSE);
				EnableWindow(apply.window(), Changelists::valid(name) &&
					(!single || std::find(included.begin(), included.end(), true) != included.end()));
			};
			auto showDiff = [&] {
				const auto rows = selector.selected();
				if (!single || rows.empty()) return;
				try {
					DiffSelection comparison;
					if (rows.size() == 1) {
						comparison.index = static_cast<size_t>(rows.front());
						for (const auto& file : single->files) comparison.files.push_back(shelfRequest(*single, file));
					} else for (int index : rows) comparison.files.push_back(shelfRequest(*single, single->files[index]));
					viewPatch(dialog.window, editor, rows.size() == 1 ? single->files[rows.front()].title : single->name, std::move(comparison));
				} catch (const std::exception& error) { showDetails(dialog.window, L"Show Diff", {}, fromUtf8(error.what())); }
			};
			dialog.accept = [&] {
				if (!IsWindowEnabled(apply.window())) return;
				group = editorText(target);
				remove = keep.checked;
				if (single) {
					auto& result = selected.front().files;
					result.clear();
					for (size_t i = 0; i < included.size(); ++i)
						if (included[i]) result.push_back(single->files[i]);
				}
				dialog.finish(true);
			};
			dialog.init = [&] {
				if (single) {
					selector.create(dialog.window, dialog.instance, dialog.font, 7, L"Files to Unshelve");
					dialog.button(diff, 9, L"Show Diff", showDiff);
					diff.framed = true;
					selector.state = [&](int i) { return included[i] ? 2 : 0; };
					selector.include = [&](const std::vector<int>& indices, bool value) {
						for (int index : indices) included[index] = value;
						update();
					};
					selector.onSelect = [&](int) { EnableWindow(diff.window(), !selector.selected().empty()); };
					selector.open = [&](int) { showDiff(); };
					dialog.bindInput(list.window(), false);
					dialog.shortcut = [&](HWND input, UINT, WPARAM key, LPARAM param) {
						if (input != list.window()) return false;
						bool consumed = false;
						const auto id = keymap.action(KeyStroke::current(key),
							{GitCommand::ShowDiff, GitCommand::StandaloneDiff, GitCommand::ExpandFiles, GitCommand::CollapseFiles, GitCommand::GroupFiles},
							(param & (1LL << 30)) != 0, consumed);
						if (id != GitCommand::None && !selector.handle(id)) showDiff();
						return consumed;
					};
					list.onMenu = [&](POINT at) {
						options.open(at, list.window(), {{L"Show Diff", !selector.selected().empty(), showDiff, GitCommand::ShowDiff}}, dialog.font);
					};
					std::vector<CommitFile> files;
					for (const auto& file : single->files) files.push_back({L"M", file.path, file.originalPath});
					selector.files(std::move(files), static_cast<int>(std::find(included.begin(), included.end(), true) - included.begin()));
				}
				target = createText(dialog.window, dialog.instance, 5, L"Changelist");
				textStyle(target, dialog.font);
				editorText(target, group);
				dialog.bindInput(target);
				options.create(dialog.window, dialog.instance);
				dialog.button(choose, 8, L"Choose Changelist", Icon::Down, [&] {
					std::vector<Menu::Item> items;
					for (const auto& name : changelists.names) items.push_back({name, true, [&, name] { editorText(target, name); }});
					options.open(below(target), target, std::move(items), dialog.font);
				});
				dialog.button(keep, 6, L"Remove successfully applied files from Shelf", [&] { keep.checked = !keep.checked; keep.repaint(); });
				keep.checkbox = true;
				keep.checked = remove;
				dialog.button(apply, IDOK, L"Unshelve", dialog.accept);
				dialog.button(cancel, IDCANCEL, L"Cancel", [&] { dialog.finish(false); });
				apply.primary = cancel.framed = true;
				update();
			};
			dialog.layout = [&] {
				RECT rc{}; GetClientRect(dialog.window, &rc);
				if (single) {
					master = {pixels(12), pixels(6), rc.right - pixels(190), pixels(33)};
					selector.layoutTools(master.right, pixels(7));
					place(diff.window(), rc.right - pixels(102), pixels(6), pixels(90), pixels(26));
					place(list.window(), pixels(12), pixels(36), rc.right - pixels(24), rc.bottom - pixels(160));
				}
				frame = {pixels(104), rc.bottom - pixels(113), rc.right - pixels(12), rc.bottom - pixels(86)};
				place(target, frame.left + pixels(2), frame.top + pixels(3), frame.right - frame.left - pixels(28), pixels(22));
				place(choose.window(), frame.right - pixels(25), frame.top + 1, pixels(24), pixels(24));
				place(keep.window(), pixels(7), rc.bottom - pixels(79), rc.right - pixels(18), pixels(25));
				place(apply.window(), rc.right - pixels(199), rc.bottom - pixels(38), pixels(99), pixels(27));
				place(cancel.window(), rc.right - pixels(92), rc.bottom - pixels(38), pixels(80), pixels(27));
			};
			dialog.paint = [&](HDC dc) {
				if (single) {
					const auto count = static_cast<size_t>(std::count(included.begin(), included.end(), true));
					drawCheckBox(dc, master.left + pixels(5), (master.top + master.bottom) / 2,
						!count ? 0 : count == included.size() ? 2 : 1);
					Appearance::label(dc, {master.left + pixels(27), master.top, master.right, master.bottom},
						single->name + L"   " + std::to_wstring(count) + L" / " + std::to_wstring(included.size()), Appearance::text());
				}
				Appearance::label(dc, {pixels(12), frame.top, pixels(100), frame.bottom}, L"Changelist", Appearance::text());
				SetDCBrushColor(dc, Appearance::border());
				FrameRect(dc, &frame, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
			};
			dialog.event = [&](UINT msg, WPARAM, LPARAM l) {
				if (msg == WM_NOTIFY && reinterpret_cast<SCNotification*>(l)->nmhdr.code == SCN_MODIFIED) update();
				if (single && msg == WM_LBUTTONDOWN && PtInRect(&master, POINT{GET_X_LPARAM(l), GET_Y_LPARAM(l)})) {
					const bool all = std::find(included.begin(), included.end(), false) == included.end();
					std::fill(included.begin(), included.end(), !all);
					list.repaint();
					update();
					return true;
				}
				return false;
			};
			return dialog.run(owner(), L"Unshelve Changes", single ? 630 : 485, single ? 429 : 177);
		}

		std::vector<GitWorkspace::Menu::Item> shelfActions()
		{
			using namespace GitWorkspace;
			const auto selected = chosenShelfFiles();
			const bool exists = !selected.empty();
			std::vector<Menu::Item> items{
				{L"Show Diff", exists, [this] { showShelfPatch(); }, GitCommand::ShowDiff},
				{L"Unshelve", exists, [this] { unshelve(false); }, GitCommand::Unshelve},
				{L"Unshelve Silently", exists, [this] { unshelve(true); }, GitCommand::UnshelveSilently},
				{L"Import Patches", true, [this] {
					std::vector<std::pair<std::wstring, std::wstring>> input{{L"Patch file", L""}};
					if (!prompt(owner(), L"Import Patch to Shelf", L"", input, L"Import") || input[0].second.empty()) return;
					try {
						runOperation<bool>(owner(), L"Import Patch", [source = snapshot, path = input[0].second](const std::atomic_bool& stop) {
							importPatch(source, path, stop);
							return true;
						});
						loadShelf();
					} catch (const std::exception& error) { issue(L"Import Patch", error); }
				}, GitCommand::ImportPatch},
				{Menu::Toggle{L"Show Already Unshelved and Deleted", showShelfHistory}, true,
					[this] { showShelfHistory = !showShelfHistory; populateShelfRows(); }, GitCommand::ShowDeleted},
			};
			if (selected.size() == 1) {
				const auto shelf = shelves[selected.begin()->first];
				items.push_back({L"Rename", true, [this, shelf] { editShelf(shelf, -1); }, GitCommand::RenameShelf});
				if (shelf.deleted || shelf.restored) items.push_back({L"Restore Shelf", true, [this, shelf] { editShelf(shelf, 0); }, GitCommand::RestoreShelf});
				if (!shelf.deleted) items.push_back({L"Delete", true, [this, shelf] { editShelf(shelf, 2); }, GitCommand::DeleteShelf});
			}
			items.push_back({L"Compare with Local", exists, [this] { showShelfPatch(true); }, GitCommand::DiffLocal});
			items.push_back({L"Show Diff in Separate Window", exists, [this] { showShelfPatch(false, true); }, GitCommand::StandaloneDiff});
			items.push_back({L"Create Patch", exists, [this] { exportShelf(false); }, GitCommand::ExportPatch});
			items.push_back({L"Create Patch to Clipboard", exists, [this] { exportShelf(true); }, GitCommand::CopyPatch});
			return items;
		}

		void editShelf(const GitWorkspace::ShelfEntry& shelf, int state)
		{
			using namespace GitWorkspace;
			std::wstring name;
			if (state == -1) {
				std::vector<std::pair<std::wstring, std::wstring>> input{{L"Name", shelf.name}};
				if (!prompt(owner(), L"Rename Shelf", L"", input, L"Rename") || input[0].second.empty()) return;
				name = input[0].second;
			}
			if (state == 2 && !confirm(owner(), L"Delete Shelf", L"Move " + shelf.name + L" to the deleted list?", L"Delete")) return;
			try {
				runOperation<bool>(owner(), L"Update Shelf", [source = snapshot, shelf, state, name](const std::atomic_bool& stop) {
					changeShelf(source, shelf, name, state, stop);
					return true;
				});
				loadShelf();
			} catch (const std::exception& error) { issue(L"Update Shelf", error); }
		}

		void resolveConflicts(std::vector<std::wstring> paths = {},
			GitWorkspace::ConflictAction action = GitWorkspace::ConflictAction::List)
		{
			using namespace GitWorkspace;
			const auto source = snapshot;
			if (source.root.empty()) return;
			if (action == ConflictAction::List)
				for (const auto& file : source.changes) if (file.conflict) paths.push_back(file.path);
			if (paths.empty()) return;
			try {
				const bool complete = resolveFiles(owner(), keymap, source, paths, action,
					[this, root = source.root](const auto& files) { checkSaved(files, false, root); });
				if (complete && ownedRebase && source.operation == Operation::Rebase) {
					runGitAction(L"Continue Rebase", {L"rebase", L"--continue"}, true, true, true);
					return;
				}
			} catch (const std::exception& error) { issue(L"Resolve Conflicts", error); }
			refresh();
		}

		void revertResolved(const std::vector<std::wstring>& paths)
		{
			using namespace GitWorkspace;
			const auto source = snapshot;
			try {
				checkSaved(paths);
				auto resolved = runOperation<std::vector<ResolvedFile>>(owner(), L"Read Resolved Files",
					[source, paths](const std::atomic_bool& stop) { return readResolved(source, paths, stop); });
				std::wstring names;
				for (const auto& path : paths) names += path + L"\r\n";
				if (!showDetails(owner(), L"Revert Resolved Files",
					L"Reopen the original conflicts? This replaces the current working and staged versions.", names, L"Revert")) return;
				checkSaved(paths, false, source.root);
				runOperation<bool>(owner(), L"Revert Resolved Files",
					[source, resolved = std::move(resolved)](const std::atomic_bool& stop) {
						reopenConflicts(source, resolved, stop);
						return true;
					});
			} catch (const std::exception& error) { issue(L"Revert Resolved Files", error); }
			refresh();
		}

		bool restoreSavedChanges(const std::wstring& root)
		{
			if (savedChanges.empty()) return true;
			const auto saved = std::move(savedChanges);
			savedChanges.clear();
			try {
				GitWorkspace::runOperation<bool>(owner(), L"Restore Local Changes", [root, saved](const std::atomic_bool& stop) {
					GitWorkspace::restoreLocalChanges(root, saved, stop);
					return true;
				});
			} catch (const std::exception& error) {
				GitWorkspace::showDetails(owner(), L"Restore Local Changes",
					L"Git could not restore all saved changes. Check Git Stash and the working tree.",
					saved + L"\n\n" + GitWorkspace::fromUtf8(error.what()));
				return false;
			}
			return true;
		}

		bool gitOperation(const std::wstring& title, std::function<std::string(const std::atomic_bool&)> work,
			bool resolve, bool manageOperation, std::wstring* updated = nullptr, bool refreshAfter = true)
		{
			using namespace GitWorkspace;
			const auto root = snapshot.root;
			std::wstring error;
			bool complete = true;
			try {
				auto output = runOperation<std::string>(owner(), title, std::move(work));
				if (!output.empty()) status(fromUtf8(output));
			} catch (const std::exception& failed) { error = fromUtf8(failed.what()); }
			if (manageOperation || !savedChanges.empty() || (resolve && !error.empty())) {
				try {
					auto current = runOperation<Snapshot>(owner(), L"Read Repository State", [root](const std::atomic_bool& stop) {
						return readRepository(root, stop);
					});
					const bool conflict = std::any_of(current.changes.begin(), current.changes.end(), [](const auto& file) { return file.conflict; });
					if (manageOperation) ownedRebase = current.operation == Operation::Rebase;
					complete = current.operation == Operation::None && !conflict;
					if (complete && !savedChanges.empty()) complete = restoreSavedChanges(root);
					if (complete && updated) *updated = current.head;
					if (resolve && conflict) {
						snapshot = std::move(current);
						populateChanges();
						resolveConflicts();
						return false;
					}
				} catch (const std::exception& failed) {
					if (!error.empty()) error += L"\n";
					error += fromUtf8(failed.what());
				}
			}
			if (!error.empty()) showDetails(owner(), title, L"Git reported an error.", error);
			if (refreshAfter) refresh();
			return error.empty() && complete;
		}

		void runGitAction(const std::wstring& title, const std::vector<std::wstring>& args, bool writeWorktree,
			bool resolve = false, bool startedRebase = false)
		{
			const auto root = snapshot.root;
			if (root.empty()) return;
			try {
				if (writeWorktree) checkSaved({}, true);
				gitOperation(title, [root, args](const std::atomic_bool& stop) {
					return GitWorkspace::gitCommand(root, args, stop);
				}, resolve, startedRebase);
			} catch (const std::exception& error) { issue(title.c_str(), error); }
		}

		void operationActions(std::vector<GitWorkspace::Menu::Item>& items)
		{
			using namespace GitWorkspace;
			const auto state = snapshot.operation;
			const bool conflicts = std::any_of(snapshot.changes.begin(), snapshot.changes.end(), [](const auto& entry) { return entry.conflict; });
			if (state == Operation::None) return;
			const bool rebase = state == Operation::Rebase;
			const bool merge = state == Operation::Merge;
			const bool pick = state == Operation::CherryPick;
			const std::wstring name = rebase ? L"Rebase" : merge ? L"Merge" : pick ? L"Cherry-Pick" : L"Revert";
			const std::wstring verb = rebase ? L"rebase" : merge ? L"merge" : pick ? L"cherry-pick" : L"revert";
			const auto resume = rebase ? GitCommand::ContinueRebase : merge ? GitCommand::CommitMerge : pick ? GitCommand::ContinueCherryPick : GitCommand::None;
			const auto abort = rebase ? GitCommand::AbortRebase : merge ? GitCommand::AbortMerge : pick ? GitCommand::AbortCherryPick : GitCommand::AbortRevert;
			const auto label = merge ? std::wstring(L"Commit Merge") : L"Continue " + name;
			items.push_back({label, !conflicts, [this, label, verb, rebase] {
				runGitAction(label, {verb, L"--continue"}, true, true, rebase);
			}, resume});
			if (rebase) items.push_back({L"Skip Commit", true, [this] {
				if (confirm(owner(), L"Skip Commit", L"Skip the current commit and continue rebasing?", L"Skip"))
					runGitAction(L"Skip Commit", {L"rebase", L"--skip"}, true, true, true);
			}, GitCommand::SkipCommit});
			items.push_back({L"Abort " + name, true, [this, name, verb, rebase] {
				if (confirm(owner(), L"Abort " + name, L"Abort the current operation and return to the previous state?", L"Abort"))
					runGitAction(L"Abort " + name, {verb, L"--abort"}, true, false, rebase);
			}, abort});
		}

		void startRebase(const GitWorkspace::Snapshot& source, const GitWorkspace::RebasePlan& plan, bool autosquash)
		{
			using namespace GitWorkspace;
			checkSaved({}, true);
			if (std::any_of(source.changes.begin(), source.changes.end(), [](const Change& file) { return file.index != '?'; })) {
				if (!confirm(owner(), L"Local Changes", L"Save tracked changes to Git Stash and restore them with their staging state after the rebase?", L"Stash and Rebase")) {
					refresh();
					return;
				}
				savedChanges = runOperation<std::wstring>(owner(), L"Save Local Changes", [source, first = plan.first](const std::atomic_bool& stop) {
					return saveLocalChanges(source, first, stop);
				});
			}
			gitOperation(L"Rebase", [source, plan, autosquash](const std::atomic_bool& stop) {
				executeRebase(source, plan, autosquash, stop);
				return std::string{};
			}, true, true);
		}

		void undoCommit(const GitWorkspace::RebasePlan& plan)
		{
			using namespace GitWorkspace;
			const auto& last = plan.entries.front();
			ChangelistDraft draft{last.subject, last.message, false};
			if (!stagingMode) {
				if (!editChangelist(owner(), changelists, draft, true)) return;
			} else if (!confirm(owner(), L"Undo Commit", L"Return the latest commit's changes to the staging area?", L"Undo")) return;
			const auto paths = runOperation<std::vector<CommitFile>>(owner(), L"Undo Commit",
				[source = snapshot, first = plan.first, parent = plan.upstream](const std::atomic_bool& stop) {
					checkHistoryTarget(source, first, stop);
					auto affected = compareRevisions(source.root, parent, first, stop);
					gitCommand(source.root, {L"reset", L"--soft", parent}, stop);
					return affected;
				});
			if (!stagingMode) {
				++listGeneration;
				changelists.save(draft);
				for (const auto& path : paths) {
					Change change;
					change.path = path.path;
					changelists.moveAll(change, draft.name);
				}
			}
			const auto previous = editorText(commitMessage);
			if (!previous.empty() && previous != last.message) messageHistory.push_back(previous);
			if (amend && commitAuthor == amend->author) commitAuthor = previousAmendAuthor;
			amend.reset();
			editorText(commitMessage, last.message);
			openCommit();
			refresh();
		}

		void autosquashCommit(const GitWorkspace::RebasePlan& plan, bool fixup)
		{
			using namespace GitWorkspace;
			CommitDraft draft;
			draft.target = plan.first;
			draft.message = (fixup ? L"fixup! " : L"squash! ") + plan.entries.front().subject;
			bool rebase = false;
			const auto title = fixup ? L"Fixup Commit" : L"Squash into Commit";
			if (stagingMode) {
				if (!editCommitMessage(owner(), title, L"Commit", draft.message)) return;
			} else {
				const auto groups = groupedChanges();
				if (!selectForDialog(groups.at(changelists.active), draft.rows, draft.lines, draft.message, title, L"Commit", &rebase)) return;
			}
			if (!performCommit(false, false, &draft)) return;
			if (!rebase) { refresh(); return; }
			const auto current = runOperation<Snapshot>(owner(), L"Read Repository State", [root = snapshot.root](const std::atomic_bool& stop) {
				return readRepository(root, stop);
			});
			startRebase(current, plan, true);
		}

		void editHistory(GitWorkspace::HistoryAction action, const std::vector<std::wstring>& hashes)
		{
			using namespace GitWorkspace;
			if (loading || hashes.empty() || snapshot.operation != Operation::None) return;
			try {
				auto plan = runOperation<RebasePlan>(owner(), L"Read Commit History", [source = snapshot, hashes, action](const std::atomic_bool& stop) {
					return readRebasePlan(source, hashes, action, stop);
				});
				if (plan.upstream.empty() && !confirm(owner(), L"Initial Commit", L"The selection includes the initial commit. Continue?", L"Continue")) return;
				auto& first = plan.entries.front();
				if (action == HistoryAction::Undo) { undoCommit(plan); return; }
				if (action == HistoryAction::Fixup || action == HistoryAction::SquashInto) {
					autosquashCommit(plan, action == HistoryAction::Fixup);
					return;
				}
				if (action == HistoryAction::Reword) {
					auto message = first.message;
					if (!editCommitMessage(owner(), L"Edit Commit Message", L"OK", message) || message == first.message) return;
					if (plan.first == snapshot.head) {
						runOperation<bool>(owner(), L"Edit Commit Message", [source = snapshot, message](const std::atomic_bool& stop) {
							rewordHead(source, message, stop);
							return true;
						});
						refresh();
						return;
					}
					first.message = std::move(message);
					first.step = RebaseStep::Reword;
				} else if (action == HistoryAction::Drop) {
					std::wstring selected;
					for (const auto& entry : plan.entries) if (entry.selected)
						selected += entry.hash.substr(0, 10) + L"  " + entry.subject + L"\n";
					if (!showDetails(owner(), L"Drop Commits", L"Remove the following commits from the current branch?", selected, L"Drop", L"Cancel")) return;
				} else if (action == HistoryAction::Squash) {
					for (size_t i = 1; i < plan.entries.size(); ++i)
						if (plan.entries[i].selected) first.message += L"\n\n" + plan.entries[i].message;
					if (!editCommitMessage(owner(), L"Squash Commits", L"Squash", first.message)) return;
					first.step = RebaseStep::Reword;
				} else if (!editRebasePlan(owner(), editor, snapshot.root, keymap, plan)) return;
				startRebase(snapshot, plan, false);
			} catch (const std::exception& error) { issue(L"Edit History", error); refresh(); }
		}

		static std::wstring branchName(const std::wstring& ref)
		{
			if (ref.compare(0, 5, L"refs/") != 0) return ref;
			return ref.substr(ref.find(L'/', 5) + 1);
		}

		void makeRef(const std::wstring& start, bool tag)
		{
			using namespace GitWorkspace;
			std::vector<std::pair<std::wstring, std::wstring>> fields{{tag ? L"Tag name" : L"Branch name", L""}};
			std::pair<std::wstring, bool> checkoutOption{L"Checkout branch", true};
			if (!prompt(owner(), tag ? L"New Tag" : L"New Branch", L"", fields, L"Create", tag ? nullptr : &checkoutOption)) return;
			const auto name = fields[0].second;
			if (name.empty() || name[0] == L'-' || name.find_first_of(L"\r\n") != std::wstring::npos) {
				confirm(owner(), tag ? L"New Tag" : L"New Branch", L"Enter a valid name.");
				return;
			}
			if (tag) runGitAction(L"New Tag", {L"tag", L"--", name, start}, false);
			else if (checkoutOption.second) runGitAction(L"New Branch", {L"switch", L"-c", name, start}, true);
			else runGitAction(L"New Branch", {L"branch", L"--", name, start}, false);
		}

		void compareCommits(const std::wstring& before, const std::wstring& after)
		{
			using namespace GitWorkspace;
			if (before.empty() || after.empty()) return;
			try {
				const auto root = snapshot.root;
				const auto comparedFiles = runOperation<std::vector<CommitFile>>(owner(), L"Compare Revisions", [root, before, after](const std::atomic_bool& stop) {
					return compareRevisions(root, before, after, stop);
				});
				DiffSelection selection;
				for (const auto& file : comparedFiles) {
					DiffRequest request;
					request.root = root;
					request.left = {file.status[0] == L'A' ? L"" : before, file.originalPath.empty() ? file.path : file.originalPath, before.substr(0, 10)};
					request.right = {file.status[0] == L'D' ? L"" : after, file.path, after.substr(0, 10)};
					selection.files.push_back(std::move(request));
				}
				if (selection.files.empty()) { status(L"Revisions have identical files."); return; }
				openDiff(std::move(selection), editor, GetDlgCtrlID(log.window()), true);
			} catch (const std::exception& error) { issue(L"Compare Revisions", error); }
		}

		void compareWithLocal(GitWorkspace::CommitFile file, bool before = false)
		{
			using namespace GitWorkspace;
			DiffRequest request;
			request.root = repository(file.repository).snapshot.root;
			if (before) {
				file.revision = file.parent;
				if (!file.originalPath.empty()) file.path = file.originalPath;
				file.status = L"M";
			}
			request.left = {file.status[0] == L'D' ? L"" : file.revision, file.path, file.revision.substr(0, 10)};
			request.right = {L"", file.path, L"Local"};
			const auto local = request.root + L"\\" + file.path;
			const auto attributes = GetFileAttributesW(local.c_str());
			if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) request.workingFile = local;
			std::replace(request.workingFile.begin(), request.workingFile.end(), L'/', L'\\');
			try { openDiff({{std::move(request)}, 0}, editor, GetDlgCtrlID(files.window()), true); }
			catch (const std::exception& error) { issue(L"Compare with Local", error); }
		}

		GitWorkspace::Ref headRef() const
		{
			for (const auto& ref : snapshot.refs) if (ref.local() && ref.shortName() == snapshot.branch) return ref;
			GitWorkspace::Ref head;
			head.name = L"HEAD";
			head.hash = snapshot.head;
			return head;
		}

		static bool isCurrent(const GitWorkspace::Snapshot& source, const GitWorkspace::Ref& ref)
		{
			return ref.name == L"HEAD" || (ref.local() && ref.shortName() == source.branch);
		}
		bool isCurrent(const GitWorkspace::Ref& ref) const { return isCurrent(snapshot, ref); }

		static bool hasUpstream(const GitWorkspace::Ref& ref)
		{
			return ref.local() && !ref.trackingRemote.empty() && !ref.trackingRef.empty();
		}

		bool canUpdate(const std::vector<GitWorkspace::Ref>& refs) const
		{
			return !refs.empty() && snapshot.operation == GitWorkspace::Operation::None &&
				std::all_of(refs.begin(), refs.end(), hasUpstream);
		}

		void enableBranchActions()
		{
			if (!newBranch.window()) return;
			const auto refs = selectedBranches();
			const bool head = highlightedRefs.count(L"HEAD") != 0;
			const bool one = refs.size() == 1 && !head;
			const bool idle = !loading && snapshot.operation == GitWorkspace::Operation::None;
			EnableWindow(newBranch.window(), !snapshot.head.empty() && (one || (head && refs.empty())));
			EnableWindow(checkoutBranch.window(), idle && one && !isCurrent(refs.front()));
			EnableWindow(deleteBranch.window(), !head && !loading && GitWorkspace::canDeleteRefs(snapshot, refs));
			EnableWindow(compareBranch.window(), !snapshot.head.empty() && std::any_of(refs.begin(), refs.end(),
				[this](const auto& ref) { return !isCurrent(ref) && !ref.tag(); }));
			EnableWindow(favoriteBranch.window(), !refs.empty());
			EnableWindow(updateBranches.window(), !head && !loading && canUpdate(refs));
			EnableWindow(fetchBranches.window(), !loading && !snapshot.remotes.empty());
			favoriteBranch.checked = !refs.empty() && std::all_of(refs.begin(), refs.end(), [&](const auto& ref) {
				return branchDisplay.favorites.count(ref.name) != 0;
			});
			favoriteBranch.setContent(favoriteBranch.checked ? Icon::Favorite : Icon::FavoriteOutline);
		}

		void compareBranches(const GitWorkspace::Ref& from, const GitWorkspace::Ref& to)
		{
			if (from.hash.empty() || to.hash.empty() || from.name == to.name) return;
			try { openWorkspace(editor, snapshot.root, from.name, to.name); }
			catch (const std::exception& error) { issue(L"Compare Branches", error); }
		}

		void compareSelected()
		{
			const auto current = headRef();
			for (const auto& ref : selectedBranches()) if (!ref.tag() && !isCurrent(ref)) compareBranches(current, ref);
		}

		bool changeBranchDisplay(size_t index, GitWorkspace::BranchDisplay next)
		{
			auto& state = repository(index);
			if (!state.displayError.empty()) { status(state.displayError); return false; }
			try { GitWorkspace::saveBranchDisplay(state.snapshot, next); }
			catch (const std::exception& error) { issue(L"Git Branches", error); return false; }
			const bool redraw = next.tags != state.branchDisplay.tags || next.group != state.branchDisplay.group ||
				next.favorites != state.branchDisplay.favorites;
			state.branchDisplay = std::move(next);
			if (redraw && !otherLog) populateBranches();
			// An already-running refresh may have read the previous preferences.
			if (loading || (lowerLog && otherLog->loading)) refresh();
			return true;
		}

		bool changeBranchDisplay(GitWorkspace::BranchDisplay next)
		{
			return changeBranchDisplay(activeRoot, std::move(next));
		}

		void toggleFavorites()
		{
			auto next = branchDisplay;
			const auto selected = selectedBranches();
			if (selected.empty()) return;
			const bool add = std::any_of(selected.begin(), selected.end(), [&](const auto& ref) {
				return !next.favorites.count(ref.name);
			});
			for (const auto& ref : selected) {
				if (add) next.favorites.insert(ref.name);
				else next.favorites.erase(ref.name);
			}
			changeBranchDisplay(std::move(next));
		}

		void expandBranchTree(bool expand)
		{
			for (auto& node : branchTree.nodes) node.expanded = expand;
			branchTree.rebuild(branches);
			treeSelection.clear();
			highlightedRefs.clear();
			enableBranchActions();
		}

		void toggleBranches()
		{
			branchesHidden = !branchesHidden;
			hideBranches.setContent(branchesHidden ? Icon::Forward : Icon::Backward);
			resize();
			focus(branchesHidden ? log.window() : branches.window());
		}

		std::vector<GitWorkspace::Menu::Item> branchSettings()
		{
			const auto check = [](bool enabled, const wchar_t* name) { return Menu::Toggle{name, enabled}; };
			return {
				{L"Git Repositories...", !loading && !project.paths.empty(), [this] {
					try { if (GitWorkspace::editRepositories(owner(), project)) refresh(); }
					catch (const std::exception& error) { issue(L"Git Repositories", error); }
				}},
				{check(branchClick == BranchClick::Filter, L"Change Branch Filter on Selection"), true, [this] {
					branchClick = branchClick == BranchClick::Filter ? BranchClick::None : BranchClick::Filter;
				}, GitCommand::FilterOnSelect},
				{check(branchClick == BranchClick::Navigate, L"Navigate to Branch on Selection"), true, [this] {
					branchClick = branchClick == BranchClick::Navigate ? BranchClick::None : BranchClick::Navigate;
				}, GitCommand::NavigateOnSelect},
				{check(branchDisplay.group, L"Group by Directory"), true, [this] {
					auto next = branchDisplay; next.group = !next.group; changeBranchDisplay(std::move(next));
				}, GitCommand::GroupBranches},
				{check(branchDisplay.tags, L"Show Tags"), true, [this] {
					auto next = branchDisplay; next.tags = !next.tags; changeBranchDisplay(std::move(next));
				}, GitCommand::ShowTags},
				{L"Expand All", true, [this] { expandBranchTree(true); }, GitCommand::ExpandFiles},
				{L"Collapse All", true, [this] { expandBranchTree(false); }, GitCommand::CollapseFiles},
				{L"Hide Branches", true, [this] { toggleBranches(); }, GitCommand::ToggleBranches}
			};
		}

		void deleteSelection(const std::vector<GitWorkspace::Ref>& refs)
		{
			using namespace GitWorkspace;
			if (!canDeleteRefs(snapshot, refs)) return;
			std::wstring message = L"Delete the selected references?";
			for (const auto& ref : refs)
				message += L"\n" + std::wstring(ref.local() ? L"Local branch " : ref.tag() ? L"Tag " : L"Remote branch ") + ref.shortName();
			if (!confirm(owner(), L"Delete References", message, L"Delete")) return;
			gitOperation(L"Delete References", [source = snapshot, refs](const std::atomic_bool& stop) {
				deleteRefs(source, refs, stop);
				return std::string{};
			}, false, false);
		}

		void updateSelected(const std::vector<GitWorkspace::Ref>& refs)
		{
			using namespace GitWorkspace;
			if (!canUpdate(refs)) return;
			try {
				std::vector<Ref> others;
				bool includeCurrent = false;
				for (const auto& ref : refs) {
					if (isCurrent(ref)) includeCurrent = true;
					else {
						if (!ref.worktree.empty()) checkSaved({}, true, ref.worktree);
						others.push_back(ref);
					}
				}
				if (!others.empty()) runOperation<bool>(owner(), L"Update Selected Branches", [source = snapshot, others](const std::atomic_bool& stop) {
					updateOtherBranches(source, others, stop);
					return true;
				});
				if (includeCurrent) updateCurrentBranch();
				if (!others.empty()) refresh();
			} catch (const std::exception& error) { issue(L"Update Selected Branches", error); refresh(); }
		}

		void switchBranch(const GitWorkspace::Ref& ref, bool ontoCurrent = false, bool update = false)
		{
			using namespace GitWorkspace;
			if (isCurrent(ref)) return;
			if (!ref.worktree.empty()) { openWorkspace(editor, ref.worktree, {}, {}); return; }
			if (snapshot.operation != Operation::None) return;
			try {
				CheckoutPlan plan;
				if (!planCheckout(owner(), snapshot, ref, plan)) return;
				if (!plan.openPath.empty()) {
					openWorkspace(editor, plan.openPath, {}, {});
					return;
				}
				checkSaved({}, true);
				if (ontoCurrent) {
					if (!confirm(owner(), L"Checkout and Rebase", L"Check out " + plan.local + L" and rebase it onto " +
						snapshot.branch + L"?", L"Rebase")) return;
					if (!plan.rebase.empty() && plan.rebase != snapshot.head)
						throw std::runtime_error("Rebase the local branch on its remote before rebasing it onto the current branch.");
					plan.rebase = snapshot.head;
				}
				if (!plan.rebase.empty() && std::any_of(snapshot.changes.begin(), snapshot.changes.end(),
					[](const auto& file) { return file.index != '?'; })) {
					if (!confirm(owner(), L"Local Changes", L"Save tracked changes to Git Stash and restore them after the rebase?", L"Stash and Rebase")) return;
					savedChanges = runOperation<std::wstring>(owner(), L"Save Local Changes", [source = snapshot](const std::atomic_bool& stop) {
						return saveLocalChanges(source, {}, stop);
					});
				}
				const bool success = gitOperation(L"Checkout", [source = snapshot, ref, plan](const std::atomic_bool& stop) {
					return checkout(source, ref, plan, stop);
				}, true, !plan.rebase.empty());
				if (success && update) updateCurrentBranch();
			} catch (const std::exception& error) { issue(L"Checkout", error); refresh(); }
		}

		void createWorktree(const GitWorkspace::Ref& ref)
		{
			try {
				const auto source = snapshot;
				const auto path = GitWorkspace::createWorkingTree(owner(), source, ref);
				if (!path.empty()) { refresh(); openWorkspace(editor, path, {}, {}); }
			} catch (const std::exception& error) { issue(L"New Worktree", error); }
		}

		void referenceActions(std::vector<GitWorkspace::Menu::Item>& items, const GitWorkspace::Ref& ref,
			const GitWorkspace::Snapshot& source)
		{
			using namespace GitWorkspace;
			const auto name = ref.shortName();
			const bool current = isCurrent(source, ref), linked = !current && !ref.worktree.empty();
			const bool idle = !loading && source.operation == Operation::None;
			const bool hasHead = !source.head.empty();
			if (!current) {
				if (linked) items.push_back({L"Open Worktree", true, [this, ref] { switchBranch(ref); }, GitCommand::CheckoutWorktree});
				else items.push_back({L"Checkout", idle, [this, ref] { switchBranch(ref); }, GitCommand::Checkout});
				if (!ref.tag()) items.push_back({L"Compare with Current", hasHead, [this, ref] {
					compareBranches(headRef(), ref);
				}, GitCommand::CompareBranch});
			}
			items.push_back({L"New Branch from Selected...", true, [this, ref] { makeRef(ref.hash, false); }, GitCommand::CheckoutNew});
			if (!current && !ref.tag()) {
				items.push_back({L"Merge into Current", idle && hasHead, [this, ref, name] {
					if (confirm(owner(), L"Merge", L"Merge " + name + L" into " + snapshot.branch + L"?", L"Merge"))
						runGitAction(L"Merge", {L"merge", L"--no-edit", L"--", ref.name}, true, true);
				}, GitCommand::MergeBranch});
				items.push_back({L"Rebase Current onto Selected", idle && hasHead, [this, ref, name] {
					if (confirm(owner(), L"Rebase", L"Rebase " + snapshot.branch + L" onto " + name + L"?", L"Rebase"))
						runGitAction(L"Rebase", {L"rebase", L"--", ref.name}, true, true, true);
				}, GitCommand::RebaseBranch});
			}
			if (ref.local()) {
				items.push_back({L"Rename...", !linked, [this, name] {
					std::vector<std::pair<std::wstring, std::wstring>> fields{{L"New branch name", name}};
					if (prompt(owner(), L"Rename Branch", L"", fields, L"Rename") && !fields[0].second.empty() && fields[0].second != name)
						runGitAction(L"Rename Branch", {L"branch", L"-m", L"--", name, fields[0].second}, false);
				}, GitCommand::RenameBranch});
			} else if (ref.tag()) {
				for (const auto& remote : source.remotes) {
					items.push_back({L"Push Tag to " + remote, true, [this, remote, ref] {
						gitOperation(L"Push Tag", [root = snapshot.root, remote, ref](const std::atomic_bool& stop) {
							checkRemote(root, remote, stop);
							return gitCommand(root, {L"push", L"--", remote, ref.name + L":" + ref.name}, stop);
						}, false, false);
					}, GitCommand::PushTag});
				}
			} else if (ref.remote()) {
				const auto target = remoteBranch(source, ref);
				if (!target.first.empty()) {
					const bool enabled = idle && source.branch != L"(detached)";
					items.push_back({L"Pull into " + source.branch + L" Using Merge", enabled, [this, target] {
						pullBranch(target.first, target.second, UpdateMethod::Merge);
					}, GitCommand::PullWithMerge});
					items.push_back({L"Pull into " + source.branch + L" Using Rebase", enabled, [this, target] {
						pullBranch(target.first, target.second, UpdateMethod::Rebase);
					}, GitCommand::PullWithRebase});
				}
			}
			if (!current && !linked && !ref.tag()) {
				items.push_back({L"Checkout and Rebase onto " + source.branch, idle && hasHead, [this, ref] {
					switchBranch(ref, true);
				}, GitCommand::CheckoutRebase});
				if (ref.local() && !source.remotes.empty()) items.push_back({L"Checkout and Update", idle && hasUpstream(ref),
					[this, ref] { switchBranch(ref, false, true); }, GitCommand::CheckoutUpdate});
			}
			if (ref.local() && !source.remotes.empty()) items.push_back({L"Update", idle && hasUpstream(ref),
				[this, ref] { updateSelected({ref}); }, GitCommand::UpdateBranch});
			items.push_back({L"Show Diff with Working Tree", true, [this, ref] { showWorkingDiff(ref); }, GitCommand::CompareLocal});
			items.push_back({L"New Worktree...", hasHead, [this, ref] { createWorktree(ref); }, GitCommand::NewWorktree});
			if (!current) items.push_back({L"Delete...", canDeleteRefs(source, {ref}), [this, ref] {
				deleteSelection({ref});
			}, GitCommand::DeleteRef});
		}

		std::vector<GitWorkspace::Menu::Item> popupReferences(size_t index, const GitWorkspace::Ref& ref)
		{
			using namespace GitWorkspace;
			std::vector<Menu::Item> items;
			const auto& source = repository(index).snapshot;
			referenceActions(items, ref, source);
			if (ref.local()) items.push_back({L"Push...", true, [this, ref] { push(ref.shortName()); }, GitCommand::Push});
			const auto name = ref.shortName();
			for (auto& item : items) {
				// Hover and search must not change the active repository.
				item.action = [this, root = source.root, action = std::move(item.action)] {
					const auto index = findRoot(root);
					if (index == SIZE_MAX) return;
					useRoot(index);
					action();
				};
				if (item.id == GitCommand::CheckoutNew) item.label = L"New Branch from '" + name + L"'...";
				if (item.id == GitCommand::NewWorktree) item.label = L"New Worktree from '" + name + L"'...";
			}
			// The branches pane and the popup have different action groups.
			// Keep enablement and execution in referenceActions for both.
			const auto order = [](const Menu::Item& action) {
				const GitCommand ids[]{GitCommand::Checkout, GitCommand::CheckoutWorktree,
					GitCommand::CheckoutNew, GitCommand::CheckoutRebase, GitCommand::CheckoutUpdate,
					GitCommand::CompareBranch, GitCommand::CompareLocal, GitCommand::RebaseBranch, GitCommand::MergeBranch,
					GitCommand::NewWorktree, GitCommand::UpdateBranch, GitCommand::Push,
					GitCommand::PullWithRebase, GitCommand::PullWithMerge, GitCommand::PushTag,
					GitCommand::RenameBranch, GitCommand::DeleteRef};
				size_t i = 0;
				while (i < std::size(ids) && action.id != ids[i]) ++i;
				return i;
			};
			std::stable_sort(items.begin(), items.end(), [order](const auto& first, const auto& second) {
				return order(first) < order(second);
			});
			return items;
		}

		void branchPopup()
		{
			using namespace GitWorkspace;
			if (branchPicker.visible()) { branchPicker.close(true); return; }
			if (snapshot.root.empty()) return;
			menu.close(); hint.hide();
			std::vector<Menu::Item> items{
				{L"Update Project...", multiple() || (!snapshot.head.empty() && snapshot.operation == Operation::None),
					[this] { updateProject(); }, GitCommand::UpdateProject},
				{L"Commit...", true, [this] { openCommit(); }, GitCommand::OpenCommit},
				{L"Push...", multiple() || !snapshot.head.empty(), [this] { pushProject(); }, GitCommand::Push}
			};
			if (multiple()) {
				for (size_t i = 0; i < repositories.size(); ++i) {
					const auto& source = repository(i);
					items.push_back({source.rootLabel + L"  " + source.snapshot.branch, i != activeRoot,
						[this, i] { useRoot(i); branchPopup(); }});
				}
			}
			if (snapshot.operation == Operation::Rebase) operationActions(items);
			items.push_back({L"New Branch...", !snapshot.head.empty(), [this] { makeRef(snapshot.head, false); }, GitCommand::NewBranch});
			items.push_back({L"New Worktree...", !snapshot.head.empty(), [this] { createWorktree(headRef()); }, GitCommand::NewWorktree});
			items.push_back({L"Checkout Tag or Revision...", !snapshot.head.empty(), [this] { checkoutRevision(); }, GitCommand::CheckoutRevision});
			try {
				std::vector<BranchPopupSource> sources;
				for (size_t i = 0; i < repositories.size(); ++i) {
					const auto& state = repository(i);
					sources.push_back({&state.snapshot, &state.branchDisplay, state.rootLabel});
				}
				branchPicker.open(otherLog ? log.window() : branchPopupButton.window(), font, keymap, std::move(sources), activeRoot,
					recent, std::move(items), {L"Fetch", !snapshot.remotes.empty(),
						[this] { runGitAction(L"Fetch", {L"fetch", L"--all"}, false); }, GitCommand::Fetch},
					[this](size_t i, const Ref& ref) { return popupReferences(i, ref); },
					[this](size_t i, BranchDisplay updated) { return changeBranchDisplay(i, std::move(updated)); });
			} catch (const std::exception& error) { issue(L"Git Branches", error); }
		}

		void checkoutRevision()
		{
			using namespace GitWorkspace;
			std::vector<std::pair<std::wstring, std::wstring>> fields{{L"Tag or revision", L""}};
			if (!prompt(owner(), L"Checkout Tag or Revision", {}, fields, L"Checkout") || fields[0].second.empty()) return;
			try {
				const auto hash = runOperation<std::wstring>(owner(), L"Checkout Revision", [root = snapshot.root, name = fields[0].second](const std::atomic_bool& stop) {
					return resolveCommit(root, name, stop);
				});
				runGitAction(L"Checkout Revision", {L"switch", L"--detach", L"--", hash}, true);
			} catch (const std::exception& error) { issue(L"Checkout Revision", error); }
		}

		bool canEditHistory(const std::vector<std::wstring>& selection) const
		{
			// Only draw conclusions from the part of the graph already loaded.
			// Filtered or incomplete ranges are checked against Git on invocation.
			std::set<std::wstring> remaining(selection.begin(), selection.end());
			std::set<std::wstring> current{snapshot.head}, published;
			for (const auto& ref : snapshot.refs) {
				if (ref.name.compare(0, 13, L"refs/remotes/") != 0) continue;
				const auto slash = ref.name.find(L'/', 13);
				if (slash == std::wstring::npos) continue;
				const auto name = ref.name.substr(slash + 1);
				if (name == L"master" || name == L"main") published.insert(ref.hash);
			}
			if (!filter.paths.empty()) {
				for (const auto& hash : selection) if (published.count(hash)) return false;
				return true;
			}
			for (const auto& commit : commits.all()) {
				if (commit.repository != activeRoot) continue;
				const bool onHead = current.erase(commit.hash) != 0;
				const bool onProtected = published.erase(commit.hash) != 0;
				if (remaining.erase(commit.hash)) {
					if (onProtected || (!onHead && current.empty())) return false;
					if (remaining.empty()) break;
				}
				if (!onHead && !onProtected) continue;
				std::wistringstream parents(commit.parents);
				for (std::wstring parent; parents >> parent;) {
					if (onHead) current.insert(parent);
					if (onProtected) published.insert(parent);
				}
			}
			return true;
		}

		void resetCommit(const std::wstring& hash)
		{
			using namespace GitWorkspace;
			std::vector<Menu::Item> modes;
			for (const auto& mode : {L"soft", L"mixed", L"keep", L"hard"}) {
				modes.push_back({mode, true, [this, hash, mode = std::wstring(mode)] {
					const auto text = mode == L"hard" ? L"Reset and discard local tracked changes?" : L"Reset the current branch to " + hash.substr(0, 10) + L"?";
					if (confirm(owner(), L"Reset Current Branch to Here", text, L"Reset"))
						runGitAction(L"Reset", {L"reset", L"--" + mode, hash}, mode == L"hard" || mode == L"keep");
				}});
			}
			menu.open(log.anchorPoint(), log.window(), std::move(modes), font);
		}

		bool canCherryPick() const
		{
			if (loading || snapshot.head.empty() || snapshot.operation != GitWorkspace::Operation::None) return false;
			const auto rows = log.selection();
			return !rows.empty() && std::none_of(rows.begin(), rows.end(), [this](int row) {
				return commits[row].repository != activeRoot || commits[row].parents.find(L' ') != std::wstring::npos;
			});
		}

		void cherryPick(const std::vector<std::wstring>& hashes)
		{
			if (!GitWorkspace::confirm(owner(), L"Cherry-Pick", L"Apply the selected commits to " + snapshot.branch + L"?", L"Cherry-Pick")) return;
			std::vector<std::wstring> args{L"cherry-pick", L"--"};
			args.insert(args.end(), hashes.rbegin(), hashes.rend());
			runGitAction(L"Cherry-Pick", args, true, true);
		}

		void commitActions(std::vector<GitWorkspace::Menu::Item>& items)
		{
			using namespace GitWorkspace;
			const auto selected = log.selection();
			if (selected.empty()) return;
			std::vector<std::wstring> hashes;
			for (int row : selected) hashes.push_back(commits[row].hash);
			if (std::any_of(selected.begin(), selected.end(), [&](int row) { return commits[row].repository != activeRoot; })) {
				items.push_back({L"Copy Revision Number", true, [this, hashes] { copyText(hwnd, joined(hashes, L"\r\n")); }, GitCommand::CopyHash});
				return;
			}
			const auto hash = hashes.front();
			const bool needCleanOperation = snapshot.operation == Operation::None && !loading;
			const bool single = hashes.size() == 1;
			const bool merge = std::any_of(selected.begin(), selected.end(), [this](int row) {
				return commits[row].repository != activeRoot || commits[row].parents.find(L' ') != std::wstring::npos;
			});
			const bool editable = needCleanOperation && !snapshot.head.empty() && canEditHistory(hashes);
			const bool allowSequence = editable && !merge;
			items.push_back({L"Copy Revision Number", true, [this, hash] { copyText(hwnd, hash); }, GitCommand::CopyHash});
			items.push_back({L"Go to Parent", selected.size() == 1, [this] { navigateGraph(true); }, GitCommand::ParentCommit});
			items.push_back({L"Go to Child", selected.size() == 1, [this] { navigateGraph(false); }, GitCommand::ChildCommit});
			if (hashes.size() == 2)
				items.push_back({L"Compare Versions", true, [this, hashes] { compareCommits(hashes.back(), hashes.front()); }, GitCommand::CompareCommits});
			if (hashes.size() == 1) {
				items.push_back({L"New Branch", true, [this, hash] { makeRef(hash, false); }, GitCommand::NewBranch});
				items.push_back({L"New Tag", true, [this, hash] { makeRef(hash, true); }, GitCommand::CreateTag});
				items.push_back({L"Checkout Revision", true, [this, hash] {
					if (confirm(owner(), L"Checkout Revision", L"Check out " + hash.substr(0, 10) + L" in detached HEAD?", L"Checkout"))
						runGitAction(L"Checkout Revision", {L"switch", L"--detach", L"--", hash}, true);
				}});
				items.push_back({L"Reset Current Branch to Here", !snapshot.head.empty(), [this, hash] { resetCommit(hash); }, GitCommand::ResetToCommit});
				items.push_back({L"Undo Commit", allowSequence && hash == snapshot.head && !commits[selected.front()].parents.empty(),
					[this, hashes] { editHistory(HistoryAction::Undo, hashes); }, GitCommand::UndoCommit});
			}
			items.push_back({L"Cherry-Pick", canCherryPick(), [this, hashes] { cherryPick(hashes); }, GitCommand::CherryPick});
			items.push_back({L"Revert Commit", !merge && needCleanOperation && !snapshot.head.empty(), [this, hashes] {
				if (!GitWorkspace::confirm(owner(), L"Revert", L"Create revert commits for the selection?", L"Revert")) return;
				std::vector<std::wstring> args{L"revert", L"--no-edit", L"--"};
				args.insert(args.end(), hashes.begin(), hashes.end());
				runGitAction(L"Revert", args, true, true);
			}, GitCommand::RevertCommit});
			if (single) {
				const bool canCommit = stagingMode ?
					std::any_of(snapshot.changes.begin(), snapshot.changes.end(), [](const auto& file) {
						return !file.conflict && file.index != '.' && file.index != '?';
					}) : !groupedChanges().at(changelists.active).empty();
				items.push_back({L"Edit Commit Message", editable && (!merge || hash == snapshot.head),
					[this, hashes] { editHistory(HistoryAction::Reword, hashes); }, GitCommand::RewordCommit});
				items.push_back({L"Fixup Commit...", allowSequence && canCommit,
					[this, hashes] { editHistory(HistoryAction::Fixup, hashes); }, GitCommand::FixupCommit});
				items.push_back({L"Squash into Commit...", allowSequence && canCommit,
					[this, hashes] { editHistory(HistoryAction::SquashInto, hashes); }, GitCommand::SquashInto});
			}
			items.push_back({single ? L"Drop Commit..." : L"Drop Commits...", allowSequence,
				[this, hashes] { editHistory(HistoryAction::Drop, hashes); }, GitCommand::DropCommits});
			if (!single) items.push_back({L"Squash Commits...", allowSequence,
				[this, hashes] { editHistory(HistoryAction::Squash, hashes); }, GitCommand::SquashCommits});
			if (single) items.push_back({L"Interactively Rebase from Here...", allowSequence,
				[this, hashes] { editHistory(HistoryAction::Interactive, hashes); }, GitCommand::InteractiveRebase});
			if (!snapshot.remotes.empty()) {
				if (single) items.push_back({L"Push up to Here...", true, [this, hash] { push({}, hash); }, GitCommand::PushThrough});
				items.push_back({L"Push Selected Commits...", !merge && !snapshot.head.empty(),
					[this, hashes] { pushSelection(hashes, false); }, GitCommand::PushSelected});
				items.push_back({L"Add to Remote Branch...", !merge,
					[this, hashes] { pushSelection(hashes, true); }, GitCommand::AddToRemote});
			}
			items.push_back({L"Maximize Commit Message", true, [this] { showMessage(false); }, GitCommand::CommitMessage});
		}

		std::vector<GitWorkspace::Menu::Item> gitActions()
		{
			using namespace GitWorkspace;
			std::vector<Menu::Item> items{
				{L"Fetch", !snapshot.root.empty(), [this] { runGitAction(L"Fetch", {L"fetch", L"--all"}, false); }, GitCommand::Fetch},
				{L"Pull", !snapshot.root.empty(), [this] { pull(); }, GitCommand::Pull},
				{L"Push", multiple() || !snapshot.head.empty(), [this] { pushProject(); }, GitCommand::Push},
				{L"Stash Changes", !snapshot.head.empty() && !snapshot.changes.empty() &&
					std::none_of(snapshot.changes.begin(), snapshot.changes.end(), [](const auto& f) { return f.conflict; }), [this] { createStash(); }, GitCommand::Stash},
				{L"Unstash Changes", !snapshot.root.empty(), [this] { showStashes(); }, GitCommand::Unstash},
				{L"Resolve Conflicts", std::any_of(snapshot.changes.begin(), snapshot.changes.end(), [](const auto& f) { return f.conflict; }),
					[this] { resolveConflicts(); }, GitCommand::ResolveConflicts}
			};
			operationActions(items);
			const auto refs = selectedBranches();
			const bool hasHead = highlightedRefs.count(L"HEAD") != 0;
			const bool single = !hasHead && refs.size() == 1;
			if (single) {
				const auto& ref = refs.front();
				if (ref.local()) {
					const auto name = ref.shortName();
					items[2] = {L"Push " + name + L"...", true, [this, name] { push(name); }, GitCommand::Push};
				}
				referenceActions(items, ref, snapshot);
			} else if ((!hasHead && refs.size() == 2) || (hasHead && refs.size() == 1)) {
				const auto one = hasHead ? headRef() : refs.front();
				const auto two = refs.back();
				const bool pair = one.name != two.name && !one.tag() && !two.tag() && !one.hash.empty();
				items.push_back({L"Compare Branches", pair, [this, one, two] { compareBranches(one, two); }});
				items.push_back({L"Compare Files", pair, [this, one, two] { compareCommits(one.hash, two.hash); }});
			}
			if (!hasHead && refs.size() > 1) {
				if (!snapshot.remotes.empty()) items.push_back({L"Update Selected Branches", canUpdate(refs),
					[this, refs] { updateSelected(refs); }, GitCommand::UpdateBranch});
				items.push_back({L"Delete...", canDeleteRefs(snapshot, refs), [this, refs] { deleteSelection(refs); }, GitCommand::DeleteRef});
			}
			items.push_back({L"Update Project", multiple() || (snapshot.operation == Operation::None && !snapshot.head.empty()),
				[this] { updateProject(); }, GitCommand::UpdateProject});
			items.push_back({L"Manage Remotes...", !snapshot.root.empty(), [this] { remotes(); }, GitCommand::Remotes});
			if (refs.empty()) {
				items.push_back({L"New Branch...", !snapshot.head.empty(), [this] { makeRef(snapshot.head, false); }, GitCommand::NewBranch});
				items.push_back({L"Show Diff with Working Tree", !snapshot.head.empty(), [this] { showWorkingDiff(headRef()); }, GitCommand::CompareLocal});
				items.push_back({L"New Worktree...", !snapshot.head.empty(), [this] { createWorktree(headRef()); }, GitCommand::NewWorktree});
			}
			items.push_back({L"Show Worktrees", !snapshot.root.empty(), [this] { showWorktrees(); }, GitCommand::Worktrees});
			if (!highlightedRefs.empty()) {
				items.push_back({L"Change Branch Filter", true, [this] { filterSelectedBranches(); },
					GitCommand::FilterBranch});
				items.push_back({L"Navigate to Branch", highlightedRefs.size() == 1, [this] { navigateBranch(); },
					GitCommand::NavigateToBranch});
			}
			return items;
		}

		void pull()
		{
			using namespace GitWorkspace;
			if (snapshot.root.empty()) return;
			try {
				auto target = remoteTarget(false);
				if (remoteDialog(owner(), editor, keymap, target, RemoteAction::Pull))
					syncBranch(target, UpdateMethod::PullOptions, L"Pull");
				else refresh();
			} catch (const std::exception& error) { issue(L"Pull", error); refresh(); }
		}

		void updateProject()
		{
			using namespace GitWorkspace;
			if (!multiple()) { updateCurrentBranch(); return; }
			const auto original = activeRoot;
			std::vector<std::wstring> completed;
			std::wstring current;
			try {
				const auto roots = logRoots(true);
				auto targets = runOperation<std::vector<RemoteTarget>>(owner(), L"Read Project Branches",
					[roots](const std::atomic_bool& stop) {
						std::vector<RemoteTarget> result;
						for (const auto& root : roots) result.push_back(readTarget(root, {}, {}, false, stop));
						return result;
					});
				std::vector<std::wstring> rows;
				std::vector<size_t> eligible;
				for (size_t i = 0; i < targets.size(); ++i) {
					const auto& target = targets[i];
					auto label = repository(i).rootLabel + L"    ";
					if (target.current.empty()) label += L"Skipped (detached HEAD)";
					else if (target.hash.empty()) label += L"Skipped (no commits)";
					else if (!target.tracking()) label += target.current + L"    Skipped (no upstream)";
					else {
						label += target.current + L"  \u2190  " + target.remote + L"/" + target.branch;
						eligible.push_back(i);
					}
					rows.push_back(std::move(label));
				}
				for (const auto& path : project.unavailable) rows.push_back(path + L"    Skipped (unavailable)");
				if (eligible.empty()) {
					showDetails(owner(), L"Update Project", L"No checked-out branch has an upstream.", joined(rows, L"\n"));
					return;
				}
				const auto method = updateDialog(owner(), targets[eligible.front()], false, false, rows);
				if (method == UpdateMethod::Cancel) return;
				// Check all working trees and fetch all tips before changing the first branch.
				for (size_t i : eligible) checkSaved({}, true, targets[i].root);
				const auto tips = runOperation<std::vector<std::wstring>>(owner(), L"Fetch Project Branches",
					[targets, eligible](const std::atomic_bool& stop) {
						std::vector<std::wstring> result(targets.size());
						for (size_t i : eligible) checkUpdateSource(targets[i], stop);
						for (size_t i : eligible) {
							const auto& target = targets[i];
							try {
								const auto tip = fetchBranch(target, stop);
								if (!ancestorOf(target.root, tip, target.hash, stop)) result[i] = tip;
							} catch (const std::exception& error) {
								throw std::runtime_error(std::filesystem::path(target.root).u8string() + "\n" + error.what());
							}
						}
						return result;
					});
				for (size_t i : eligible) {
					if (tips[i].empty()) continue;
					current = repository(i).rootLabel;
					useRoot(i);
					if (!syncBranch(targets[i], method, L"Update " + current, tips[i])) break;
					completed.push_back(current);
					current.clear();
				}
			} catch (const std::exception& error) { issue(L"Update Project", error); }
			if (!current.empty()) {
				auto outcome = L"Stopped at " + current + L". Check its Git status before resuming.";
				if (!completed.empty()) outcome += L"\nUpdated: " + joined(completed, L", ");
				showDetails(owner(), L"Update Project", L"Project update did not finish.", outcome);
			}
			useRoot(original);
			refresh();
		}

		// Branch actions and push recovery must never widen to other project roots.
		void updateCurrentBranch()
		{
			using namespace GitWorkspace;
			if (snapshot.root.empty()) return;
			try {
				auto target = remoteTarget(false);
				if (target.current.empty()) throw std::runtime_error("Check out a local branch to update the project.");
				if (!target.tracking()) throw std::runtime_error("The current branch has no upstream. Select a remote branch in Pull.");
				const auto method = updateDialog(owner(), target, false, false);
				if (method != UpdateMethod::Cancel) syncBranch(target, method, L"Update Project");
			} catch (const std::exception& error) { issue(L"Update Project", error); refresh(); }
		}

		void pullBranch(const std::wstring& remote, const std::wstring& branch, GitWorkspace::UpdateMethod method)
		{
			try {
				auto target = remoteTarget(false);
				target.remote = remote;
				target.branch = branch;
				syncBranch(target, method, L"Pull");
			} catch (const std::exception& error) { issue(L"Pull", error); refresh(); }
		}

		void remotes()
		{
			try { GitWorkspace::configureRemotes(owner(), snapshot.root); }
			catch (const std::exception& error) { issue(L"Git Remotes", error); }
			refresh();
		}

		void createStash()
		{
			using namespace GitWorkspace;
			const auto args = stashDialog(owner(), snapshot);
			if (!args.empty()) runGitAction(L"Stash Changes", args, true);
		}

		void showStashes()
		{
			using namespace GitWorkspace;
			const auto root = snapshot.root;
			std::optional<Snapshot> conflicted;
			auto apply = [&](HWND window, const StashInfo& item, const std::vector<std::wstring>& args) {
				try {
					checkSaved({}, true);
					if (std::any_of(snapshot.changes.begin(), snapshot.changes.end(), [](const Change& c) { return c.conflict; }))
						throw std::runtime_error("Resolve the current conflicts before applying a stash.");
					runOperation<std::string>(window, L"Apply Stash", [root, item, args](const std::atomic_bool& stop) {
						if (args[1] == L"branch") gitCommand(root, {L"check-ref-format", L"--branch", args[2]}, stop);
						checkStash(root, item, stop);
						return gitCommand(root, args, stop);
					});
					return true;
				} catch (const std::exception& error) {
					auto current = runOperation<Snapshot>(window, L"Read Repository State", [root](const std::atomic_bool& stop) {
						return readRepository(root, stop);
					});
					if (std::none_of(snapshot.changes.begin(), snapshot.changes.end(), [](const Change& c) { return c.conflict; }) &&
						std::any_of(current.changes.begin(), current.changes.end(), [](const Change& c) { return c.conflict; })) {
						conflicted = std::move(current);
						return true;
					}
					showDetails(window, L"Unstash Failed", L"The stash was not removed.", fromUtf8(error.what()));
					snapshot = std::move(current);
					return false;
				}
			};
			try {
				unstashDialog(owner(), editor, snapshot, keymap, apply);
				if (conflicted) {
					snapshot = std::move(*conflicted);
					ownedRebase = false;
					populateChanges();
					resolveConflicts();
					return;
				}
			} catch (const std::exception& error) { issue(L"Unstash Changes", error); }
			refresh();
		}

		void useContextRoot(HWND target)
		{
			if (updating || !multiple()) return;
			const auto treeRoot = [](const Tree& tree, int row) {
				for (int id = tree.nodeAt(row); id > 0; id = tree.nodes[id].parent) {
					if (tree.nodes[id].repository != SIZE_MAX) return tree.nodes[id].repository;
				}
				return SIZE_MAX;
			};
			if (target == branches.window()) useRoot(treeRoot(branchTree, branches.cursor()));
			else if (target == changes.window() && !shelfShown) useRoot(treeRoot(sideTree, changes.cursor()));
			else if (target == related.window()) useRoot(relatedRoot);
			else if (target == files.window()) {
				const int file = fileTree.fileAt(files.cursor());
				if (file >= 0) useRoot(visibleFiles[file].repository);
				else useRoot(treeRoot(fileTree, files.cursor()));
			} else if (target == log.window()) {
				const int row = selectedCommit();
				if (row >= 0 && static_cast<size_t>(row) < commits.size()) useRoot(commits[row].repository);
			}
		}

		using Targets = std::vector<GitWorkspace::FileTarget>;
		using FileGroups = std::map<std::wstring, std::vector<std::wstring>>;

		static FileGroups pathsByRepository(const Targets& targets)
		{
			FileGroups groups;
			for (const auto& file : targets) groups[file.root].push_back(file.path);
			return groups;
		}

		void updateIndex(const Targets& targets, bool remove)
		{
			using namespace GitWorkspace;
			const auto groups = pathsByRepository(targets);
			gitOperation(remove ? L"Remove from Repository" : L"Add", [groups, remove](const std::atomic_bool& stop) {
				std::string errors;
				for (const auto& group : groups) {
					if (stop) break;
					std::vector<std::wstring> args{L"--literal-pathspecs", remove ? L"rm" : L"add"};
					if (remove) args.emplace_back(L"--cached");
					args.emplace_back(L"--");
					args.insert(args.end(), group.second.begin(), group.second.end());
					try { gitCommand(group.first, std::move(args), stop); }
					catch (const std::exception& error) {
						errors += GitWorkspace::wideToBytes(group.first, CP_UTF8) + "\n" + error.what() + "\n";
					}
				}
				if (!errors.empty()) throw std::runtime_error(errors);
				return std::string{};
			}, false, false);
		}

		void deleteFiles(const Targets& targets)
		{
			using namespace GitWorkspace;
			using Microsoft::WRL::ComPtr;
			try {
				const auto question = targets.size() == 1 ?
					L"Delete '" + std::filesystem::path(targets.front().path).filename().wstring() + L"'?" :
					L"Delete the " + std::to_wstring(targets.size()) + L" selected files?";
				if (!confirm(owner(), L"Delete", question, L"Delete")) return;
				for (const auto& group : pathsByRepository(targets)) checkSaved(group.second, false, group.first);
				ShellApartment apartment;
				ComPtr<IFileOperation> operation;
				if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&operation))) ||
					FAILED(operation->SetOwnerWindow(owner())) ||
					FAILED(operation->SetOperationFlags(FOFX_RECYCLEONDELETE | FOF_ALLOWUNDO | FOF_WANTNUKEWARNING | FOF_NOCONFIRMATION)))
					throw std::runtime_error("Cannot start the Windows file operation.");
				for (const auto& file : targets) {
					ComPtr<IShellItem> item;
					if (!file.onDisk() || FAILED(SHCreateItemFromParsingName(file.fullPath().c_str(), nullptr, IID_PPV_ARGS(&item))) ||
						FAILED(operation->DeleteItem(item.Get(), nullptr)))
						throw std::runtime_error("The selected files are no longer available. Refresh Changes.");
				}
				const auto result = operation->PerformOperations();
				BOOL cancelled = FALSE;
				if (FAILED(result) || FAILED(operation->GetAnyOperationsAborted(&cancelled)) || cancelled)
					throw std::runtime_error("Windows did not complete the deletion.");
			} catch (const std::exception& error) { issue(L"Delete", error); }
			refresh();
		}

		void addIgnore(const Targets& targets, const std::wstring& name)
		{
			using namespace GitWorkspace;
			namespace fs = std::filesystem;
			try {
				const auto groups = pathsByRepository(targets);
				const auto paths = runOperation<FilterValues>(owner(), L"Add to .gitignore", [groups, name](const std::atomic_bool& stop) {
					FilterValues result;
					for (const auto& group : groups)
						result.push_back(name.empty() ? excludePath(group.first, stop) : name);
					return result;
				});
				size_t index = 0;
				for (const auto& group : groups) {
					const fs::path path(paths.at(index++));
					if (!fs::exists(path)) {
						if (name.empty()) continue;
						if (!confirm(owner(), L"Create .gitignore", L"Create " + path.wstring() + L"?", L"Create")) return;
					}
					checkSaved({path.filename().wstring()}, false, path.parent_path().wstring());
					FilterValues relative;
					const auto base = name.empty() ? fs::path(group.first) : path.parent_path();
					for (const auto& file : group.second)
						relative.push_back((fs::path(group.first) / file).lexically_relative(base).generic_wstring());
					ignoreFiles(path.wstring(), relative);
					SendMessageW(owner(), NPPM_DOOPEN, 0, reinterpret_cast<LPARAM>(path.c_str()));
				}
			} catch (const std::exception& error) { issue(L"Add to .gitignore", error); }
			refresh();
		}

		void ignoreActions(std::vector<Menu::Item>& items, const Targets& targets)
		{
			using namespace GitWorkspace;
			namespace fs = std::filesystem;
			std::vector<Menu::Item> options;
			const fs::path root(targets.front().root);
			if (std::all_of(targets.begin(), targets.end(), [&](const auto& file) { return file.root == targets.front().root; })) {
				auto directory = fs::path(targets.front().path).parent_path();
				for (const auto& file : targets) {
					const auto parent = fs::path(file.path).parent_path();
					while (!directory.empty()) {
						const auto part = parent.lexically_relative(directory);
						if (!part.empty() && *part.begin() != L"..") break;
						directory = directory.parent_path();
					}
				}
				for (;;) {
					const auto candidate = directory / L".gitignore";
					const auto path = (root / candidate).wstring();
					const auto attributes = GetFileAttributesW(path.c_str());
					if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY))
						options.emplace_back(candidate.generic_wstring(), true, [this, targets, path] { addIgnore(targets, path); }, GitCommand::IgnoreFile);
					if (directory.empty()) break;
					directory = directory.parent_path();
				}
				if (options.empty()) options.emplace_back(L"Add to .gitignore", true,
					[this, targets, path = (root / L".gitignore").wstring()] { addIgnore(targets, path); }, GitCommand::IgnoreFile);
			}
			options.emplace_back(L".git/info/exclude", true, [this, targets] { addIgnore(targets, {}); }, GitCommand::ExcludeFile);
			if (options.size() == 1) {
				options.front().label = L"Add to .gitignore";
				items.push_back(std::move(options.front()));
			} else items.push_back(Menu::Item::group(L"Add to .gitignore", std::move(options)));
		}

		void showFileHistory(const Targets& targets, bool upToRevision = false)
		{
			SavedLog next;
			for (const auto& file : targets) {
				const auto& path = file.revision.empty() && !file.original.empty() ? file.original : file.path;
				next.filter.paths.push_back(multiple() ? file.root + L"/" + path : path);
			}
			if (upToRevision) next.refs.insert(targets.front().revision);
			next.labels[3] = L"Paths: " + joined(next.filter.paths, L", ");
			if (filter == next.filter && selectedRefs == next.refs && !rootFilter) { showArea(Area::Log); return; }
			for (const auto& tab : extraLogs) {
				const auto& state = tab->saved;
				if (tab.get() != activeLog && state.filter == next.filter && state.refs == next.refs && !state.roots) { switchLog(tab.get()); return; }
			}
			openLogTab(std::move(next));
		}

		void compareFile(const GitWorkspace::FileTarget& file, const GitWorkspace::Ref& ref)
		{
			using namespace GitWorkspace;
			try {
				const auto path = runOperation<std::wstring>(owner(), L"Compare", [file, ref](const std::atomic_bool& stop) {
					for (const auto& name : {file.path, file.original}) {
						if (name.empty()) continue;
						const auto entry = gitCommand(file.root, {L"--literal-pathspecs", L"ls-tree", L"-z", ref.hash, L"--", name}, stop);
						if (!entry.empty()) return name;
					}
					return std::wstring{};
				});
				if (path.empty() && (file.deleted || file.untracked))
					throw std::runtime_error("The file does not exist in the selected revision.");
				DiffRequest request;
				request.root = file.root;
				request.left = {path.empty() ? L"" : ref.hash, path.empty() ? file.path : path, ref.shortName()};
				request.right = {L"", file.path, L"Local"};
				if (file.onDisk()) request.workingFile = file.fullPath();
				openDiff({{std::move(request)}, 0}, editor, GetDlgCtrlID(changes.window()), true);
			} catch (const std::exception& error) { issue(L"Compare", error); }
		}

		void chooseFileRevision(const GitWorkspace::FileTarget& file)
		{
			using namespace GitWorkspace;
			try {
				auto records = runOperation<std::string>(owner(), L"File Revisions", [file](const std::atomic_bool& stop) {
					return gitCommand(file.root, {L"--literal-pathspecs", L"log", L"--no-show-signature", L"--no-color",
						L"--encoding=UTF-8", L"--follow", L"--name-only", L"-z", L"--format=%H%x00%as%x00%an%x00%B",
						L"--", file.original.empty() ? file.path : file.original}, stop);
				});
				std::vector<FilterChoice> choices;
				std::istringstream stream(std::move(records));
				std::string hash, date, author, message, path;
				while (std::getline(stream, hash, '\0')) {
					if (hash.empty()) continue;
					if (!std::getline(stream, date, '\0') || !std::getline(stream, author, '\0') ||
						!std::getline(stream, message, '\0') || !std::getline(stream, path, '\0'))
						throw std::runtime_error("Incomplete file history.");
					Ref revision;
					revision.hash = fromUtf8(hash);
					revision.name = revision.hash.substr(0, 10);
					auto entry = file;
					entry.original = fromUtf8(path.substr(!path.empty() && path.front() == '\n' ? 1 : 0));
					FilterChoice choice{revision.name + L"     " + fromUtf8(date) + L"     " + fromUtf8(author),
						[this, entry, revision] { compareFile(entry, revision); }};
					choice.comment = fromUtf8(message);
					choices.push_back(std::move(choice));
				}
				if (choices.empty()) throw std::runtime_error("No revisions found for this file.");
				filterPopup.open(changes.window(), font, std::move(choices), {}, {}, {}, {}, {}, nullptr, {}, true);
			} catch (const std::exception& error) { issue(L"Compare with Revision", error); }
		}

		void chooseFileBranch(const GitWorkspace::FileTarget& file)
		{
			using namespace GitWorkspace;
			const auto index = findRoot(file.root);
			if (index == SIZE_MAX) return;
			const auto& state = repository(index);
			branchPicker.open(changes.window(), font, keymap, {{&state.snapshot, &state.branchDisplay, state.rootLabel}},
				0, state.recent, {}, {}, {}, [this, index](size_t, BranchDisplay next) {
					return changeBranchDisplay(index, std::move(next));
				}, [this, file](Ref ref) { compareFile(file, ref); });
		}

		void annotateFile(const GitWorkspace::FileTarget& file)
		{
			using namespace GitWorkspace;
			try {
				const auto path = file.fullPath();
				checkSaved({file.path}, false, file.root);
				activateContext();
				SendMessageW(owner(), NPPM_DOOPEN, 0, reinterpret_cast<LPARAM>(path.c_str()));
				const auto& editors = editorApi();
				const auto buffer = editors.findDocument(path.c_str(), FALSE);
				if (!buffer) throw std::runtime_error("Cannot open the file for annotation.");
				if (editors.hasMargin(buffer, annotationMargin)) {
					editors.clearMargin(buffer, annotationMargin);
					return;
				}
				using Lines = std::vector<std::pair<std::string, std::string>>;
				auto lines = runOperation<Lines>(owner(), L"Annotate", [file](const std::atomic_bool& stop) {
					const auto result = gitCommand(file.root, {L"--literal-pathspecs", L"blame", L"--root", L"-l", L"--date=short",
						L"--encoding=UTF-8", L"--", file.path}, stop);
					std::istringstream input(result);
					Lines entries;
					std::string line;
					while (std::getline(input, line)) {
						const auto endHash = line.find(' ');
						const auto start = line.find('(', endHash);
						const auto end = line.find(") ", start);
						if (start == std::string::npos || end == std::string::npos)
							throw std::runtime_error("Cannot read Git annotation data.");
						const auto last = line.find_last_not_of(" 0123456789", end - 1);
						auto hash = line.substr(0, endHash);
						const bool local = hash.find_first_not_of('0') == std::string::npos;
						auto label = line.substr(start + 1, last + 2 - start);
						entries.emplace_back(local ? std::string{} : hash, local ? "  " : "  " + label + "  ");
					}
					return entries;
				});
				if (lines.empty() || buffer != editors.findDocument(path.c_str(), FALSE) || documentHas(buffer, PageDocumentDirty)) return;
				auto annotations = std::make_unique<Annotations>();
				annotations->document = buffer;
				std::vector<const char*> labels;
				annotations->revisions.reserve(lines.size());
				labels.reserve(lines.size());
				for (auto& [hash, label] : lines) {
					annotations->revisions.push_back(std::move(hash));
					labels.push_back(label.c_str());
				}
				if (editors.setMargin(buffer, labels.data(), labels.size(), annotationMargin, annotations.get()))
					annotations.release();
			} catch (const std::exception& error) { issue(L"Annotate", error); }
		}

		void workingFileActions(std::vector<Menu::Item>& items, const Targets& targets)
		{
			using namespace GitWorkspace;
			if (targets.empty()) return;
			filePathActions(hwnd, targets, items);
			Targets existing, missing, untracked;
			for (const auto& file : targets) {
				if (file.onDisk()) {
					existing.push_back(file);
					if (file.untracked) untracked.push_back(file);
				} else if (file.deleted && !file.conflict) missing.push_back(file);
			}
			if (!existing.empty()) items.push_back({L"Delete...", true, [this, existing] { deleteFiles(existing); }, GitCommand::DeleteFile});
			if (!untracked.empty()) {
				if (!stagingMode) items.push_back({L"Add to VCS", true, [this, untracked] { updateIndex(untracked, false); }, GitCommand::AddFiles});
				ignoreActions(items, existing);
			}
			if (!missing.empty()) items.push_back({L"Remove from VCS", true, [this, missing] { updateIndex(missing, false); }, GitCommand::RecordDeletion});

			std::vector<Menu::Item> git;
			for (const auto& item : items) if (item.id == GitCommand::CommitFiles) git.push_back(item);
			if (!existing.empty()) git.push_back({L"Add", true, [this, existing] { updateIndex(existing, false); }, GitCommand::AddToIndex});
			if (!untracked.empty()) ignoreActions(git, existing);
			if (!existing.empty() && untracked.empty())
				git.push_back({L"Remove from Repository", true, [this, existing] { updateIndex(existing, true); }, GitCommand::UntrackFile});
			const auto& file = targets.front();
			const auto& source = repository(findRoot(file.root)).snapshot;
			const bool single = targets.size() == 1 && !existing.empty();
			const bool tracked = single && !file.untracked && !file.conflict && !source.head.empty();
			if (tracked) {
				const auto& editors = editorApi();
				const auto buffer = editors.findDocument(file.fullPath().c_str(), FALSE);
				git.push_back({Menu::Toggle{L"Annotate", buffer && editors.hasMargin(buffer, annotationMargin)}, true,
					[this, file] { annotateFile(file); }, GitCommand::FileBlame, true});
				Ref head;
				head.name = L"HEAD"; head.hash = source.head;
				git.push_back({L"Compare with Same Repository Version", true,
					[this, file, head] { compareFile(file, head); }, GitCommand::CompareHeadFile});
				git.push_back({L"Compare with Revision...", true, [this, file] { chooseFileRevision(file); }, GitCommand::FileRevision});
			}
			const bool available = single && std::any_of(source.refs.begin(), source.refs.end(), [&](const auto& ref) {
				return ref.remote() || (ref.local() && ref.shortName() != source.branch);
			});
			git.push_back({L"Compare with Branch or Tag...", available, [this, file] { chooseFileBranch(file); }, GitCommand::CompareFileBranch});
			git.push_back({L"Show History", targets.size() == 1 && untracked.empty(), [this, targets] { showFileHistory(targets); }, GitCommand::FileHistory});
			items.push_back(Menu::Item::group(L"Git", std::move(git)));

			// Match ChangesViewPopupMenu while preserving the order of staging and changelist actions.
			auto rank = [](const Menu::Item& item) {
				switch (item.id) {
				case GitCommand::CommitFiles: return 0;
				case GitCommand::Rollback: return 1;
				case GitCommand::MoveChanges: case GitCommand::MoveLines: return 2;
				case GitCommand::ShowDiff: case GitCommand::StandaloneDiff: case GitCommand::EditSource: return 3;
				case GitCommand::ShowInExplorer: return 4;
				case GitCommand::DeleteFile: case GitCommand::AddFiles: case GitCommand::RecordDeletion:
				case GitCommand::IgnoreFile: case GitCommand::ExcludeFile: return 5;
				case GitCommand::Refresh: return 8;
				default: break;
				}
				if (!item.children.empty()) {
					switch (item.children.front().id) {
					case GitCommand::CopyFullPath: return 4;
					case GitCommand::IgnoreFile: return 5;
					default: return 9;
					}
				}
				return 6;
			};
			std::stable_sort(items.begin(), items.end(), [&](const auto& left, const auto& right) { return rank(left) < rank(right); });
			for (auto& item : items) if (item.id == GitCommand::DeleteFile || rank(item) >= 8) item.divider = true;
		}

		std::vector<GitWorkspace::Menu::Item> contextActions(HWND target)
		{
			std::vector<GitWorkspace::Menu::Item> items;
			useContextRoot(target);
			if (target == branches.window()) return gitActions();
			if (target == related.window()) {
				items = relatedMenu();
				if (area == Area::Worktrees) return items;
			}
			if (target == changes.window() && shelfShown) return shelfActions();
			if (target == changes.window() || target == files.window()) {
				const auto targets = fileTargets(target);
				const bool comparable = std::any_of(targets.begin(), targets.end(), [](const auto& file) { return !file.conflict; });
				items.push_back({L"Show Diff", !targets.empty(), [this, target] { showDiff(target); }, GitCommand::ShowDiff});
				if (comparable) items.push_back({L"Show Diff in a New Tab", true,
					[this, target] { showDiff(target, false, true); }, GitCommand::StandaloneDiff});
				const bool available = std::any_of(targets.begin(), targets.end(), [](const auto& file) { return file.onDisk(); });
				items.push_back({L"Edit Source", available, [this, target] { editSource(target); }, GitCommand::EditSource});
			}
			if (target == changes.window()) {
				changeActions(items);
				listActions(items);
				items.push_back({L"Refresh", true, [this] { refresh(); }, GitCommand::Refresh});
				workingFileActions(items, fileTargets(target));
				return items;
			}
			if (target == log.window()) commitActions(items);
			if (target == files.window()) {
				const auto selected = selectedFiles();
				if (selected.size() == 1) {
					const auto file = visibleFiles[selected.front()];
					items.push_back({L"Compare with Local", true, [this, file] { compareWithLocal(file); }, GitCommand::DiffLocal});
					if (!file.parent.empty() && file.status != L"A" && !file.combined)
						items.push_back({L"Compare Before with Local", true, [this, file] { compareWithLocal(file, true); }, GitCommand::CompareBefore});
				} else if (commitDetails.parents.size() > 1) {
					// Rebuilding the file tree clears selection. Keep the parent toggle under the pointer.
					items.push_back({L"Compare with Local", false, {}, GitCommand::DiffLocal});
				}
				appendParentOption(items);
			}
			if (target == files.window() || target == related.window()) {
				const auto targets = fileTargets(target);
				GitWorkspace::filePathActions(hwnd, targets, items);
				if (!otherLog && !targets.empty()) {
					const bool atRevision = target == files.window() && targets.size() == 1 && !targets.front().revision.empty();
					items.push_back({atRevision ? L"History Up to Here" : L"Show History", targets.size() == 1,
						[this, targets, atRevision] { showFileHistory(targets, atRevision); }, GitCommand::FileHistory});
				}
				if (target == related.window()) return items;
			}
			items.push_back({L"Refresh", true, [this] { refresh(); }, GitCommand::Refresh});
			return items;
		}

		void contextMenu(HWND target, POINT point)
		{
			auto items = contextActions(target);
			Menu::Options rebuild;
			if (std::any_of(items.begin(), items.end(), [](const auto& item) { return item.toggle; }))
				rebuild = [this, target] { return contextActions(target); };
			menu.open(point, target, std::move(items), font, std::move(rebuild));
		}

		void updateCommitCue()
		{
			const bool empty = !SendMessageW(commitMessage, SCI_GETLENGTH, 0, 0);
			SendMessageW(commitMessage, SCI_EOLANNOTATIONSETTEXT, 0,
				reinterpret_cast<LPARAM>(empty ? "Commit Message" : nullptr));
		}

		void updateSearchCue()
		{
			const bool empty = !SendMessageW(search, SCI_GETLENGTH, 0, 0);
			const bool focused = SendMessageW(search, SCI_GETFOCUS, 0, 0) != 0;
			const char* cue = empty && !focused ? "Text or hash" : nullptr;
			SendMessageW(search, SCI_EOLANNOTATIONSETTEXT, 0, reinterpret_cast<LPARAM>(cue));
		}

		void searchModified(HWND input, const SCNotification& notice)
		{
			if (notice.modificationType & SC_MOD_INSERTCHECK) {
				std::string text(notice.text, notice.length);
				const auto end = text.find_first_of("\r\n");
				if (end != std::string::npos)
					SendMessageW(input, SCI_CHANGEINSERTION, end, reinterpret_cast<LPARAM>(text.c_str()));
			}
		}

		static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
		{
			auto self = reinterpret_cast<View*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
			if (message == WM_NCCREATE) {
				self = static_cast<View*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
				self->hwnd = hwnd; SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
			}
			if (!self) return DefWindowProcW(hwnd, message, wParam, lParam);
			switch (message) {
			case WM_PARENTNOTIFY:
				if (LOWORD(wParam) == WM_LBUTTONDOWN || LOWORD(wParam) == WM_RBUTTONDOWN) {
					const POINT at{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
					self->filterPopup.outsideClick(at);
				}
				break;
			case WM_SIZE: self->menu.close(); self->branchPicker.close(false); self->filterPopup.close(false); self->resize(); return 0;
			case WM_ERASEBKGND: return 1;
			case WM_PAINT: {
				PAINTSTRUCT ps{}; HDC dc = BeginPaint(hwnd, &ps);
				self->drawBackground(dc); EndPaint(hwnd, &ps); return 0;
			}
			case WM_PRINTCLIENT: self->drawBackground(reinterpret_cast<HDC>(wParam)); return 0;
			case WM_TIMER: self->poll(); return 0;
			case WM_GIT_INDEX_CHANGED:
				if (self->activeWorkspace()) self->refresh();
				else self->pauseWatching();
				return 0;
				case showRelatedArea:
					if (lParam) self->showWorkingDiff(*reinterpret_cast<const GitWorkspace::Ref*>(lParam));
					else self->showWorktrees();
					return 0;
			case WM_LBUTTONDOWN: {
				self->branchPicker.close(false);
				self->filterPopup.close(false);
				const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
				if (self->area == Area::Log && PtInRect(&self->searchFrame, point)) { focus(self->search); return 0; }
				if (self->area == Area::Log && !self->branchesHidden && PtInRect(&self->branchSearchFrame, point)) { focus(self->branchSearch); return 0; }
				break;
			}
			case WM_CONTEXTMENU: {
				const auto control = reinterpret_cast<HWND>(wParam);
				if (control == self->search || control == self->details || control == self->branchSearch || control == self->commitMessage)
					self->menu.open(GitWorkspace::editorMenuPoint(control, lParam), control,
						GitWorkspace::editorMenuItems(control), self->font);
				return 0;
			}
			case WM_NOTIFY: {
				const auto& notice = *reinterpret_cast<SCNotification*>(lParam);
				if (notice.nmhdr.hwndFrom == self->search) {
					if (notice.nmhdr.code == SCN_FOCUSIN) { self->activateContext(); self->updateSearchCue(); }
					if (notice.nmhdr.code == SCN_FOCUSOUT) { self->updateSearchCue(); self->applyFilter(); }
					if (notice.nmhdr.code == SCN_MODIFIED) {
						self->searchModified(self->search, notice);
						if (notice.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))
							self->updateSearchCue();
					}
				} else if (notice.nmhdr.hwndFrom == self->commitMessage) {
					if (notice.nmhdr.code == SCN_FOCUSIN) self->activateContext();
					if (notice.nmhdr.code == SCN_UPDATEUI) self->commitScroll.repaint();
					if (notice.nmhdr.code == SCN_MODIFIED && (notice.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT)))
						self->updateCommitCue();
				} else if (notice.nmhdr.hwndFrom == self->branchSearch) {
					const bool focusChanged = notice.nmhdr.code == SCN_FOCUSIN || notice.nmhdr.code == SCN_FOCUSOUT;
					const bool textChanged = notice.nmhdr.code == SCN_MODIFIED &&
						(notice.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT));
					if (notice.nmhdr.code == SCN_FOCUSIN) self->activateContext();
					if (notice.nmhdr.code == SCN_MODIFIED) self->searchModified(self->branchSearch, notice);
					if (textChanged) {
						const bool previous = std::exchange(self->updating, true);
						self->populateBranches();
						self->updating = previous;
					}
					if (focusChanged || textChanged) {
						const bool cue = !SendMessageW(self->branchSearch, SCI_GETLENGTH, 0, 0) &&
							!SendMessageW(self->branchSearch, SCI_GETFOCUS, 0, 0);
						SendMessageW(self->branchSearch, SCI_EOLANNOTATIONSETTEXT, 0,
							reinterpret_cast<LPARAM>(cue ? "Branch or tag" : nullptr));
					}
				} else if (notice.nmhdr.hwndFrom == self->details) {
					if (notice.nmhdr.code == SCN_FOCUSIN) self->activateContext();
					if (notice.nmhdr.code == SCN_UPDATEUI) self->detailsScroll.repaint();
				}
				return 0;
			}
			case WM_SETFOCUS: focus(self->otherLog ? self->log.window() : self->area != Area::Log ? self->related.window() : self->changes.window()); return 0;
			case WM_SETTINGCHANGE: self->updateFont(); self->resize(); return 0;
			case WM_NCDESTROY: KillTimer(hwnd, 1); self->hwnd = nullptr; break;
			}
			return DefWindowProcW(hwnd, message, wParam, lParam);
		}

		void create(HWND parent, HINSTANCE instance)
		{
			WNDCLASSW cls{}; cls.hInstance = instance; cls.lpszClassName = L"NppGitWorkspace";
			cls.lpfnWndProc = procedure; cls.hCursor = LoadCursor(nullptr, IDC_ARROW);
			RegisterClassW(&cls);
			CreateWindowExW(WS_EX_CONTROLPARENT, cls.lpszClassName, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
				0, 0, 0, 0, parent, nullptr, instance, this);
			if (!hwnd) throw std::runtime_error("Cannot create Git workspace window.");
			changes.create(hwnd, instance, 2, L"Changes", true);
			commitTab.create(hwnd, instance, 22, L"Commit", L"Commit");
			shelfTab.create(hwnd, instance, 23, L"Shelf", L"Shelf");
			commitOptions.create(hwnd, instance, 24, L"Commit Options", Icon::Settings);
			commitButton.create(hwnd, instance, 25, L"Commit", L"Commit");
			commitPush.create(hwnd, instance, 26, L"Commit and Push", L"Commit and Push...");
			commitButton.primary = true;
			commitPush.framed = true;
			commitMessage = GitWorkspace::createText(hwnd, instance, 27, L"Commit Message");
			SendMessageW(commitMessage, SCI_SETWRAPMODE, SC_WRAP_WORD, 0);
			SendMessageW(commitMessage, SCI_EOLANNOTATIONSETSTYLEOFFSET, 1, 0);
			SendMessageW(commitMessage, SCI_EOLANNOTATIONSETVISIBLE, EOLANNOTATION_STANDARD, 0);
			updateCommitCue();
			commitScroll.create(hwnd, instance, commitMessage);
			commitTab.checked = true;
			commitTab.action = [this] { showSide(false); };
			shelfTab.action = [this] { showSide(true); };
			commitOptions.action = [this] { optionsMenu(); };
			commitButton.action = [this] { performCommit(false); };
			commitPush.action = [this] { performCommit(true); };
			branchSearch = GitWorkspace::createText(hwnd, instance, 10, L"Branch or tag");
			SendMessageW(branchSearch, SCI_SETMODEVENTMASK, SC_MOD_INSERTCHECK | SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT, 0);
			SendMessageW(branchSearch, SCI_EOLANNOTATIONSETSTYLEOFFSET, 1, 0);
			SendMessageW(branchSearch, SCI_EOLANNOTATIONSETVISIBLE, EOLANNOTATION_STANDARD, 0);
			SendMessageW(branchSearch, SCI_EOLANNOTATIONSETTEXT, 0, reinterpret_cast<LPARAM>("Branch or tag"));
			SendMessageW(branchSearch, SCI_CLEARCMDKEY, SCK_RETURN, 0);
			SendMessageW(branchSearch, SCI_CLEARCMDKEY, SCK_TAB, 0);
			branches.create(hwnd, instance, 3, L"Branches", true);
			search = GitWorkspace::createText(hwnd, instance, 6, L"Text or hash");
			SendMessageW(search, SCI_SETMODEVENTMASK, SC_MOD_INSERTCHECK | SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT, 0);
			SendMessageW(search, SCI_EOLANNOTATIONSETSTYLEOFFSET, 1, 0);
			SendMessageW(search, SCI_EOLANNOTATIONSETVISIBLE, EOLANNOTATION_STANDARD, 0);
			updateSearchCue();
			SendMessageW(search, SCI_CLEARCMDKEY, SCK_RETURN, 0);
			SendMessageW(search, SCI_CLEARCMDKEY, SCK_TAB, 0);
			regex.create(hwnd, instance, 7, L"Regex", Icon::Regex);
			matchCase.create(hwnd, instance, 8, L"Match Case", Icon::MatchCase);
			log.create(hwnd, instance, 4, L"Log", true);
			const wchar_t* names[]{L"Branch", L"User", L"Date", L"Paths"};
			for (size_t i = 0; i < filters.size(); ++i) {
				filters[i].create(hwnd, instance, 11 + static_cast<int>(i), names[i], names[i]);
				filters[i].combo = true;
				filters[i].action = [this, i] { filterButton(i); };
				if (i) {
					filters[i].clearAction = [this, i] { clearFilter(i); };
					filters[i].hover = [this, i](bool show) {
						if (show && !filterDescriptions[i].empty() && !filterPopup.visible())
							hint.show(filters[i].window(), filterDescriptions[i].c_str(), font);
						else hint.hide();
					};
				}
			}
			auto toolbarButton = [&](GitWorkspace::Button& button, int id, const wchar_t* name, Caption content, std::function<void()> action) {
				button.create(hwnd, instance, id, name, std::move(content));
				button.action = std::move(action);
				button.hover = [this, &button, name](bool show) {
					if (show) hint.show(button.window(), &button == &shelveButton && stagingMode ? L"Stash Silently" : name, font);
					else hint.hide();
				};
			};
			toolbarButton(amendButton, 28, L"Amend", L"Amend last commit", [this] { toggleAmend(); });
			amendButton.checkbox = true;
			toolbarButton(historyButton, 29, L"Commit Message History", Icon::History, [this] { showMessageHistory(); });
			toolbarButton(refreshChanges, 30, L"Refresh", Icon::Refresh, [this] { refresh(); });
			toolbarButton(rollbackButton, 31, L"Rollback", Icon::Rollback, [this] { rollbackChanges(chosenRows()); });
			toolbarButton(showChangesDiff, 66, L"Show Diff", Icon::Diff, [this] { showDiff(changes.window()); });
			toolbarButton(shelveButton, 32, L"Shelve Silently", Icon::Shelve, [this] {
				if (stagingMode) {
					useContextRoot(changes.window());
					runGitAction(L"Stash Changes", {L"stash", L"push"}, true);
				}
				else createShelf(chosenRows(), false, true);
			});
			toolbarButton(expandChanges, 33, L"Expand All", Icon::ExpandAll, [this] { expandGroups(true); });
			toolbarButton(collapseButton, 34, L"Collapse All", Icon::CollapseAll, [this] { expandGroups(false); });
			toolbarButton(groupChanges, 61, L"Group by Directory", Icon::Group, [this] { groupSideFiles(); });
			toolbarButton(hideBranches, 35, L"Hide Branches", Icon::Backward, [this] { toggleBranches(); });
			toolbarButton(newBranch, 36, L"New Branch", Icon::Add, [this] {
				useContextRoot(branches.window());
				const auto refs = selectedBranches();
				makeRef(refs.empty() ? snapshot.head : refs.front().hash, false);
			});
			toolbarButton(checkoutBranch, 37, L"Checkout", Icon::Check, [this] {
				useContextRoot(branches.window());
				const auto refs = selectedBranches();
				if (refs.size() == 1) switchBranch(refs.front());
			});
			toolbarButton(deleteBranch, 38, L"Delete", Icon::Remove, [this] { useContextRoot(branches.window()); deleteSelection(selectedBranches()); });
			toolbarButton(compareBranch, 39, L"Compare with Current", Icon::Diff, [this] { useContextRoot(branches.window()); compareSelected(); });
			toolbarButton(myBranch, 40, L"Show My Branches", Icon::Person, [this] {
				onlyMine = !onlyMine;
				myBranch.checked = onlyMine; myBranch.repaint();
				refresh();
			});
			toolbarButton(fetchBranches, 41, L"Fetch", Icon::Fetch, [this] { useContextRoot(branches.window()); runGitAction(L"Fetch", {L"fetch", L"--all"}, false); });
			toolbarButton(favoriteBranch, 42, L"Toggle Favorite", Icon::FavoriteOutline, [this] { useContextRoot(branches.window()); toggleFavorites(); });
			toolbarButton(branchOptions, 43, L"Branch Options", Icon::Settings, [this] {
				menu.openOptions(branchOptions.window(), font, [this] { return branchSettings(); });
			});
			toolbarButton(updateBranches, 44, L"Update Selected Branches", Icon::Update, [this] { useContextRoot(branches.window()); updateSelected(selectedBranches()); });
			toolbarButton(branchPopupButton, 45, L"Git Branches", Caption(L"Git", Icon::Down), [this] { branchPopup(); });
			branchPopupButton.dismissPopup = [this] {
				if (!branchPicker.visible()) return false;
				branchPicker.close(true);
				return true;
			};
			toolbarButton(logTab, 46, L"Log", L"Log", [this] { switchLog(nullptr); });
			toolbarButton(closeExtraLog, 74, L"Close Log Tab", Icon::Close, [this] { closeActiveLog(); });
			createJumpNotice(instance);
			logTab.checked = true;
			toolbarButton(worktreesTab, 47, L"Worktrees", L"Worktrees", [this] { showWorktrees(); });
			toolbarButton(comparisonTab, 48, L"Changes with Working Tree", L"", [this] { showArea(Area::Local); });
			toolbarButton(closeComparison, 49, L"Close Comparison", Icon::Close, [this] {
				comparisonRef = {};
				if (area == Area::Local) showArea(Area::Log);
				else resize();
			});
			toolbarButton(swapBranches, 58, L"Swap Branches", L"Swap branches", [this] {
				localFirst = !localFirst;
				populateLocal();
				InvalidateRect(hwnd, &directionCaption, FALSE);
			});
			swapBranches.link = true;
			toolbarButton(closeTrees, 59, L"Close Worktrees", Icon::Close, [this] {
				worktreesShown = false;
				if (area == Area::Worktrees) showArea(Area::Log);
				else resize();
			});
			toolbarButton(clearBranch, 60, L"Clear Branch Filter", Icon::Clear, [this] { setBranchFilter({}); });
			clearBranch.checked = true;
			filterPopup.isRootChecked = [this](size_t index) { return filter.paths.empty() && visibleRoot(index); };
			filterPopup.toggleRoot = [this](size_t index, bool exclusive) { toggleRoot(index, exclusive); };
			filterPopup.isFavorite = [this](const std::wstring& name) { return favoriteRef(name); };
			filterPopup.toggleFavorite = [this](const std::wstring& name) {
				if (name == L"HEAD") return;
				const bool add = !favoriteRef(name);
				const auto original = activeRoot;
				for (size_t i = 0; i < repositories.size(); ++i) {
					if (!visibleRoot(i) || hashOf(repository(i).snapshot, name).empty()) continue;
					useRoot(i);
					auto next = branchDisplay;
					if (add) next.favorites.insert(name); else next.favorites.erase(name);
					changeBranchDisplay(std::move(next));
				}
				useRoot(original);
			};
			related.create(hwnd, instance, 50, L"Worktrees and Changes", true, false);
			related.onFocus = [this] { activateContext(); useContextRoot(related.window()); };
			related.onMenu = [this](POINT point) { contextMenu(related.window(), point); };
			related.onSelection = [this](int) {
				enableRelatedActions();
				if (area == Area::Local) updateEditorPreview(related.window());
			};
			related.drawRow = [this](HDC dc, int row, RECT rect, COLORREF fg, COLORREF bg) { drawRelated(dc, row, rect, fg, bg); };
			related.onOpen = [this](int row) {
				if (area == Area::Worktrees) invokeRelated(1);
				else if (localTree.fileAt(row) >= 0) invokeRelated(0);
				else { localTree.toggle(related, row); enableRelatedActions(); }
			};
			related.onDisclosure = [this](int row, int key, bool keyboard) {
				if (area != Area::Local || !localTree.disclosure(related, row, key, keyboard)) return false;
				enableRelatedActions();
				return true;
			};
			for (size_t i = 0; i < relatedTools.size(); ++i) {
				auto& button = relatedTools[i];
				button.create(hwnd, instance, 51 + static_cast<int>(i), L"", L"");
				button.action = [this, i] { invokeRelated(i); };
				button.hover = [this, i](bool show) {
					if (show && i < relatedActions.size()) hint.show(relatedTools[i].window(), relatedActions[i].label.c_str(), font);
					else hint.hide();
				};
			}
			enableBranchActions();
			changes.onSelection = [this](int) {
				useContextRoot(changes.window()); enableChangeActions();
				if (!shelfShown && sideTree.fileAt(changes.cursor()) >= 0) updateEditorPreview(changes.window());
			};
			enableChangeActions();
			toolbarButton(graphButton, 62, L"Graph Options", Icon::Vcs, [this] {
				menu.openOptions(graphButton.window(), font, [this] { return graphOptions(); });
			});
			toolbarButton(viewButton, 63, L"View Options", Icon::Preview, [this] {
				menu.openOptions(viewButton.window(), font, [this] { return logOptions(); });
			});
			toolbarButton(jumpButton, 64, L"Go to Hash/Branch/Tag", Icon::Search, [this] { goToRef(); });
			toolbarButton(cherryButton, 65, L"Cherry-Pick", Icon::CherryPick, [this] {
				useContextRoot(log.window());
				if (!canCherryPick()) return;
				std::vector<std::wstring> hashes;
				for (const int row : log.selection()) hashes.push_back(commits[row].hash);
				cherryPick(hashes);
			});
			EnableWindow(cherryButton.window(), FALSE);
			toolbarButton(refreshLog, 15, L"Refresh", Icon::Refresh, [this] { refresh(); });
			toolbarButton(previewButton, 16, L"Show Diff Preview", Icon::LogPreview, [this] {
				inlinePreview = !inlinePreview;
				previewButton.checked = inlinePreview; previewButton.repaint();
				previewFiles();
			});
			toolbarButton(fileDiff, 17, L"Show Diff", Icon::Diff, [this] { showDiff(files.window()); });
			toolbarButton(fileSource, 18, L"Jump to Source", Icon::Edit, [this] { editSource(files.window()); });
			toolbarButton(expandFiles, 19, L"Expand All", Icon::ExpandAll, [this] { expandFileTree(true); });
			toolbarButton(collapseFiles, 20, L"Collapse All", Icon::CollapseAll, [this] { expandFileTree(false); });
			toolbarButton(groupFiles, 21, L"View Options", Icon::Settings, [this] {
				menu.openOptions(groupFiles.window(), font, [this] { return fileOptions(); });
			});
			files.create(hwnd, instance, 9, L"Changed Files", true);
			details = GitWorkspace::createText(hwnd, instance, 5, L"Commit Details");
			SendMessageW(details, SCI_SETREADONLY, TRUE, 0);
			SendMessageW(details, SCI_SETWRAPMODE, SC_WRAP_WORD, 0);
			SendMessageW(details, SCI_SETUNDOCOLLECTION, FALSE, 0);
			detailsScroll.create(hwnd, instance, details);
			menu.create(hwnd, instance);
			menu.keymap = &keymap;
			hint.create(hwnd, instance);
			for (auto list : {&changes, &branches, &log, &files}) {
				list->onFocus = [this, list] { activateContext(); useContextRoot(list->window()); };
				list->onMenu = [this, list](POINT point) { contextMenu(list->window(), point); };
			}
			auto toggle = [this](GitWorkspace::Button& button) {
				button.checked = !button.checked;
				button.repaint(); applyFilter();
			};
			regex.action = [this, toggle] { toggle(regex); };
			matchCase.action = [this, toggle] { toggle(matchCase); };
			regex.hover = [this](bool show) { if (show) hint.show(regex.window(), L"Regex", font); else hint.hide(); };
			matchCase.hover = [this](bool show) { if (show) hint.show(matchCase.window(), L"Match Case", font); else hint.hide(); };
			changes.drawRow = [this](HDC dc, int row, RECT rect, COLORREF fg, COLORREF bg) { drawChange(dc, row, rect, fg, bg); };
			changes.hitCheck = [this](int row, int x) {
				return !shelfShown && !stagingMode && changes.valid(row) &&
					GitWorkspace::TreeLayout(sideTree.rows[row].depth, true, changes.frame ? 1 : 0).hitCheck(x) &&
					sideCheckState(row) >= 0;
			};
			changes.onCheck = [this](int row) { toggleChange(row, false); };
			changes.onSpace = [this](int row) { if (shelfShown) openSideRow(row); else toggleChange(row, true); };
			changes.onDisclosure = [this](int row, int value, bool keyboard) { return discloseSide(row, value, keyboard); };
			branches.drawRow = [this](HDC dc, int row, RECT rect, COLORREF fg, COLORREF bg) {
				if (branchTree.nodes[branchTree.rows[row].node].kind == Tree::Kind::Repository)
					drawRepository(branchTree, dc, row, rect, fg, false, false);
				else drawTree(branchTree, visibleFiles, dc, row, rect, fg, bg);
			};
			files.drawRow = [this](HDC dc, int row, RECT rect, COLORREF fg, COLORREF bg) {
				if (fileTree.nodes[fileTree.rows[row].node].kind == Tree::Kind::Repository)
					drawRepository(fileTree, dc, row, rect, fg, false, false);
				else drawTree(fileTree, visibleFiles, dc, row, rect, fg, bg);
			};
			log.drawRow = [this](HDC dc, int row, RECT rect, COLORREF fg, COLORREF bg) { drawLog(dc, row, rect, fg, bg); };
			branches.onDisclosure = [this](int row, int key, bool keyboard) {
				if (!branchTree.disclosure(branches, row, key, keyboard)) return false;
				enableBranchActions();
				return true;
			};
			files.onDisclosure = [this](int row, int key, bool keyboard) { return fileTree.disclosure(files, row, key, keyboard); };
			branches.onOpen = [this](int row) {
				if (!branchTree.nodes[branchTree.rows[row].node].children.empty()) { branchTree.toggle(branches, row); enableBranchActions(); }
				else if (!highlightedRefs.empty()) filterSelectedBranches();
			};
			branches.onSelection = [this](int) { branchSelection(); };
			log.onSelection = [this](int) {
				if (!updating) { pendingNavigation.clear(); dismissJump(); selectCommit(); }
			};
			log.onPointer = [this](int row, RECT cell, POINT point) { return graphPointer(row, cell, point); };
			log.onElementClick = [this] { graphClick(); };
			log.onHint = [this](int row) {
				if (row < 0 || static_cast<size_t>(row) >= commits.size()) { hint.hide(); return; }
				std::wstring label;
				if (!graphHover.jump.empty()) {
					label = L"Jump to " + graphHover.jump.substr(graphHover.jump.find(L':') + 1, 8);
					if (!graphHover.subject.empty()) label += L"  " + graphHover.subject;
				} else if (!graphHover.element) {
					label = commits[row].refs;
					if (multiple()) label = repository(commits[row].repository).rootLabel + (label.empty() ? L"" : L"  " + label);
				}
				if (label.empty()) hint.hide();
				else hint.show(log.window(), label.c_str(), font, (row - log.first() + 1) * log.cellHeight());
			};
			files.onSelection = [this](int) { useContextRoot(files.window()); enableFileActions(); previewFiles(); updateEditorPreview(); };
			enableFileActions();
			changes.onOpen = [this](int row) { openSideRow(row); };
			files.onOpen = [this](int row) {
				if (fileTree.nodes[fileTree.rows[row].node].kind == Tree::Kind::File) showDiff(files.window());
				else if (!fileTree.nodes[fileTree.rows[row].node].children.empty()) fileTree.toggle(files, row);
			};
			updateFont(); resize(); SetTimer(hwnd, 1, 100, nullptr);
			if (!lowerLog) refresh();
		}

	};

	class Page final : public DocumentPage
	{
		struct Tab {
			GitWorkspace::Surface split;
			View top;
			std::unique_ptr<View> bottom;
			HWND window() const { return bottom ? split.window() : top.hwnd; }
			void layout()
			{
				const auto bounds = split.bounds();
				const auto half = bounds.bottom / 2;
				GitWorkspace::place(top.hwnd, 0, 0, bounds.right, half);
				GitWorkspace::place(bottom->hwnd, 0, half + 1, bounds.right, bounds.bottom - half - 1);
			}
		};
		static constexpr int lowerControl = 1000;
	public:
		Page(std::wstring folder, OpenWorkspaceDiff diff, OpenGitWorkspace open, std::wstring from, std::wstring to) :
			_folder(std::move(folder)), _base(std::move(from)), _target(std::move(to)),
			_openDiff(std::move(diff)), _openWorkspace(std::move(open)) {}
		std::wstring title() const override { return gitWorkspacePageTitle(_folder, _base, _target); }
		std::wstring type() const override { return _base.empty() ? L"git-workspace" : L"git-branches"; }
		std::wstring identity() const override { return _base.empty() ? _folder : branchPageIdentity(_folder, _base, _target); }
		std::wstring containingDirectory(HWND editor) const override {
			const auto i = _views.find(editor);
			return i == _views.end() ? std::wstring{} : i->second->top.snapshot.root;
		}
		HWND window(HWND editor, HWND parent, HINSTANCE instance) override {
			auto& slot = _views[editor];
			if (slot) return slot->window();
			auto tab = std::make_unique<Tab>();
			auto initialize = [&](View& view, bool reverse) {
				view.folder = _folder;
				view.editor = editor;
				view.openWorkspace = _openWorkspace;
				view.openDiff = [this, reverse](GitWorkspace::DiffSelection files, HWND source, int control, bool activate) {
					_openDiff(std::move(files), source, control + (reverse ? lowerControl : 0), activate);
				};
				if (tab->bottom) {
					view.rangeBase = reverse ? _target : _base;
					view.rangeTarget = reverse ? _base : _target;
					view.otherLog = reverse ? &tab->top : tab->bottom.get();
					view.lowerLog = reverse;
				}
				view.create(tab->bottom ? tab->split.window() : parent, instance);
			};
			if (_base.empty()) initialize(tab->top, false);
			else {
				tab->bottom = std::make_unique<View>();
				tab->split.create(parent, instance, 0, L"Compare Branches", WS_CLIPCHILDREN);
				initialize(tab->top, false);
				initialize(*tab->bottom, true);
				tab->split.handle = [state = tab.get()](UINT msg, WPARAM w, LPARAM l) -> LRESULT {
					if (msg == WM_SIZE) { state->layout(); return 0; }
					if (msg == WM_SETFOCUS) { focus(state->top.log.window()); return 0; }
					if (msg == WM_GIT_INDEX_CHANGED) {
						if (state->top.activeWorkspace()) state->top.refresh();
						else state->top.pauseWatching();
						return 0;
					}
					return DefWindowProcW(state->split.window(), msg, w, l);
				};
				tab->split.draw = [](HDC dc, const RECT& bounds) { Appearance::fill(dc, bounds, Appearance::border()); };
				tab->layout();
				ShowWindow(tab->top.hwnd, SW_SHOWNA);
				ShowWindow(tab->bottom->hwnd, SW_SHOWNA);
			}
			slot = std::move(tab);
			return slot->window();
		}
		bool initialContentLoading(HWND editor) const noexcept override {
			const auto view = _views.find(editor);
			if (view == _views.end() || !view->second) return false;
			const auto& tab = *view->second;
			return tab.top.initialContentPending || (tab.bottom && tab.bottom->initialContentPending);
		}
		void hide(HWND editor) override {
			auto i = _views.find(editor);
			if (i == _views.end()) return;
			auto& tab = *i->second;
			tab.top.pauseWatching();
			tab.top.branchPicker.close(false);
			tab.top.filterPopup.close(false);
			if (tab.bottom) {
				tab.bottom->branchPicker.close(false);
				tab.bottom->filterPopup.close(false);
			}
			ShowWindow(tab.window(), SW_HIDE);
		}
		bool visible(HWND editor) const override {
			auto i = _views.find(editor);
			return i != _views.end() && IsWindowVisible(i->second->window());
		}
		bool contains(HWND editor, HWND target) const override {
			auto i = _views.find(editor);
			return i != _views.end() && (target == i->second->window() || IsChild(i->second->window(), target));
		}
		HWND focusControl(HWND editor, int control) const override {
			auto i = _views.find(editor);
			if (i == _views.end()) return nullptr;
			const auto& tab = *i->second;
			return tab.bottom && control >= lowerControl ? GetDlgItem(tab.bottom->hwnd, control - lowerControl) : GetDlgItem(tab.top.hwnd, control);
		}
		void documentSaved(PageDocumentHandle file) override {
			if (!_base.empty()) return;
			auto name = std::wstring(GitWorkspace::editorApi().documentInfo(file).path);
			std::replace(name.begin(), name.end(), L'\\', L'/');
			for (auto& item : _views) {
				auto& view = item.second->top;
				if (view.snapshot.root.empty()) continue;
				auto index = view.pathOwner(name);
				if (index == SIZE_MAX && view.multiple()) {
					std::error_code error;
					const auto actual = std::filesystem::canonical(name, error);
					if (!error) index = view.pathOwner(actual.generic_wstring());
				}
				if (index != SIZE_MAX) view.savedRoots.insert(view.repository(index).snapshot.root);
			}
		}
		View* commitView(HWND editor) const
		{
			const auto found = _views.find(editor);
			return found == _views.end() || found->second->bottom ? nullptr : &found->second->top;
		}
		void detach(HWND editor) override { _views.erase(editor); }
		void themeChanged() override {
			for (auto& item : _views) for (auto view : {&item.second->top, item.second->bottom.get()})
				if (view) { view->updateFont(); view->resize(); }
		}
		bool translate(MSG& message) override {
			// A title bar or another view can receive the press without taking focus.
			switch (message.message) {
			case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK:
			case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK:
			case WM_NCLBUTTONDOWN: case WM_NCLBUTTONDBLCLK: case WM_NCRBUTTONDOWN: case WM_NCRBUTTONDBLCLK:
			case WM_NCMBUTTONDOWN: case WM_NCMBUTTONDBLCLK: case WM_NCXBUTTONDOWN: case WM_NCXBUTTONDBLCLK:
				for (auto& item : _views) for (auto view : {&item.second->top, item.second->bottom.get()}) {
					if (!view || !view->branchPicker.visible()) continue;
					if ((message.message == WM_LBUTTONDOWN || message.message == WM_LBUTTONDBLCLK) &&
						message.hwnd == view->branchPopupButton.window()) continue;
					view->branchPicker.outsideClick(message.hwnd);
				}
				break;
			}
			for (auto& item : _views) for (auto view : {&item.second->top, item.second->bottom.get()}) {
				if (view && IsWindowVisible(view->hwnd) && (message.hwnd == view->hwnd || IsChild(view->hwnd, message.hwnd)))
					return view->translate(message);
			}
			return false;
		}
	private:
		std::wstring _folder, _base, _target;
		OpenWorkspaceDiff _openDiff;
		OpenGitWorkspace _openWorkspace;
		std::map<HWND, std::unique_ptr<Tab>> _views;
	};
}

namespace
{
	View* commitView(const std::shared_ptr<DocumentPage>& page, HWND editor, const GitWorkspace::DiffRequest& request)
	{
		auto source = dynamic_cast<Page*>(page.get());
		auto view = source ? source->commitView(editor) : nullptr;
		if (!view || view->stagingMode || request.changelist.empty()) return nullptr;
		const size_t index = view->findRoot(request.root);
		if (index == SIZE_MAX || (!request.left.revision.empty() &&
			request.left.revision != view->repository(index).snapshot.head)) return nullptr;
		return view;
	}
}

std::optional<size_t> readCommitLines(const PageFocusTarget& origin, const GitWorkspace::DiffRequest& request,
	GitWorkspace::CommitLines* lines)
{
	using namespace GitWorkspace;
	const auto source = origin.page.lock();
	auto view = commitView(source, origin.editor, request);
	if (!view) return {};
	if (lines) {
		const auto& state = view->repository(view->findRoot(request.root));
		const auto& changes = state.snapshot.changes;
		const auto it = std::find_if(changes.begin(), changes.end(), [&](const Change& entry) { return entry.path == request.right.path; });
		if (it == changes.end() || it->conflict || it->index == '?' || it->index == 'D' || it->worktree == 'D') return {};
		lines->change = *it;
		lines->group = request.changelist;
		lines->generation = view->listGeneration;
		lines->lists.checkByDefault = state.changelists.checkByDefault;
		lines->lists.active = state.changelists.active;
		lines->lists.copyFileChoices(state.changelists, it->path);
	}
	return view->listGeneration;
}

bool updateCommitLines(HWND owner, const PageFocusTarget& origin, const GitWorkspace::DiffRequest& request,
	GitWorkspace::CommitLines& lines, const GitWorkspace::LineSelection* move)
{
	using namespace GitWorkspace;
	const auto source = origin.page.lock();
	auto view = commitView(source, origin.editor, request);
	if (!view || lines.generation != view->listGeneration) return false;
	ChangelistDraft target;
	if (move) {
		bool belongs = false;
		for (const auto& b : move->file.blocks) {
			if (move->state(b, lines.membership()) > 0) { belongs = true; break; }
		}
		if (belongs) {
			target.activate = view->repository(view->findRoot(request.root)).changelists.activateNew;
			if (!editChangelist(owner, view->repository(view->findRoot(request.root)).changelists, target, true) || target.name == lines.group) return true;
			view = commitView(source, origin.editor, request);
			if (!view || lines.generation != view->listGeneration) return false;
		} else {
			target.name = lines.group;
			target.description = view->repository(view->findRoot(request.root)).changelists.description(lines.group);
		}
		lines.lists.moveLines(lines.change, target.name, *move);
		if (!lines.membership()) lines.group = target.name;
	} else lines.store();
	view->repository(view->findRoot(request.root)).changelists.copyFileChoices(lines.lists, lines.change.path);
	lines.generation = ++view->listGeneration;
	if (move) {
		view->repository(view->findRoot(request.root)).changelists.save(target);
		view->collapsedGroups.erase(target.name);
		if (!view->shelfShown) view->populateChanges();
	} else view->changes.repaint();
	return true;
}

std::wstring gitWorkspacePageTitle(const std::wstring& folder, const std::wstring& base, const std::wstring& target)
{
	if (!base.empty()) return L"Compare: " + View::branchName(target) + L" / " + View::branchName(base);
	const auto end = folder.find_last_not_of(L"/\\");
	const auto begin = folder.find_last_of(L"/\\", end);
	const auto start = begin == std::wstring::npos ? 0 : begin + 1;
	return L"Git: " + folder.substr(start, end - start + 1);
}

std::wstring branchPageIdentity(const std::wstring& folder, const std::wstring& base, const std::wstring& target)
{
	std::wstring value;
	for (const auto& part : {folder, base, target}) GitWorkspace::packField(value, part);
	return value;
}

std::shared_ptr<DocumentPage> makeGitWorkspacePage(const std::wstring& folder, OpenWorkspaceDiff openDiff,
	OpenGitWorkspace openWorkspace, const std::wstring& base, const std::wstring& target)
{
	return std::make_shared<Page>(folder, std::move(openDiff), std::move(openWorkspace), base, target);
}

void clearGitAnnotations()
{
	GitWorkspace::editorApi().clearMargins(annotationMargin);
}
