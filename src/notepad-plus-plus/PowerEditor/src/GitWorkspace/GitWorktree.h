// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitRepository.h"
#include <map>

namespace GitWorkspace
{
	struct PartialSelection {
		std::string before, after, result;
		GitEncoding beforeEncoding, afterEncoding;
	};
	struct FileChoice {
		Change change;
		std::optional<PartialSelection> partial;
		std::optional<std::string> remainder;
	};
	struct CommitOptions {
		std::wstring message, author;
		bool amend = false, signOff = false, staged = false, runHooks = true;
	};
	enum class HistoryAction { Reword, Drop, Squash, Interactive, Undo, Fixup, SquashInto };
	enum class RebaseStep { Pick, Reword, Edit, Drop, Fixup, Squash };

	struct RebaseEntry {
		std::wstring hash, subject, author, message;
		RebaseStep step = RebaseStep::Pick;
		bool selected = false;
	};
	struct RebasePlan {
		std::wstring first, upstream;
		std::vector<RebaseEntry> entries;
	};
	RebasePlan readRebasePlan(const Snapshot& snapshot, const std::vector<std::wstring>& hashes, HistoryAction action,
		const std::atomic_bool& stop);
	void checkHistoryTarget(const Snapshot& snapshot, const std::wstring& first, const std::atomic_bool& stop);
	void executeRebase(const Snapshot& snapshot, const RebasePlan& plan, bool autosquash, const std::atomic_bool& stop);
	void rewordHead(const Snapshot& snapshot, const std::wstring& message, const std::atomic_bool& stop);
	std::wstring saveLocalChanges(const Snapshot& snapshot, const std::wstring& first, const std::atomic_bool& stop);
	void restoreLocalChanges(const std::wstring& root, const std::wstring& hash, const std::atomic_bool& stop);

	struct ShelfFile { std::wstring title, path, originalPath; size_t ordinal = 0; };
	struct ShelfEntry {
		std::wstring id, name;
		std::vector<ShelfFile> files;
		bool restored = false, deleted = false;
	};
	struct WorkingState {
		std::wstring path;
		bool present = false;
		std::string bytes;
		bool operator==(const WorkingState& other) const {
			return path == other.path && present == other.present && bytes == other.bytes;
		}
	};
	struct WorkingEdit { WorkingState before, after; };
	struct MergeFile {
		std::wstring path;
		std::string base, ours, theirs;
		bool hasBase = false, hasOurs = false, hasTheirs = false, rebase = false, text = false;
		bool regular = true;
		struct SideHistory { std::wstring revision, other; };
		std::wstring root;
		SideHistory history[2];
		std::string indexEntries;
		WorkingState disk;
		GitEncoding encodings[3]{};
		bool decode();
		std::string output(const std::string& value, int accepted) const;

		bool present(int side) const {
			return side == 1 ? hasBase : (side == 0) != rebase ? hasOurs : hasTheirs;
		}
		const std::string& bytes(int side) const {
			return side == 1 ? base : (side == 0) != rebase ? ours : theirs;
		}
	};
	struct MergeWrite {
		std::string indexEntries;
		WorkingEdit edit;
	};
	struct ResolvedFile {
		WorkingState disk;
		std::string mode, hash;
	};

	// Git executes all writes through its own worktree or index plumbing.
	std::string gitCommand(const std::wstring& root, std::vector<std::wstring> arguments,
		const std::atomic_bool& stop, const std::string& input = {});
	std::wstring excludePath(const std::wstring& root, const std::atomic_bool& stop);
	void ignoreFiles(const std::wstring& destination, const std::vector<std::wstring>& files);
	std::wstring currentHead(const std::wstring& root, const std::atomic_bool& stop);
	struct AmendDetails { std::wstring head, author, message; };
	AmendDetails readAmendDetails(const Snapshot& snapshot, const std::atomic_bool& stop);
	std::wstring readCommitTemplate(const std::wstring& root, const std::atomic_bool& stop);
	FileContents readChange(const Snapshot& snapshot, const Change& file, ChangeSide side, const std::atomic_bool& stop);
	std::string selectText(const FileContents& file, const std::vector<bool>& removed, const std::vector<bool>& added, bool remainder = false);
	void updateStaging(const Snapshot& snapshot, const std::vector<FileChoice>& files, bool unstage, const std::atomic_bool& stop);
	void commitChanges(const Snapshot& snapshot, const std::vector<FileChoice>& files, const CommitOptions& options, const std::atomic_bool& stop);

	std::vector<MergeFile> readConflicts(const Snapshot& snapshot, const std::vector<std::wstring>& paths, const std::atomic_bool& stop);
	void saveMerges(const Snapshot& snapshot, std::vector<MergeWrite> results, const std::atomic_bool& stop);
	std::vector<ResolvedFile> readResolved(const Snapshot& snapshot, const std::vector<std::wstring>& paths, const std::atomic_bool& stop);
	void reopenConflicts(const Snapshot& snapshot, const std::vector<ResolvedFile>& files, const std::atomic_bool& stop);

	struct StashInfo {
		std::wstring id, hash, subject, base, untracked;
	};
	std::vector<StashInfo> readStashes(const std::wstring& root, const std::atomic_bool& stop);
	std::vector<CommitFile> stashFiles(const std::wstring& root, const StashInfo& item, const std::atomic_bool& stop);
	void checkStash(const std::wstring& root, const StashInfo& item, const std::atomic_bool& stop);

	std::vector<ShelfEntry> readShelf(const Snapshot& snapshot, const std::atomic_bool& stop);
	void shelve(const Snapshot& snapshot, const std::map<std::wstring, std::vector<FileChoice>>& batches,
		const std::vector<FileChoice>& combined, bool keep, const std::atomic_bool& stop);
	void changeShelf(const Snapshot& snapshot, const ShelfEntry& entry, const std::wstring& name, int state, const std::atomic_bool& stop);
	std::string shelfPatchContents(const Snapshot& snapshot, const std::vector<ShelfEntry>& entries, const std::atomic_bool& stop);
	void finishUnshelve(const Snapshot& snapshot, const ShelfEntry& entry, const std::vector<size_t>& applied, const std::atomic_bool& stop);
	struct ShelfApplication {
		std::vector<WorkingEdit> edits;
		std::optional<MergeFile> conflict;
	};
	ShelfApplication restoreShelfFile(const Snapshot& snapshot, const ShelfEntry& entry, const ShelfFile& file,
		const std::atomic_bool& stop);
	void writeWorkingFiles(const Snapshot& snapshot, const std::vector<WorkingEdit>& edits, bool undo);
	void rollbackFiles(const Snapshot& snapshot, const std::vector<FileChoice>& files, const std::atomic_bool& stop);
	std::string patchContents(const Snapshot& snapshot, const std::vector<FileChoice>& files, const std::atomic_bool& stop);
	void exportPatch(const std::wstring& destination, const std::string& bytes);
	void importPatch(const Snapshot& snapshot, const std::wstring& path, const std::atomic_bool& stop);
}
