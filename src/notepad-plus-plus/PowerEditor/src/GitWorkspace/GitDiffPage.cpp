// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "GitDiffPage.h"
#include "GitTabIdentity.h"
#include "GitWorkspacePage.h"
#include "GitKeymap.h"
#include "GitControls.h"
#include "GitCodeEditor.h"
#include "GitFileMenu.h"
#include "GitChanges.h"
#include "AsyncRead.h"
#include "ScintillaEditView.h"
#include "NppDarkMode.h"
#include "MISC/PluginsManager/Notepad_plus_msgs.h"
#include "menuCmdID.h"
#include "Utf8_16.h"
#include <commctrl.h>
#include <shlwapi.h>
#include <windowsx.h>
#include <algorithm>
#include <limits>
#include <filesystem>
#include <map>

namespace
{
	using namespace GitWorkspace;

	std::wstring packFiles(const DiffSelection& selection, bool forSession = false)
	{
		std::wstring value;
		for (const auto& request : selection.files) {
			for (const auto& field : {request.root, request.left.revision, request.left.path, request.left.label,
				request.right.revision, request.right.path, request.right.label, request.workingFile}) {
				packField(value, field);
			}
			if (!forSession) packField(value, request.changelist);
			if (const auto& patch = request.shelf) {
				packField(value, patch->withLocal ? L"shelf-local" : L"shelf");
				packField(value, patch->id);
				value += std::to_wstring(patch->ordinal) + L":";
			} else if (const auto& stage = request.staging) {
				packField(value, stage->threeWay ? L"three" : stage->side == ChangeSide::Staged ? L"staged" : L"unstaged");
				if (!forSession) continue;
				packField(value, stage->head);
				packField(value, stage->file.originalPath);
				packField(value, std::wstring{static_cast<wchar_t>(stage->file.index), static_cast<wchar_t>(stage->file.worktree)});
			} else packField(value, request.localFirst ? L"local-first" : request.combined ? L"1" : L"0");
		}
		return value;
	}

	DiffRequest readFile(const std::wstring& value, size_t& offset, bool chain)
	{
		DiffRequest request;
		for (auto* field : {&request.root, &request.left.revision, &request.left.path, &request.left.label,
			&request.right.revision, &request.right.path, &request.right.label, &request.workingFile}) {
			*field = readField(value, offset);
		}
		if (chain) {
			const auto mode = readField(value, offset);
			if (mode == L"shelf" || mode == L"shelf-local") {
				auto id = readField(value, offset);
				request.shelf = ShelfDiff{std::move(id), readNumber(value, offset), mode == L"shelf-local"};
			} else if (mode == L"three" || mode == L"staged" || mode == L"unstaged") {
				StagingDiff stage;
				stage.head = readField(value, offset);
				stage.file.path = request.right.path;
				stage.file.originalPath = readField(value, offset);
				const auto flags = readField(value, offset);
				if (flags.size() != 2) throw std::runtime_error("Invalid saved Git file status.");
				stage.file.index = static_cast<char>(flags[0]);
				stage.file.worktree = static_cast<char>(flags[1]);
				stage.side = mode == L"staged" ? ChangeSide::Staged : ChangeSide::Unstaged;
				stage.threeWay = mode == L"three";
				request.staging = std::move(stage);
			} else if (mode == L"local-first") request.localFirst = true;
			else if (mode == L"0" || mode == L"1") request.combined = mode == L"1";
			else throw std::runtime_error("Invalid saved Git comparison.");
		}
		return request;
	}

	void validateSelection(const DiffSelection& selection)
	{
		if (selection.index >= selection.files.size())
			throw std::runtime_error("No file selected for comparison.");
	}

	class DiffPage final : public DocumentPage
	{
		struct View
		{
			DiffPage& page;
			HWND hwnd = nullptr, hostEditor = nullptr;
			Button previousHunk, nextHunk, previousFile, nextFile, viewerMode, whitespaceMode, collapseButton, settings;
			GitCodeEditor unifiedCode, indexCode;
			HWND unifiedEditor = nullptr, indexEditor = nullptr;
			EditorScroll unifiedScroll{true};
			EditorScroll indexScroll{true}, indexHorizontal{false};
			std::vector<size_t> unifiedStarts;
			std::wstring findText;
			int whitespace = 0;
			bool unifiedView = false, collapse = false, words = true;
			struct Scrollbars { EditorScroll vertical{true}, horizontal{false}; };
			Scrollbars bars[2];
			Menu menu;
			Hint hint;
			HFONT font = nullptr;
			std::wstring status, labels[2];
			int activeSide = 1;
			// Backup reads the document attached to the view. Keep edits and undo
			// history attached, but recycle the view when just browsing files.
			struct LocalEditor {
				std::unique_ptr<ScintillaEditView> view;
				std::wstring path;
				bool reusable() const {
					const auto file = view->getCurrentBuffer();
					return !file->isDirty() && !file->isLoadedDirty() && !file->getUserReadOnly() &&
						file->getEncoding() == -1 && !file->isMonitoringOn() && file->getBackupFileName().empty() &&
						!view->execute(SCI_CANUNDO) && !view->execute(SCI_CANREDO);
				}
			};
			struct Editors {
				ScintillaEditView history[2];
				std::map<Buffer*, LocalEditor> local;
				ScintillaEditView* active = nullptr;
				ScintillaEditView& operator[](int side) { return side == 1 && active ? *active : history[side]; }
				const ScintillaEditView& operator[](int side) const { return side == 1 && active ? *active : history[side]; }
			} editors;
			bool attached[2]{}, working = false, ready = false, activating = false;
			DiffScroll scroll[3];
			int pendingScroll = -1;
			bool syncScroll = true;
			DiffFolds folds;
			Keymap keymap;
			struct Comparison {
				LineComparison diff;
				std::shared_ptr<CommitLines> choices;
			};
			std::shared_ptr<Pending<Comparison>> comparing;
			std::shared_ptr<CommitLines> commit;
			std::optional<size_t> commitVersion;
			std::optional<GitEncoding> baselineEncoding;
			bool binary = false;
			std::vector<int> inclusion;
			int allIncluded = 0;
			RECT includeAll{};
			HWND hoverPane = nullptr;
			size_t hoverLine = SIZE_MAX;
			std::vector<WordSpan> wordSpans[2];
			DiffText texts[2];
			std::vector<DiffBlock> blocks, localBlocks;
			bool changed = false;
			ULONGLONG changedAt = 0;
			explicit View(DiffPage& owner) : page(owner) {}
			~View() {
				ready = false; cancel(comparing); folds.reset();
				if (hwnd) { KillTimer(hwnd, 1); SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0); }
				for (auto& [buffer, entry] : editors.local) {
					auto& view = entry.view;
					RemoveWindowSubclass(view->getHSelf(), editorProcedure, 1);
					buffer->removePageDocumentReference();
					view->destroy();
					MainFileManager.closeBuffer(buffer, view.get());
				}
				editors.active = nullptr;
				for (int side = 0; side < 2; ++side) {
					auto buffer = editors[side].getCurrentBufferID();
					if (editors[side].getHSelf()) RemoveWindowSubclass(editors[side].getHSelf(), editorProcedure, side);
					editors[side].destroy();
					if (attached[side]) MainFileManager.closeBuffer(buffer, &editors[side]);
				}
				if (indexEditor) RemoveWindowSubclass(indexEditor, editorProcedure, 2);
				if (unifiedEditor) RemoveWindowSubclass(unifiedEditor, unifiedProcedure, 0);
				indexCode.destroy();
				unifiedCode.destroy();
				if (hwnd) DestroyWindow(hwnd);
				if (font) DeleteObject(font);
			}
			int scale(int n) const { return NppParameters::getInstance()._dpiManager.scaleX(n); }
			HWND owner() const { return GetAncestor(hwnd, GA_ROOT); }
			void activate() {
				if (activating) return;
				activating = true; HWND focus = GetFocus();
				SendMessageW(owner(), NPPM_INTERNAL_SWITCHVIEWFROMHWND, 0, reinterpret_cast<LPARAM>(hostEditor));
				if (focus && IsChild(hwnd, focus)) GitWorkspace::focus(focus);
				activating = false;
			}
			int toolbarHeight() const { return scale(27); }
			int editorTop() const { return toolbarHeight() + scale(23); }
			int connectorWidth() const { return scale(26); }
			// The worktree document keeps its editing and undo state when the displayed sides swap.
			bool localFirst() const { return page.request().localFirst; }
			int displaySide(int side) const { return localFirst() ? 1 - side : side; }
			bool threeWay() const { return page.request().staging && page.request().staging->threeWay; }
			bool singlePane() const { return page.request().combined || (unifiedView && !threeWay() && !binary); }
			HWND pane(int side) const { return side == 2 ? indexEditor : editors[side].getHSelf(); }
			HWND focusedEditor() const { return singlePane() ? unifiedEditor : pane(activeSide); }
			std::pair<int, int> connector(const RECT& client, bool second = false) const
			{
				const int center = threeWay() ? client.right * (second ? 2 : 1) / 3 : client.right / 2;
				return {center - connectorWidth() / 2, center + connectorWidth() / 2};
			}

			void toggleView(bool unified)
			{
				if (linked && !unified) {
					editors[1].execute(SCI_SETSEL, toWorking(unifiedMessage(SCI_GETANCHOR)), toWorking(unifiedMessage(SCI_GETCURRENTPOS)));
					lockUnified();
				}
				unifiedView = unified;
				viewerMode.checked = unified;
				viewerMode.setContent(unified ? Icon::Unified : Icon::Split);
				if (ready && !changed && !comparing) present();
				resize();
				updateNavigation();
			}

			void present()
			{
				folds.reset();
				hoverPane = nullptr;
				hoverLine = SIZE_MAX;
				commitMargins();
				for (int side = 0; side < 2; ++side) {
					auto& edit = editors[side];
					const auto lines = edit.execute(SCI_GETLINECOUNT);
					edit.execute(SCI_SHOWLINES, 0, lines - 1);
					if (!collapse || singlePane() || changed || comparing) continue;
					collapseContext(blocks, side, static_cast<size_t>(lines), [&](size_t first, size_t end) {
						folds.hide(edit.getHSelf(), side, first, end);
					});
				}
				if (singlePane() && !page.request().combined) {
					try { buildUnified(); }
					catch (const std::exception& error) {
						lockUnified();
						unifiedView = viewerMode.checked = false;
						viewerMode.setContent(Icon::Split);
						resize();
						say(fromUtf8(error.what()));
					}
				}
				for (int side = 0; side < 2; ++side) {
					bars[side].vertical.repaint();
					InvalidateRect(editors[side].getHSelf(), nullptr, FALSE);
				}
				InvalidateRect(hwnd, nullptr, FALSE);
			}

