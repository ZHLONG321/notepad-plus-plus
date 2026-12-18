// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "GitMergeDialog.h"
#include "GitCodeEditor.h"
#include "GitHistoryDialog.h"
#include "GitDiffPage.h"
#include "GitTree.h"
#include <set>

namespace GitWorkspace
{
	std::string editorBytes(HWND editor)
	{
		const auto size = static_cast<size_t>(SendMessageW(editor, SCI_GETLENGTH, 0, 0));
		std::string bytes(size + 1, 0);
		SendMessageW(editor, SCI_GETTEXT, bytes.size(), reinterpret_cast<LPARAM>(bytes.data()));
		bytes.resize(size);
		return bytes;
	}

	std::vector<MergeRegion> mergeRegions(const DiffText inputs[3], const std::atomic_bool& stop)
	{
		const std::vector<DiffBlock> edits[]{
			compareLines(inputs[1], inputs[0], stop), compareLines(inputs[1], inputs[2], stop)
		};
		size_t current[2]{}, last[3]{};
		std::vector<MergeRegion> regions;
		while (current[0] < edits[0].size() || current[1] < edits[1].size()) {
			if (stop) throw std::runtime_error("Cancelled");
			const auto nextSide = [&] {
				if (current[0] == edits[0].size()) return 1;
				if (current[1] == edits[1].size()) return 0;
				return edits[0][current[0]].leftBegin <= edits[1][current[1]].leftBegin ? 0 : 1;
			};
			const auto begin = edits[nextSide()][current[nextSide()]].leftBegin;
			size_t end = begin;
			MergeRegion region;
			ptrdiff_t delta[2]{};
			while (current[0] < edits[0].size() || current[1] < edits[1].size()) {
				const int side = nextSide();
				const auto& block = edits[side][current[side]];
				if (block.leftBegin != begin && block.leftBegin >= end) break;
				++current[side];
				region.changed[side] = true;
				end = (std::max)(end, block.leftEnd);
				delta[side] += static_cast<ptrdiff_t>(block.rightEnd - block.rightBegin) -
					static_cast<ptrdiff_t>(block.leftEnd - block.leftBegin);
			}
			region.lines[1] = {begin, end};
			for (int side : {0, 2}) {
				const auto first = last[side] + begin - last[1];
				const auto length = static_cast<ptrdiff_t>(end - begin) + delta[side / 2];
				region.lines[side] = {first, first + static_cast<size_t>(length)};
			}
			for (int side = 0; side < 3; ++side) {
				const auto span = region.lines[side];
				const auto from = inputs[side].lines[span.begin], to = inputs[side].lines[span.end];
				region.versions[side] = inputs[side].bytes.substr(from, to - from);
				last[side] = span.end;
			}
			region.conflict = region.changed[0] && region.changed[1] && region.versions[0] != region.versions[2];
			regions.push_back(std::move(region));
		}
		return regions;
	}

	DiffText mergeCharacters(const std::string& value)
	{
		DiffText result;
		result.bytes = value;
		for (size_t first = 0, end; first < value.size(); first = end) {
			end = first + 1;
			while (end < value.size() && (static_cast<unsigned char>(value[end]) & 0xc0) == 0x80) ++end;
			result.keys.push_back(value.substr(first, end - first));
			result.lines.push_back(end);
		}
		return result;
	}

	std::vector<MergeRegion> planMerge(const DiffText inputs[3], const std::atomic_bool& stop)
	{
		auto changes = mergeRegions(inputs, stop);
		for (auto& change : changes) {
			change.output = {inputs[1].lines[change.lines[1].begin], inputs[1].lines[change.lines[1].end]};
			for (int side : {0, 2}) {
				if (!change.changed[side / 2] || change.versions[1].empty() || change.versions[side].empty()) continue;
				const auto& base = change.lines[1];
				const auto& version = change.lines[side];
				auto highlights = compareForDisplay(DiffText(change.versions[1]), DiffText(change.versions[side]), 0, true, stop,
					{{0, base.end - base.begin, 0, version.end - version.begin}});
				change.words[side] = std::move(highlights.words[1]);
				change.words[1].insert(change.words[1].end(), highlights.words[0].begin(), highlights.words[0].end());
			}
			if (!change.conflict || std::any_of(std::begin(change.lines), std::end(change.lines),
				[](const MergeRegion::Span& span) { return span.end - span.begin != 1; })) continue;
			const DiffText characters[]{mergeCharacters(change.versions[0]), mergeCharacters(change.versions[1]),
				mergeCharacters(change.versions[2])};
			auto parts = mergeRegions(characters, stop);
			if (std::any_of(parts.begin(), parts.end(), [](const MergeRegion& part) { return part.conflict; })) continue;
			size_t cursor = 0;
			std::string result;
			for (const auto& part : parts) {
				const auto begin = characters[1].lines[part.lines[1].begin];
				result.append(characters[1].bytes, cursor, begin - cursor);
				result += part.versions[part.changed[0] ? 0 : 2];
				cursor = characters[1].lines[part.lines[1].end];
			}
			result.append(characters[1].bytes, cursor);
			change.simple = std::move(result);
		}
		return changes;
	}

	void defineMergeIcons(HWND editor, int side)
	{
		const int size = pixels(14);
		const COLORREF color = Appearance::text();
		SendMessageW(editor, SCI_RGBAIMAGESETWIDTH, size, 0);
		SendMessageW(editor, SCI_RGBAIMAGESETHEIGHT, size, 0);
		for (int action = 0; action < 2; ++action) {
			std::vector<unsigned char> rgba(size * size * 4);
			for (int y = 0; y < size; ++y) {
				for (int x = 0; x < size; ++x) {
					const int col = side == 2 ? 13 - 14 * x / size : 14 * x / size, row = 14 * y / size;
					const bool wand = (col + row >= 11 && col + row <= 13 && col > 0 && col <= 7 && row < 12) ||
						(col == 9 && row > 0 && row < 6) || (row == 3 && col >= 7 && col <= 11) ||
						(col == 11 && row >= 7 && row <= 9) || (row == 8 && col >= 10 && col <= 12);
					const bool ink = action == 0 ? (side == 1 ? wand :
						(col >= 4 && col <= 9 && abs(6 - row) == 9 - col)) :
						(col >= 3 && col <= 10 && (col == row || col + row == 13));
					if (!ink) continue;
					const auto offset = (y * size + x) * 4;
					rgba[offset] = GetRValue(color);
					rgba[offset + 1] = GetGValue(color);
					rgba[offset + 2] = GetBValue(color);
					rgba[offset + 3] = 255;
				}
			}
			SendMessageW(editor, SCI_MARKERDEFINE, action + 1, SC_MARK_RGBAIMAGE);
			SendMessageW(editor, SCI_MARKERDEFINERGBAIMAGE, action + 1, reinterpret_cast<LPARAM>(rgba.data()));
		}
	}

	// Scintilla owns the text undo stack. Remember only the boundaries an
	// edit intersected. Ranges after the edit move by its byte length.
	struct MergeHistory
	{
		struct Edit {
			size_t first;
			std::vector<MergeRegion::Span> touched;
		};
		std::vector<MergeRegion>& changes;
		std::vector<Edit> edits;
		std::vector<std::pair<size_t, MergeRegion::Resolution>> decisions;
		size_t cursor = 0, applying = SIZE_MAX;

