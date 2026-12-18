// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitDialog.h"
#include "GitKeymap.h"
#include "GitWorktree.h"
#include <tuple>
#include <set>

namespace GitWorkspace
{
	inline size_t firstDiffLine(HWND editor)
	{
		const auto row = SendMessageW(editor, SCI_GETFIRSTVISIBLELINE, 0, 0);
		return static_cast<size_t>(SendMessageW(editor, SCI_DOCLINEFROMVISIBLE, row, 0));
	}

	// A band may cross the viewport even when one endpoint is off screen.
	inline auto firstConnector(const std::vector<DiffBlock>& blocks, HWND left, HWND right)
	{
		const auto a = firstDiffLine(left), b = firstDiffLine(right);
		return std::partition_point(blocks.begin(), blocks.end(), [a, b](const DiffBlock& block) {
			return block.leftEnd < a && block.rightEnd < b;
		});
	}

	// Scintilla reports SC_UPDATE_V_SCROLL during paint. Propagate user input
	// before either view paints and consume the later notification only once.
	class DiffScroll
	{
		HWND editor = nullptr;
		LRESULT top = 0;
		bool following = false;
		std::function<void(LRESULT)> moved;

		static LRESULT CALLBACK input(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data)
		{
			if (msg == WM_NCDESTROY) {
				reinterpret_cast<DiffScroll*>(data)->editor = nullptr;
				RemoveWindowSubclass(hwnd, input, id);
			}
			const auto result = DefSubclassProc(hwnd, msg, w, l);
			if (msg == WM_MOUSEWHEEL || msg == WM_VSCROLL || msg == WM_KEYDOWN ||
				(msg == WM_MOUSEMOVE && (w & MK_LBUTTON)) || (msg == WM_TIMER && GetCapture() == hwnd) ||
				msg == SCI_SETFIRSTVISIBLELINE || msg == SCI_LINESCROLL || msg == SCI_SCROLLCARET) {
				DWORD_PTR current{};
				if (GetWindowSubclass(hwnd, input, id, &current) && current == data)
					reinterpret_cast<DiffScroll*>(data)->notify();
			}
			return result;
		}

		LRESULT first() const { return SendMessageW(editor, SCI_GETFIRSTVISIBLELINE, 0, 0); }
		void moveTo(LRESULT row) {
			following = true;
			SendMessageW(editor, SCI_SETFIRSTVISIBLELINE, (std::max)(LRESULT{0}, row), 0);
			// A shorter document can clamp the requested position.
			top = first();
			following = false;
		}

	public:
		~DiffScroll() { if (editor) RemoveWindowSubclass(editor, input, 0); }

		void bind(HWND hwnd, std::function<void(LRESULT)> onScroll) {
			if (editor) RemoveWindowSubclass(editor, input, 0);
			editor = hwnd;
			moved = std::move(onScroll);
			top = first();
			SetWindowSubclass(editor, input, 0, reinterpret_cast<DWORD_PTR>(this));
		}

		void remember() { if (editor) top = first(); }
		void notify() {
			if (!editor || following) return;
			const auto row = first();
			if (row == top) return;
			const auto previous = std::exchange(top, row);
			moved(row - previous);
		}
		size_t line() const { return firstDiffLine(editor); }
		void align(size_t line) { moveTo(SendMessageW(editor, SCI_VISIBLEFROMDOCLINE, line, 0)); }
		void advance(LRESULT delta) { moveTo(first() + delta); }
	};