			// Only the working document owns undo and save state. The unified pane
			// inserts read-only runs of deleted lines into a view of its bytes.
			struct DeletedRun { size_t start, end; };
			struct PendingEdit { size_t position, removed; std::string inserted; };
			std::vector<DeletedRun> deleted;
			std::vector<PendingEdit> unifiedEdits;
			bool linked = false, forwarding = false, processingInput = false;
			LRESULT unifiedMessage(UINT message, WPARAM w = 0, LPARAM l = 0) const {
				return SendMessageW(unifiedEditor, message, w, l);
			}
			size_t toWorking(size_t position) const {
				size_t skipped = 0;
				for (const auto& run : deleted) {
					if (position < run.start) break;
					if (position < run.end) return run.start - skipped;
					skipped += run.end - run.start;
				}
				return position - skipped;
			}
			size_t toUnified(size_t position) const {
				for (const auto& run : deleted) {
					if (position < run.start) break;
					position += run.end - run.start;
				}
				return position;
			}
			void rememberEdit(const SCNotification& n) {
				if (!linked || !processingInput || !(n.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) return;
				const auto pos = static_cast<size_t>(n.position), length = static_cast<size_t>(n.length);
				const bool insert = (n.modificationType & SC_MOD_INSERTTEXT) != 0;
				auto& change = unifiedEdits.emplace_back(PendingEdit{pos, insert ? 0 : length, {}});
				if (insert) {
					change.inserted.resize(length + 1);
					Sci_TextRange range{{static_cast<Sci_PositionCR>(pos), static_cast<Sci_PositionCR>(pos + length)}, change.inserted.data()};
					unifiedMessage(SCI_GETTEXTRANGE, 0, reinterpret_cast<LPARAM>(&range));
					change.inserted.resize(length);
				}
			}
			void lockUnified() {
				linked = false;
				unifiedMessage(SCI_SETREADONLY, TRUE);
			}
			void commitEdits() {
				if (unifiedEdits.empty()) return;
				auto pending = std::move(unifiedEdits);
				unifiedEdits.clear();
				if (!linked || !canApply()) { lockUnified(); invalidateDiff(); return; }
				// Validate the whole operation before changing the file. A paste
				// can generate both a deletion and an insertion in one message.
				for (auto& edit : pending) {
					const auto begin = edit.position;
					const auto end = begin + edit.removed;
					edit.position = toWorking(begin);
					for (auto& run : deleted) {
						if (begin >= run.end) continue;
						if (end >= run.start) {
							lockUnified();
							invalidateDiff();
							say(L"Lines from the other revision are read-only.");
							return;
						}
						run.start = run.start - edit.removed + edit.inserted.size();
						run.end = run.end - edit.removed + edit.inserted.size();
					}
				}
				auto& document = editors[1];
				forwarding = true;
				if (pending.size() > 1) document.execute(SCI_BEGINUNDOACTION);
				for (const auto& edit : pending) {
					document.execute(SCI_SETTARGETRANGE, edit.position, edit.position + edit.removed);
					document.execute(SCI_REPLACETARGET, edit.inserted.size(), reinterpret_cast<LPARAM>(edit.inserted.data()));
				}
				if (pending.size() > 1) document.execute(SCI_ENDUNDOACTION);
				document.execute(SCI_SETSEL, toWorking(unifiedMessage(SCI_GETANCHOR)), toWorking(unifiedMessage(SCI_GETCURRENTPOS)));
				forwarding = false;
			}
			static LRESULT CALLBACK unifiedProcedure(HWND window, UINT message, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
				auto& view = *reinterpret_cast<View*>(data);
				if (view.commit && view.singlePane()) {
					view.hover(window, message, l);
					if (message == WM_ERASEBKGND) return 1;
					if (message == WM_PAINT || message == WM_PRINTCLIENT)
						return paintDiffEditor(window, message, w, l, [&](HDC dc, const RECT& update) {
							view.paintGutter(window, dc, update);
						});
				}
				if (!view.working || !view.singlePane() || view.processingInput)
					return DefSubclassProc(window, message, w, l);
				if (message == SCI_CANUNDO || message == SCI_CANREDO) return view.editors[1].execute(message);
				const bool key = message == WM_KEYDOWN && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0;
				const bool redo = message == SCI_REDO || (key && (w == 'Y' || (w == 'Z' && GetKeyState(VK_SHIFT) < 0)));
				if (redo || message == SCI_UNDO || message == WM_UNDO || (key && w == 'Z')) {
					if (view.canApply()) view.editors[1].execute(redo ? SCI_REDO : SCI_UNDO);
					return 0;
				}
				if (!view.linked) return DefSubclassProc(window, message, w, l);
				view.processingInput = true;
				const auto result = DefSubclassProc(window, message, w, l);
				view.processingInput = false;
				view.commitEdits();
				return result;
			}

			void setUnifiedText(const std::string& value, int codePage = SC_CP_UTF8)
			{
				linked = false;
				unifiedMessage(SCI_SETREADONLY, FALSE);
				unifiedMessage(SCI_CLEARALL);
				unifiedMessage(SCI_SETCODEPAGE, codePage);
				if (!value.empty()) unifiedMessage(SCI_ADDTEXT, value.size(), reinterpret_cast<LPARAM>(value.data()));
				unifiedMessage(SCI_SETREADONLY, TRUE);
				unifiedMessage(SCI_GOTOPOS);
			}

			void markUnifiedWords() const
			{
				if (!words) return;
				for (int side = 0; side < 2; ++side) {
					const auto& editor = editors[side];
					const bool sameEncoding = editor.execute(SCI_GETCODEPAGE) == unifiedMessage(SCI_GETCODEPAGE);
					unifiedMessage(SCI_SETINDICATORCURRENT, 8 + displaySide(side));
					unifiedMessage(SCI_INDICATORCLEARRANGE, 0, unifiedMessage(SCI_GETLENGTH));
					size_t index = 0;
					for (const auto& span : wordSpans[side]) {
						if (commit && !included(side, span.line)) continue;
						while (index < blocks.size() && span.line >= (side ? blocks[index].rightEnd : blocks[index].leftEnd)) ++index;
						if (index >= blocks.size()) break;
						const auto& block = blocks[index];
						const auto preceding = localFirst() ? block.rightEnd - block.rightBegin : block.leftEnd - block.leftBegin;
						const auto line = unifiedStarts[index] + (displaySide(side) ? preceding : 0)
							+ span.line - (side ? block.rightBegin : block.leftBegin);
						const auto source = texts[side].lines[span.line];
						const auto target = unifiedMessage(SCI_POSITIONFROMLINE, line);
						if (target < 0) continue;
						const auto position = [&](size_t pos) -> LRESULT {
							if (sameEncoding) return target + static_cast<LRESULT>(pos - source);
							return unifiedMessage(SCI_POSITIONRELATIVE, target, editor.execute(SCI_COUNTCHARACTERS, source, pos));
						};
						const auto first = position(span.start), last = position(span.end);
						if (first >= 0 && last > first) unifiedMessage(SCI_INDICATORFILLRANGE, first, last - first);
					}
				}
			}

			void buildUnified()
			{
				const auto firstVisible = unifiedMessage(SCI_GETFIRSTVISIBLELINE);
				std::string text;
				std::vector<std::pair<size_t, int>> markers;
				std::vector<std::pair<size_t, size_t>> hidden;
				std::vector<std::string> numbers;
				size_t row = 0, left = 0, right = 0;
				deleted.clear();
				unifiedStarts.clear();
				auto append = [&](size_t a, size_t b, int kind) {
					if (kind) markers.push_back({row, localFirst() ? 3 - kind : kind});
					auto leftNumber = a == SIZE_MAX ? std::string() : std::to_string(a + 1);
					auto rightNumber = b == SIZE_MAX ? std::string() : std::to_string(b + 1);
					if (localFirst()) std::swap(leftNumber, rightNumber);
					numbers.push_back(leftNumber + "   " + rightNumber);
					if (working && b != SIZE_MAX) {
						const auto& work = texts[1];
						text.append(work.bytes, work.lines[b], work.lines[b + 1] - work.lines[b]);
					} else if (working) {
						text += replacement({a, a + 1, 0, 0});
						if (text.empty() || (text.back() != '\n' && text.back() != '\r')) text += '\n';
					} else {
						const auto& line = a != SIZE_MAX ? texts[0].keys[a] : texts[1].keys[b];
						text += line;
						if (line.empty() || line.back() != '\n') text += '\n';
					}
					++row;
				};
				auto equalUntil = [&](size_t leftEnd, size_t rightEnd, bool leading, bool trailing) {
					const auto count = (std::min)(leftEnd - left, rightEnd - right);
					for (size_t i = 0; i < count; ++i) {
						if (collapse && (leading || i >= 3) && (trailing || i + 3 < count)) {
							if (row && !blocks.empty()) {
								if (!hidden.empty() && hidden.back().second + 1 == row) hidden.back().second = row;
								else hidden.emplace_back(row, row);
							}
						}
						append(left + i, right + i, 0);
					}
					left = leftEnd;
					right = rightEnd;
				};
				for (const auto& block : blocks) {
					equalUntil(block.leftBegin, block.rightBegin, left == 0 && right == 0, false);
					unifiedStarts.push_back(row);
					auto appendLocal = [&] { for (; right < block.rightEnd; ++right) append(SIZE_MAX, right, 2); };
					if (localFirst()) appendLocal();
					const auto begin = text.size();
					if (working && left != block.leftEnd && !text.empty() && text.back() != '\n' && text.back() != '\r')
						text += '\n';
					for (; left < block.leftEnd; ++left) append(left, SIZE_MAX, 1);
					if (working && text.size() > begin) deleted.push_back({begin, text.size()});
					if (!localFirst()) appendLocal();
				}
				equalUntil(texts[0].count(), texts[1].count(), blocks.empty(), true);
				setUnifiedText(text, working ? static_cast<int>(editors[1].execute(SCI_GETCODEPAGE)) : SC_CP_UTF8);
				unifiedMessage(SCI_MARGINTEXTCLEARALL);
				for (size_t i = 0; i < numbers.size(); ++i)
					unifiedMessage(SCI_MARGINSETTEXT, i, reinterpret_cast<LPARAM>(numbers[i].c_str()));
				for (const auto& marker : markers) unifiedMessage(SCI_MARKERADD, marker.first, marker.second);
				shadeUnified();
				markUnifiedWords();
				unifiedMessage(SCI_SETMARGINWIDTHN, 1, canApply() ? scale(18) : 0);
				unifiedArrows();
				for (const auto& lines : hidden) folds.hide(unifiedEditor, 0, lines.first, lines.second + 1);
				if (working) {
					unifiedMessage(SCI_SETEOLMODE, editors[1].execute(SCI_GETEOLMODE));
					unifiedMessage(SCI_SETSEL, toUnified(editors[1].execute(SCI_GETANCHOR)), toUnified(editors[1].execute(SCI_GETCURRENTPOS)));
					unifiedMessage(SCI_SETFIRSTVISIBLELINE, firstVisible);
					unifiedMessage(SCI_SCROLLCARET);
					linked = canApply();
					unifiedMessage(SCI_SETREADONLY, !linked);
				}
				unifiedScroll.repaint();
			}

			void say(const std::wstring& message)
			{
				status = message;
				InvalidateRect(hwnd, nullptr, FALSE);
			}

			void setLabels()
			{
				const auto& request = page.request();
				for (int side = 0; side < 2; ++side) {
					const auto& revision = side ? request.right : request.left;
					labels[side] = revision.label + L"   " + revision.path;
				}
				InvalidateRect(hwnd, nullptr, FALSE);
			}

			void updateMargins(int side)
			{
				auto& editor = editors[side];
				const auto lineCount = editor.execute(SCI_GETLINECOUNT);
				const std::string digits(std::to_string(lineCount).size(), '9');
				const auto width = editor.execute(SCI_TEXTWIDTH, STYLE_LINENUMBER, reinterpret_cast<LPARAM>(digits.c_str()));
				editor.execute(SCI_SETMARGINWIDTHN, 0, width + scale(10));
			}
			void setHistoryText(int side, const char* content, size_t size, int codePage)
			{
				auto& editor = editors[side];
				editor.execute(SCI_SETREADONLY, false);
				editor.execute(SCI_CLEARALL);
				editor.execute(SCI_SETCODEPAGE, codePage);
				if (size)
					editor.execute(SCI_ADDTEXT, size, reinterpret_cast<LPARAM>(content));
				editor.execute(SCI_EMPTYUNDOBUFFER);
				editor.execute(SCI_SETSAVEPOINT);
				editor.execute(SCI_SETREADONLY, true);
				editor.execute(SCI_GOTOPOS, 0);
				editor.execute(SCI_SETFIRSTVISIBLELINE, 0);
				editor.getCurrentBuffer()->setDirty(false);
				updateMargins(side);
			}

			void loading()
			{
				ready = changed = binary = false;
				baselineEncoding.reset();
				clearCommit();
				commitVersion.reset();
				commitMargins();
				folds.reset();
				cancel(comparing);
				blocks.clear(); localBlocks.clear();
				unifiedStarts.clear();
				unifiedMessage(SCI_SETMARGINWIDTHN, 1, 0);
				setUnifiedText({});
				texts[0] = DiffText{};
				texts[1] = DiffText{};
				setLabels();
				for (int side = 0; side < 2; ++side) {
					if (side == 0 || !working)
						setHistoryText(side, nullptr, 0, SC_CP_UTF8);
				}
				if (indexEditor) {
					SendMessageW(indexEditor, SCI_SETREADONLY, FALSE, 0);
					SendMessageW(indexEditor, SCI_CLEARALL, 0, 0);
					SendMessageW(indexEditor, SCI_SETREADONLY, TRUE, 0);
				}
				updateNavigation();
				say(L"Loading comparison...");
				InvalidateRect(hwnd, nullptr, TRUE);
			}
			void resize()
			{
				RECT rect{}; GetClientRect(hwnd, &rect);
				const int width = rect.right, height = rect.bottom, top = editorTop();
				const auto first = connector(rect), last = connector(rect, true);
				const int bar = scale(10), button = scale(25);
				place(previousHunk.window(), scale(4), 1, button, toolbarHeight() - 2);
				place(nextHunk.window(), scale(4) + button, 1, button, toolbarHeight() - 2);
				const bool chain = page._selection.files.size() > 1;
				for (auto control : {previousFile.window(), nextFile.window()})
					if (control) ShowWindow(control, chain ? SW_SHOWNA : SW_HIDE);
				if (chain) {
					const int start = scale(14) + 2 * button;
					place(previousFile.window(), start, 1, button, toolbarHeight() - 2);
					place(nextFile.window(), start + button + scale(49), 1, button, toolbarHeight() - 2);
				}
				const int tools = chain ? scale(173) : scale(57);
				place(viewerMode.window(), tools, 1, button, toolbarHeight() - 2);
				place(whitespaceMode.window(), tools + button, 1, button, toolbarHeight() - 2);
				place(collapseButton.window(), tools + 2 * button, 1, button, toolbarHeight() - 2);
				place(settings.window(), tools + 3 * button, 1, button, toolbarHeight() - 2);
				const auto single = singlePane();
				place(unifiedEditor, 0, top, width - bar, height - top);
				place(unifiedScroll.window(), width - bar, top, bar, height - top);
				for (HWND control : {unifiedEditor, unifiedScroll.window()}) if (control) ShowWindow(control, single ? SW_SHOWNA : SW_HIDE);
				for (HWND control : {indexEditor, indexScroll.window(), indexHorizontal.window()})
					if (control) ShowWindow(control, threeWay() ? SW_SHOWNA : SW_HIDE);
				if (threeWay()) {
					place(indexEditor, first.second, top, last.first - first.second - bar, height - top - bar);
					place(indexScroll.window(), last.first - bar, top, bar, height - top - bar);
					place(indexHorizontal.window(), first.second, height - bar, last.first - first.second - bar, bar);
				}
				for (int side = 0; side < 2; ++side) {
					for (HWND control : {editors[side].getHSelf(), bars[side].vertical.window(), bars[side].horizontal.window()})
						if (control) ShowWindow(control, single ? SW_HIDE : SW_SHOWNA);
					const int x = displaySide(side) ? last.second : 0;
					const int paneWidth = displaySide(side) ? width - x : first.first;
					place(editors[side].getHSelf(), x, top, paneWidth - bar, height - top - bar);
					place(bars[side].vertical.window(), x + paneWidth - bar, top, bar, height - top - bar);
					place(bars[side].horizontal.window(), x, height - bar, paneWidth - bar, bar);
				}
				menu.closeCommands();
				hint.hide();
				InvalidateRect(hwnd, nullptr, FALSE);
			}

			void stylePane(int side)
			{
				auto& editor = editors[side];
				if (!editor.getHSelf()) return;
				// A window-bound DirectWrite target bypasses WM_PRINTCLIENT's DC.
				const auto technology = editor.execute(SCI_GETTECHNOLOGY);
				if (technology == SC_TECHNOLOGY_DIRECTWRITE || technology == SC_TECHNOLOGY_DIRECTWRITERETAIN)
					editor.execute(SCI_SETTECHNOLOGY, SC_TECHNOLOGY_DIRECTWRITEDC);
				styleCodeEditor(editor);
				hideEditorScrollbars(editor.getHSelf());
				editor.execute(SCI_SETMARGINWIDTHN, 1, 0);
				editor.execute(SCI_SETMARGINWIDTHN, 2, 0);
				updateMargins(side);
			}

			void theme()
			{
				menu.close();
				const auto replacement = Appearance::createFont(NppParameters::getInstance()._dpiManager.getDPIY());
				if (replacement) {
					for (auto button : {&previousHunk, &nextHunk, &previousFile, &nextFile, &viewerMode, &whitespaceMode, &collapseButton, &settings}) {
						if (button->window()) button->font(replacement);
					}
					if (font) DeleteObject(font);
					font = replacement;
				}
				unifiedCode.theme();
				if (indexEditor) {
					indexCode.theme();
					SendMessageW(indexEditor, SCI_SETMARGINTYPEN, 0, SC_MARGIN_NUMBER);
					SendMessageW(indexEditor, SCI_SETMARGINWIDTHN, 0, scale(41));
				}
				SendMessageW(unifiedEditor, SCI_SETMARGINTYPEN, 0, SC_MARGIN_RTEXT);
				SendMessageW(unifiedEditor, SCI_SETMARGINWIDTHN, 0, scale(71));
				unifiedMessage(SCI_SETMARGINTYPEN, 1, SC_MARGIN_COLOUR);
				unifiedMessage(SCI_SETMARGINBACKN, 1, Appearance::background());
				unifiedMessage(SCI_SETMARGINMASKN, 1, 1 << 3);
				unifiedMessage(SCI_SETMARGINSENSITIVEN, 1, TRUE);
				unifiedMessage(SCI_MARKERDEFINE, 3, SC_MARK_SHORTARROW);
				unifiedMessage(SCI_MARKERSETFORE, 3, Appearance::text());
				unifiedMessage(SCI_MARKERSETBACK, 3, Appearance::changeColor(L'M'));
				for (int side = 0; side < 2; ++side) {
					unifiedMessage(SCI_INDICSETSTYLE, 8 + side, INDIC_STRAIGHTBOX);
					unifiedMessage(SCI_INDICSETFORE, 8 + side, Appearance::changeColor(side ? L'A' : L'D'));
					unifiedMessage(SCI_INDICSETUNDER, 8 + side, TRUE);
					unifiedMessage(SCI_INDICSETALPHA, 8 + side, 104);
					unifiedMessage(SCI_INDICSETOUTLINEALPHA, 8 + side, 65);
				}
				for (int marker : {1, 2, 4, 5}) {
					SendMessageW(unifiedEditor, SCI_MARKERDEFINE, marker, SC_MARK_BACKGROUND);
					SendMessageW(unifiedEditor, SCI_MARKERSETBACK, marker,
						Appearance::blend(Appearance::background(), Appearance::changeColor(marker == 1 || marker == 4 ? L'D' : L'A'), marker <= 2 ? 45 : 14));
				}
				for (int side = 0; side < 2; ++side) stylePane(side);
				commitMargins();
				if (indexEditor) SendMessageW(indexEditor, SCI_SETZOOM, editors[0].execute(SCI_GETZOOM), 0);
				RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
			}
			void invalidateDiff() {
				if (!ready) return;
				if (linked) {
					unifiedMessage(SCI_MARKERDELETEALL, 3);
					if (!forwarding) lockUnified();
				}
				cancel(comparing); clearCommit(); blocks.clear(); localBlocks.clear(); changed = true; changedAt = GetTickCount64();
				updateNavigation();
				say(L"Comparing..."); InvalidateRect(hwnd, nullptr, TRUE);
				for (int side = 0; side < 2; ++side) InvalidateRect(pane(side), nullptr, FALSE);
			}
			std::string text(int side) const {
				auto length = editors[side].execute(SCI_GETLENGTH);
				std::string value(static_cast<size_t>(length) + 1, 0);
				editors[side].execute(SCI_GETTEXT, value.size(), reinterpret_cast<LPARAM>(&value[0]));
				value.resize(static_cast<size_t>(length)); return value;
			}
			DiffText capture(int side) const {
				DiffText value(text(side));
				UINT codepage = static_cast<UINT>(editors[side].execute(SCI_GETCODEPAGE));
				if (codepage != SC_CP_UTF8 && !value.bytes.empty()) {
					int length = 0;
					auto utf8 = WcharMbcsConvertor::getInstance().encode(codepage, CP_UTF8, value.bytes.data(), static_cast<int>(value.bytes.size()), &length);
					value.keys = DiffText(std::string(utf8, length)).keys;
				}
				return value;
			}
			std::optional<GitEncoding> workingEncoding() const {
				if (!working) return {};
				const auto file = editors[1].getCurrentBuffer();
				if (file->getEncoding() != -1) return {};
				switch (file->getUnicodeMode()) {
					case uniCookie: case uni7Bit: case uni8Bit: return GitEncoding::Utf8;
					case uniUTF8: return GitEncoding::Utf8Bom;
					case uni16LE: return GitEncoding::Utf16LE;
					case uni16BE: return GitEncoding::Utf16BE;
					default: return {};
				}
			}

			void poll() {
				page.receiveContent();
				if (ready && !changed && !comparing && !page.request().changelist.empty() && IsWindowVisible(hwnd) &&
					commitVersion != readCommitLines(page._origin, page.request())) invalidateDiff();
				if (changed && ready && GetTickCount64() - changedAt >= 120) {
					changed = false;
					texts[0] = capture(0); texts[1] = capture(1);
					auto left = texts[0], right = texts[1];
					const auto policy = whitespace;
					const auto wordHighlight = words;
					std::optional<DiffText> middle;
					if (threeWay() && page._content.staged) middle = page._content.staged->after;
					std::shared_ptr<CommitLines> choices;
					commitVersion.reset();
					const auto encoding = workingEncoding();
					if (working && !page.request().changelist.empty()) {
						commitVersion = readCommitLines(page._origin, page.request());
						if (commitVersion && baselineEncoding && encoding) {
							choices = std::make_shared<CommitLines>();
							if (!readCommitLines(page._origin, page.request(), choices.get())) choices.reset();
						}
					}
					comparing = start<Comparison>([left = std::move(left), right = std::move(right),
						middle = std::move(middle), choices = std::move(choices), policy, wordHighlight,
						baseline = baselineEncoding, encoding](const std::atomic_bool& stopped) mutable -> Comparison {
						if (choices && textBytes(left.bytes) && textBytes(right.bytes)) {
							FileContents file{std::move(left), std::move(right), {}, true, *baseline, *encoding};
							file.blocks = compareLines(file.before, file.after, stopped);
							auto diff = compareSelectable(file, policy, wordHighlight, stopped);
							if (!choices->prepare(std::move(file), stopped)) choices.reset();
							return {std::move(diff), std::move(choices)};
						}
						if (!middle) return {compareForDisplay(std::move(left), std::move(right), policy, wordHighlight, stopped), {}};
						// Each divider compares its two adjacent documents. Local may have unsaved edits.
						auto staged = compareForDisplay(std::move(left), *middle, 0, wordHighlight, stopped);
						auto local = compareForDisplay(std::move(*middle), std::move(right), 0, wordHighlight, stopped);
						staged.localBlocks = std::move(local.blocks);
						staged.words[1] = std::move(local.words[1]);
						return {std::move(staged), {}};
					});
				}
				if (!comparing) return;
				auto result = comparing;
				std::unique_lock<std::mutex> guard(result->mutex, std::try_to_lock);
				if (!guard.owns_lock() || !result->done) return;
				comparing.reset();
				if (!result->error.empty()) say(result->error);
				else {
					blocks = std::move(result->value.diff.blocks);
					localBlocks = std::move(result->value.diff.localBlocks);
					if (indexEditor) InvalidateRect(indexEditor, nullptr, FALSE);
					for (int side = 0; side < 2; ++side) wordSpans[side] = std::move(result->value.diff.words[side]);
					commit = std::move(result->value.choices);
					if (commit) refreshInclusion();
					else {
						const auto count = blocks.size() + localBlocks.size();
						say(!count ? L"Contents are identical" :
							std::to_wstring(count) + (count == 1 ? L" difference" : L" differences"));
					}
				}
				const int source = std::exchange(pendingScroll, -1);
				if (result->error.empty()) {
					present();
					if (source >= 0) synchronize(source, 0);
				}
				updateNavigation();
				InvalidateRect(hwnd, nullptr, TRUE);
			}
			int focusedSide() const { return activeSide; }
			size_t linePosition(int side, size_t line) const { return texts[side].lines[(std::min)(line, texts[side].count())]; }

			int hunkState(const DiffBlock& block) const {
				return commit ? inclusion[&block - blocks.data()] : 2;
			}

			bool showArrow(const DiffBlock& block) const {
				const int state = hunkState(block);
				return state == 0 || state == 2;
			}

			void unifiedArrows() const {
				unifiedMessage(SCI_MARKERDELETEALL, 3);
				if (!canApply() || unifiedStarts.size() != blocks.size()) return;
				for (size_t i = 0; i < blocks.size(); ++i)
					if (showArrow(blocks[i])) unifiedMessage(SCI_MARKERADD, unifiedStarts[i], 3);
			}

			const DiffBlock* hunk(bool forward) const
			{
				if (blocks.empty()) return nullptr;
				const auto& editor = editors[activeSide == 2 ? 1 : activeSide];
				const auto line = static_cast<size_t>(editor.execute(SCI_LINEFROMPOSITION, editor.execute(SCI_GETCURRENTPOS)));
				const auto start = [this](const DiffBlock& block) { return activeSide ? block.rightBegin : block.leftBegin; };
				const auto end = [this](const DiffBlock& block) { return activeSide ? block.rightEnd : block.leftEnd; };
				if (forward) {
					auto found = std::upper_bound(blocks.begin(), blocks.end(), line,
						[&](size_t position, const DiffBlock& block) { return position < start(block); });
					while (found != blocks.end() && hunkState(*found) < 0) ++found;
					return found == blocks.end() ? nullptr : &*found;
				}
				for (auto block = blocks.rbegin(); block != blocks.rend(); ++block) {
					if (start(*block) < line && end(*block) <= line && hunkState(*block) >= 0) return &*block;
				}
				return nullptr;
			}

			std::vector<size_t> stagingHunks() const
			{
				std::vector<size_t> lines;
				const auto staged = stagingChanges(true), unstaged = stagingChanges(false);
				if (!staged || !unstaged) return lines;
				for (const auto& block : blocks) lines.push_back(block.rightBegin);
				for (const auto& block : localBlocks) lines.push_back(block.leftBegin);
				std::sort(lines.begin(), lines.end());
				lines.erase(std::unique(lines.begin(), lines.end()), lines.end());
				return lines;
			}

			std::pair<std::vector<size_t>, size_t> navigationLines() const
			{
				const auto input = threeWay() ? indexEditor : unifiedEditor;
				const auto position = SendMessageW(input, SCI_GETCURRENTPOS, 0, 0);
				const auto line = static_cast<size_t>(SendMessageW(input, SCI_LINEFROMPOSITION, position, 0));
				if (threeWay()) return {stagingHunks(), line};
				if (!commit || unifiedStarts.size() != blocks.size()) return {unifiedStarts, line};
				std::vector<size_t> active;
				for (size_t i = 0; i < blocks.size(); ++i)
					if (inclusion[i] >= 0) active.push_back(unifiedStarts[i]);
				return {std::move(active), line};
			}

			void updateNavigation()
			{
				if (singlePane() || threeWay()) {
					const auto [starts, line] = navigationLines();
					EnableWindow(previousHunk.window(), !starts.empty() && starts.front() < line);
					EnableWindow(nextHunk.window(), !starts.empty() && starts.back() > line);
				} else {
					EnableWindow(previousHunk.window(), hunk(false) != nullptr);
					EnableWindow(nextHunk.window(), hunk(true) != nullptr);
				}
				if (previousFile.window()) {
					EnableWindow(previousFile.window(), page._selection.index > 0);
					EnableWindow(nextFile.window(), page._selection.index + 1 < page._selection.files.size());
				}
			}

			void go(bool forward)
			{
				if (singlePane() || threeWay()) {
					const auto [starts, line] = navigationLines();
					auto it = forward ? std::upper_bound(starts.begin(), starts.end(), line) :
						std::lower_bound(starts.begin(), starts.end(), line);
					if (!forward && it != starts.begin()) --it;
					if (it != starts.end() && (forward || *it < line)) {
						if (threeWay()) {
							SendMessageW(indexEditor, SCI_GOTOLINE, *it, 0);
							editors[0].execute(SCI_GOTOLINE, correspondingLine(blocks, *it, true));
							editors[1].execute(SCI_GOTOLINE, correspondingLine(localBlocks, *it, false));
						} else SendMessageW(unifiedEditor, SCI_GOTOLINE, *it, 0);
						focus(focusedEditor());
						updateNavigation();
					}
					return;
				}
				const auto target = hunk(forward);
				if (!target) return;
				const int side = focusedSide();
				editors[0].execute(SCI_ENSUREVISIBLE, target->leftBegin);
				editors[1].execute(SCI_ENSUREVISIBLE, target->rightBegin);
				editors[0].execute(SCI_GOTOLINE, target->leftBegin);
				editors[1].execute(SCI_GOTOLINE, target->rightBegin);
				focus(pane(side));
				updateNavigation();
			}
			std::string replacement(const DiffBlock& block) {
				// The Scintilla document is shared with ordinary tabs. Replacing a
				// hunk edits that document in one undo action and does not save it.
				auto replacement = texts[0].bytes.substr(linePosition(0, block.leftBegin), linePosition(0, block.leftEnd) - linePosition(0, block.leftBegin));
				// Historical and working documents may use different code pages.
				UINT sourceCP = static_cast<UINT>(editors[0].execute(SCI_GETCODEPAGE));
				UINT targetCP = static_cast<UINT>(editors[1].execute(SCI_GETCODEPAGE));
				if (sourceCP != targetCP && !replacement.empty()) {
					int length = 0;
					auto& converter = WcharMbcsConvertor::getInstance();
					auto unicode = converter.char2wchar(replacement.data(), sourceCP, static_cast<int>(replacement.size()), &length);
					if (!unicode || length <= 0)
						throw std::runtime_error("Cannot read the source text in its current encoding.");
					const DWORD flags = targetCP == CP_UTF8 ? 0 : WC_NO_BEST_FIT_CHARS;
					BOOL substituted = FALSE;
					auto usedDefault = targetCP == CP_UTF8 ? nullptr : &substituted;
					const int bytes = WideCharToMultiByte(targetCP, flags, unicode, length, nullptr, 0, nullptr, usedDefault);
					if (bytes <= 0 || substituted)
						throw std::runtime_error("The working file encoding cannot represent this change. Change its encoding before applying it.");
					std::string encoded(bytes, 0);
					if (WideCharToMultiByte(targetCP, flags, unicode, length, &encoded[0], bytes, nullptr, usedDefault) != bytes || substituted)
						throw std::runtime_error("The working file encoding cannot represent this change. Change its encoding before applying it.");
					replacement = std::move(encoded);
				}
				int eol = static_cast<int>(editors[1].execute(SCI_GETEOLMODE));
				std::string normalized;
				for (size_t i = 0; i < replacement.size(); ++i) {
					if (replacement[i] == '\r' || replacement[i] == '\n') {
						if (replacement[i] == '\r' && i + 1 < replacement.size() && replacement[i + 1] == '\n') ++i;
						normalized += eol == SC_EOL_CRLF ? "\r\n" : eol == SC_EOL_CR ? "\r" : "\n";
					} else normalized += replacement[i];
				}
				return normalized;
			}
			static bool canAppend(const DiffBlock& block) {
				return block.leftBegin != block.leftEnd && block.rightBegin != block.rightEnd;
			}
			void applyBlocks(std::vector<DiffBlock> selected, bool append = false) {
				if (!ready || changed || comparing || !working || editors[1].getCurrentBuffer()->isReadOnly() || selected.empty()) return;
				struct Edit { size_t begin, end; std::string text; };
				std::vector<Edit> edits;
				try {
					for (const auto& block : selected) {
						if (append && block.leftBegin == block.leftEnd) continue;
						const auto begin = linePosition(1, append ? block.rightEnd : block.rightBegin);
						const auto end = linePosition(1, block.rightEnd);
						auto value = replacement(block);
						if (append && !value.empty()) {
							const auto& local = texts[1].bytes;
							const auto eol = editors[1].execute(SCI_GETEOLMODE);
							const auto separator = eol == SC_EOL_CRLF ? "\r\n" : eol == SC_EOL_CR ? "\r" : "\n";
							if (begin && local[begin - 1] != '\r' && local[begin - 1] != '\n') value.insert(0, separator);
							if (end < local.size() && value.back() != '\n' && value.back() != '\r') value += separator;
						}
						edits.push_back({begin, end, std::move(value)});
					}
				} catch (const std::exception& error) { say(fromUtf8(error.what())); return; }
				editors[1].execute(SCI_BEGINUNDOACTION);
				for (auto edit = edits.rbegin(); edit != edits.rend(); ++edit) {
					editors[1].execute(SCI_SETTARGETSTART, edit->begin); editors[1].execute(SCI_SETTARGETEND, edit->end);
					editors[1].execute(SCI_REPLACETARGET, edit->text.size(), reinterpret_cast<LPARAM>(edit->text.data()));
				}
				editors[1].execute(SCI_ENDUNDOACTION);
			}
			static std::pair<size_t, size_t> selectedLines(HWND input) {
				const auto begin = SendMessageW(input, SCI_GETSELECTIONSTART, 0, 0);
				const auto end = SendMessageW(input, SCI_GETSELECTIONEND, 0, 0);
				return {SendMessageW(input, SCI_LINEFROMPOSITION, begin, 0),
					SendMessageW(input, SCI_LINEFROMPOSITION, end > begin ? end - 1 : end, 0)};
			}
			std::vector<DiffBlock> selectedBlocks() const {
				if (!ready || !working || threeWay() || changed || comparing) return {};
				if (singlePane()) {
					const auto [first, last] = selectedLines(unifiedEditor);
					std::vector<DiffBlock> selected;
					for (size_t i = 0; i < blocks.size() && i < unifiedStarts.size(); ++i) {
						const auto& block = blocks[i];
						const auto height = (block.leftEnd - block.leftBegin) + (block.rightEnd - block.rightBegin);
						if (unifiedStarts[i] <= last && unifiedStarts[i] + height > first && hunkState(block) >= 0) selected.push_back(block);
					}
					return selected;
				}
				int side = focusedSide();
				const auto [start, end] = selectedLines(pane(side));
				std::vector<DiffBlock> selected;
				for (const auto& block : blocks) {
					size_t a = side ? block.rightBegin : block.leftBegin, b = side ? block.rightEnd : block.leftEnd;
					if (a <= end && (a == b ? a >= start : b > start) && hunkState(block) >= 0) selected.push_back(block);
				}
				return selected;
			}
			void find()
			{
				if (!findInDiff(owner(), focusedEditor(), findText)) say(L"No matches");
			}
			bool translate(MSG& message, bool modal = false) {
				if (working && message.wParam == VK_CONTROL && (message.message == WM_KEYDOWN || message.message == WM_KEYUP))
					InvalidateRect(hwnd, nullptr, FALSE);
				if (message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN) return false;
				if (!IsWindowEnabled(owner())) return false;
				HWND focus = modal ? message.hwnd : GetFocus(); auto stroke = KeyStroke::current(message.wParam);
				if (stroke.key == VK_CONTROL || stroke.key == VK_SHIFT || stroke.key == VK_MENU) return false;
				if (!modal && (stroke.key == VK_ESCAPE || stroke.key == VK_TAB || stroke.key == VK_RETURN) && composingText(focus)) {
					TranslateMessage(&message); DispatchMessageW(&message); return true;
				}
				if (const auto command = keymap.hostCommand(stroke)) {
					if (!modal) { activate(); return false; }
					if (command == IDM_FILE_CLOSE) { PostMessageW(owner(), WM_COMMAND, IDCANCEL, 0); return true; }
				}
				if (menu.visible() && menu.contains(focus)) { if (modal) return false; DispatchMessageW(&message); return true; }
				if (page._selection.preview && stroke.key == VK_ESCAPE && !stroke.control && !stroke.alt && !stroke.shift) {
					activate();
					PostMessageW(owner(), WM_COMMAND, IDM_FILE_CLOSE, 0);
					return true;
				}
				if (!modal && stroke.key == VK_TAB && !stroke.control && !stroke.alt && focus != editors[0].getHSelf() &&
					focus != editors[1].getHSelf() && focus != unifiedEditor && focus != indexEditor) {
					GitWorkspace::focus(GetNextDlgTabItem(hwnd, focus, stroke.shift));
					return true;
				}
				// Text navigation/editing belongs to the focused editor. Other
				// shortcuts are dispatched before the host's accelerators.
				bool editorFocus = focus == editors[0].getHSelf() || focus == editors[1].getHSelf() || focus == unifiedEditor || focus == indexEditor;
				bool editKey = !stroke.alt && ((stroke.key >= VK_PRIOR && stroke.key <= VK_DOWN) || stroke.key == VK_BACK || stroke.key == VK_DELETE ||
					(stroke.control && (stroke.key == 'A' || stroke.key == 'C' || stroke.key == 'X' || stroke.key == 'V' || stroke.key == 'Z' || stroke.key == 'Y' || stroke.key == VK_INSERT)));
				if (editorFocus && editKey) {
					if (modal) return false;
					TranslateMessage(&message); DispatchMessageW(&message); return true;
				}
				std::vector<GitCommand> actions{GitCommand::NextDifference, GitCommand::PreviousDifference};
				if (page._selection.files.size() > 1) {
					actions.push_back(GitCommand::NextFile);
					actions.push_back(GitCommand::PreviousFile);
				}
				if (!modal && editorFocus && commit) actions.insert(actions.end(), {
					GitCommand::MoveLines, GitCommand::IncludeLines,
					GitCommand::ExcludeLines, GitCommand::ToggleBlock});
				if (canApply() && !threeWay()) actions.push_back(localFirst() ? GitCommand::AppendRight : GitCommand::AppendLeft);
				actions.push_back(GitCommand::Find);
				actions.push_back(GitCommand::SwitchPane);
				std::vector<Menu::Item> paths;
				if (editorFocus && keymap.startsShortcut(stroke)) {
					pathActions(focus, paths);
					if (!paths.empty()) {
						auto copies = std::move(paths.front().children);
						for (auto& item : copies) paths.push_back(std::move(item));
						for (const auto& item : paths) if (item.id != GitCommand::None) actions.push_back(item.id);
					}
				}
				if (!modal) actions.insert(actions.end(), {GitCommand::ApplyLeft, GitCommand::ApplyRight});
				bool consumed = false;
				const auto action = keymap.action(stroke, actions,
					(message.lParam & (1LL << 30)) != 0, consumed);
				if (action == GitCommand::NextDifference) go(true);
				else if (action == GitCommand::PreviousDifference) go(false);
				else if (action == GitCommand::NextFile) page.goToFile(true);
				else if (action == GitCommand::PreviousFile) page.goToFile(false);
				else if (action == GitCommand::Find) find();
				else if (action == GitCommand::MoveLines) choose(IncludeAction::Move);
				else if (action == GitCommand::IncludeLines) choose(IncludeAction::Include);
				else if (action == GitCommand::ExcludeLines) choose(IncludeAction::Exclude);
				else if (action == GitCommand::ToggleBlock) choose(IncludeAction::ToggleBlock);
				else if (action == GitCommand::SwitchPane && !singlePane()) {
					const int next = threeWay() ? (activeSide == 0 ? 2 : activeSide == 2 ? 1 : 0) : 1 - activeSide;
					GitWorkspace::focus(pane(next));
				}
				else if (action == GitCommand::ApplyLeft || action == GitCommand::ApplyRight) {
					const bool fromRight = action == GitCommand::ApplyRight;
					if (fromRight && !localFirst()) stageSelected(false);
					else if (!fromRight && page._content.staged) stageSelected(true);
					else if (fromRight == localFirst()) applyBlocks(selectedBlocks());
				}
				else if (action == GitCommand::AppendLeft || action == GitCommand::AppendRight) applyBlocks(selectedBlocks(), true);
				else if (action != GitCommand::None) for (const auto& item : paths) if (item.id == action) item.action();
				return consumed;
			}
			void pathActions(HWND input, std::vector<Menu::Item>& items) {
				const auto& request = page.request();
				const auto& path = input == pane(0) && !request.left.path.empty() ? request.left.path : request.right.path;
				if (!request.root.empty() && !path.empty()) filePathActions(hwnd, {{request.root, path}}, items);
			}

			int lineY(int side, size_t line) const
			{
				const auto editor = pane(side);
				auto position = SendMessageW(editor, SCI_POSITIONFROMLINE, line, 0);
				if (position < 0) position = SendMessageW(editor, SCI_GETLENGTH, 0, 0);
				return static_cast<int>(SendMessageW(editor, SCI_POINTYFROMPOSITION, 0, position));
			}

			std::pair<int, int> lineRange(int side, const DiffBlock& block) const
			{
				return lineRange(side, side ? block.rightBegin : block.leftBegin, side ? block.rightEnd : block.leftEnd);
			}

			std::pair<int, int> lineRange(int side, size_t begin, size_t end) const
			{
				const int top = lineY(side, begin);
				if (begin == end) return {top, top};
				const auto editor = pane(side);
				if (SendMessageW(editor, SCI_POSITIONFROMLINE, end, 0) >= 0) return {top, lineY(side, end)};
				return {top, lineY(side, end - 1) + static_cast<int>(SendMessageW(editor, SCI_TEXTHEIGHT, 0, 0))};
			}

			COLORREF blockColor(const DiffBlock& block) const
			{
				const bool addition = block.leftBegin == block.leftEnd, deletion = block.rightBegin == block.rightEnd;
				if (!addition && !deletion) return Appearance::changeColor(L'M');
				return Appearance::changeColor(addition != localFirst() ? L'A' : L'D');
			}

			bool canApply() const { return working && !editors[1].getCurrentBuffer()->isReadOnly(); }

			const FileContents* stagingChanges(bool unstage) const
			{
				const auto& changes = unstage ? page._content.staged : page._content.unstaged;
				return ready && changes && changes->text ? &*changes : nullptr;
			}

			bool canStage(bool unstage) const
			{
				return !changed && !comparing && stagingChanges(unstage) && (unstage || !working || !editors[1].getCurrentBuffer()->isDirty());
			}

			void applyStaging(bool unstage, const std::vector<DiffBlock>& selected)
			{
				if (selected.empty()) return;
				if (!canStage(unstage)) { say(L"Save the local file before staging its changes."); return; }
				const auto contents = stagingChanges(unstage);
				const auto spec = *page.request().staging;
				LineSelection lines;
				lines.file = *contents;
				lines.removed.assign(contents->before.count(), false);
				lines.added.assign(contents->after.count(), false);
				for (const auto& range : selected) {
					std::fill(lines.removed.begin() + range.leftBegin, lines.removed.begin() + range.leftEnd, true);
					std::fill(lines.added.begin() + range.rightBegin, lines.added.begin() + range.rightEnd, true);
				}
				Snapshot snapshot;
				snapshot.head = spec.head;
				snapshot.root = page.request().root;
				try {
					runOperation<bool>(owner(), unstage ? L"Unstage" : L"Stage",
						[snapshot = std::move(snapshot), file = spec.file, choice = lines.change(unstage), unstage](const std::atomic_bool& stop) {
							updateStaging(snapshot, {{file, choice}}, unstage, stop);
							return true;
						});
					page.refreshOrigin();
					page.load();
				} catch (const std::exception& error) { say(fromUtf8(error.what())); }
			}

			void stageSelected(bool unstage)
			{
				const auto changes = stagingChanges(unstage);
				if (!changes) return;
				const int left = threeWay() && !unstage ? 2 : 0;
				const int right = threeWay() && unstage ? 2 : 1;
				if (activeSide != left && activeSide != right) return;
				const bool fromRight = activeSide == right;
				const auto [first, last] = selectedLines(singlePane() ? unifiedEditor : pane(activeSide));
				if (singlePane()) {
					std::vector<DiffBlock> selected;
					for (size_t i = 0; i < blocks.size() && i < unifiedStarts.size(); ++i) {
						const auto& block = blocks[i];
						const auto height = (block.leftEnd - block.leftBegin) + (block.rightEnd - block.rightBegin);
						if (unifiedStarts[i] > last || unifiedStarts[i] + height <= first) continue;
						for (const auto& change : changes->blocks)
							if (change.leftBegin == block.leftBegin && change.leftEnd == block.leftEnd &&
								change.rightBegin == block.rightBegin && change.rightEnd == block.rightEnd)
								selected.push_back(change);
					}
					applyStaging(unstage, selected);
					return;
				}
				std::vector<DiffBlock> selected;
				for (const auto& block : changes->blocks) {
					const auto a = fromRight ? block.rightBegin : block.leftBegin;
					const auto b = fromRight ? block.rightEnd : block.leftEnd;
					if (a <= last && (a == b ? a >= first : b > first)) selected.push_back(block);
				}
				applyStaging(unstage, selected);
			}

			void clearCommit() {
				commit.reset();
				hoverPane = nullptr;
				hoverLine = SIZE_MAX;
				inclusion.clear();
				includeAll = {};
			}

			void commitMargins() {
				for (auto input : {pane(0), pane(1), unifiedEditor}) {
					if (!input) continue;
					SendMessageW(input, SCI_SETMARGINTYPEN, 2, SC_MARGIN_COLOUR);
					SendMessageW(input, SCI_SETMARGINMASKN, 2, 0);
					SendMessageW(input, SCI_SETMARGINBACKN, 2, Appearance::background());
					SendMessageW(input, SCI_SETMARGINSENSITIVEN, 2, commit ? TRUE : FALSE);
					SendMessageW(input, SCI_SETMARGINWIDTHN, 2, commit ? scale(21) : 0);
					SendMessageW(input, SCI_SETMARGINWIDTHN, 3, 0);
				}
			}

			void refreshInclusion() {
				const auto member = commit->membership();
				allIncluded = commit->ticks.state(member);
				inclusion.clear();
				inclusion.reserve(blocks.size());
				say(commit->ticks.summary(blocks, member, &inclusion));
			}

			void applyInclusion(const LineSelection* move = nullptr) {
				auto lines = commit;
				if (!lines) return;
				const auto version = lines->generation;
				try {
					const bool valid = updateCommitLines(owner(), page._origin, page.request(), *lines, move);
					if (lines != commit) return;
					if (!valid) { invalidateDiff(); return; }
				} catch (const std::exception& error) {
					invalidateDiff();
					say(fromUtf8(error.what()));
					return;
				}
				if (move) {
					if (version == lines->generation) return;
					page.request().changelist = lines->group;
					invalidateDiff();
					return;
				}
				commitVersion = lines->generation;
				refreshInclusion();
				if (singlePane()) {
					shadeUnified();
					unifiedArrows();
					markUnifiedWords();
					InvalidateRect(unifiedEditor, nullptr, FALSE);
				} else {
					for (int side : {0, 1}) InvalidateRect(pane(side), nullptr, FALSE);
				}
				InvalidateRect(hwnd, nullptr, FALSE);
			}

			void toggleAll() {
				for (const auto& block : commit->ticks.file.blocks)
					commit->ticks.include(block, allIncluded != 2, commit->membership());
				applyInclusion();
			}

			bool lineAllowed(int side, size_t line) const {
				const auto member = commit->membership();
				return !member || (side ? member->added : member->removed)[line];
			}

			bool included(int side, size_t line) const {
				return lineAllowed(side, line) && (side ? commit->ticks.added : commit->ticks.removed)[line];
			}

			// Only the unified projection has a private document. A normal file
			// tab may share our working buffer, so draw its gutter on this view.
			void shadeUnified() const {
				if (!commit || unifiedStarts.size() != blocks.size()) return;
				for (size_t i = 0; i < blocks.size(); ++i) {
					const auto& b = blocks[i];
					auto row = unifiedStarts[i];
					for (int side : {0, 1}) {
						auto begin = side ? b.rightBegin : b.leftBegin;
						const auto end = side ? b.rightEnd : b.leftEnd;
						for (; begin < end; ++begin, ++row) {
							const int color = side + 1, faint = color + 3;
							if (!lineAllowed(side, begin)) {
								unifiedMessage(SCI_MARKERDELETE, row, color);
								unifiedMessage(SCI_MARKERDELETE, row, faint);
								continue;
							}
							const bool tick = included(side, begin);
							const int marker = tick ? color : faint;
							if (unifiedMessage(SCI_MARKERGET, row) & (LRESULT{1} << marker)) continue;
							unifiedMessage(SCI_MARKERDELETE, row, tick ? faint : color);
							unifiedMessage(SCI_MARKERADD, row, marker);
						}
					}
				}
			}

			struct Gutter {
				size_t index = SIZE_MAX, line = SIZE_MAX;
				int side = 0;
				bool anchor = false;
			};

			Gutter gutterAt(HWND input, size_t row, size_t last) const {
				const bool unified = input == unifiedEditor;
				if (unified && unifiedStarts.size() != blocks.size()) return {};
				const bool right = input == pane(1);
				auto start = [&](const DiffBlock& b) {
					if (unified) return unifiedStarts[&b - blocks.data()];
					return right ? (std::min)(last, b.rightBegin) : b.leftBegin;
				};
				const auto it = std::upper_bound(blocks.begin(), blocks.end(), row,
					[&](size_t n, const DiffBlock& b) { return n < start(b); });
				if (it == blocks.begin()) return {};
				const auto& b = *(it - 1);
				const auto top = start(b);
				Gutter result;
				result.index = &b - blocks.data();
				if (result.index >= inclusion.size() || inclusion[result.index] < 0) return {};
				const size_t leftCount = b.leftEnd - b.leftBegin;
				// In a unified diff the old lines precede the working copy.
				result.anchor = unified ? row == (std::min)(last, top + leftCount) : right && top == row;
				// The source row already owns the apply arrow. A partially included
				// block has no arrow and exposes all of its eligible lines.
				if (!right && top == row && canApply() && showArrow(b)) return result;
				result.side = right || (unified && row - top >= leftCount);
				const auto line = unified ? (result.side ? b.rightBegin + row - top - leftCount : b.leftBegin + row - top) : row;
				if (line >= (result.side ? b.rightBegin : b.leftBegin) &&
					line < (result.side ? b.rightEnd : b.leftEnd) && lineAllowed(result.side, line)) result.line = line;
				return result;
			}

			DiffCheck checkAt(const Gutter& g, bool hovered) const {
				if (g.index >= inclusion.size()) return DiffCheck::None;
				return diffCheck(inclusion[g.index], g.anchor, g.line != SIZE_MAX, hovered);
			}

			void gutterClick(HWND input, size_t row) {
				const auto g = gutterAt(input, row, static_cast<size_t>(SendMessageW(input, SCI_GETLINECOUNT, 0, 0) - 1));
				const auto kind = checkAt(g, hoverPane == input && hoverLine == row);
				if (kind == DiffCheck::Block) {
					commit->ticks.include(blocks[g.index], inclusion[g.index] != 2, commit->membership());
				} else if (kind == DiffCheck::Line) {
					auto& flags = g.side ? commit->ticks.added : commit->ticks.removed;
					flags[g.line] = !flags[g.line];
				} else return;
				hoverPane = nullptr;
				hoverLine = SIZE_MAX;
				applyInclusion();
			}

			void paintLineCell(HWND input, HDC dc, const RECT& cell, const Gutter& g, bool hovered) const {
				const auto kind = checkAt(g, hovered);
				const auto state = inclusion[g.index];
				const bool partial = state == 1;
				const bool checked = partial ? included(g.side, g.line) : state == 2;
				const auto base = Appearance::background();
				const auto color = partial || input == unifiedEditor ?
					Appearance::changeColor(g.side ? L'A' : L'D') : blockColor(blocks[g.index]);
				const int tint = input == unifiedEditor ? 0 : checked ? (NppDarkMode::isEnabled() ? 20 : 12) : 2;
				Appearance::fill(dc, cell, Appearance::blend(base, color, tint));
				if (kind != DiffCheck::None)
					diffCheckMark(dc, cell.left + scale(4), (cell.top + cell.bottom) / 2, checked ? 2 : 0);
			}

			// Hover changes only the opaque icon cell, never the editor text.
			void redrawHoverCell(HWND input, size_t row, bool hovered) const {
				if (!input || row == SIZE_MAX || !commit || !IsWindowVisible(input)) return;
				const auto count = SendMessageW(input, SCI_GETLINECOUNT, 0, 0);
				if (count <= 0 || row >= static_cast<size_t>(count)) return;
				const auto g = gutterAt(input, row, static_cast<size_t>(count - 1));
				if (checkAt(g, false) != DiffCheck::None || checkAt(g, true) != DiffCheck::Line ||
					!SendMessageW(input, SCI_GETLINEVISIBLE, row, 0)) return;

				const auto layout = diffGutter(input);
				if (layout.height <= 0 || layout.right <= layout.left) return;
				const auto first = SendMessageW(input, SCI_GETFIRSTVISIBLELINE, 0, 0);
				const auto offset = SendMessageW(input, SCI_VISIBLEFROMDOCLINE, row, 0) - first;
				RECT client{};
				GetClientRect(input, &client);
				if (offset < 0 || offset * layout.height >= client.bottom) return;
				const int y = static_cast<int>(offset) * layout.height;
				const RECT cell{layout.left, y, layout.right, y + layout.height};
				const HDC target = GetDC(input);
				if (!target) return;
				{
					NppDarkMode::BufferedPaint buffer(target, cell);
					paintLineCell(input, buffer.getDC(), cell, g, hovered);
				}
				ReleaseDC(input, target);
			}

			void hover(HWND input, UINT message, LPARAM param) {
				if (!commit || (message != WM_MOUSEMOVE && message != WM_MOUSELEAVE)) return;
				if (message == WM_MOUSELEAVE && hoverPane != input) return;
				HWND next = nullptr;
				size_t row = SIZE_MAX;
				if (message == WM_MOUSEMOVE) {
					const auto area = diffGutter(input);
					const int y = GET_Y_LPARAM(param);
					if (area.contains(GET_X_LPARAM(param)) && area.height > 0 && y >= 0) {
						const auto first = SendMessageW(input, SCI_GETFIRSTVISIBLELINE, 0, 0);
						const auto visible = first + y / area.height;
						const auto line = SendMessageW(input, SCI_DOCLINEFROMVISIBLE, visible, 0);
						const auto count = SendMessageW(input, SCI_GETLINECOUNT, 0, 0);
						if (line >= 0 && line < count && SendMessageW(input, SCI_VISIBLEFROMDOCLINE, line, 0) == visible) {
							const auto g = gutterAt(input, static_cast<size_t>(line), static_cast<size_t>(count - 1));
							if (checkAt(g, false) == DiffCheck::None && checkAt(g, true) == DiffCheck::Line) {
								next = input;
								row = static_cast<size_t>(line);
							}
						}
					}
				}
				if (hoverPane == next && hoverLine == row) return;
				if (next && hoverPane != next) {
					TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, next, 0};
					TrackMouseEvent(&track);
				}
				const auto previous = std::exchange(hoverPane, next);
				const auto oldRow = std::exchange(hoverLine, row);
				redrawHoverCell(previous, oldRow, false);
				redrawHoverCell(next, row, true);
			}