		void modified(const SCNotification& notice)
		{
			const int flags = notice.modificationType;
			if (flags & SC_MOD_CONTAINER) {
				auto& decision = decisions.at(notice.token);
				std::swap(changes[decision.first].resolution, decision.second);
				return;
			}
			if (!(flags & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) return;
			const size_t position = notice.position, length = notice.length;
			const bool insert = (flags & SC_MOD_INSERTTEXT) != 0;
			size_t suffix;
			if (flags & (SC_PERFORMED_UNDO | SC_PERFORMED_REDO)) {
				auto& edit = edits.at(flags & SC_PERFORMED_UNDO ? --cursor : cursor++);
				suffix = edit.first;
				for (auto& span : edit.touched) std::swap(span, changes[suffix++].output);
			} else {
				edits.resize(cursor++);
				Edit edit{0, {}};
				if (applying != SIZE_MAX) {
					edit.first = applying;
					auto& span = changes[applying].output;
					edit.touched.push_back(span);
					span.end = insert ? span.end + length : span.end - length;
					suffix = applying + 1;
				} else {
					while (edit.first < changes.size()) {
						const auto span = changes[edit.first].output;
						if (span.end > position || (insert && span.begin == position)) break;
						++edit.first;
					}
					suffix = edit.first;
					if (insert) {
						if (suffix < changes.size() && changes[suffix].output.begin <= position) {
							auto& span = changes[suffix++].output;
							edit.touched.push_back(span);
							span.end += length;
						}
					} else {
						auto adjust = [&](size_t offset) {
							return offset <= position ? offset : (std::max)(offset, position + length) - length;
						};
						while (suffix < changes.size() && changes[suffix].output.begin < position + length) {
							auto& span = changes[suffix++].output;
							edit.touched.push_back(span);
							span = {adjust(span.begin), adjust(span.end)};
						}
					}
				}
				edits.push_back(std::move(edit));
			}
			for (size_t i = suffix; i < changes.size(); ++i) {
				auto& span = changes[i].output;
				span.begin = insert ? span.begin + length : span.begin - length;
				span.end = insert ? span.end + length : span.end - length;
			}
		}
	};