	struct LineSelection
	{
		std::vector<bool> removed, added;
		FileContents file;
		bool matches(const FileContents& contents) const {
			return file.matches(contents) && removed.size() == contents.before.count() && added.size() == contents.after.count();
		}
		// -1 means a hunk belongs entirely to another changelist.
		int state(const DiffBlock& block, const LineSelection* allowed) const {
			bool included = false, skipped = false;
			for (int side : {0, 1}) {
				const auto& bits = side ? added : removed;
				const auto first = side ? block.rightBegin : block.leftBegin;
				const auto end = side ? block.rightEnd : block.leftEnd;
				for (size_t line = first; line < end; ++line) {
					if (allowed && !(side ? allowed->added : allowed->removed)[line]) continue;
					if (bits[line]) included = true;
					else skipped = true;
					if (included && skipped) return 1;
				}
			}
			return included ? 2 : skipped ? 0 : -1;
		}
		int state(const LineSelection* allowed) const {
			int result = -1;
			for (const auto& block : file.blocks) {
				const int item = state(block, allowed);
				if (item < 0) continue;
				if (result >= 0 && result != item) return 1;
				result = item;
			}
			return (std::max)(0, result);
		}
		std::wstring summary(const std::vector<DiffBlock>& ranges, const LineSelection* allowed,
			std::vector<int>* states = nullptr) const {
			if (ranges.empty()) return file.blocks.empty() ? L"Contents are identical" : L"All differences are ignored";
			size_t total = 0, included = 0, inactive = 0;
			for (const auto& block : ranges) {
				const auto value = state(block, allowed);
				if (states) states->push_back(value);
				if (value < 0) { ++inactive; continue; }
				if (value != 1) { ++total; if (value == 2) ++included; continue; }
				for (int side : {0, 1}) {
					const auto& bits = side ? added : removed;
					const auto end = side ? block.rightEnd : block.leftEnd;
					for (size_t i = side ? block.rightBegin : block.leftBegin; i < end; ++i) {
						if (allowed && !(side ? allowed->added : allowed->removed)[i]) continue;
						++total;
						if (bits[i]) ++included;
					}
				}
			}
			auto label = std::to_wstring(total) + (total == 1 ? L" difference" : L" differences");
			if (included != total) label += L", " + std::to_wstring(included) + L" included";
			if (inactive) label += L" (" + std::to_wstring(inactive) + L" inactive)";
			return label;
		}
		void include(const DiffBlock& block, bool value, const LineSelection* allowed) {
			for (int side : {0, 1}) {
				auto& bits = side ? added : removed;
				const auto first = side ? block.rightBegin : block.leftBegin;
				const auto end = side ? block.rightEnd : block.leftEnd;
				for (size_t line = first; line < end; ++line)
					if (!allowed || (side ? allowed->added : allowed->removed)[line]) bits[line] = value;
			}
		}
		bool any() const {
			for (const auto& block : file.blocks) {
				if (std::find(removed.begin() + block.leftBegin, removed.begin() + block.leftEnd, true) != removed.begin() + block.leftEnd ||
					std::find(added.begin() + block.rightBegin, added.begin() + block.rightEnd, true) != added.begin() + block.rightEnd)
					return true;
			}
			return false;
		}
		PartialSelection change(bool invert = false) const {
			auto left = removed, right = added;
			if (invert) { left.flip(); right.flip(); }
			return {file.before.bytes, file.after.bytes, selectText(file, left, right), file.beforeEncoding, file.afterEncoding};
		}
	};

	LineComparison compareSelectable(FileContents file, int policy, bool words, const std::atomic_bool& stop);

	bool chooseLines(HWND owner, const Change& change, const FileContents& contents,
		LineSelection& selection, bool initiallyChecked, const wchar_t* action, ChangeSide mode, const Keymap& keymap,
		const LineSelection* membership = nullptr);

	struct ChangeOption
	{
		Change change;
		std::wstring group;
		int state = 0;
		std::optional<LineSelection> membership, selection;
	};

	bool selectLocalChanges(HWND owner, const Snapshot& source, std::vector<ChangeOption>& options,
		std::wstring& message, const Keymap& keymap, const std::vector<std::wstring>& history,
		const wchar_t* title, const wchar_t* action, bool* rebaseAfter,
		const std::function<bool(HWND, const std::vector<int>&)>& reload);

	struct ChangelistDraft
	{
		std::wstring name, description;
		bool activate = false;
	};

	struct Changelists;
	bool editChangelist(HWND owner, const Changelists& lists, ChangelistDraft& draft, bool move);

	struct Changelists
	{
		struct Key {
			ChangeSide side;
			std::wstring path, group;
			bool operator<(const Key& other) const { return std::tie(side, path, group) < std::tie(other.side, other.path, other.group); }
		};
		struct Parts {
			std::map<std::wstring, LineSelection> groups;