			void paintGutter(HWND input, HDC dc, const RECT& update) const {
				if (!commit || (input != pane(0) && input != pane(1) && input != unifiedEditor)) return;
				const auto [x, right, height] = diffGutter(input);
				if (height <= 0 || right <= x || inclusion.size() != blocks.size()) return;
				const auto last = static_cast<size_t>(SendMessageW(input, SCI_GETLINECOUNT, 0, 0) - 1);
				const auto first = SendMessageW(input, SCI_GETFIRSTVISIBLELINE, 0, 0);
				const auto saved = SaveDC(dc);
				if (input == unifiedEditor && unifiedStarts.size() == blocks.size()) {
					const auto begin = static_cast<size_t>(SendMessageW(input, SCI_DOCLINEFROMVISIBLE, first + update.top / height, 0));
					const auto end = static_cast<size_t>(SendMessageW(input, SCI_DOCLINEFROMVISIBLE, first + update.bottom / height, 0));
					auto it = std::upper_bound(unifiedStarts.begin(), unifiedStarts.end(), begin);
					if (it != unifiedStarts.begin()) --it;
					IntersectClipRect(dc, update.left, update.top, update.right, update.bottom);
					for (; it != unifiedStarts.end() && *it <= end; ++it) {
						const auto i = it - unifiedStarts.begin();
						if (inclusion[i] >= 0) continue;
						const auto& b = blocks[i];
						const auto after = *it + (b.leftEnd - b.leftBegin) + (b.rightEnd - b.rightBegin);
						const int top = editorLineY(input, *it), bottom = editorLineY(input, after);
						const auto border = Appearance::blend(Appearance::background(), blockColor(b), 54);
						Appearance::fill(dc, {0, top, update.right, top + 1}, border);
						Appearance::fill(dc, {0, bottom - 1, update.right, bottom}, border);
					}
				}
				if (update.right <= x || update.left >= right) { RestoreDC(dc, saved); return; }
				IntersectClipRect(dc, x, update.top, right, update.bottom);
				for (int y = (update.top / height) * height; y < update.bottom; y += height) {
					const auto row = static_cast<size_t>(SendMessageW(input, SCI_DOCLINEFROMVISIBLE, first + y / height, 0));
					if (row > last) break;
					if (SendMessageW(input, SCI_VISIBLEFROMDOCLINE, row, 0) != first + y / height) continue;
					const auto g = gutterAt(input, row, last);
					if (g.index == SIZE_MAX || (g.line == SIZE_MAX && !g.anchor)) continue;
					if (inclusion[g.index] == 1 && g.line == SIZE_MAX) continue;
					paintLineCell(input, dc, {x, y, right, y + height}, g, hoverPane == input && hoverLine == row);
				}
				RestoreDC(dc, saved);
			}

