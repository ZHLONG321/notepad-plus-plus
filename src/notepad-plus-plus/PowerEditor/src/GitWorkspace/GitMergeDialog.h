// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitDialog.h"
#include "GitKeymap.h"
#include "GitWorktree.h"

namespace GitWorkspace
{
	struct MergeRegion {
		struct Span { size_t begin, end; };
		Span lines[3]{}, output{};
		struct Resolution { int mask = 0; bool append = false; } resolution;
		std::string versions[3];
		std::vector<WordSpan> words[3];
		bool changed[2]{};
		bool conflict = false;
		std::optional<std::string> simple;
	};

	std::vector<MergeRegion> planMerge(const DiffText inputs[3], const std::atomic_bool& stop);

	struct MergeDraft {
		std::vector<MergeRegion> blocks;
		std::string text;
		int accepted = -1;
		bool started = false, edited = false, reviewed = false;

		void accept(const MergeFile& file, int side)
		{
			accepted = side;
			text = file.bytes(side);
			started = edited = true;
			if (!file.text) return;
			const DiffText chosen(text);
			for (auto& block : blocks) {
				const auto span = block.lines[side];
				block.output = {chosen.lines[span.begin], chosen.lines[span.end]};
				block.resolution = {3, false};
			}
		}

		void applyAutomatic()
		{
			std::string next;
			size_t cursor = 0;
			for (auto& block : blocks) {
				const auto range = block.output;
				next.append(text, cursor, range.begin - cursor);
				block.output.begin = next.size();
				if (block.resolution.mask == 0 && (!block.conflict || block.simple) &&
					text.compare(range.begin, range.end - range.begin, block.versions[1]) == 0) {
					next += block.simple ? *block.simple : block.versions[block.changed[0] ? 0 : 2];
					block.resolution = {3, false};
					edited = true;
				} else next.append(text, range.begin, range.end - range.begin);
				block.output.end = next.size();
				cursor = range.end;
			}
			next.append(text, cursor);
			text = std::move(next);
		}
		bool resolved() const {
			return accepted >= 0 || (started && std::all_of(blocks.begin(), blocks.end(),
				[](const MergeRegion& region) { return region.resolution.mask == 3; }));
		}
	};

	std::optional<std::string> mergeDialog(HWND owner, const Keymap& keymap, const MergeFile& file,
		const std::wstring& leftTitle, const std::wstring& rightTitle, MergeDraft* draft = nullptr,
		const std::function<bool(HWND)>& cancelPatch = {}, bool direct = false);
	void viewPatch(HWND owner, HWND editor, const std::wstring& title, DiffSelection selection,
		std::optional<DiffContent> content = {});
	enum class ConflictAction { List, Merge, Yours, Theirs };
	bool resolveFiles(HWND owner, const Keymap& keymap, const Snapshot& source,
		const std::vector<std::wstring>& paths, ConflictAction action,
		const std::function<void(const std::vector<std::wstring>&)>& checkSaved);
}