	// A draft belongs to the open Conflicts window. It never changes the
	// working file or the unmerged index entries while the user is reviewing it.
	std::optional<std::string> mergeDialog(HWND owner, const Keymap& keymap, const MergeFile& file,
		const std::wstring& leftTitle, const std::wstring& rightTitle, MergeDraft* draft,
		const std::function<bool(HWND)>& cancelPatch, bool direct)
	{
		const auto& left = file.bytes(0);
		const auto& right = file.bytes(2);
		const bool resume = draft && draft->started && file.text;
		const bool keepDraft = draft && !direct;
		std::vector<MergeRegion> blocks;
		if (resume) blocks = draft->blocks;
		else if (file.text) blocks = runOperation<std::vector<MergeRegion>>(owner, L"Compare Merge Versions",
			[left, base = file.base, right](const std::atomic_bool& stop) {
				const DiffText inputs[]{DiffText(left), DiffText(base), DiffText(right)};
				return planMerge(inputs, stop);
			});
		const auto& initial = resume ? draft->text : file.base;
		const std::wstring centerTitle = file.text ? L"Result" : L"Base";
		MergeHistory history{blocks};
		Modal dialog;
		GitCodeEditor code[3];
		HWND panes[3]{};
		EditorScroll vertical[3]{EditorScroll{true}, EditorScroll{true}, EditorScroll{true}};
		EditorScroll horizontal[3]{EditorScroll{false}, EditorScroll{false}, EditorScroll{false}};
		Button previous, next, takeLeft, takeRight, autoApply, autoLeft, autoRight, apply, cancel;
		Button compare, collapse, resolveSimple, revert, settings, details[2];
		std::wstring findText;
		DiffFolds folds;
		Hint hint;
		Menu menu;
		RECT captions[3]{}, countRect{}, dividers[2]{};
		size_t conflicts = 0;
		size_t visible[3]{};
		bool scrolling = false, syncScroll = true, words = true, foldPending = false;
		RECT automaticLabel{};
		std::optional<std::string> result;
		size_t current = 0, remaining = 0;
		if (resume && !draft->resolved()) {
			while (current < blocks.size() && blocks[current].resolution.mask == 3) ++current;
		}
		bool dirty = true;
		auto send = [&](int side, UINT msg, WPARAM w = 0, LPARAM l = 0) {
			return SendMessageW(panes[side], msg, w, l);
		};
		auto lines = [&](const MergeRegion& block, int side) {
			auto span = block.lines[side];
			if (side == 1) {
				const auto bytes = block.output;
				span.begin = send(1, SCI_LINEFROMPOSITION, bytes.begin);
				span.end = bytes.begin == bytes.end ? span.begin : send(1, SCI_LINEFROMPOSITION, bytes.end - 1) + 1;
			}
			const auto last = static_cast<size_t>(send(side, SCI_GETLINECOUNT) - 1);
			span.begin = (std::min)(span.begin, last);
			return span;
		};
		auto original = [&](const MergeRegion& block) {
			const auto bytes = block.output;
			if (bytes.end - bytes.begin != block.versions[1].size()) return false;
			std::string value(bytes.end - bytes.begin + 1, '\0');
			Sci_TextRange range{{static_cast<Sci_PositionCR>(bytes.begin), static_cast<Sci_PositionCR>(bytes.end)}, value.data()};
			send(1, SCI_GETTEXTRANGE, 0, reinterpret_cast<LPARAM>(&range));
			value.pop_back();
			return value == block.versions[1];
		};
		auto pending = [](const MergeRegion& block, int side) {
			if (side == 1) return block.resolution.mask != 3;
			return block.changed[side / 2] && !(block.resolution.mask & (1 << (side / 2)));
		};
		auto foldContext = [&] {
			folds.reset();
			if (!collapse.checked || blocks.empty()) return;
			size_t prior[3]{};
			for (size_t i = 0; i <= blocks.size(); ++i) {
				MergeRegion::Span range[3]{};
				size_t common = SIZE_MAX;
				for (int side = 0; side < 3; ++side) {
					size_t end = static_cast<size_t>(send(side, SCI_GETLINECOUNT));
					range[side] = i < blocks.size() ? lines(blocks[i], side) : MergeRegion::Span{end, end};
					const auto next = range[side].begin;
					common = (std::min)(common, next > prior[side] ? next - prior[side] : 0);
				}
				const size_t lead = i == 0 ? 1 : 3;
				if (common > lead + 3) for (int side = 0; side < 3; ++side)
					folds.hide(panes[side], side, prior[side] + lead, prior[side] + common - 3);
				for (int side = 0; side < 3; ++side) prior[side] = range[side].end;
			}
		};
		auto update = [&] {
			if (!dirty) return;
			dirty = false;
			remaining = conflicts = 0;
			bool automatic[2]{}, simple = false, resolved = false;
			for (int side = 0; side < 3; ++side) {
				for (int marker = 1; marker <= 4; ++marker) send(side, SCI_MARKERDELETEALL, marker);
				send(side, SCI_SETINDICATORCURRENT, 8);
				send(side, SCI_INDICATORCLEARRANGE, 0, send(side, SCI_GETLENGTH));
			}
			for (const auto& block : blocks) {
				if (!pending(block, 1)) { resolved = true; continue; }
				if (block.simple && !block.resolution.mask && original(block)) simple = true;
				++remaining;
				if (block.conflict) ++conflicts;
				if (!block.conflict && original(block)) {
					for (int side : {0, 1}) if (block.changed[side]) automatic[side] = true;
				}
				for (int side = 0; side < 3; ++side) {
					if (!pending(block, side)) continue;
					const auto span = lines(block, side);
					for (auto line = span.begin; line < span.end; ++line)
						send(side, SCI_MARKERADD, line, block.conflict ? 4 : 3);
					if (words && !block.words[side].empty() && (side != 1 || original(block))) {
						const auto start = side == 1 ? block.output.begin : static_cast<size_t>(send(side, SCI_POSITIONFROMLINE, span.begin));
						for (const auto& piece : block.words[side]) send(side, SCI_INDICATORFILLRANGE, start + piece.start, piece.end - piece.start);
					}
					if (side != 1 || (block.simple && !block.resolution.mask && original(block)))
						send(side, SCI_MARKERADD, span.begin, 1);
					if (side != 1) send(side, SCI_MARKERADD, span.begin, 2);
				}
			}
			EnableWindow(resolveSimple.window(), simple);
			EnableWindow(revert.window(), resolved);
			EnableWindow(previous.window(), remaining != 0);
			EnableWindow(next.window(), remaining != 0);
			EnableWindow(autoApply.window(), automatic[0] || automatic[1]);
			EnableWindow(autoLeft.window(), automatic[0]);
			EnableWindow(autoRight.window(), automatic[1]);
			InvalidateRect(dialog.window, &countRect, FALSE);
			for (const auto& divider : dividers) InvalidateRect(dialog.window, &divider, FALSE);
		};
		auto synchronize = [&](int source) {
			const auto top = static_cast<size_t>(send(source, SCI_DOCLINEFROMVISIBLE, send(source, SCI_GETFIRSTVISIBLELINE)));
			if (!syncScroll || scrolling || visible[source] == top) return;
			scrolling = true;
			visible[source] = top;
			for (int target = 0; target < 3; ++target) {
				if (source == target) continue;
				size_t from = 0, to = 0;
				for (const auto& block : blocks) {
					const auto a = lines(block, source);
					if (a.begin > top) break;
					const auto b = lines(block, target);
					if (a.end > top) {
						from = top;
						to = b.begin + (std::min)(top - a.begin, b.end - b.begin);
						break;
					}
					from = a.end;
					to = b.end;
				}
				const auto mapped = (std::min)(to + top - from, static_cast<size_t>(send(target, SCI_GETLINECOUNT) - 1));
				send(target, SCI_SETFIRSTVISIBLELINE, send(target, SCI_VISIBLEFROMDOCLINE, mapped));
				visible[target] = send(target, SCI_DOCLINEFROMVISIBLE, send(target, SCI_GETFIRSTVISIBLELINE));
			}
			scrolling = false;
		};
		auto reveal = [&] {
			if (current >= blocks.size()) return;
			scrolling = true;
			for (int side = 0; side < 3; ++side) {
				const auto line = lines(blocks[current], side).begin;
				send(side, SCI_GOTOLINE, line);
				const auto padding = static_cast<size_t>(send(side, SCI_LINESONSCREEN) / 3);
				const auto shown = static_cast<size_t>(send(side, SCI_VISIBLEFROMDOCLINE, line));
				send(side, SCI_SETFIRSTVISIBLELINE, shown > padding ? shown - padding : 0);
				visible[side] = send(side, SCI_DOCLINEFROMVISIBLE, send(side, SCI_GETFIRSTVISIBLELINE));
			}
			scrolling = false;
		};
		auto step = [&](bool forward) {
			for (size_t i = 0; i < blocks.size(); ++i) {
				current = (current + (forward ? 1 : blocks.size() - 1)) % blocks.size();
				if (pending(blocks[current], 1)) { reveal(); break; }
			}
		};
		auto choose = [&](size_t index, int side, bool ignore, bool both, bool reset = false) {
			auto& block = blocks[index];
			if (!reset && !pending(block, side)) return;
			const bool simple = side == 1 && !ignore && !reset;
			if (simple && (!block.simple || block.resolution.mask || !original(block))) return;
			const auto span = block.output;
			const bool append = !reset && !ignore && block.resolution.append;
			std::string value;
			if (!ignore) {
				value = simple ? *block.simple : block.versions[side];
				if (append && span.end > span.begin && !value.empty()) {
					const auto last = send(1, SCI_GETCHARAT, span.end - 1);
					if (last != '\n' && last != '\r') {
						const auto mode = send(1, SCI_GETEOLMODE);
						value.insert(0, mode == SC_EOL_LF ? "\n" : mode == SC_EOL_CR ? "\r" : "\r\n");
					}
				}
			}
			history.decisions.emplace_back(index, block.resolution);
			send(1, SCI_BEGINUNDOACTION);
			send(1, SCI_ADDUNDOACTION, history.decisions.size() - 1);
			if (reset) block.resolution = {};
			else if (both || side == 1 || !block.conflict || (!ignore && block.versions[2 - side].empty()))
				block.resolution.mask = 3;
			else block.resolution.mask |= 1 << (side / 2);
			if (!ignore) {
				block.resolution.append = !reset && block.resolution.mask != 3;
				history.applying = index;
				send(1, SCI_SETTARGETRANGE, append ? span.end : span.begin, span.end);
				send(1, SCI_REPLACETARGET, value.size(), reinterpret_cast<LPARAM>(value.c_str()));
				history.applying = SIZE_MAX;
			}
			send(1, SCI_ENDUNDOACTION);
			dirty = true;
		};
		auto applyAutomatic = [&](int source) {
			send(1, SCI_BEGINUNDOACTION);
			for (size_t i = blocks.size(); i-- > 0;) {
				const auto& block = blocks[i];
				if (block.conflict || !pending(block, source) || !original(block)) continue;
				choose(i, source == 1 ? (block.changed[0] ? 0 : 2) : source, false, true);
			}
			send(1, SCI_ENDUNDOACTION);
			update();
		};
		auto applySimple = [&] {
			send(1, SCI_BEGINUNDOACTION);
			for (size_t i = blocks.size(); i-- > 0;) if (blocks[i].simple) choose(i, 1, false, true);
			send(1, SCI_ENDUNDOACTION);
			update();
		};
		auto resetResolved = [&] {
			if (!confirm(dialog.window, L"Revert Conflict Resolution",
				L"Revert all resolved changes in this file to their base version?", L"Revert")) return;
			send(1, SCI_BEGINUNDOACTION);
			for (size_t i = blocks.size(); i-- > 0;)
				if (blocks[i].resolution.mask == 3) choose(i, 1, false, true, true);
			send(1, SCI_ENDUNDOACTION);
			update();
		};
		auto changed = [&] {
			if (send(1, SCI_GETMODIFY)) return true;
			for (size_t i = 0; i < blocks.size(); ++i) {
				const auto previousDecision = resume ? draft->blocks[i].resolution : MergeRegion::Resolution{};
				if (blocks[i].resolution.mask != previousDecision.mask ||
					blocks[i].resolution.append != previousDecision.append) return true;
			}
			return false;
		};
		auto preserve = [&](bool applied) {
			if (!draft || !file.text) return;
			if (applied) for (auto& block : blocks) block.resolution.mask = 3;
			if (changed()) {
				draft->edited = true;
				draft->accepted = -1;
			}
			draft->text = editorBytes(panes[1]);
			draft->blocks = std::move(blocks);
			draft->started = true;
			draft->reviewed = applied;
		};
		auto close = [&] {
			if (keepDraft) {
				preserve(false);
				dialog.finish(false);
				return;
			}
			if (cancelPatch) {
				if (!cancelPatch(dialog.window)) return;
			} else if (changed() && !confirm(dialog.window, L"Cancel Merge",
				L"Discard the edited merge result?", L"Discard")) return;
			dialog.finish(false);
		};
		auto acceptSide = [&](int side) {
			const bool remove = !file.present(side);
			if ((remove || changed() || (draft && draft->edited)) && !confirm(dialog.window, side ? L"Accept Right" : L"Accept Left",
				remove ? L"This side deleted the file. Accept the deletion?" :
				L"Discard the edited result and accept the entire file from this side?", remove ? L"Delete" : L"Accept")) return;
			result = draft ? (side ? right : left) : file.output(side ? right : left, side);
			if (draft) {
				draft->blocks = std::move(blocks);
				draft->accept(file, side);
				draft->reviewed = true;
			}
			dialog.finish(true);
		};
		dialog.accept = [&] {
			if (!file.text) return;
			update();
			if (remaining && !confirm(dialog.window, L"Apply Merge Result",
				L"The result still contains unresolved changes. Apply it anyway?", L"Apply")) return;
			preserve(true);
			result = draft ? draft->text : file.output(editorBytes(panes[1]), -1);
			dialog.finish(true);
		};
		auto atLine = [&](int pane, size_t line, int side, bool margin, bool includeResolved = false) {
			for (size_t i = 0; i < blocks.size(); ++i) {
				if (!includeResolved && !pending(blocks[i], side)) continue;
				const auto span = lines(blocks[i], pane);
				if (line == span.begin || (!margin && span.begin < line && line < span.end)) return i;
			}
			return blocks.size();
		};
		auto comparePair = [&](int a, int b) {
			const auto label = [&](int index) -> std::wstring {
				if (index == 3) return L"Base";
				return index == 1 ? centerTitle : index == 0 ? leftTitle : rightTitle;
			};
			const auto bytes = [&](int index) {
				return index == 1 ? editorBytes(panes[1]) : file.bytes(index == 3 ? 1 : index);
			};
			DiffRequest request;
			request.left = {L"", file.path, label(a)};
			request.right = {L"", file.path, label(b)};
			viewPatch(dialog.window, panes[1], L"Compare Contents: " + file.path, {{request}}, DiffContent{bytes(a), bytes(b)});
		};
		auto compareMenu = [&] {
			std::vector<Menu::Item> items;
			if (file.text) {
				items.push_back({L"Left and Result", true, [&] { comparePair(0, 1); }});
				items.push_back({L"Right and Result", true, [&] { comparePair(2, 1); }});
			}
			items.push_back({L"Left and Right", true, [&] { comparePair(0, 2); }});
			items.push_back({L"Base and Left", true, [&] { comparePair(3, 0); }, GitCommand::CompareBaseLeft});
			if (file.text) items.push_back({L"Base and Result", true, [&] { comparePair(3, 1); }, GitCommand::CompareBaseResult});
			items.push_back({L"Base and Right", true, [&] { comparePair(3, 2); }, GitCommand::CompareBaseRight});
			menu.open(below(compare.window()), compare.window(), std::move(items), dialog.font);
		};
		dialog.shortcut = [&](HWND target, UINT, WPARAM key, LPARAM param) {
			if (!panes[1]) return false;
			if (key == VK_CONTROL || key == VK_MENU || key == VK_SHIFT) return false;
			bool handled = false;
			const auto action = keymap.action(KeyStroke::current(key), {GitCommand::NextDifference, GitCommand::PreviousDifference,
				GitCommand::ApplyLeft, GitCommand::ApplyRight, GitCommand::IgnoreLeft, GitCommand::IgnoreRight,
				GitCommand::ResolveBlock, GitCommand::SwitchPane, GitCommand::Find, GitCommand::ResolveSimple,
				GitCommand::CompareBaseLeft, GitCommand::CompareBaseRight, GitCommand::CompareBaseResult}, (param & (1LL << 30)) != 0, handled);
			if (action == GitCommand::None) return handled;
			const int pane = target == panes[0] ? 0 : target == panes[2] ? 2 : 1;
			if (action == GitCommand::Find) return findInDiff(dialog.window, panes[pane], findText);
			if (action == GitCommand::CompareBaseLeft) comparePair(3, 0);
			else if (action == GitCommand::CompareBaseRight) comparePair(3, 2);
			else if (action == GitCommand::CompareBaseResult && file.text) comparePair(3, 1);
			else if (action == GitCommand::ResolveSimple && file.text) applySimple();
			else if (action == GitCommand::NextDifference || action == GitCommand::PreviousDifference) step(action == GitCommand::NextDifference);
			else if (action == GitCommand::SwitchPane) focus(panes[(pane + 1) % 3]);
			else {
				const int side = action == GitCommand::ResolveBlock ? 1 :
					(action == GitCommand::ApplyLeft || action == GitCommand::IgnoreLeft ? 0 : 2);
				const auto line = send(pane, SCI_LINEFROMPOSITION, send(pane, SCI_GETCURRENTPOS));
				const auto index = atLine(pane, line, side, false);
				if (index < blocks.size()) {
					current = index;
					choose(index, side, action == GitCommand::IgnoreLeft || action == GitCommand::IgnoreRight, false);
					update();
				}
			}
			return true;
		};
		dialog.init = [&] {
			const std::wstring titles[]{leftTitle, centerTitle, rightTitle};
			const std::string* inputs[]{&left, &initial, &right};
			const auto path = file.text ? file.path : std::wstring{};
			std::string summaries[3];
			if (!file.text) for (int side = 0; side < 3; ++side) {
				const auto& bytes = file.bytes(side);
				if (!file.present(side)) summaries[side] = side == 1 ? "No common base" : "Deleted";
				else if (bytes.find('\0') != std::string::npos || (!bytes.empty() && !MultiByteToWideChar(CP_UTF8,
					MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0)))
					summaries[side] = "Binary file  " + std::to_string(bytes.size()) + " bytes";
				else continue;
				inputs[side] = &summaries[side];
			}
			for (int i = 0; i < 3; ++i) {
				panes[i] = code[i].create(dialog.window, dialog.instance, 20 + i, titles[i].c_str());
				const auto technology = send(i, SCI_GETTECHNOLOGY);
				if (technology == SC_TECHNOLOGY_DIRECTWRITE || technology == SC_TECHNOLOGY_DIRECTWRITERETAIN)
					send(i, SCI_SETTECHNOLOGY, SC_TECHNOLOGY_DIRECTWRITEDC);
				dialog.bindInput(panes[i], false);
				send(i, SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(inputs[i]->c_str()));
				code[i].language(path);
				const auto eol = inputs[i]->find_first_of("\r\n");
				if (eol != std::string::npos) send(i, SCI_SETEOLMODE, (*inputs[i])[eol] == '\n' ?
					SC_EOL_LF : inputs[i]->compare(eol, 2, "\r\n") == 0 ? SC_EOL_CRLF : SC_EOL_CR);
				send(i, SCI_SETMARGINTYPEN, 0, SC_MARGIN_NUMBER);
				send(i, SCI_SETMARGINWIDTHN, 0, pixels(39));
				defineMergeIcons(panes[i], i);
				for (int margin : {1, 2}) {
					send(i, SCI_SETMARGINTYPEN, margin, SC_MARGIN_SYMBOL);
					send(i, SCI_SETMARGINMASKN, margin, WPARAM{1} << margin);
					send(i, SCI_SETMARGINWIDTHN, margin, i == 1 && margin == 2 ? 0 : pixels(17));
					send(i, SCI_SETMARGINSENSITIVEN, margin, TRUE);
				}
				for (int marker : {3, 4}) {
					send(i, SCI_MARKERDEFINE, marker, SC_MARK_BACKGROUND);
					send(i, SCI_MARKERSETBACK, marker, Appearance::blend(Appearance::background(),
						Appearance::changeColor(marker == 4 ? L'D' : L'M'), 27));
				}
				send(i, SCI_INDICSETSTYLE, 8, INDIC_STRAIGHTBOX);
				send(i, SCI_INDICSETFORE, 8, Appearance::changeColor(L'M'));
				send(i, SCI_INDICSETUNDER, 8, TRUE);
				send(i, SCI_INDICSETALPHA, 8, 103);
				send(i, SCI_INDICSETOUTLINEALPHA, 8, 0);
				send(i, SCI_SETREADONLY, i != 1 || !file.text);
				send(i, SCI_EMPTYUNDOBUFFER);
				send(i, SCI_SETSAVEPOINT);
				send(i, SCI_SETMODEVENTMASK, i == 1 ? SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT | SC_MOD_CONTAINER : 0);
				vertical[i].create(dialog.window, dialog.instance, panes[i]);
				horizontal[i].create(dialog.window, dialog.instance, panes[i]);
			}
			hint.create(dialog.window, dialog.instance);
			auto tool = [&](Button& button, int id, const wchar_t* name, Caption content, std::function<void()> action) {
				button.create(dialog.window, dialog.instance, id, name, std::move(content));
				button.font(dialog.font);
				button.action = std::move(action);
				button.hover = [&, name, control = button.window()](bool show) {
					if (show) hint.show(control, name, dialog.font);
					else hint.hide();
				};
			};
			tool(compare, 38, L"Compare Contents", Icon::Diff, compareMenu);
			tool(collapse, 39, L"Collapse Unchanged Fragments", Icon::Fold, [&] {
				collapse.checked = !collapse.checked;
				collapse.repaint();
				foldContext();
			});
			tool(resolveSimple, 40, L"Resolve All Simple Conflicts", Icon::Resolve, applySimple);
			tool(revert, 41, L"Revert Conflict Resolution", Icon::Rollback, resetResolved);
			tool(previous, 30, L"Previous Difference", Icon::ArrowUp, [&] { step(false); });
			tool(next, 31, L"Next Difference", Icon::ArrowDown, [&] { step(true); });
			tool(autoLeft, 36, L"Apply Non-Conflicting Changes from the Left", Caption(Icon::ApplyLeft, L"Left"), [&] { applyAutomatic(0); });
			tool(autoApply, 35, L"Apply All Non-Conflicting Changes", Caption(Icon::ApplyBoth, L"All"), [&] { applyAutomatic(1); });
			tool(autoRight, 37, L"Apply Non-Conflicting Changes from the Right", Caption(Icon::ApplyRight, L"Right"), [&] { applyAutomatic(2); });
			tool(settings, 42, L"Diff Settings", Icon::Settings, [&] {
				auto control = GetFocus();
				if (control != panes[0] && control != panes[2]) control = panes[1];
				chooseDiffSettings(menu, settings, dialog.font, words, true, syncScroll,
					[&](bool value) { words = value; dirty = true; update(); },
					[&, control] { findInDiff(dialog.window, control, findText); });
			});
			dialog.button(takeLeft, 32, L"Accept Left", [&] { acceptSide(0); });
			dialog.button(takeRight, 33, L"Accept Right", [&] { acceptSide(2); });
			dialog.button(apply, IDOK, L"Apply Changes", dialog.accept);
			apply.primary = true;
			takeLeft.framed = takeRight.framed = cancel.framed = true;
			dialog.button(cancel, IDCANCEL, keepDraft && file.text ? L"Save and Close" : cancelPatch ? L"Abort" : L"Cancel", close);
			if (!file.text) for (auto* button : {&apply, &previous, &next, &autoLeft, &autoApply, &autoRight, &collapse, &resolveSimple, &revert, &settings})
				ShowWindow(button->window(), SW_HIDE);
			for (int side : {0, 1}) if (!file.history[side].revision.empty()) {
				dialog.button(details[side], 43 + side, L"Show Details", [&, side] {
					showMergeHistory(dialog.window, panes[1], side == 0 ? leftTitle : rightTitle, keymap, file, side);
				});
				details[side].link = true;
			}
			menu.keymap = &keymap;
			menu.create(dialog.window, dialog.instance);
			update();
		};
		bool initialLayout = true;
		dialog.layout = [&] {
			if (!panes[1]) return;
			RECT rect{}; GetClientRect(dialog.window, &rect);
			const int gap = pixels(18), column = (rect.right - pixels(10) - gap * 2) / 3, height = rect.bottom - pixels(105);
			for (int side = 0; side < 3; ++side) {
				const int x = pixels(5) + side * (column + gap);
				if (side < 2) dividers[side] = {x + column - pixels(11), pixels(54), x + column + gap, pixels(54) + height};
				captions[side] = {x, pixels(31), x + column, pixels(53)};
				if (side != 1 && details[side / 2].window()) {
					captions[side].right -= pixels(101);
					place(details[side / 2].window(), captions[side].right + pixels(4), pixels(31), pixels(96), pixels(22));
				}
				place(panes[side], x, pixels(54), column - pixels(11), height);
				place(vertical[side].window(), x + column - pixels(11), pixels(54), pixels(11), height);
				place(horizontal[side].window(), x, pixels(54) + height, column - pixels(11), pixels(11));
			}
			if (initialLayout) {
				initialLayout = false;
				reveal();
			}
			int x = pixels(5);
			for (auto* button : {&previous, &next, &compare, &collapse, &autoLeft, &autoApply, &autoRight, &resolveSimple, &revert, &settings}) {
				if (!file.text && button != &compare) continue;
				if (button == &autoLeft) {
					automaticLabel = {};
					if (rect.right >= pixels(760)) {
						automaticLabel = {x + pixels(7), pixels(3), x + pixels(206), pixels(28)};
						x = automaticLabel.right;
					}
				}
				const int width = pixels(button == &autoApply || button == &autoLeft || button == &autoRight ? 61 : 25);
				place(button->window(), x, pixels(3), width, pixels(25));
				x += width + pixels(3);
			}
			countRect = {x + pixels(8), pixels(3), rect.right - pixels(9), pixels(28)};
			place(takeLeft.window(), pixels(7), rect.bottom - pixels(35), pixels(102), pixels(26));
			place(takeRight.window(), pixels(116), rect.bottom - pixels(35), pixels(102), pixels(26));
			const int cancelWidth = pixels(keepDraft && file.text ? 125 : 85);
			if (file.text) place(apply.window(), rect.right - pixels(134), rect.bottom - pixels(35), pixels(127), pixels(26));
			place(cancel.window(), rect.right - pixels(file.text ? 141 : 7) - cancelWidth, rect.bottom - pixels(35), cancelWidth, pixels(26));
		};
		dialog.paint = [&](HDC dc) {
			if (!panes[1]) return;
			diffTitle(dc, captions[0], leftTitle, true);
			diffTitle(dc, captions[1], file.text ? centerTitle + L"    " + file.path : centerTitle, !file.text);
			diffTitle(dc, captions[2], rightTitle, true);
			if (!file.text) {
				Appearance::label(dc, countRect, file.hasOurs && file.hasTheirs ? L"Binary conflict" : L"Deletion conflict", Appearance::muted());
				return;
			}
			if (automaticLabel.right) Appearance::label(dc, automaticLabel, L"Apply non-conflicting changes", Appearance::text());
			const auto counts = std::to_wstring(remaining - conflicts) +
				(remaining - conflicts == 1 ? L" change, " : L" changes, ") + std::to_wstring(conflicts) +
				(conflicts == 1 ? L" conflict" : L" conflicts");
			SetTextColor(dc, Appearance::text());
			SetBkMode(dc, TRANSPARENT);
			if (countRect.right > countRect.left)
				DrawTextW(dc, counts.c_str(), static_cast<int>(counts.size()), &countRect,
					DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
			for (int i = 0; i < 2; ++i) {
				const auto& divider = dividers[i];
				const int saved = SaveDC(dc);
				IntersectClipRect(dc, divider.left, divider.top, divider.right, divider.bottom);
				for (const auto& block : blocks) {
					if (!pending(block, i * 2)) continue;
					const auto a = lines(block, i), b = lines(block, i + 1);
					const auto y = [&](int pane, size_t line) { return divider.top + editorLineY(panes[pane], line); };
					const auto first = y(i, a.begin), last = y(i, a.end);
					const auto otherFirst = y(i + 1, b.begin), otherLast = y(i + 1, b.end);
					if ((std::max)(last, otherLast) < divider.top || (std::min)(first, otherFirst) > divider.bottom) continue;
					changeBand(dc, divider.left, divider.right, first, last, otherFirst, otherLast,
						Appearance::blend(Appearance::background(), Appearance::changeColor(block.conflict ? L'D' : L'M'), 27));
				}
				RestoreDC(dc, saved);
			}
		};
		dialog.event = [&](UINT msg, WPARAM wParam, LPARAM lParam) {
			if (msg == WM_DESTROY) {
				std::fill(std::begin(panes), std::end(panes), nullptr);
				folds.reset();
				for (auto& editor : code) editor.destroy();
				return false;
			}
			if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wParam) == IDCANCEL)) { close(); return true; }
			if (msg == WM_NOTIFY) {
				const auto& notice = *reinterpret_cast<SCNotification*>(lParam);
				const auto sender = notice.nmhdr.hwndFrom;
				if (!sender || std::find(std::begin(panes), std::end(panes), sender) == std::end(panes)) return false;
				if (sender == panes[1] && notice.nmhdr.code == SCN_MODIFIED) {
					history.modified(notice);
					if (collapse.checked && (notice.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) foldPending = true;
					dirty = true;
				}
				if (notice.nmhdr.code == SCN_MARGINCLICK && (notice.margin == 1 || notice.margin == 2)) {
					const int side = sender == panes[0] ? 0 : sender == panes[2] ? 2 : 1;
					const auto line = send(side, SCI_LINEFROMPOSITION, notice.position);
					const auto index = atLine(side, line, side, true);
					if (index < blocks.size()) {
						current = index;
						choose(index, side, notice.margin == 2, (notice.modifiers & SCMOD_CTRL) != 0);
						update();
					}
					return true;
				}
				if (notice.nmhdr.code == SCN_UPDATEUI) {
					if (foldPending) { foldPending = false; foldContext(); }
					if (notice.updated & SC_UPDATE_V_SCROLL) {
						synchronize(sender == panes[0] ? 0 : sender == panes[2] ? 2 : 1);
						for (const auto& divider : dividers) InvalidateRect(dialog.window, &divider, FALSE);
					}
					for (auto& bar : vertical) bar.repaint();
					for (auto& bar : horizontal) bar.repaint();
					update();
				}
			}
			if (msg == WM_CONTEXTMENU) {
				const auto control = reinterpret_cast<HWND>(wParam);
				if (!control || std::find(std::begin(panes), std::end(panes), control) == std::end(panes)) return false;
				const auto point = editorMenuPoint(control, lParam);
				auto items = editorMenuItems(control);
				if (control == panes[1]) {
					auto client = point;
					ScreenToClient(control, &client);
					const auto pos = lParam == -1 ? send(1, SCI_GETCURRENTPOS) : send(1, SCI_POSITIONFROMPOINT, client.x, client.y);
					const auto index = atLine(1, send(1, SCI_LINEFROMPOSITION, pos), 1, false, true);
					if (index < blocks.size()) {
						const auto& block = blocks[index];
						if (block.resolution.mask || !original(block))
							items.insert(items.begin(), {L"Revert", true, [&, index] { choose(index, 1, false, true, true); update(); }});
						if (pending(block, 1)) {
							items.insert(items.begin(), {L"Mark as Resolved", true, [&, index] { choose(index, 1, true, true); update(); }});
							for (int side : {2, 0}) if (pending(block, side))
								items.insert(items.begin(), {side ? L"Resolve using Right" : L"Resolve using Left", true,
									[&, index, side] { choose(index, side, false, true); update(); }});
						}
					}
				}
				menu.open(point, control, std::move(items), dialog.font);
				return true;
			}
			return false;
		};
		dialog.run(owner, L"Merge: " + file.path, 1160, 720);
		return result;
	}