			enum class IncludeAction { Move, Include, Exclude, ToggleBlock };
			struct LineChoice {
				std::vector<DiffBlock> chunks, lines;
				bool partial = false, include = false, exclude = false, other = true;
			};

			LineChoice lineChoice() const {
				LineChoice selection;
				if (!commit) return selection;
				const auto [first, last] = selectedLines(focusedEditor());
				const auto member = commit->membership();
				for (size_t i = 0; i < blocks.size(); ++i) {
					const auto& block = blocks[i];
					DiffBlock clipped = block;
					bool touched = false, cut = false;
					for (int side : {0, 1}) {
						auto& begin = side ? clipped.rightBegin : clipped.leftBegin;
						auto& end = side ? clipped.rightEnd : clipped.leftEnd;
						if (!singlePane() && side != activeSide) { end = begin; continue; }
						const auto row = singlePane() ? unifiedStarts[i] + (side ? block.leftEnd - block.leftBegin : 0) : begin;
						const auto after = row + end - begin;
						if (begin == end) {
							if (!singlePane() && first <= row && row <= last) touched = true;
							continue;
						}
						if (after <= first || row > last) { end = begin; cut = true; continue; }
						touched = true;
						if (row < first) { begin += first - row; cut = true; }
						if (after > last + 1) { end -= after - last - 1; cut = true; }
					}
					if (!touched) continue;
					selection.chunks.push_back(block);
					if (inclusion[i] < 0) continue;
					selection.other = false;
					selection.partial |= cut || inclusion[i] == 1;
					selection.lines.push_back(clipped);
				}
				for (const auto& part : selection.partial ? selection.lines : selection.chunks) {
					const int state = commit->ticks.state(part, member);
					selection.include |= state == 0 || state == 1;
					selection.exclude |= state > 0;
				}
				return selection;
			}