			Parts remaining(const LineSelection& applied, const std::string& newBase) const {
				auto result = *this;
				for (auto it = result.groups.begin(); it != result.groups.end();) {
					auto& part = it->second;
					for (const auto& block : applied.file.blocks) {
						for (size_t n = block.leftBegin; n < block.leftEnd; ++n)
							if (applied.removed[n]) part.removed[n] = false;
						for (size_t n = block.rightBegin; n < block.rightEnd; ++n)
							if (applied.added[n]) part.added[n] = false;
					}
					if (part.any()) ++it;
					else it = result.groups.erase(it);
				}
				// A single remaining list owns the whole change. Otherwise the
				// working side stays put, but removed lines move in the new HEAD.
				if (result.groups.size() < 2) return result;
				const DiffText base(newBase);
				for (auto& entry : result.groups) {
					auto& part = entry.second;
					std::vector<bool> removed(base.count(), false);
					size_t original = 0, offset = 0;
					const auto& before = applied.file.before;
					const auto& after = applied.file.after;
					for (const auto& block : applied.file.blocks) {
						offset += before.lines[block.leftBegin] - before.lines[original];
						for (size_t n = block.leftBegin; n < block.leftEnd; ++n) {
							if (applied.removed[n]) continue;
							if (part.removed[n]) {
								const auto row = std::upper_bound(base.lines.begin(), base.lines.end(), offset);
								removed[static_cast<size_t>(row - base.lines.begin() - 1)] = true;
							}
							offset += before.lines[n + 1] - before.lines[n];
						}
						for (size_t n = block.rightBegin; n < block.rightEnd; ++n)
							if (applied.added[n]) offset += after.lines[n + 1] - after.lines[n];
						original = block.leftEnd;
					}
					part.removed = std::move(removed);
					part.file.before = base;
					part.file.beforeEncoding = applied.file.afterEncoding;
					part.file.blocks.clear();
				}
				return result;
			}
		};
		using Assignments = std::map<std::wstring, Parts>;
		std::map<std::wstring, std::wstring> whole;
		Assignments fragments;
		std::map<Key, bool> inclusion;
		std::map<Key, LineSelection> checkedLines;
		std::vector<std::wstring> names{L"Default Changelist"};
		std::wstring active = names.front();
		std::map<std::wstring, std::wstring> descriptions;
		bool activateNew = false, checkByDefault = true;

		static bool valid(const std::wstring& name) {
			return name.find_first_not_of(L" \t\r\n") != std::wstring::npos && name.find_first_of(L"\r\n") == std::wstring::npos &&
				name != L"Merge Conflicts" && name != L"Unversioned Files";
		}
		bool has(const std::wstring& name) const {
			return std::find(names.begin(), names.end(), name) != names.end();
		}
		std::wstring description(const std::wstring& name) const {
			const auto found = descriptions.find(name);
			return found == descriptions.end() ? std::wstring{} : found->second;
		}
		void save(const ChangelistDraft& draft, const std::wstring& original = {}) {
			if (!original.empty() && draft.name != original) {
				redirect(original, draft.name);
				*std::find(names.begin(), names.end(), original) = draft.name;
				descriptions.erase(original);
			} else if (!has(draft.name)) {
				names.push_back(draft.name);
				activateNew = draft.activate;
			}
			if (draft.description.empty()) descriptions.erase(draft.name);
			else descriptions[draft.name] = draft.description;
			if (draft.activate) active = draft.name;
		}


		std::wstring group(const Change& file) const {
			const auto item = whole.find(file.path);
			return item == whole.end() ? active : item->second;
		}
		bool includes(const Key& key, const Change& file) const {
			const auto item = inclusion.find(key);
			return item != inclusion.end() ? item->second : key.side == ChangeSide::Staged ||
				(checkByDefault && key.side == ChangeSide::Working && !file.conflict && file.index != '?' && key.group == active);
		}
		// Track the old side and the working side separately. Unchanged lines
		// keep their owner even when an earlier edit shifts the entire block.
		struct LineOwner {
			const std::wstring* name = nullptr;
			bool checked = false, mixed = false;
			void include(LineOwner line) {
				if (!line.name) return;
				if (name && *name != *line.name) mixed = true;
				if (!name) name = line.name;
				checked |= line.checked;
				mixed |= line.mixed;
			}
		};

		static std::vector<LineOwner> projectOwners(const DiffText& before, const DiffText& after,
			std::vector<LineOwner> values, const std::atomic_bool& stop)
		{
			if (before.bytes == after.bytes) return values;
			std::vector<LineOwner> result(after.count());
			size_t from = 0, to = 0;
			for (const auto& edit : compareLines(before, after, stop)) {
				while (from < edit.leftBegin) result[to++] = values[from++];
				LineOwner inherited;
				while (from < edit.leftEnd) inherited.include(values[from++]);
				while (to < edit.rightEnd) result[to++] = inherited;
			}
			while (from < values.size()) result[to++] = values[from++];
			return result;
		}