	namespace
	{
		struct Conflict {
			MergeFile file;
			MergeDraft draft;

			void reset()
			{
				auto blocks = std::move(draft.blocks);
				draft = {};
				if (!file.text) return;
				const DiffText base(file.base);
				for (auto& block : blocks) {
					const auto& source = block.lines[1];
					block.output = {base.lines[source.begin], base.lines[source.end]};
					block.resolution = {};
				}
				draft.blocks = std::move(blocks);
				draft.text = file.base;
				draft.started = !draft.blocks.empty();
			}

			MergeWrite result() const
			{
				const bool present = draft.accepted < 0 || file.present(draft.accepted);
				return {file.indexEntries, {file.disk, {file.path, present, file.output(draft.text, draft.accepted)}}};
			}
			bool available() const { return file.regular && (file.hasOurs || file.hasTheirs); }

			std::wstring progress() const {
				if (!file.text) return file.hasOurs && file.hasTheirs ? L"Binary" : L"";
				const auto count = std::count_if(draft.blocks.begin(), draft.blocks.end(),
					[](const MergeRegion& block) { return block.resolution.mask == 3; });
				return std::to_wstring(count) + L"/" + std::to_wstring(draft.blocks.size());
			}
		};

		std::vector<Conflict> prepareConflicts(const Snapshot& source, const std::vector<std::wstring>& paths,
			bool plan, const std::atomic_bool& stop)
		{
			auto inputs = readConflicts(source, paths, stop);
			std::vector<Conflict> result;
			result.reserve(inputs.size());
			for (auto& input : inputs) {
				MergeDraft draft;
				if (plan && input.text) {
					const DiffText versions[]{DiffText(input.bytes(0)), DiffText(input.base), DiffText(input.bytes(2))};
					draft.blocks = planMerge(versions, stop);
					draft.text = input.base;
					draft.started = !draft.blocks.empty();
				}
				result.push_back({std::move(input), std::move(draft)});
			}
			return result;
		}
	}