			void choose(IncludeAction action) {
				if (!commit) return;
				const auto selection = lineChoice();
				if (selection.chunks.empty()) return;
				const auto member = commit->membership();
				if (action == IncludeAction::Move) {
					LineSelection move;
					move.file = commit->ticks.file;
					move.removed.resize(move.file.before.count());
					move.added.resize(move.file.after.count());
					for (const auto& b : selection.chunks) move.include(b, true, nullptr);
					applyInclusion(&move);
					return;
				}
				const bool toggle = action == IncludeAction::ToggleBlock;
				const bool on = !toggle ? action == IncludeAction::Include :
					std::any_of(selection.chunks.begin(), selection.chunks.end(), [&](const DiffBlock& b) {
						const int state = commit->ticks.state(b, member);
						return state == 0 || state == 1;
					});
				for (const auto& b : !toggle && selection.partial ? selection.lines : selection.chunks)
					commit->ticks.include(b, on, member);
				applyInclusion();
			}

			void commitMenu(std::vector<Menu::Item>& items) {
				if (!commit) return;
				const auto selection = lineChoice();
				const bool back = selection.other && !selection.chunks.empty();
				items.push_back({back ? L"Move to '" + commit->group + L"'" : L"Move Changes to Another Changelist...",
					!selection.chunks.empty(), [this] { choose(IncludeAction::Move); }, GitCommand::MoveLines});
				items.push_back({selection.partial ? L"Include Selected Lines into Commit" : L"Include Changes into Commit",
					selection.include, [this] { choose(IncludeAction::Include); }, GitCommand::IncludeLines});
				items.push_back({selection.partial ? L"Exclude Selected Lines from Commit" : L"Exclude Changes from Commit",
					selection.exclude, [this] { choose(IncludeAction::Exclude); }, GitCommand::ExcludeLines});
			}

