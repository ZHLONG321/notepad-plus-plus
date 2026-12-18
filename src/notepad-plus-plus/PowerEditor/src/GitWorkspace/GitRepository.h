// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "LineDiff.h"
#include <atomic>
#include <optional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace GitWorkspace
{
	struct Change {
		std::wstring path, originalPath;
		char index = '.', worktree = '.';
		bool conflict = false;
		bool operator==(const Change& other) const {
			return path == other.path && originalPath == other.originalPath && index == other.index &&
				worktree == other.worktree && conflict == other.conflict;
		}
	};
	struct ProjectRoots {
		std::wstring folder, settings;
		std::vector<std::wstring> detected, paths, unavailable;
	};
	ProjectRoots readProjectRoots(const std::wstring& folder, bool comparison, const std::atomic_bool& stop);
	void saveProjectRoots(const ProjectRoots& project, const std::vector<std::wstring>& paths);

	struct GraphParent { std::wstring hash; bool collapsed = false; };
	struct Commit {
		std::wstring hash, parents, author, date, subject, refs;
		std::vector<GraphParent> graphParents;
		std::wstring authorEmail, committedAt;
		bool onCurrentBranch = false;
		size_t repository = 0;
		long long timestamp = 0;
		static std::wstring key(size_t root, const std::wstring& id) {
			return root ? std::to_wstring(root) + L":" + id : id;
		}
		std::wstring key() const { return key(repository, hash); }
		std::wstring parentKey(const std::wstring& id) const { return key(repository, id); }
	};
	struct FilteredCommit { std::string hash; std::vector<GraphParent> parents; };
	using FilteredGraph = std::vector<FilteredCommit>;
	struct Ref {
		std::wstring name, hash, upstream, worktree;
		std::wstring trackingRemote, trackingRef, pushRemote, pushRef;
		bool local() const { return name.compare(0, 11, L"refs/heads/") == 0; }
		bool tag() const { return name.compare(0, 10, L"refs/tags/") == 0; }
		bool remote() const { return name.compare(0, 13, L"refs/remotes/") == 0; }
		std::wstring shortName() const { return name.substr(local() ? 11 : remote() ? 13 : tag() ? 10 : 0); }
	};
	enum class Operation { None, Merge, Rebase, CherryPick, Revert };
	struct Snapshot
	{
		std::wstring root, branch, head, mergeHead, mergeName, gitDirectory;
		std::vector<Change> changes;
		std::vector<Ref> refs;
		std::vector<std::wstring> remotes;
		std::unordered_map<std::wstring, std::string> resolved;
		Operation operation = Operation::None;
		std::wstring commonDirectory;
	};
	enum class LogOrder { Date, Topological, FirstParent };
	struct LogFilter
	{
		std::wstring text, after, before;
		std::vector<std::wstring> authors, paths;
		bool regex = false, matchCase = false;
		LogOrder order = LogOrder::Date;
		bool noMerges = false;
		bool filtered() const {
			return !text.empty() || !authors.empty() || !after.empty() || !before.empty() || !paths.empty();
		}
		bool operator==(const LogFilter& rhs) const {
			return text == rhs.text && authors == rhs.authors && after == rhs.after && before == rhs.before &&
				paths == rhs.paths && regex == rhs.regex && matchCase == rhs.matchCase && order == rhs.order && noMerges == rhs.noMerges;
		}
	};
	struct LogHighlights {
		std::wstring myEmail;
		bool classified = false;
		std::unordered_set<std::wstring> outsideHead, notPicked;
	};
	struct History
	{
		static constexpr size_t pageSize = 500;
		std::vector<Commit> commits;
		std::vector<std::wstring> exactTips;
		std::shared_ptr<const FilteredGraph> graph;
		std::shared_ptr<const LogHighlights> highlights;
		bool more = false;
	};
	struct CommitFile {
		std::wstring status, path, originalPath, parent, revision;
		bool combined = false;
		size_t repository = 0;
	};
	struct CommitDetails {
		std::wstring message, author, authorEmail, authoredAt, committer, committerEmail, committedAt;
		std::vector<std::wstring> parents;
		std::vector<CommitFile> files, combinedFiles;
	};
	enum class ChangeSide { Working, Unstaged, Staged };
	enum class GitEncoding { Utf8, Utf8Bom, Utf16LE, Utf16BE };
	std::optional<GitEncoding> decodeText(std::string& bytes);
	std::string encodeText(const std::string& text, GitEncoding mode);

	struct FileContents {
		DiffText before, after;
		std::vector<DiffBlock> blocks;
		bool text = false;
		GitEncoding beforeEncoding = GitEncoding::Utf8, afterEncoding = GitEncoding::Utf8;
		bool matches(const FileContents& other) const {
			return text == other.text && beforeEncoding == other.beforeEncoding && afterEncoding == other.afterEncoding &&
				before.bytes == other.before.bytes && after.bytes == other.after.bytes;
		}
	};
	struct StagingDiff {
		std::wstring head;
		Change file;
		ChangeSide side;
		bool threeWay = false;
	};
	struct DiffRevision { std::wstring revision, path, label; };
	struct ShelfDiff {
		std::wstring id;
		size_t ordinal;
		bool withLocal;
	};
	struct DiffRequest {
		std::wstring root;
		DiffRevision left, right;
		std::wstring workingFile;
		bool combined = false, localFirst = false;
		std::optional<StagingDiff> staging;
		std::optional<ShelfDiff> shelf;
		std::wstring changelist;
	};
	struct DiffSelection {
		std::vector<DiffRequest> files;
		size_t index = 0;
		bool preview = false;
	};
	struct DiffContent {
		std::string left, right;
		std::optional<FileContents> staged, unstaged;
	};
	bool textBytes(const std::string& bytes);
	std::wstring fromUtf8(const std::string& value);
	std::wstring worktreeRoot(const std::wstring& folder, const std::atomic_bool& cancelled);
	Snapshot readRepository(const std::wstring& folder, const std::atomic_bool& cancelled);
	Snapshot readWorkingState(const std::wstring& root, const std::wstring& gitDirectory, const std::atomic_bool& cancel);
	bool repositoryRefsChanged(const std::wstring& root, const std::vector<Ref>& previous, const std::atomic_bool& cancel);
	std::vector<std::wstring> logAuthors(const std::wstring& root, const std::atomic_bool& stop);
	std::vector<std::wstring> trackedPaths(const std::wstring& root, const std::atomic_bool& stop);
	History readHistory(const std::wstring& root, const std::vector<std::wstring>& tips,
		const LogFilter& filter, size_t skip, const std::atomic_bool& cancelled,
		std::shared_ptr<const FilteredGraph> graph = {}, size_t batchSize = History::pageSize);
	std::shared_ptr<const LogHighlights> readLogHighlights(const std::wstring& root, const std::vector<std::wstring>& tips,
		const std::wstring& head, bool filtered, const std::wstring& cherryBase, const std::wstring& cherryTip, const std::atomic_bool& stop);
	CommitDetails readCommitDetails(const std::wstring& root, const Commit& commit, const std::atomic_bool& cancelled);
	CommitDetails readSelectedCommits(const std::wstring& root, const std::vector<Commit>& commits, const std::atomic_bool& cancelled);
	std::vector<CommitFile> compareRevisions(const std::wstring& root, const std::wstring& before,
		const std::wstring& after, const std::atomic_bool& cancelled);
	DiffRequest commitDiff(const std::wstring& root, const CommitFile& file);
	DiffContent readDiff(const DiffRequest& request, const std::atomic_bool& cancelled);
}