	bool resolveFiles(HWND owner, const Keymap& keymap, const Snapshot& source,
		const std::vector<std::wstring>& paths, ConflictAction action,
		const std::function<void(const std::vector<std::wstring>&)>& checkSaved)
	{
		if (paths.empty()) return false;
		const bool direct = action != ConflictAction::List;
		const bool whole = action == ConflictAction::Yours || action == ConflictAction::Theirs;
		if (direct) checkSaved(paths);
		auto files = runOperation<std::vector<Conflict>>(owner, L"Read Conflicts",
			[source, paths, whole](const std::atomic_bool& stop) { return prepareConflicts(source, paths, !whole, stop); });
		const bool rebase = source.operation == Operation::Rebase;
		const std::wstring left = rebase ? L"Yours (rebased commit)" :
			source.branch.empty() || source.branch == L"(detached)" ? L"Yours (current branch)" : L"Yours (" + source.branch + L")";
		const std::wstring right = rebase ? L"Theirs (rebased onto)" : source.mergeName.empty() ?
			L"Theirs (incoming)" : L"Theirs (" + source.mergeName + L")";
		auto install = [&](HWND parent) {
			std::vector<std::wstring> selected;
			std::vector<MergeWrite> edits;
			for (const auto& item : files) if (item.draft.resolved()) {
				selected.push_back(item.file.path);
				edits.push_back(item.result());
			}
			if (edits.empty()) return;
			checkSaved(selected);
			runOperation<bool>(parent, L"Save Merge Results",
				[source, edits = std::move(edits)](const std::atomic_bool& stop) mutable {
					saveMerges(source, std::move(edits), stop);
					return true;
				});
		};
		auto acceptSide = [&](HWND parent, const std::vector<int>& selected, int side) {
			std::wstring warning;
			for (int index : selected) {
				const auto& item = files[index];
				if (!item.available()) throw std::runtime_error("Only regular files with at least one remaining version can be merged here.");
				if (!item.file.present(side)) warning += L"Delete   " + item.file.path + L"\r\n";
				else if (item.draft.edited) warning += L"Replace edited result   " + item.file.path + L"\r\n";
			}
			if (!warning.empty() && !showDetails(parent, side ? L"Accept Theirs" : L"Accept Yours",
				L"Accepting this version affects the following files.", warning, L"Accept")) return false;
			for (int index : selected) {
				auto& item = files[index];
				item.draft.accept(item.file, side);
				item.draft.reviewed = false;
			}
			return true;
		};
		if (direct) {
			if (whole) {
				std::vector<int> all;
				for (int i = 0; i < static_cast<int>(files.size()); ++i) all.push_back(i);
				if (!acceptSide(owner, all, action == ConflictAction::Yours ? 0 : 2)) return false;
			} else {
				for (auto& item : files) {
					if (!item.available()) throw std::runtime_error("Cannot merge this file type.");
					if (!mergeDialog(owner, keymap, item.file, left, right, &item.draft, {}, true)) break;
				}
			}
			install(owner);
			return false;
		}

		Modal dialog;
		Rows list;
		Button merge, automatic, finish, close, grouping;
		Menu actions;
		Tree tree;
		std::vector<CommitFile> names;
		for (const auto& item : files) names.push_back({L"M", item.file.path});
		bool grouped = false, allReviewed = false;
		std::wstring note;
		auto selection = [&] { return tree.filesUnder(list.selection(), files.size()); };
		auto refresh = [&] {
			const auto selected = selection();
			bool complete = true, canApply = false;
			for (const auto& item : files) {
				if (item.draft.resolved()) continue;
				complete = false;
				if (item.file.text) for (const auto& block : item.draft.blocks)
					if (!block.resolution.mask && (!block.conflict || block.simple)) { canApply = true; break; }
			}
			const bool review = !selected.empty() && std::all_of(selected.begin(), selected.end(),
				[&](int index) { return files[index].draft.resolved(); });
			const auto label = review ? L"Review Changes" : L"Resolve Manually";
			merge.setContent(label);
			SetWindowTextW(merge.window(), label);
			EnableWindow(merge.window(), !selected.empty() && std::all_of(selected.begin(), selected.end(),
				[&](int index) { return files[index].available(); }));
			EnableWindow(automatic.window(), canApply);
			EnableWindow(finish.window(), complete);
			allReviewed = complete && std::all_of(files.begin(), files.end(),
				[](const Conflict& file) { return file.draft.reviewed; });
			ShowWindow(merge.window(), allReviewed ? SW_HIDE : SW_SHOWNA);
			finish.primary = complete;
			merge.primary = !complete;
			finish.framed = merge.framed = true;
			if (dialog.layout) dialog.layout();
			finish.repaint();
			merge.repaint();
			list.repaint();
			InvalidateRect(dialog.window, nullptr, FALSE);
		};
		auto rebuild = [&](int preferred = -1) {
			std::set<std::pair<std::wstring, std::wstring>> collapsed;
			for (const auto& node : tree.nodes) if (!node.expanded && !node.children.empty())
				collapsed.emplace(tree.nodes[node.parent].name, node.name);
			tree = {};
			std::map<std::pair<int, std::wstring>, int> dirs;
			for (bool done : {false, true}) {
				int group = 0;
				for (int i = 0; i < static_cast<int>(files.size()); ++i) {
					if (files[i].draft.resolved() != done) continue;
					if (!group) group = tree.add(0, done ? L"Resolved" : L"Unresolved", Tree::Kind::Folder);
					const auto& path = files[i].file.path;
					if (grouped) addPath(tree, dirs, group, path, Tree::Kind::File, i);
					else tree.add(group, path.substr(path.find_last_of(L'/') + 1), Tree::Kind::File, i);
				}
			}
			tree.sortFiles(false);
			for (auto& node : tree.nodes) if (collapsed.count({tree.nodes[node.parent].name, node.name})) node.expanded = false;
			tree.rebuild(list);
			int first = -1;
			for (int i = 0; i < list.size(); ++i) {
				const auto index = tree.fileAt(i);
				if (index < 0) continue;
				if (first < 0) first = i;
				if (preferred == index) { first = i; break; }
			}
			if (first >= 0) list.select(first);
			else refresh();
		};
		auto accept = [&](std::vector<int> selected, int side) {
			try {
				note.clear();
				if (selected.empty() || !acceptSide(dialog.window, selected, side)) return;
				rebuild();
			} catch (const std::exception& error) { note = fromUtf8(error.what()); refresh(); }
		};
		auto review = [&] {
			if (!IsWindowEnabled(merge.window())) return;
			auto queue = selection();
			if (queue.empty()) return;
			std::vector<bool> queued(files.size());
			for (int i : queue) queued[i] = true;
			for (bool done : {false, true}) for (int i = 0; i < static_cast<int>(files.size()); ++i) {
				const auto& item = files[i];
				if (!queued[i] && item.available() && item.draft.resolved() == done && (!done || !item.draft.reviewed))
					queue.push_back(i);
			}
			int active = queue.front();
			try {
				note.clear();
				for (int index : queue) {
					active = index;
					auto& item = files[index];
					checkSaved({item.file.path});
					if (!mergeDialog(dialog.window, keymap, item.file, left, right, &item.draft)) break;
				}
			} catch (const std::exception& error) { note = fromUtf8(error.what()); }
			rebuild(active);
		};
		auto automaticMerge = [&] {
			note.clear();
			for (auto& item : files)
				if (!item.draft.resolved() && item.file.text) item.draft.applyAutomatic();
			rebuild();
		};
		auto save = [&](bool acceptAll) {
			if (acceptAll && !IsWindowEnabled(finish.window())) return;
			const bool partial = std::any_of(files.begin(), files.end(), [](const Conflict& file) {
				return file.draft.edited && !file.draft.resolved();
			});
			if (partial && !confirm(dialog.window, L"Discard Changes?",
				L"Closing will discard edits to partially resolved files and save the completed files.", L"Discard Changes")) return;
			try {
				install(dialog.window);
				dialog.finish(acceptAll);
			} catch (const std::exception& error) {
				note = fromUtf8(error.what());
				refresh();
			}
		};
		auto toggleGrouping = [&] {
			const int index = tree.fileAt(list.cursor());
			grouped = !grouped;
			grouping.checked = grouped;
			grouping.repaint();
			rebuild(index);
		};
		auto rectForListEnd = [&] {
			RECT bounds{};
			GetClientRect(list.window(), &bounds);
			return static_cast<int>(bounds.right) - pixels(12);
		};
		auto sideStart = [&](int side) {
			RECT bounds{};
			GetClientRect(list.window(), &bounds);
			const int width = (std::min)(pixels(183), static_cast<int>(bounds.right) * 27 / 100);
			return static_cast<int>(bounds.right) - pixels(12) - width * (side ? 1 : 2);
		};
		auto draw = [&](HDC dc, int row, RECT rect, COLORREF fg, COLORREF bg) {
			const auto& node = tree.nodes[tree.rows[row].node];
			const auto muted = bg == Appearance::selection() ? fg : Appearance::muted();
			const int y = (rect.top + rect.bottom) / 2;
			if (!node.parent) {
				const TreeLayout layout(0, false, rect.left);
				chevron(dc, layout.arrow, y, node.expanded);
				const bool done = node.name == L"Resolved";
				RECT mark{layout.content, rect.top, layout.content + pixels(16), rect.bottom};
				drawIcon(dc, mark, done ? Icon::Check : Icon::Close, Appearance::changeColor(done ? L'A' : L'D'));
				rect.left = layout.content + pixels(20);
				treeLabel(dc, rect, node.name, fg, node.fileCount);
				return;
			}
			rect.right = sideStart(0) - pixels(6);
			if (node.kind != Tree::Kind::File) {
				drawTree(tree, names, dc, row, rect, fg, bg, false, true);
				return;
			}
			const auto& item = files[node.index];
			RECT name = rect;
			name.right -= pixels(64);
			drawTree(tree, names, dc, row, name, fg, bg);
			SIZE textSize{};
			GetTextExtentPoint32W(dc, node.name.c_str(), static_cast<int>(node.name.size()), &textSize);
			const int x = (std::min)(static_cast<int>(name.right), TreeLayout(tree.rows[row].depth, false, name.left).content + pixels(25) + static_cast<int>(textSize.cx));
			RECT progress{x, rect.top, rect.right, rect.bottom};
			Appearance::label(dc, progress, item.progress(), item.draft.edited ? fg : muted);
			const auto slash = item.file.path.find_last_of(L'/');
			if (!grouped && slash != std::wstring::npos) {
				progress.left += pixels(57);
				if (progress.left < progress.right) Appearance::label(dc, progress, item.file.path.substr(0, slash), muted);
			}
			for (int side : {0, 2}) {
				const auto end = side ? rectForListEnd() : sideStart(2);
				const bool show = item.available() && !item.draft.resolved() && list.selected(row);
				const bool deleted = !item.file.present(side);
				const auto state = !item.file.regular ? L"Unsupported" : deleted ? L"Deleted" : item.file.hasBase ? L"Modified" : L"Added";
				RECT label{sideStart(side) + pixels(5), rect.top, end - pixels(show ? 75 : 5), rect.bottom};
				Appearance::label(dc, label, state, fg);
				if (show) {
					RECT target{end - pixels(70), rect.top + pixels(2), end - pixels(5), rect.bottom - pixels(2)};
					Appearance::fill(dc, target, Appearance::background());
					auto previous = SetTextColor(dc, Appearance::text());
					auto mode = SetBkMode(dc, TRANSPARENT);
					DrawTextW(dc, L"Accept", -1, &target, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
					SetBkMode(dc, mode);
					SetTextColor(dc, previous);
				}
			}
		};
		auto revertSelected = [&] {
			const auto selected = selection();
			if (selected.empty() || !confirm(dialog.window, L"Revert Conflict Resolution",
				L"Discard the selected resolutions and reopen the original conflicts?", L"Revert")) return;
			for (int index : selected) files[index].reset();
			note.clear();
			rebuild(selected.front());
		};
		dialog.init = [&] {
			list.create(dialog.window, dialog.instance, 7, L"Conflicted Files", true);
			list.font(dialog.font);
			list.frame = true;
			list.drawRow = draw;
			list.onSelection = [&](int) { refresh(); };
			list.onOpen = [&](int row) {
				if (tree.fileAt(row) >= 0) review();
				else if (row >= 0 && row < list.size()) { tree.toggle(list, row); refresh(); }
			};
			list.onDisclosure = [&](int row, int x, bool keyboard) {
				const auto index = tree.fileAt(row);
				if (!keyboard && index >= 0 && !files[index].draft.resolved() && files[index].available()) {
					const auto rows = list.selection();
					if (std::find(rows.begin(), rows.end(), row) != rows.end()) for (int side : {0, 2}) {
						const auto end = side ? rectForListEnd() : sideStart(2);
						if (x >= end - pixels(70) && x < end - pixels(5)) {
							accept({index}, side);
							return true;
						}
					}
				}
				if (!tree.disclosure(list, row, x, keyboard)) return false;
				refresh();
				return true;
			};
			actions.create(dialog.window, dialog.instance);
			actions.keymap = &keymap;
			list.onMenu = [&](POINT point) {
				const auto selected = selection();
				if (selected.empty()) return;
				const auto all = [&](auto predicate) { return std::all_of(selected.begin(), selected.end(),
					[&](int i) { return predicate(files[i]); }); };
				const bool available = all([](const Conflict& c) { return c.available(); });
				const bool done = all([](const Conflict& c) { return c.draft.resolved(); });
				std::vector<Menu::Item> items{{done ? L"Review Changes" : L"Resolve Manually", available, review, GitCommand::ResolveManually}};
				if (!done) {
					items.push_back({L"Accept Yours", available, [&, selected] { accept(selected, 0); }, GitCommand::AcceptOurs});
					items.push_back({L"Accept Theirs", available, [&, selected] { accept(selected, 2); }, GitCommand::AcceptTheirs});
				}
				if (all([](const Conflict& c) { return c.draft.edited || c.draft.resolved(); }))
					items.push_back({L"Revert Conflict Resolution", true, revertSelected});
				actions.open(point, list.window(), std::move(items), dialog.font);
			};
			dialog.bindInput(list.window(), false);
			dialog.shortcut = [&](HWND target, UINT, WPARAM key, LPARAM param) {
				if (target != list.window() || key == VK_CONTROL || key == VK_MENU || key == VK_SHIFT) return false;
				bool handled = false;
				const auto id = keymap.action(KeyStroke::current(key),
					{GitCommand::GroupFiles, GitCommand::ResolveManually, GitCommand::AcceptOurs,
					 GitCommand::AcceptTheirs, GitCommand::ExpandFiles, GitCommand::CollapseFiles}, (param & (1LL << 30)) != 0, handled);
				if (id == GitCommand::GroupFiles) toggleGrouping();
				else if (id == GitCommand::ResolveManually) review();
				else if (id == GitCommand::AcceptOurs || id == GitCommand::AcceptTheirs)
					accept(selection(), id == GitCommand::AcceptOurs ? 0 : 2);
				else if (id == GitCommand::ExpandFiles || id == GitCommand::CollapseFiles) {
					for (auto& node : tree.nodes) node.expanded = id == GitCommand::ExpandFiles;
					tree.rebuild(list);
					if (list.size()) list.select(0);
				}
				return handled;
			};
			dialog.button(merge, 10, L"Resolve Manually", review);
			dialog.button(automatic, 11, L"Resolve All Simple Conflicts", automaticMerge);
			automatic.framed = true;
			grouping.create(dialog.window, dialog.instance, 12, L"Group by Directory", Icon::Group);
			grouping.font(dialog.font);
			grouping.action = toggleGrouping;
			dialog.button(finish, IDOK, L"Accept and Finish", [&] { save(true); });
			dialog.button(close, IDCANCEL, L"Close", [&] { save(false); });
			close.framed = true;
			rebuild();
		};
		dialog.accept = [&] { if (IsWindowEnabled(finish.window())) save(true); else review(); };
		dialog.event = [&](UINT message, WPARAM w, LPARAM) {
			if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(w) == IDCANCEL)) {
				save(false);
				return true;
			}
			return false;
		};
		dialog.layout = [&] {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			place(automatic.window(), pixels(12), pixels(35), pixels(215), pixels(26));
			place(grouping.window(), rect.right - pixels(42), pixels(35), pixels(28), pixels(26));
			place(list.window(), pixels(12), pixels(92), rect.right - pixels(24), rect.bottom - pixels(178));
			place(merge.window(), rect.right - pixels(165), rect.bottom - pixels(38), pixels(153), pixels(27));
			place(finish.window(), rect.right - pixels(allReviewed ? 160 : 321), rect.bottom - pixels(38), pixels(148), pixels(27));
			place(close.window(), rect.right - pixels(allReviewed ? 252 : 413), rect.bottom - pixels(38), pixels(84), pixels(27));
		};
		dialog.paint = [&](HDC dc) {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			const std::wstring summary = allReviewed ? L"All conflicts resolved and reviewed" : rebase ? L"Rebasing commits" : source.operation == Operation::Merge ?
				L"Merging " + source.mergeName + L" into " + source.branch : L"Resolve conflicts in " + source.root;
			Appearance::label(dc, {pixels(13), pixels(6), rect.right - pixels(13), pixels(30)}, summary, Appearance::text());
			Appearance::label(dc, {pixels(17) + sideStart(0), pixels(65), pixels(11) + sideStart(2), pixels(90)}, left, Appearance::muted());
			Appearance::label(dc, {pixels(17) + sideStart(2), pixels(65), rect.right - pixels(12), pixels(90)}, right, Appearance::muted());
			RECT feedback{pixels(13), rect.bottom - pixels(83), rect.right - pixels(13), rect.bottom - pixels(40)};
			SetTextColor(dc, Appearance::text());
			SetBkMode(dc, TRANSPARENT);
			DrawTextW(dc, note.c_str(), -1, &feedback, DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS);
		};
		return dialog.run(owner, L"Conflicts", 830, 500);
	}

	void viewPatch(HWND owner, HWND editor, const std::wstring& title, DiffSelection selection,
		std::optional<DiffContent> content)
	{
		if (selection.files.empty()) return;
		Modal dialog;
		Button close;
		std::shared_ptr<DocumentPage> page;
		HWND pane = nullptr;
		dialog.accept = [&] { dialog.finish(true); };
		dialog.init = [&] {
			page = makeModalGitDiffPage(std::move(selection), editor, dialog, {}, std::move(content));
			pane = page->window(editor, dialog.window, dialog.instance);
			ShowWindow(pane, SW_SHOWNA);
			dialog.button(close, IDOK, L"Close", dialog.accept);
			close.framed = true;
		};
		dialog.layout = [&] {
			RECT rect{}; GetClientRect(dialog.window, &rect);
			if (pane) place(pane, pixels(5), pixels(5), rect.right - pixels(10), rect.bottom - pixels(50));
			place(close.window(), rect.right - pixels(95), rect.bottom - pixels(37), pixels(84), pixels(27));
		};
		dialog.event = [&](UINT message, WPARAM, LPARAM) {
			if (message == WM_DESTROY) { page.reset(); pane = nullptr; }
			return false;
		};
		dialog.run(owner, title, 1060, 670);
	}
}