			void draw(HDC dc)
			{
				RECT rect{}; GetClientRect(hwnd, &rect);
				Appearance::fill(dc, rect, Appearance::background());
				const auto previous = SelectObject(dc, font ? font : GetStockObject(DEFAULT_GUI_FONT));
				const auto first = connector(rect), last = connector(rect, true);
				const int top = editorTop(), toolbar = toolbarHeight();
				const auto divider = Appearance::blend(Appearance::background(), Appearance::text(), 16);
				Appearance::fill(dc, {0, toolbar, rect.right, toolbar + 1}, divider);
				Appearance::fill(dc, {0, top - 1, rect.right, top}, divider);
				const bool chain = page._selection.files.size() > 1;
				if (chain) {
					const int start = scale(14 + 25 * 3 + 3);
					Appearance::label(dc, {start, 0, start + scale(43), toolbar},
						std::to_wstring(page._selection.index + 1) + L" / " + std::to_wstring(page._selection.files.size()), Appearance::muted());
				}
				RECT state{chain ? scale(280) : scale(164), 0, rect.right - scale(8), toolbar};
				SetTextColor(dc, Appearance::muted());
				SetBkMode(dc, TRANSPARENT);
				DrawTextW(dc, status.c_str(), static_cast<int>(status.size()), &state, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
				int localTitle = (singlePane() ? 0 : last.second) + scale(7);
				if (commit) {
					includeAll = {localTitle, toolbar + 1, localTitle + scale(21), top};
					diffCheckMark(dc, localTitle, (toolbar + 1 + top) / 2, allIncluded);
					localTitle = includeAll.right;
				}
				if (singlePane()) {
					diffTitle(dc, {localTitle, toolbar + 1, rect.right, top},
						page.request().combined ? L"Combined changes   " + labels[1] : labels[displaySide(0)] + L"  \u2192  " + labels[displaySide(1)], !canApply());
					SelectObject(dc, previous);
					return;
				}
				diffTitle(dc, {scale(7), toolbar + 1, first.first, top}, labels[displaySide(0)], !localFirst() || !canApply());
				diffTitle(dc, {localTitle, toolbar + 1, rect.right, top}, labels[displaySide(1)], localFirst() || !canApply());
				if (threeWay()) Appearance::label(dc, {first.second + scale(7), toolbar + 1, last.first, top},
					L"Staged   " + page.request().staging->file.path, Appearance::text());
				SelectObject(dc, previous);

				const int bottom = rect.bottom - scale(10);
				const auto staged = stagingChanges(true), unstaged = stagingChanges(false);
				if (threeWay()) {
					if (staged) drawConnector(dc, first, bottom, 0, 2, blocks, canStage(true), false);
					if (unstaged) drawConnector(dc, last, bottom, 2, 1, localBlocks, canStage(false), true);
				} else if (staged) {
					drawConnector(dc, first, bottom, 0, 1, staged->blocks, canStage(true), false);
				} else if (unstaged) {
					drawConnector(dc, first, bottom, 0, 1, unstaged->blocks, canStage(false), true);
				} else drawConnector(dc, first, bottom, 0, 1, blocks, canApply(), false);
			}

			void drawConnector(HDC dc, std::pair<int, int> bounds, int bottom, int before, int after,
				const std::vector<DiffBlock>& changes, bool action, bool backwards)
			{
				const auto [left, right] = bounds;
				const int top = editorTop(), middle = (left + right) / 2;
				const auto saved = SaveDC(dc);
				IntersectClipRect(dc, left, top, right, bottom);
				Appearance::fill(dc, {left, top, right, bottom}, Appearance::blend(Appearance::background(), Appearance::text(), 5));
				const auto first = firstConnector(changes, pane(before), pane(after));
				for (auto it = first; it != changes.end(); ++it) {
					const auto& block = *it;
					const auto [a, b] = lineRange(before, block.leftBegin, block.leftEnd);
					const auto [c, d] = lineRange(after, block.rightBegin, block.rightEnd);
					if ((std::min)(a, c) >= bottom - top) break;
					if ((std::max)(b, d) < 0) continue;
					const auto state = hunkState(block);
					if (state == 1) {
						partialChangeBand(dc, left, right, a + top, b + top, c + top, d + top);
						continue;
					}
					const auto fill = Appearance::blend(Appearance::background(), blockColor(block), state < 0 ? 6 : state == 0 ? 14 : 41);
					if (localFirst()) changeBand(dc, left, right, c + top, d + top, a + top, b + top, fill);
					else changeBand(dc, left, right, a + top, b + top, c + top, d + top, fill);
					if (action && state >= 0) {
						const int y = (page.request().staging && !backwards ? c : a) + top + scale(7);
						const bool leftward = backwards || localFirst();
						const bool append = !page.request().staging && canAppend(block) && GetKeyState(VK_CONTROL) < 0;
						const auto icon = append ? (leftward ? Icon::GutterAppendLeft : Icon::GutterAppendRight) :
							page.request().staging ? (leftward ? Icon::Left : Icon::Right) : (leftward ? Icon::Backward : Icon::Forward);
						const int half = scale(8);
						drawIcon(dc, {middle - half, y - half, middle + half, y + half}, icon);
					}
				}
				RestoreDC(dc, saved);
			}

			void paintChanges(int side, HWND editor, HDC dc, const RECT& update)
			{
				if (singlePane() || (blocks.empty() && localBlocks.empty()) || IsRectEmpty(&update)) return;
				const auto saved = SaveDC(dc);
				HDC source = CreateCompatibleDC(dc);
				IntersectClipRect(dc, update.left, update.top, update.right, update.bottom);
				HBITMAP pixel = CreateCompatibleBitmap(dc, 1, 1);
				const auto previous = SelectObject(source, pixel);
				RECT client{}; GetClientRect(editor, &client);
				const auto paper = static_cast<COLORREF>(SendMessageW(editor, SCI_STYLEGETBACK, STYLE_DEFAULT, 0));
				const BLENDFUNCTION blend{AC_SRC_OVER, 0, static_cast<BYTE>(NppDarkMode::isEnabled() ? 52 : 30), 0};
				const auto firstLine = firstDiffLine(editor);
				auto tint = [&](const std::vector<DiffBlock>& ranges, bool right) {
					auto it = std::lower_bound(ranges.begin(), ranges.end(), firstLine,
						[right](const DiffBlock& b, size_t line) { return (right ? b.rightEnd : b.leftEnd) < line; });
					for (; it != ranges.end(); ++it) {
						const auto& block = *it;
						const auto lines = right ? lineRange(side, block.rightBegin, block.rightEnd) :
							lineRange(side, block.leftBegin, block.leftEnd);
						int top = lines.first, bottom = lines.second;
						if (top == bottom) bottom += scale(2);
						if (top >= update.bottom) break;
						if (bottom <= update.top) continue;
						top = (std::max)(static_cast<int>(update.top), top);
						bottom = (std::min)(static_cast<int>(update.bottom), bottom);
						const auto state = hunkState(block);
						const auto color = state == 1 ? Appearance::changeColor(right ? L'A' : L'D') : blockColor(block);
						if (state < 0) {
							const auto border = Appearance::blend(paper, color, 54);
							Appearance::fill(dc, {0, lines.first, client.right, lines.first + 1}, border);
							if (lines.second > lines.first + 1)
								Appearance::fill(dc, {0, lines.second - 1, client.right, lines.second}, border);
							continue;
						}
						auto shade = [&](int a, int b, bool on) {
							if (b <= a) return;
							SetPixelV(source, 0, 0, on ? color : Appearance::blend(paper, color, NppDarkMode::isEnabled() ? 24 : 45));
							AlphaBlend(dc, 0, a, client.right, b - a, source, 0, 0, 1, 1, blend);
						};
						const size_t begin = right ? block.rightBegin : block.leftBegin;
						const size_t end = right ? block.rightEnd : block.leftEnd;
						if (state == 1 && begin < end) {
							const auto first = SendMessageW(editor, SCI_GETFIRSTVISIBLELINE, 0, 0);
							const auto row = static_cast<size_t>(SendMessageW(editor, SCI_DOCLINEFROMVISIBLE, first, 0));
							for (auto n = (std::max)(begin, row); n < end; ++n) {
								const auto range = lineRange(side, n, n + 1);
								if (range.first >= bottom) break;
								shade((std::max)(top, range.first), (std::min)(bottom, range.second), included(side, n));
							}
						} else shade(top, bottom, state > 0);
					}
				};
				if (!threeWay() || side != 1) tint(blocks, side != 0);
				if (threeWay() && side != 0) tint(localBlocks, side == 1);
				if (words && side != 2) {
					const auto& spans = wordSpans[side];
					auto begin = std::lower_bound(spans.begin(), spans.end(), firstLine,
						[](const WordSpan& span, size_t line) { return span.line < line; });
					SetPixelV(source, 0, 0, Appearance::changeColor(L'M'));
					const BLENDFUNCTION highlight{AC_SRC_OVER, 0, 108, 0};
					const int lineHeight = static_cast<int>(editors[side].execute(SCI_TEXTHEIGHT, 0));
					IntersectClipRect(dc, static_cast<int>(editors[side].execute(SCI_GETMARGINWIDTHN, 0)), 0, client.right, client.bottom);
					for (auto span = begin; span != spans.end(); ++span) {
						if (!editors[side].execute(SCI_GETLINEVISIBLE, span->line) || (commit && !included(side, span->line))) continue;
						const int y = lineY(side, span->line);
						if (y >= update.bottom) break;
						if (y + lineHeight <= update.top) continue;
						const int x = static_cast<int>(editors[side].execute(SCI_POINTXFROMPOSITION, 0, span->start));
						const int end = static_cast<int>(editors[side].execute(SCI_POINTXFROMPOSITION, 0, span->end));
						if (end > x) AlphaBlend(dc, x, y, end - x, lineHeight, source, 0, 0, 1, 1, highlight);
					}
				}
				SelectObject(source, previous); DeleteObject(pixel); DeleteDC(source);
				RestoreDC(dc, saved);
			}
			static LRESULT CALLBACK editorProcedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR side, DWORD_PTR data) {
				auto view = reinterpret_cast<View*>(data);
				if (view->commit && !view->singlePane()) view->hover(hwnd, message, lParam);
				if ((message == WM_ERASEBKGND || message == WM_PAINT || message == WM_PRINTCLIENT) &&
					(view->commit || !view->blocks.empty() || !view->localBlocks.empty()) && !view->singlePane()) {
					if (message == WM_ERASEBKGND) return 1;
					// Changes are view-local. Document markers would leak into the ordinary file tab.
					return paintDiffEditor(hwnd, message, wParam, lParam, [&](HDC dc, const RECT& update) {
						view->paintChanges(static_cast<int>(side), hwnd, dc, update);
						view->paintGutter(hwnd, dc, update);
					});
				}
				return DefSubclassProc(hwnd, message, wParam, lParam);
			}
			void synchronize(int side, LRESULT delta) {
				if (!ready || singlePane() || !syncScroll || (side == 2 && !threeWay())) return;
				if (changed || comparing) {
					// No valid ranges yet. Move by the same number of display rows
					// until the worker returns, then align from the last user input.
					pendingScroll = side;
					for (int i = 0; i < (threeWay() ? 3 : 2); ++i)
						if (i != side) scroll[i].advance(delta);
				} else {
					const auto first = scroll[side].line();
					if (threeWay()) {
						const auto middle = side == 2 ? first : correspondingLine(side == 0 ? blocks : localBlocks, first, side == 1);
						if (side != 2) scroll[2].align(middle);
						if (side != 0) scroll[0].align(correspondingLine(blocks, middle, true));
						if (side != 1) scroll[1].align(correspondingLine(localBlocks, middle, false));
					} else scroll[1 - side].align(correspondingLine(blocks, first, side == 1));
				}
				redrawConnectors();
			}
			void redrawConnectors() const {
				if (singlePane()) return;
				RECT client{};
				GetClientRect(hwnd, &client);
				for (int i = 0; i < (threeWay() ? 2 : 1); ++i) {
					const auto [left, right] = connector(client, i != 0);
					const RECT strip{left, editorTop(), right, client.bottom - scale(10)};
					InvalidateRect(hwnd, &strip, FALSE);
				}
			}
			LRESULT notify(SCNotification& notification) {
				if (commit && notification.nmhdr.code == SCN_MARGINCLICK && notification.margin == 2) {
					const auto input = static_cast<HWND>(notification.nmhdr.hwndFrom);
					if (input != pane(0) && input != pane(1) && input != unifiedEditor) return 0;
					const auto row = SendMessageW(input, SCI_LINEFROMPOSITION, notification.position, 0);
					if (row >= 0) gutterClick(input, static_cast<size_t>(row));
					return 0;
				}
				if (notification.nmhdr.code == SCN_UPDATEUI && (notification.updated & SC_UPDATE_V_SCROLL) &&
					notification.nmhdr.hwndFrom == hoverPane) {
					hoverPane = nullptr;
					hoverLine = SIZE_MAX;
				}
				if (notification.nmhdr.hwndFrom == indexEditor) {
					if (!threeWay()) return 0;
					if (notification.nmhdr.code == SCN_FOCUSIN) { activeSide = 2; activate(); }
					if (notification.nmhdr.code == SCN_UPDATEUI) {
						if (notification.updated & (SC_UPDATE_CONTENT | SC_UPDATE_V_SCROLL)) indexScroll.repaint();
						if (notification.updated & (SC_UPDATE_CONTENT | SC_UPDATE_H_SCROLL)) indexHorizontal.repaint();
						if (notification.updated & SC_UPDATE_V_SCROLL) scroll[2].notify();
						if (notification.updated & SC_UPDATE_SELECTION) updateNavigation();
						if ((notification.updated & SC_UPDATE_CONTENT) || (!syncScroll && (notification.updated & SC_UPDATE_V_SCROLL)))
							redrawConnectors();
					}
					return 0;
				}
				if (notification.nmhdr.hwndFrom == unifiedEditor) {
					if (notification.nmhdr.code == SCN_MODIFIED) rememberEdit(notification);
					if (notification.nmhdr.code == SCN_MARGINCLICK && notification.margin == 1 &&
						linked && ready && !changed && !comparing) {
						const auto line = static_cast<size_t>(unifiedMessage(SCI_LINEFROMPOSITION, notification.position));
						const auto at = std::lower_bound(unifiedStarts.begin(), unifiedStarts.end(), line);
						if (at != unifiedStarts.end() && *at == line && showArrow(blocks[at - unifiedStarts.begin()])) {
							const auto block = blocks[at - unifiedStarts.begin()];
							applyBlocks({block}, (notification.modifiers & SCMOD_CTRL) && canAppend(block));
						}
					}
					if (notification.nmhdr.code == SCN_FOCUSIN) activate();
					if (notification.nmhdr.code == SCN_UPDATEUI) {
						if (notification.updated & (SC_UPDATE_CONTENT | SC_UPDATE_SELECTION)) updateNavigation();
						if (notification.updated & (SC_UPDATE_CONTENT | SC_UPDATE_V_SCROLL)) unifiedScroll.repaint();
					}
					return 0;
				}
				int side = notification.nmhdr.hwndFrom == editors[0].getHSelf() ? 0 : notification.nmhdr.hwndFrom == editors[1].getHSelf() ? 1 : -1;
				if (side < 0 || !attached[side]) return 0;
				auto buffer = editors[side].getCurrentBuffer();
				if (notification.nmhdr.code == SCN_FOCUSIN) { activeSide = side; activate(); updateNavigation(); }
				if (notification.nmhdr.code == SCN_SAVEPOINTLEFT || notification.nmhdr.code == SCN_SAVEPOINTREACHED) {
					bool dirty = notification.nmhdr.code == SCN_SAVEPOINTLEFT || (buffer->isLoadedDirty() && !editors[side].execute(SCI_CANUNDO));
					buffer->setDirty(dirty);
				}
				if (notification.nmhdr.code == SCN_MODIFIED && (notification.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) {
					buffer->setModifiedStatus(true); updateMargins(side); invalidateDiff();
				}
				if (notification.nmhdr.code == SCN_UPDATEUI) {
					if (notification.updated & SC_UPDATE_V_SCROLL) scroll[side].notify();
					if (notification.updated & (SC_UPDATE_CONTENT | SC_UPDATE_V_SCROLL)) {
						bars[side].vertical.repaint();
						if (!syncScroll || (notification.updated & SC_UPDATE_CONTENT)) redrawConnectors();
					}
					if (notification.updated & (SC_UPDATE_CONTENT | SC_UPDATE_H_SCROLL))
						bars[side].horizontal.repaint();
					if (notification.updated & SC_UPDATE_SELECTION) updateNavigation();
				}
				if (notification.nmhdr.code == SCN_ZOOM) {
					updateMargins(side);
					redrawConnectors();
				}
				if (notification.nmhdr.code == SCN_PAINTED) editors[side].restoreCurrentPosPostStep();
				return 0;
			}
			static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
				auto self = reinterpret_cast<View*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
				if (message == WM_NCCREATE) {
					self = static_cast<View*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
					self->hwnd = hwnd; SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
				}
				if (!self) return DefWindowProcW(hwnd, message, wParam, lParam);
				switch (message) {
				case WM_SIZE: self->menu.close(); self->resize(); return 0;
				case WM_PAINT:
					bufferedPaint(hwnd, [&](HDC dc, const RECT&) { self->draw(dc); });
					return 0;
				case WM_PRINTCLIENT: self->draw(reinterpret_cast<HDC>(wParam)); return 0;
				case WM_ERASEBKGND: return 1;
				case WM_TIMER: self->poll(); return 0;
				case WM_NOTIFY: return self->notify(*reinterpret_cast<SCNotification*>(lParam));
				case WM_SETFOCUS: GitWorkspace::focus(self->focusedEditor()); return 0;
				case WM_SETTINGCHANGE: self->theme(); self->resize(); return 0;
				case WM_CONTEXTMENU: {
					const auto editor = reinterpret_cast<HWND>(wParam);
					if (editor == self->pane(0) || editor == self->pane(1) || editor == self->unifiedEditor || editor == self->indexEditor) {
						auto items = editorMenuItems(editor);
						if (editor != self->unifiedEditor)
							self->activeSide = editor == self->pane(0) ? 0 : editor == self->indexEditor ? 2 : 1;
						if (self->stagingChanges(true) && (!self->threeWay() || self->activeSide != 1)) items.push_back({L"Unstage", self->canStage(true), [self] { self->stageSelected(true); }});
						if (self->stagingChanges(false) && (!self->threeWay() || self->activeSide != 0)) items.push_back({L"Stage", self->canStage(false), [self] { self->stageSelected(false); }});
						if (self->canApply() && !self->threeWay()) {
							const auto selected = self->selectedBlocks();
							items.push_back({L"Revert Selected Changes", !selected.empty(), [self] { self->applyBlocks(self->selectedBlocks()); }});
							items.push_back({self->localFirst() ? L"Append Right Side" : L"Append Left Side", std::any_of(selected.begin(), selected.end(), canAppend),
								[self] { self->applyBlocks(self->selectedBlocks(), true); }});
						}
						self->commitMenu(items);
						self->pathActions(editor, items);
						self->menu.open(editorMenuPoint(editor, lParam), editor, std::move(items), self->font);
					}
					return 0;
				}
				case WM_LBUTTONDOWN: {
					RECT rect{}; GetClientRect(hwnd, &rect);
					if (self->commit && PtInRect(&self->includeAll, {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)})) {
						self->toggleAll(); return 0;
					}
					if (self->singlePane()) return 0;
					const int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam) - self->editorTop();
					if (y < 0) return 0;
					const bool second = self->threeWay() && x > rect.right / 2;
					const auto [left, right] = self->connector(rect, second);
					if (abs(x - (left + right) / 2) > self->scale(10)) return 0;
					if (const auto& spec = self->page.request().staging) {
						const bool unstage = self->threeWay() ? !second : spec->side == ChangeSide::Staged;
						if (!self->canStage(unstage)) return 0;
						const int target = self->threeWay() ? 2 : unstage ? 1 : 0;
						for (const auto& block : self->stagingChanges(unstage)->blocks) {
							const auto line = unstage ? block.rightBegin : block.leftBegin;
							if (abs(y - self->lineY(target, line) - self->scale(7)) > self->scale(7)) continue;
							self->applyStaging(unstage, {block});
							break;
						}
						return 0;
					}
					if (!self->canApply()) return 0;
					for (const auto& block : self->blocks) {
						if (!self->showArrow(block)) continue;
						const auto top = self->lineRange(0, block).first;
						if (abs(y - top - self->scale(7)) <= self->scale(7)) {
							const bool append = (wParam & MK_CONTROL) && canAppend(block);
							self->applyBlocks({block}, append);
							break;
						}
					}
					return 0;
				}
				}
				return DefWindowProcW(hwnd, message, wParam, lParam);
			}
			ScintillaEditView* workingView(const DiffRequest& request) const
			{
				if (!request.workingFile.empty()) for (const auto& entry : editors.local)
					if (OrdinalIgnoreCaseCompareStrings(entry.second.path.c_str(), request.workingFile.c_str()) == 0)
						return entry.second.view.get();
				return nullptr;
			}

			void prepareWorking(DiffRequest& request)
			{
				if (request.workingFile.empty() || workingView(request)) return;
				auto slot = editors.local.end();
				if (unifiedEditor) {
					slot = std::find_if(editors.local.begin(), editors.local.end(),
						[](const auto& entry) { return entry.second.reusable(); });
				}
				std::unique_ptr<ScintillaEditView> created;
				if (slot == editors.local.end()) {
					created = std::make_unique<ScintillaEditView>();
					created->init(reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE)), hwnd, false);
					ShowWindow(created->getHSelf(), SW_HIDE);
				}
				auto local = created ? created.get() : slot->second.view.get();
				const auto initial = local->getCurrentBufferID();
				try {
					auto file = MainFileManager.getBufferFromName(request.workingFile.c_str(), true);
					if (!file) {
						PageFileState state;
						for (const auto& saved : page._restore) {
							if (OrdinalIgnoreCaseCompareStrings(saved.path.c_str(), request.workingFile.c_str()) == 0) {
								state = saved;
								break;
							}
						}
						const bool hasBackup = !state.backup.empty() && PathFileExists(state.backup.c_str());
						file = MainFileManager.loadFile(request.workingFile.c_str(), 0, state.encoding,
							hasBackup ? state.backup.c_str() : nullptr, state.timestamp);
						if (file) {
							file->setUserReadOnly(state.readOnly);
							if (hasBackup) {
								file->setLoadedDirty(true);
								file->setDirty(true);
							}
						}
					}
					if (!file) throw std::runtime_error("Cannot open the working file for comparison.");
					request.workingFile = file->getFullPathName();
					if (editors.local.count(file)) {
						if (created) {
							created->destroy();
							MainFileManager.closeBuffer(initial, local);
						}
						return;
					}
					MainFileManager.addBufferReference(file, local);
					local->activateBuffer(file);
					if (!created) initial->removePageDocumentReference();
					MainFileManager.closeBuffer(initial, local);
					file->addPageDocumentReference();
				} catch (...) {
					if (created) {
						const auto buffer = local->getCurrentBufferID();
						local->destroy();
						MainFileManager.closeBuffer(buffer, local);
					}
					throw;
				}
				if (created) {
					const auto input = local->getHSelf();
					SetWindowLongPtrW(input, GWL_STYLE, GetWindowLongPtrW(input, GWL_STYLE) | WS_TABSTOP | WS_CLIPSIBLINGS);
					local->execute(SCI_USEPOPUP, SC_POPUP_NEVER);
					local->execute(SCI_SETSCROLLWIDTH, 1);
					local->execute(SCI_SETSCROLLWIDTHTRACKING, TRUE);
					SetWindowSubclass(input, editorProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
				} else {
					created = std::move(slot->second.view);
					editors.local.erase(slot);
				}
				editors.local.emplace(local->getCurrentBuffer(), LocalEditor{std::move(created), request.workingFile});
			}

			void selectWorking(const DiffRequest& request)
			{
				auto next = workingView(request);
				const auto previous = pane(1);
				const auto focus = GetFocus();
				const bool refocus = focus && (focus == previous || focus == indexEditor || focus == unifiedEditor);
				if (!threeWay() && activeSide == 2) activeSide = 1;
				if (next != editors.active) {
					ShowWindow(previous, SW_HIDE);
					editors.active = next;
					working = next != nullptr;
					bars[1].vertical.target(pane(1));
					bars[1].horizontal.target(pane(1));
				}
				if (unifiedEditor) {
					stylePane(1);
					resize();
					if (refocus) GitWorkspace::focus(focusedEditor());
				}
			}

			void create(HWND editor, HWND parent, HINSTANCE instance) {
				hostEditor = editor;
				WNDCLASSW wc{}; wc.lpfnWndProc = procedure; wc.hInstance = instance; wc.lpszClassName = L"NppGitDiffPage"; wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
				RegisterClassW(&wc);
				// Present the panes and connectors together after the scroll positions agree.
				if (!CreateWindowExW(WS_EX_CONTROLPARENT | WS_EX_COMPOSITED, wc.lpszClassName, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
					0, 0, 0, 0, parent, nullptr, instance, this)) throw std::runtime_error("Cannot create the Diff window.");
				previousHunk.create(hwnd, instance, 1, L"Previous Difference", Icon::ArrowUp);
				nextHunk.create(hwnd, instance, 2, L"Next Difference", Icon::ArrowDown);
				previousHunk.action = [this] { go(false); };
				nextHunk.action = [this] { go(true); };
				previousFile.create(hwnd, instance, 3, L"Previous File", Icon::ArrowLeft);
				nextFile.create(hwnd, instance, 4, L"Next File", Icon::ArrowRight);
				previousFile.action = [this] { focus(focusedEditor()); page.goToFile(false); };
				nextFile.action = [this] { focus(focusedEditor()); page.goToFile(true); };
				for (int side = 0; side < 2; ++side) {
					editors[side].init(instance, hwnd, false); attached[side] = true;
					const auto input = editors[side].getHSelf();
					SetWindowLongPtrW(input, GWL_STYLE, GetWindowLongPtrW(input, GWL_STYLE) | WS_TABSTOP | WS_CLIPSIBLINGS);
					editors[side].execute(SCI_USEPOPUP, SC_POPUP_NEVER);
					editors[side].execute(SCI_SETSCROLLWIDTH, 1);
					editors[side].execute(SCI_SETSCROLLWIDTHTRACKING, TRUE);
					bars[side].vertical.create(hwnd, instance, input);
					bars[side].horizontal.create(hwnd, instance, input);
					SetWindowSubclass(input, editorProcedure, side, reinterpret_cast<DWORD_PTR>(this));
					auto file = editors[side].getCurrentBuffer();
					file->setPageInput();
					file->setUserReadOnly(true);
					editors[side].execute(SCI_SETREADONLY, true);
				}
				for (auto& request : page._selection.files) {
					if (!request.workingFile.empty() && std::any_of(page._restore.begin(), page._restore.end(),
						[&](const PageFileState& saved) {
							return OrdinalIgnoreCaseCompareStrings(saved.path.c_str(), request.workingFile.c_str()) == 0;
						})) prepareWorking(request);
				}
				prepareWorking(page.request());
				selectWorking(page.request());
				if (std::any_of(page._selection.files.begin(), page._selection.files.end(),
					[](const DiffRequest& file) { return file.staging && file.staging->threeWay; })) {
					indexEditor = indexCode.create(hwnd, instance, 14, L"Staged");
					SetWindowSubclass(indexEditor, editorProcedure, 2, reinterpret_cast<DWORD_PTR>(this));
					SendMessageW(indexEditor, SCI_SETREADONLY, TRUE, 0);
					SendMessageW(indexEditor, SCI_SETUNDOCOLLECTION, FALSE, 0);
					indexScroll.create(hwnd, instance, indexEditor);
					indexHorizontal.create(hwnd, instance, indexEditor);
				}
				unifiedEditor = unifiedCode.create(hwnd, instance, 9, L"Unified Diff");
				SendMessageW(unifiedEditor, SCI_SETREADONLY, TRUE, 0);
				SendMessageW(unifiedEditor, SCI_SETUNDOCOLLECTION, FALSE, 0);
				SetWindowSubclass(unifiedEditor, unifiedProcedure, 0, reinterpret_cast<DWORD_PTR>(this));
				unifiedScroll.create(hwnd, instance, unifiedEditor);
				menu.create(hwnd, instance);
				menu.keymap = &keymap;
				hint.create(hwnd, instance);
				viewerMode.create(hwnd, instance, 10, L"Diff Viewer", Icon::Split);
				whitespaceMode.create(hwnd, instance, 11, L"Whitespace", Icon::Whitespace);
				collapseButton.create(hwnd, instance, 12, L"Collapse Unchanged Fragments", Icon::Fold);
				settings.create(hwnd, instance, 13, L"Diff Settings", Icon::Settings);
				viewerMode.action = [this] {
					chooseDiffViewer(menu, viewerMode, font, unifiedView, [this](bool unified) { toggleView(unified); });
				};
				whitespaceMode.action = [this] {
					chooseWhitespace(menu, whitespaceMode, font, whitespace, [this](int value) {
						if (whitespace == value) return;
						whitespace = value;
						whitespaceMode.checked = value != 0;
						whitespaceMode.repaint();
						invalidateDiff();
					});
				};
				collapseButton.action = [this] {
					collapse = !collapse; collapseButton.checked = collapse; collapseButton.repaint();
					if (ready && !changed && !comparing) present();
				};
				settings.action = [this] {
					chooseDiffSettings(menu, settings, font, words, !singlePane(), syncScroll,
						[this](bool mark) { if (words != mark) { words = mark; invalidateDiff(); } }, [this] { find(); });
				};
				const auto addHint = [this](Button& button, const wchar_t* text) {
					button.hover = [this, &button, text](bool show) {
						if (show) hint.show(button.window(), text, font);
						else hint.hide();
					};
				};
				addHint(previousHunk, L"Previous Difference");
				addHint(nextHunk, L"Next Difference");
				addHint(viewerMode, L"Diff Viewer");
				addHint(whitespaceMode, L"Whitespace");
				addHint(collapseButton, L"Collapse Unchanged Fragments");
				addHint(settings, L"Diff Settings");
				if (previousFile.window()) {
					addHint(previousFile, L"Previous File");
					addHint(nextFile, L"Next File");
				}
				theme();
				resize();
				setLabels();
				SetTimer(hwnd, 1, 100, nullptr);
			}

			void showBinary(const DiffContent& value) {
				// Detach the live view before writing summaries. Never replace
				// the working document or its undo history with display text.
				auto local = working ? text(1) : value.right;
				if (const auto mode = workingEncoding(); mode && *mode != GitEncoding::Utf8) local = encodeText(local, *mode);
				binary = true;
				if (working) selectWorking({});
				for (auto* button : {&viewerMode, &whitespaceMode, &collapseButton, &settings}) EnableWindow(button->window(), FALSE);
				auto summary = [](const std::string& data) { return "Binary file  " + std::to_string(data.size()) + " bytes"; };
				auto left = value.left;
				auto middle = std::string();
				if (value.staged) {
					const auto& file = *value.staged;
					left = file.text ? encodeText(file.before.bytes, file.beforeEncoding) : file.before.bytes;
					middle = file.text ? encodeText(file.after.bytes, file.afterEncoding) : file.after.bytes;
					if (threeWay()) {
						const auto label = summary(middle);
						SendMessageW(indexEditor, SCI_SETREADONLY, FALSE, 0);
						SendMessageW(indexEditor, SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(label.c_str()));
						SendMessageW(indexEditor, SCI_SETREADONLY, TRUE, 0);
					} else local = middle;
				}
				for (int side : {0, 1}) {
					const auto label = summary(side ? local : left);
					setHistoryText(side, label.c_str(), label.size(), SC_CP_UTF8);
				}
				say(left == local && (!threeWay() || middle == local) ? L"Binary files are identical" : L"Binary files differ");
				resize();
				updateNavigation();
			}

			void content(const DiffContent& value)
			{
				ready = false;
				EnableWindow(settings.window(), TRUE);
				if (!working && !page.request().workingFile.empty()) selectWorking(page.request());
				if (threeWay() && (!value.staged || !value.unstaged)) throw std::runtime_error("The staging comparison is incomplete.");
				if ((value.staged && !value.staged->text) || (value.unstaged && !value.unstaged->text)) {
					showBinary(value); return;
				}
				const auto& request = page.request();
				const auto& rightPath = request.right.path.empty() ? request.left.path : request.right.path;
				const auto& leftPath = request.left.path.empty() ? rightPath : request.left.path;
				if (threeWay() && value.staged) {
					SendMessageW(indexEditor, SCI_SETREADONLY, FALSE, 0);
					SendMessageW(indexEditor, SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(value.staged->after.bytes.c_str()));
					SendMessageW(indexEditor, SCI_SETREADONLY, TRUE, 0);
					indexCode.language(rightPath);
				}
				const bool combined = request.combined;
				unifiedCode.language(combined ? L"combined.diff" : rightPath);
				for (auto* button : {&viewerMode, &whitespaceMode, &collapseButton}) EnableWindow(button->window(), !combined && !threeWay());
				resize();
				if (combined) {
					setUnifiedText(value.right);
					unifiedStarts.clear();
					for (size_t begin = 0, line = 0; begin < value.right.size(); ++line) {
						if (value.right.compare(begin, 3, "@@@") == 0) unifiedStarts.push_back(line);
						const auto end = value.right.find('\n', begin);
						begin = end == std::string::npos ? value.right.size() : end + 1;
					}
					updateNavigation();
					say(unifiedStarts.empty() ? L"No combined text differences" : L"Combined Diff");
					return;
				}
				if (working) {
					const auto length = static_cast<size_t>(editors[1].execute(SCI_GETLENGTH));
					const auto data = reinterpret_cast<const char*>(editors[1].execute(SCI_GETCHARACTERPOINTER));
					if (data && memchr(data, '\0', length)) { showBinary(value); return; }
				}
				for (int side = 0; side < 2; ++side) {
					if (side == 1 && working) continue;
					auto bytes = side ? value.right : value.left;
					if (value.staged || value.unstaged) {
						setHistoryText(side, bytes.data(), bytes.size(), SC_CP_UTF8);
						continue;
					}
					const auto mode = decodeText(bytes);
					if (side == 0) baselineEncoding = mode;
					if (mode) {
						setHistoryText(side, bytes.data(), bytes.size(), SC_CP_UTF8);
						continue;
					}
					if (bytes.find('\0') != std::string::npos || bytes.compare(0, 2, "\xff\xfe") == 0 ||
						bytes.compare(0, 2, "\xfe\xff") == 0) { showBinary(value); return; }
					// For an unmarked non-UTF8 file retain the host's code page.
					setHistoryText(side, bytes.data(), bytes.size(), 0);
				}
				setCodeLanguage(editors[0], leftPath);
				if (!working) setCodeLanguage(editors[1], rightPath);
				pendingScroll = -1;
				for (int i = 0; i < (threeWay() ? 3 : 2); ++i)
					scroll[i].bind(pane(i), [this, i](LRESULT delta) { synchronize(i, delta); });
				ready = true;
				invalidateDiff();
			}
		};
	public:
		DiffPage(DiffSelection selection, const std::vector<PageFileState>& restore, PageFocusTarget origin)
			: _selection(std::move(selection)), _restore(restore), _origin(std::move(origin))
		{
			validateSelection(_selection);
		}

		~DiffPage() override
		{
			cancel(_loading);
			_views.clear();
		}

		std::wstring title() const override
		{
			const auto& file = _selection.files[_selection.index];
			const auto& path = file.right.path.empty() ? file.left.path : file.right.path;
			return L"Diff: " + path.substr(path.find_last_of(L"/\\") + 1);
		}

		std::wstring type() const override { return L"git-diff"; }
		std::wstring containingDirectory(HWND) const override
		{
			const auto& file = _selection.files[_selection.index];
			if (!file.workingFile.empty()) return std::filesystem::path(file.workingFile).parent_path().wstring();
			const auto& path = file.right.path.empty() ? file.left.path : file.right.path;
			return (std::filesystem::path(file.root) / path).parent_path().make_preferred().wstring();
		}
		std::wstring identity() const override
		{
			return L"chain:" + std::to_wstring(_selection.index) + L":" + packFiles(_selection, true);
		}
		PageFocusTarget closeFocusTarget() const override { return _origin; }

		HWND window(HWND editor, HWND parent, HINSTANCE instance) override
		{
			auto it = _views.find(editor);
			if (it != _views.end()) return it->second->hwnd;
			auto view = std::make_unique<View>(*this);
			view->create(editor, parent, instance);
			view->loading();
			if (_loaded) display(*view);
			auto hwnd = view->hwnd;
			_views.emplace(editor, std::move(view));
			return hwnd;
		}

		void loadContent(DiffContent value)
		{
			_content = std::move(value);
			_loaded = true;
			for (auto& view : _views) display(*view.second);
		}

		void load()
		{
			cancel(_loading);
			_reloadStaging = false;
			_loaded = false;
			_error.clear();
			_content = {};
			for (auto& item : _views) item.second->loading();
			const auto comparison = request();
			_loading = start<DiffContent>([comparison](const std::atomic_bool& stopped) {
				return readDiff(comparison, stopped);
			});
		}

		bool reuse(const DiffSelection& selection, const PageFocusTarget& origin)
		{
			if (_selection.preview != selection.preview) return false;
			const bool sameFiles = packFiles(selection) == packFiles(_selection);
			if (selection.preview) {
				auto previous = _origin.page.lock();
				if (!previous || previous != origin.page.lock() || _origin.controlId != origin.controlId) return false;
			} else if (!sameFiles) return false;
			const bool newSource = _origin.page.lock() != origin.page.lock() || _origin.editor != origin.editor;
			_origin = origin;
			if (!sameFiles || (newSource && !selection.files[selection.index].changelist.empty()) || _selection.index != selection.index || selection.files[selection.index].staging ||
				(selection.files[selection.index].shelf && selection.files[selection.index].shelf->withLocal)) {
				auto next = selection;
				for (auto& item : _views) item.second->prepareWorking(next.files[next.index]);
				_selection = std::move(next);
				showSelectedFile();
			}
			return true;
		}

		void bindModal(HWND editor, Modal& dialog, std::function<void(size_t)> onFile)
		{
			_fileSelected = std::move(onFile);
			auto& view = *_views.at(editor);
			for (auto input : {view.pane(0), view.pane(1), view.unifiedEditor, view.previousFile.window(),
				view.nextFile.window(), view.previousHunk.window(), view.nextHunk.window(), view.viewerMode.window(),
				view.whitespaceMode.window(), view.collapseButton.window(), view.settings.window()})
				dialog.bindInput(input, false);
			dialog.shortcut = [&view, other = std::move(dialog.shortcut)](HWND input, UINT msg, WPARAM key, LPARAM param) {
				if (!IsChild(view.hwnd, input)) return other && other(input, msg, key, param);
				MSG message{input, msg, key, param};
				return view.translate(message, true);
			};
		}

		void hide(HWND editor) override
		{
			auto found = _views.find(editor);
			if (found != _views.end()) {
				ShowWindow(found->second->hwnd, SW_HIDE);
			}
		}

		void detach(HWND editor) override { hide(editor); }
		bool visible(HWND editor) const override
		{
			auto found = _views.find(editor);
			return found != _views.end() && IsWindowVisible(found->second->hwnd);
		}
		bool contains(HWND editor, HWND target) const override
		{
			auto found = _views.find(editor);
			return found != _views.end() && (target == found->second->hwnd || IsChild(found->second->hwnd, target));
		}
		bool translate(MSG& message) override
		{
			for (auto& item : _views)
				if (visible(item.first) && contains(item.first, message.hwnd)) return item.second->translate(message);
			return false;
		}
		void themeChanged() override
		{
			for (auto& item : _views) {
				item.second->theme();
				item.second->resize();
			}
		}
		std::vector<Buffer*> documents() const override
		{
			std::vector<Buffer*> result;
			for (const auto& item : _views) for (const auto& entry : item.second->editors.local) {
				if (_views.size() > 1 && std::find(result.begin(), result.end(), entry.first) != result.end()) continue;
				result.push_back(entry.first);
			}
			return result;
		}
		ScintillaEditView* documentView(Buffer* buffer) const override
		{
			for (const auto& item : _views) {
				const auto& local = item.second->editors.local;
				auto it = local.find(buffer);
				if (it != local.end()) return it->second.view.get();
			}
			return nullptr;
		}
		bool dirty() const override
		{
			for (auto document : documents()) if (document->isDirty()) return true;
			return false;
		}
		void documentSaved(Buffer* buffer) override {
			if (!request().staging) return;
			for (const auto& item : _views) if (item.second->working && item.second->editors[1].getCurrentBuffer() == buffer)
				_reloadStaging = true;
		}
		void documentChanged(Buffer* buffer, int mask) override
		{
			for (auto& item : _views) {
				auto& local = item.second->editors.local;
				const auto found = local.find(buffer);
				if (found == local.end()) continue;
				auto& entry = found->second;
				entry.view->bufferUpdated(buffer, mask);
				if (mask & BufferChangeFilename) {
					for (auto& file : _selection.files)
						if (OrdinalIgnoreCaseCompareStrings(file.workingFile.c_str(), entry.path.c_str()) == 0)
							file.workingFile = buffer->getFullPathName();
					entry.path = buffer->getFullPathName();
				}
				if (!item.second->working || item.second->editors[1].getCurrentBuffer() != buffer) continue;
				if (mask & (BufferChangeContent | BufferChangeReadonly | BufferChangeUnicode)) item.second->invalidateDiff();
				if ((mask & BufferChangeTimestamp) && request().staging && !buffer->isDirty()) load();
				if (mask & BufferChangeFilename) item.second->setLabels();
			}
		}

	private:
		DiffRequest& request() { return _selection.files[_selection.index]; }

		void refreshOrigin() const {
			if (auto origin = _origin.page.lock()) {
				if (auto control = origin->focusControl(_origin.editor, _origin.controlId))
					PostMessageW(GetParent(control), WM_GIT_INDEX_CHANGED, 0, 0);
			}
		}

		void showSelectedFile()
		{
			for (auto& item : _views) item.second->selectWorking(request());
			load();
			MainFileManager.updatePageTitle(*this);
		}

		void goToFile(bool forward)
		{
			if (forward ? _selection.index + 1 >= _selection.files.size() : _selection.index == 0) return;
			const auto index = forward ? _selection.index + 1 : _selection.index - 1;
			try {
				for (auto& item : _views) item.second->prepareWorking(_selection.files[index]);
			} catch (const std::exception& error) {
				for (auto& item : _views) item.second->say(fromUtf8(error.what()));
				return;
			}
			_selection.index = index;
			showSelectedFile();
			if (_fileSelected) _fileSelected(index);
		}

		void display(View& view) const
		{
			if (!_error.empty()) {
				view.say(_error);
				return;
			}
			try {
				view.content(_content);
			} catch (const std::exception& error) {
				view.loading();
				view.say(fromUtf8(error.what()));
			}
		}

		void receiveContent()
		{
			if (_reloadStaging) load();
			if (!_loading) return;
			auto result = _loading;
			{
				std::unique_lock<std::mutex> guard(result->mutex, std::try_to_lock);
				if (!guard.owns_lock() || !result->done) return;
				_content = std::move(result->value);
				_error = std::move(result->error);
			}
			_loading.reset();
			_loaded = true;
			for (auto& item : _views) display(*item.second);
		}

		DiffSelection _selection;
		std::function<void(size_t)> _fileSelected;
		std::vector<PageFileState> _restore;
		PageFocusTarget _origin;
		std::map<HWND, std::unique_ptr<View>> _views;
		std::shared_ptr<Pending<DiffContent>> _loading;
		DiffContent _content;
		std::wstring _error;
		bool _loaded = false, _reloadStaging = false;
	};
}