		void clearChoices(const std::wstring& path)
		{
			auto erase = [&](auto& selections) {
				for (auto it = selections.lower_bound(Key{ChangeSide::Working, path, {}});
					it != selections.end() && it->first.side == ChangeSide::Working && it->first.path == path;)
					it = selections.erase(it);
			};
			erase(inclusion);
			erase(checkedLines);
		}

		void copyFileChoices(const Changelists& source, const std::wstring& path) {
			clearChoices(path);
			whole.erase(path);
			fragments.erase(path);
			if (source.whole.count(path)) whole.emplace(path, source.whole.at(path));
			if (source.fragments.count(path)) fragments.emplace(path, source.fragments.at(path));
			auto copy = [&](auto& to, const auto& from) {
				for (auto it = from.lower_bound(Key{ChangeSide::Working, path, {}});
					it != from.end() && it->first.side == ChangeSide::Working && it->first.path == path; ++it)
					to.insert(*it);
			};
			copy(inclusion, source.inclusion);
			copy(checkedLines, source.checkedLines);
		}

		bool remap(const Change& file, const FileContents& fresh, const std::atomic_bool& stop, bool* remapped = nullptr)
		{
			const auto& path = file.path;
			auto parts = fragments.find(path);
			const auto checked = checkedLines.lower_bound(Key{ChangeSide::Working, path, {}});
			const bool split = parts != fragments.end() && !parts->second.groups.empty();
			if (!split && (checked == checkedLines.end() || checked->first.path != path || checked->first.side != ChangeSide::Working))
				return false;
			const auto& old = split ? parts->second.groups.begin()->second.file : checked->second.file;
			if (old.matches(fresh)) return false;
			if (remapped) *remapped = true;
			const std::wstring fallback = group(file);
			if (!fresh.text || fresh.blocks.empty()) {
				clearChoices(path);
				fragments.erase(path);
				inclusion[{ChangeSide::Working, path, fallback}] = false;
				return true;
			}

			std::vector<LineOwner> left(old.before.count()), right(old.after.count());
			bool hasActive = false, allActive = true;
			auto assign = [&](const std::wstring& name, const LineSelection* member) {
				const Key key{ChangeSide::Working, path, name};
				const auto partial = checkedLines.find(key);
				const bool include = includes(key, file);
				const bool hasSelection = partial != checkedLines.end() && partial->second.matches(old);
				auto mark = [&](size_t row, bool added) {
					if (member && !(added ? member->added : member->removed)[row]) return;
					const bool tick = include && (!hasSelection || (added ? partial->second.added : partial->second.removed)[row]);
					(added ? right : left)[row] = {&name, tick, false};
					if (name == active) { hasActive = true; allActive &= tick; }
				};
				for (const auto& block : old.blocks) {
					for (size_t n = block.leftBegin; n < block.leftEnd; ++n) mark(n, false);
					for (size_t n = block.rightBegin; n < block.rightEnd; ++n) mark(n, true);
				}
			};
			if (split) for (const auto& part : parts->second.groups) assign(part.first, &part.second);
			else assign(fallback, nullptr);
			left = projectOwners(old.before, fresh.before, std::move(left), stop);
			right = projectOwners(old.after, fresh.after, std::move(right), stop);

			Parts next;
			std::map<std::wstring, LineSelection> ticks;
			bool damaged = false;
			auto mark = [&](LineOwner owner, bool added, size_t n) {
				if (owner.mixed) damaged = true;
				const auto& name = owner.name && !owner.mixed ? *owner.name : active;
				const bool include = owner.name ? owner.checked : hasActive && allActive;
				auto [it, created] = next.groups.try_emplace(name);
				if (created) {
					auto& data = it->second;
					data.file = fresh;
					data.removed.assign(fresh.before.count(), false);
					data.added.assign(fresh.after.count(), false);
					ticks.emplace(name, data);
				}
				auto& part = it->second;
				auto& selection = ticks.at(name);
				(added ? part.added : part.removed)[n] = true;
				(added ? selection.added : selection.removed)[n] = include;
			};
			for (const auto& block : fresh.blocks) {
				LineOwner context;
				for (size_t n = block.leftBegin; n < block.leftEnd; ++n) context.include(left[n]);
				for (size_t n = block.rightBegin; n < block.rightEnd; ++n) context.include(right[n]);
				for (size_t n = block.leftBegin; n < block.leftEnd; ++n) mark(left[n].name ? left[n] : context, false, n);
				for (size_t n = block.rightBegin; n < block.rightEnd; ++n) mark(right[n].name ? right[n] : context, true, n);
			}
			clearChoices(path);
			for (auto& item : ticks) {
				const Key key{ChangeSide::Working, path, item.first};
				const auto& member = next.groups.at(item.first);
				const bool any = item.second.any();
				inclusion[key] = any;
				if (any && (item.second.removed != member.removed || item.second.added != member.added))
					checkedLines.emplace(key, std::move(item.second));
			}
			if (next.groups.size() > 1) fragments[path] = std::move(next);
			else {
				whole[path] = next.groups.begin()->first;
				fragments.erase(path);
			}
			return damaged;
		}

