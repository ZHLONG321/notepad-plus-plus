// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitChanges.h"
#include "GitTree.h"
#include <filesystem>

namespace GitWorkspace
{
	// The consumer needs one bit per repository, not a queue of paths for
	// every write under directories such as node_modules.
	class DirectorySignal
	{
		HANDLE _handle = INVALID_HANDLE_VALUE;
		void close() {
			if (_handle != INVALID_HANDLE_VALUE)
				FindCloseChangeNotification(std::exchange(_handle, INVALID_HANDLE_VALUE));
		}
	public:
		DirectorySignal(const std::filesystem::path& path, bool recursive) {
			const DWORD flags = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
				FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;
			_handle = FindFirstChangeNotificationW(std::filesystem::path(path).make_preferred().c_str(), recursive, flags);
		}
		DirectorySignal(const DirectorySignal&) = delete;
		DirectorySignal& operator=(const DirectorySignal&) = delete;
		~DirectorySignal() { close(); }
		bool available() const { return _handle != INVALID_HANDLE_VALUE; }

		bool take() {
			if (!available()) return false;
			// FindNext can immediately signal for writes recorded before rearming.
			// Coalesce that signal into the same *upcoming* read, without spinning
			// on an active writer. Later writes stay pending for the next pass.
			bool changed = false;
			for (int i = 0; i < 2; ++i) {
				const auto result = WaitForSingleObject(_handle, 0);
				if (result == WAIT_TIMEOUT) break;
				changed = true;
				if (result != WAIT_OBJECT_0 || !FindNextChangeNotification(_handle)) { close(); break; }
			}
			return changed;
		}
	};

	struct RepositoryWatch
	{
		DirectorySignal work, git, refs;
		std::unique_ptr<DirectorySignal> common;

		explicit RepositoryWatch(const Snapshot& source) :
			work(source.root, true), git(source.gitDirectory, false),
			refs(std::filesystem::path(source.commonDirectory) / L"refs", true)
		{
			if (!samePath(source.gitDirectory, source.commonDirectory))
				common = std::make_unique<DirectorySignal>(source.commonDirectory, false);
		}
		static bool samePath(const std::wstring& a, const std::wstring& b) {
			return OrdinalIgnoreCaseCompareStrings(std::filesystem::path(a).make_preferred().c_str(),
				std::filesystem::path(b).make_preferred().c_str()) == 0;
		}
		bool available() const {
			return work.available() && git.available() && refs.available() && (!common || common->available());
		}
		bool takeMetadata() {
			bool changed = git.take();
			if (refs.take()) changed = true;
			if (common && common->take()) changed = true;
			return changed;
		}
	};

	inline void excludeEmbeddedRepositories(Snapshot& snapshot) {
		auto& entries = snapshot.changes;
		entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const Change& entry) {
			if (entry.index != '?' || entry.path.empty() || entry.path.back() != L'/') return false;
			return std::filesystem::exists(std::filesystem::path(snapshot.root) / entry.path / L".git");
		}), entries.end());
	}

	// A worker owns a copy of the affected root only. A repository switch can
	// move the active snapshot, so publish by root, never by the old UI cursor.
	struct WorkingRead
	{
		Snapshot before;
		Changelists lists;
		bool activate = false, checkRefs = false, reload = false, changed = false;
		std::wstring review, error;
		std::unique_ptr<RepositoryWatch> initialWatch;

		void read(const std::atomic_bool& stop) {
			if (activate) initialWatch = std::make_unique<RepositoryWatch>(before);
			auto current = readWorkingState(before.root, before.gitDirectory, stop);
			reload = current.head != before.head || current.branch != before.branch ||
				current.operation != before.operation || current.mergeHead != before.mergeHead ||
				current.resolved != before.resolved ||
				(checkRefs && repositoryRefsChanged(before.root, before.refs, stop));
			if (reload) return;
			excludeEmbeddedRepositories(current);
			changed = current.changes != before.changes;
			if (changed || !lists.fragments.empty() || !lists.checkedLines.empty()) {
				review = lists.reconcile(current, stop, nullptr, &changed);
				before.changes = std::move(current.changes);
			}
		}
	};

	// Match by the complete tree path, including the changelist/stage and
	// repository nodes. A row number can refer to a different file after refresh.
	struct ChangesPosition
	{
		using Key = std::vector<std::pair<Tree::Kind, std::wstring>>;
		std::set<Key> selected, collapsed;
		Key cursor, anchor, first;
		int offset;

		static Key key(const Tree& tree, int node) {
			Key path;
			for (; node > 0; node = tree.nodes[node].parent)
				path.emplace_back(tree.nodes[node].kind, tree.nodes[node].name);
			return path;
		}
		ChangesPosition(const Tree& tree, const Rows& list) :
			cursor(key(tree, tree.nodeAt(list.cursor()))), anchor(key(tree, tree.nodeAt(list.anchor()))),
			first(key(tree, tree.nodeAt(list.first()))), offset(list.first())
		{
			for (int row : list.selection()) selected.insert(key(tree, tree.nodeAt(row)));
			for (size_t i = 1; i < tree.nodes.size(); ++i)
				if (!tree.nodes[i].expanded && tree.nodes[i].kind == Tree::Kind::Directory)
					collapsed.insert(key(tree, static_cast<int>(i)));
		}
		void restore(Tree& tree, Rows& list) const {
			if (!collapsed.empty()) {
				for (size_t i = 1; i < tree.nodes.size(); ++i)
					if (tree.nodes[i].kind == Tree::Kind::Directory && collapsed.count(key(tree, static_cast<int>(i))))
						tree.nodes[i].expanded = false;
				tree.rebuild(list);
			}
			int current = -1, start = -1, top = offset;
			std::vector<int> rows;
			for (int row = 0; row < list.size(); ++row) {
				const auto id = key(tree, tree.nodeAt(row));
				if (selected.count(id)) rows.push_back(row);
				if (id == cursor) current = row;
				if (id == anchor) start = row;
				if (id == first) top = row;
			}
			list.restoreSelection(rows, current, start, top, false);
		}
	};
}