std::shared_ptr<DocumentPage> makeGitDiffPage(GitWorkspace::DiffSelection selection,
	HWND editor, HWND parent, HINSTANCE instance, const std::vector<PageFileState>& restore, PageFocusTarget origin)
{
	auto page = std::make_shared<DiffPage>(std::move(selection), restore, std::move(origin));
	page->window(editor, parent, instance);
	page->load();
	return page;
}

std::shared_ptr<DocumentPage> makeModalGitDiffPage(GitWorkspace::DiffSelection selection,
	HWND editor, GitWorkspace::Modal& dialog, std::function<void(size_t)> onFile,
	std::optional<GitWorkspace::DiffContent> content)
{
	auto page = std::make_shared<DiffPage>(std::move(selection), std::vector<PageFileState>{}, PageFocusTarget{});
	page->window(editor, dialog.window, dialog.instance);
	page->bindModal(editor, dialog, std::move(onFile));
	if (content) page->loadContent(std::move(*content));
	else page->load();
	return page;
}

bool reuseGitDiffPage(DocumentPage& page, const GitWorkspace::DiffSelection& selection, const PageFocusTarget& origin)
{
	auto diff = dynamic_cast<DiffPage*>(&page);
	return diff && diff->reuse(selection, origin);
}

GitWorkspace::DiffSelection restoreGitDiffSelection(const std::wstring& identity)
{
	GitWorkspace::DiffSelection selection;
	const bool chain = identity.compare(0, 6, L"chain:") == 0;
	size_t offset = chain ? 6 : 0;
	if (chain) selection.index = readNumber(identity, offset);
	do {
		selection.files.push_back(readFile(identity, offset, chain));
	} while (chain && offset < identity.size());
	if (offset != identity.size())
		throw std::runtime_error("Invalid saved Git comparison.");
	validateSelection(selection);
	return selection;
}