		std::wstring reconcile(const Snapshot& source, const std::atomic_bool& stop, Changelists* draft = nullptr, bool* remapped = nullptr)
		{
			std::set<std::wstring> tracked, present;
			for (const auto& entry : fragments) tracked.insert(entry.first);
			for (const auto& entry : checkedLines) tracked.insert(entry.first.path);
			if (draft) for (const auto& entry : draft->checkedLines) tracked.insert(entry.first.path);
			std::wstring review;
			for (const auto& change : source.changes) {
				present.insert(change.path);
				if (change.conflict || change.index == '?') continue;
				whole.try_emplace(change.path, active);
				if (!tracked.count(change.path)) continue;
				const auto updated = readChange(source, change, ChangeSide::Working, stop);
				const bool reviewDraft = draft && draft->remap(change, updated, stop);
				if (remap(change, updated, stop, remapped) || reviewDraft) review += change.path + L"\n";
			}
			for (auto it = whole.begin(); it != whole.end();) {
				if (present.count(it->first)) { ++it; continue; }
				clearChoices(it->first);
				fragments.erase(it->first);
				it = whole.erase(it);
			}
			return review;
		}

		// Renaming and merging lists change ownership, never file contents.
		void redirect(const std::wstring& from, const std::wstring& to)
		{
			if (from == to) return;
			for (auto& item : whole) if (item.second == from) item.second = to;
			for (auto file = fragments.begin(); file != fragments.end();) {
				auto& groups = file->second.groups;
				auto old = groups.find(from), next = groups.find(to);
				if (old == groups.end()) { ++file; continue; }
				if (next == groups.end()) {
					auto node = groups.extract(old);
					node.key() = to;
					groups.insert(std::move(node));
					++file;
					continue;
				}
				const auto& path = file->first;
				LineSelection checked = next->second;
				checked.removed.assign(checked.removed.size(), false);
				checked.added.assign(checked.added.size(), false);
				for (auto it : {old, next}) {
					const Key key{ChangeSide::Working, path, it->first};
					const auto partial = checkedLines.find(key);
					const auto include = inclusion.find(key);
					const bool enabled = include == inclusion.end() ? checkByDefault && it->first == active : include->second;
					auto merge = [&](bool right) {
						const auto& part = right ? it->second.added : it->second.removed;
						auto& combined = right ? checked.added : checked.removed;
						for (size_t n = 0; n < part.size(); ++n) if (part[n] && enabled &&
							(partial == checkedLines.end() || (right ? partial->second.added : partial->second.removed)[n]))
							combined[n] = true;
					};
					merge(false); merge(true);
					inclusion.erase(key); checkedLines.erase(key);
				}
				auto& merged = next->second;
				for (size_t n = 0; n < merged.added.size(); ++n) if (old->second.added[n]) merged.added[n] = true;
				for (size_t n = 0; n < merged.removed.size(); ++n) if (old->second.removed[n]) merged.removed[n] = true;
				groups.erase(old);
				const Key key{ChangeSide::Working, path, to};
				inclusion[key] = checked.any();
				if (inclusion[key] && (checked.removed != merged.removed || checked.added != merged.added))
					checkedLines[key] = std::move(checked);
				if (groups.size() > 1) { ++file; continue; }
				whole[path] = to;
				file = fragments.erase(file);
			}
			auto transfer = [&](auto& selections) {
				for (auto it = selections.begin(); it != selections.end();) {
					if (it->first.group != from) { ++it; continue; }
					auto node = selections.extract(it++);
					node.key().group = to;
					selections.insert(std::move(node));
				}
			};
			transfer(inclusion);
			transfer(checkedLines);
			if (active == from) active = to;
		}

		void moveAll(const Change& file, const std::wstring& target) {
			whole[file.path] = target;
			fragments.erase(file.path);
			clearChoices(file.path);
		}
		void moveLines(const Change& file, const std::wstring& target, const LineSelection& selected) {
			auto& groups = fragments[file.path].groups;
			if (!groups.empty() && !groups.begin()->second.file.matches(selected.file))
				throw std::runtime_error("The file changed since its lines were assigned. Move the file before reassigning its lines.");
			if (groups.empty()) {
				auto all = selected;
				std::fill(all.removed.begin(), all.removed.end(), true);
				std::fill(all.added.begin(), all.added.end(), true);
				groups[group(file)] = std::move(all);
			}
			for (auto& item : groups) {
				for (size_t n = 0; n < selected.removed.size(); ++n) if (selected.removed[n]) item.second.removed[n] = false;
				for (size_t n = 0; n < selected.added.size(); ++n) if (selected.added[n]) item.second.added[n] = false;
			}
			auto found = groups.find(target);
			if (found == groups.end()) groups[target] = selected;
			else {
				for (size_t n = 0; n < selected.removed.size(); ++n) if (selected.removed[n]) found->second.removed[n] = true;
				for (size_t n = 0; n < selected.added.size(); ++n) if (selected.added[n]) found->second.added[n] = true;
			}
			for (auto i = groups.begin(); i != groups.end();) {
				if (!i->second.any()) i = groups.erase(i);
				else ++i;
			}
			// Remove moved lines from any existing partial selection. Keep the
			// choices for the lines that stayed in their original list.
			for (auto it = inclusion.lower_bound(Key{ChangeSide::Working, file.path, {}});
				it != inclusion.end() && it->first.side == ChangeSide::Working && it->first.path == file.path;) {
				if (!groups.count(it->first.group)) it = inclusion.erase(it);
				else ++it;
			}
			for (auto it = checkedLines.lower_bound(Key{ChangeSide::Working, file.path, {}});
				it != checkedLines.end() && it->first.side == ChangeSide::Working && it->first.path == file.path;) {
				const auto owner = groups.find(it->first.group);
				auto& choice = it->second;
				if (owner == groups.end() || !choice.matches(selected.file)) {
					it = checkedLines.erase(it);
					continue;
				}
				for (size_t i = 0; i < choice.removed.size(); ++i) if (!owner->second.removed[i]) choice.removed[i] = false;
				for (size_t i = 0; i < choice.added.size(); ++i) if (!owner->second.added[i]) choice.added[i] = false;
				inclusion[it->first] = choice.any();
				++it;
			}
			if (groups.size() == 1) {
				whole[file.path] = groups.begin()->first;
				fragments.erase(file.path);
			}
		}
	};

	// A comparison worker receives just this file's assignments and inclusion
	// flags. The source page owns the lists, and rejects out-of-date edits.
	struct CommitLines {
		Change change;
		std::wstring group;
		size_t generation = 0;
		Changelists lists;
		LineSelection ticks;
		Changelists::Key key() const { return {ChangeSide::Working, change.path, group}; }
		const LineSelection* membership() const {
			const auto file = lists.fragments.find(change.path);
			if (file == lists.fragments.end()) return nullptr;
			const auto match = file->second.groups.find(group);
			return match == file->second.groups.end() ? nullptr : &match->second;
		}
		bool prepare(FileContents contents, const std::atomic_bool& stop) {
			if (!contents.text || contents.blocks.empty() || lists.remap(change, contents, stop)) return false;
			const auto* member = membership();
			if (member ? !member->matches(contents) : lists.fragments.count(change.path) || lists.group(change) != group)
				return false;
			const auto saved = lists.checkedLines.find(key());
			if (saved != lists.checkedLines.end()) {
				if (!saved->second.matches(contents)) return false;
				ticks = saved->second;
			} else {
				ticks.removed.assign(contents.before.count(), false);
				ticks.added.assign(contents.after.count(), false);
				ticks.file = std::move(contents);
				if (lists.includes(key(), change))
					for (const auto& block : ticks.file.blocks) ticks.include(block, true, member);
			}
			return true;
		}
		void store() {
			const auto value = ticks.state(membership());
			lists.inclusion[key()] = value != 0;
			if (value == 1) lists.checkedLines[key()] = ticks;
			else lists.checkedLines.erase(key());
		}
	};
}
