// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "GitRepository.h"
#include "GitWorktree.h"
#include "GitRemote.h"
#include "GitBranches.h"
#include "TinyXml/tinyxml.h"
#include <cwctype>
#include <filesystem>
#include <fstream>
#include "MISC/Process/CapturedProcess.h"
#include <windows.h>
#include <stdexcept>
#include <sstream>
#include <set>
#include <list>
#include <iterator>
#include <algorithm>
#include <unordered_set>
#include <string_view>

namespace
{
	std::string utf8(const std::wstring& value)
	{
		if (value.empty()) return {};
		const auto units = static_cast<int>(value.size());
		const auto size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), units, nullptr, 0, nullptr, nullptr);
		if (size <= 0) throw std::runtime_error("Cannot encode text as UTF-8.");
		std::string bytes(size, 0);
		WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), units, bytes.data(), size, nullptr, nullptr);
		return bytes;
	}

	GitWorkspace::Operation operationAt(const std::filesystem::path& directory)
	{
		using GitWorkspace::Operation;
		if (std::filesystem::exists(directory / L"rebase-merge") || std::filesystem::exists(directory / L"rebase-apply" / L"rebasing"))
			return Operation::Rebase;
		if (std::filesystem::exists(directory / L"MERGE_HEAD")) return Operation::Merge;
		if (std::filesystem::exists(directory / L"CHERRY_PICK_HEAD")) return Operation::CherryPick;
		if (std::filesystem::exists(directory / L"REVERT_HEAD")) return Operation::Revert;
		std::ifstream todo(directory / L"sequencer" / L"todo");
		std::string verb;
		if (todo >> verb) {
			if (verb == "pick") return Operation::CherryPick;
			if (verb == "revert") return Operation::Revert;
		}
		return Operation::None;
	}

	std::wstring executable()
	{
		DWORD size = SearchPathW(nullptr, L"git.exe", nullptr, 0, nullptr, nullptr);
		if (!size) throw std::runtime_error("Git for Windows was not found in PATH.");
		std::vector<wchar_t> path(size + 1);
		if (!SearchPathW(nullptr, L"git.exe", nullptr, static_cast<DWORD>(path.size()), path.data(), nullptr))
			throw std::runtime_error("Cannot locate git.exe.");
		return path.data();
	}

	CapturedProcess::Result runGit(const std::wstring& folder, std::vector<std::wstring> arguments, const std::atomic_bool& cancel,
		const std::string& input = {}, const std::wstring& index = {}, bool write = false, bool planOnStdin = false,
		std::map<std::wstring, std::wstring> environment = {})
	{
		arguments.insert(arguments.begin(), {L"--no-pager", L"-c", L"core.quotepath=false", L"-C", folder});
		environment.insert({{L"GIT_DIR", L""}, {L"GIT_WORK_TREE", L""}, {L"GIT_INDEX_FILE", index},
			 {L"GIT_COMMON_DIR", L""}, {L"GIT_OPTIONAL_LOCKS", write ? L"1" : L"0"},
			 {L"GIT_TERMINAL_PROMPT", L"0"}, {L"GIT_EDITOR", L"true"}, {L"GIT_SEQUENCE_EDITOR", planOnStdin ? L"cat >" : L"true"}});
		return CapturedProcess::run(executable(), arguments, folder, environment, cancel, input);
	}

	std::string checkGit(CapturedProcess::Result result)
	{
		if (result.cancelled) throw std::runtime_error("Cancelled");
		if (result.exitCode) {
			if (result.error.empty()) result.error = std::move(result.output);
			if (result.error.empty()) result.error = "Git exited with code " + std::to_string(result.exitCode) + ".";
			throw std::runtime_error(result.error);
		}
		return std::move(result.output);
	}

	std::string query(const std::wstring& folder, std::vector<std::wstring> arguments, const std::atomic_bool& cancel, const std::string& input = {})
	{
		return checkGit(runGit(folder, std::move(arguments), cancel, input));
	}

	std::string field(const std::string& bytes, size_t& position, char separator)
	{
		auto end = bytes.find(separator, position);
		if (end == std::string::npos) throw std::runtime_error("Incomplete Git output.");
		auto value = bytes.substr(position, end - position);
		position = end + 1;
		return value;
	}

	std::string trimLine(std::string value)
	{
		if (!value.empty() && value.back() == '\n') value.pop_back();
		if (!value.empty() && value.back() == '\r') value.pop_back();
		return value;
	}

	std::vector<std::wstring> remoteNames(const std::wstring& root, const std::atomic_bool& stop)
	{
		const auto names = query(root, {L"remote"}, stop);
		std::vector<std::wstring> result;
		for (size_t pos = 0; pos < names.size();)
			result.push_back(GitWorkspace::fromUtf8(trimLine(field(names, pos, '\n'))));
		return result;
	}

	std::set<std::wstring> resolveLogHashes(const std::wstring& root, std::wstring input, const std::atomic_bool& cancel)
	{
		for (auto& ch : input) if (ch == L',' || ch == L';') ch = L' ';
		std::wistringstream words(input);
		std::set<std::wstring> prefixes;
		for (std::wstring prefix; words >> prefix;) {
			if (prefix.size() < 7 || prefix.size() > 64 ||
				prefix.find_first_not_of(L"0123456789abcdefABCDEF") != std::wstring::npos) return {};
			std::transform(prefix.begin(), prefix.end(), prefix.begin(), [](wchar_t ch) {
				return ch >= L'A' && ch <= L'F' ? ch + (L'a' - L'A') : ch;
			});
			prefixes.insert(std::move(prefix));
		}
		std::string objects;
		for (const auto& prefix : prefixes)
			objects += query(root, {L"rev-parse", L"--disambiguate=" + prefix}, cancel);
		if (objects.empty()) return {};
		auto types = query(root, {L"cat-file", L"--batch-check=%(objectname) %(objecttype)"}, cancel, objects);
		std::set<std::wstring> matches;
		for (size_t offset = 0; offset < types.size();) {
			const auto entry = field(types, offset, '\n');
			const auto space = entry.find(' ');
			if (space != std::string::npos && entry.substr(space + 1) == "commit")
				matches.insert(GitWorkspace::fromUtf8(entry.substr(0, space)));
		}
		return matches;
	}

	std::wstring authorEmail(const std::wstring& root, const std::atomic_bool& stop)
	{
		auto identity = runGit(root, {L"var", L"GIT_AUTHOR_IDENT"}, stop);
		if (identity.cancelled) throw std::runtime_error("Cancelled");
		if (identity.exitCode) return {};
		const auto email = identity.output.rfind('<'), end = identity.output.rfind('>');
		if (email == std::string::npos || end == std::string::npos || email >= end) return {};
		return GitWorkspace::fromUtf8(identity.output.substr(email + 1, end - email - 1));
	}

	void addFilter(std::vector<std::wstring>& args, const GitWorkspace::LogFilter& filter,
		const std::wstring& root, const std::atomic_bool& stop)
	{
		if (filter.order == GitWorkspace::LogOrder::FirstParent) args.push_back(L"--first-parent");
		if (filter.noMerges) args.push_back(L"--no-merges");
		if (!filter.text.empty()) args.push_back(L"--grep=" + filter.text);
		for (const auto& user : filter.authors) {
			auto name = user;
			if (user == L"me") {
				const auto email = authorEmail(root, stop);
				if (email.empty()) throw std::runtime_error("No Git author is configured for this repository.");
				name = L"<" + email + L">";
			}
			// Git applies its grep syntax to author patterns too. A name
			// selected from the list is literal even with message regex enabled.
			std::wstring pattern = L"--author=";
			for (wchar_t ch : name) {
				if (filter.regex && wcschr(L"\\.^$|()[]{}*+?", ch)) pattern += L'\\';
				pattern += ch;
			}
			args.push_back(std::move(pattern));
		}
		args.push_back(filter.regex ? L"--extended-regexp" : L"--fixed-strings");
		if (!filter.matchCase) args.push_back(L"--regexp-ignore-case");
		if (!filter.after.empty()) args.push_back(L"--since=" + filter.after);
		if (!filter.before.empty()) args.push_back(L"--until=" + filter.before);
		args.push_back(L"--stdin");
		args.push_back(L"--");
		for (const auto& path : filter.paths) args.push_back(L":(literal)" + path);
	}

	std::shared_ptr<const GitWorkspace::FilteredGraph> filteredGraph(const std::wstring& root,
		const std::string& revisions, const GitWorkspace::LogFilter& filter, const wchar_t* sort, const std::atomic_bool& cancel)
	{
		using namespace GitWorkspace;
		// Keep Git's ordering and reuse it for every page. The projected links
		// are independent of the actual parents used for comparisons.
		std::vector<std::wstring> args{L"log", L"--no-show-signature", L"-z", sort, L"--encoding=UTF-8", L"--format=%H"};
		addFilter(args, filter, root, cancel);
		auto matches = query(root, args, cancel, revisions);
		auto result = std::make_shared<FilteredGraph>();
		for (size_t offset = 0; offset < matches.size();) {
			if (cancel) throw std::runtime_error("Cancelled");
			result->push_back({field(matches, offset, '\0'), {}});
		}
		if (result->size() < 2) return result;
		// The strings in the finished vector and topology outlive these views.
		std::unordered_map<std::string_view, size_t> visible;
		visible.reserve(result->size());
		for (size_t i = 0; i < result->size(); ++i) visible.emplace((*result)[i].hash, i);

		// Read only hashes and edges, not every commit message. Reverse
		// topological order lets hidden chains share their ancestor vectors.
		std::vector<std::wstring> walk{L"rev-list", L"--parents", L"--topo-order", L"--reverse"};
		if (filter.order == LogOrder::FirstParent) walk.push_back(L"--first-parent");
		walk.insert(walk.end(), {L"--stdin", L"--"});
		const auto topology = query(root, std::move(walk), cancel, revisions);
		using Ancestors = std::vector<size_t>;
		std::unordered_map<std::string_view, std::shared_ptr<const Ancestors>> nearest;
		std::string_view lines(topology);
		while (!lines.empty()) {
			if (cancel) throw std::runtime_error("Cancelled");
			const auto eol = lines.find('\n');
			if (eol == std::string_view::npos) throw std::runtime_error("Incomplete Git output.");
			auto row = lines.substr(0, eol);
			lines.remove_prefix(eol + 1);
			const auto hash = row.substr(0, row.find(' '));
			row.remove_prefix(hash.size());
			const auto match = visible.find(hash);
			if (match == visible.end() && row.size() > 1 && row.find(' ', 1) == std::string_view::npos) {
				// A hidden linear commit inherits its parent's entire frontier.
				const auto link = nearest.find(row.substr(1));
				if (link != nearest.end()) {
					auto ancestors = link->second;
					nearest.emplace(hash, std::move(ancestors));
					continue;
				}
			}
			Ancestors parents;
			std::unordered_map<size_t, bool> direct;
			auto add = [&](size_t index, bool adjacent) {
				auto inserted = direct.emplace(index, adjacent);
				if (inserted.second) parents.push_back(index);
				else if (adjacent) inserted.first->second = true;
			};
			while (!row.empty()) {
				row.remove_prefix(1);
				const auto parent = row.substr(0, row.find(' '));
				row.remove_prefix(parent.size());
				const auto shown = visible.find(parent);
				if (shown != visible.end()) add(shown->second, true);
				else {
					const auto hidden = nearest.find(parent);
					if (hidden != nearest.end())
						for (auto ancestor : *hidden->second) add(ancestor, false);
				}
				if (filter.order == LogOrder::FirstParent) break;
			}
			if (match != visible.end()) {
				auto& edges = (*result)[match->second].parents;
				for (auto parent : parents) edges.push_back({fromUtf8((*result)[parent].hash), !direct.at(parent)});
			} else if (!parents.empty()) {
				nearest.emplace(hash, std::make_shared<Ancestors>(std::move(parents)));
			}
		}
		return result;
	}
}

bool GitWorkspace::textBytes(const std::string& bytes)
{
	return bytes.find('\0') == std::string::npos && (bytes.empty() ||
		MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0) > 0);
}

std::wstring GitWorkspace::fromUtf8(const std::string& value)
{
	if (value.empty()) return {};
	int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
	if (!size) throw std::runtime_error("Git returned text that cannot be decoded as UTF-8.");
	std::wstring result(size, 0);
	MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), &result[0], size);
	return result;
}

std::wstring GitWorkspace::worktreeRoot(const std::wstring& folder, const std::atomic_bool& cancel)
{
	return fromUtf8(trimLine(query(folder, {L"rev-parse", L"--show-toplevel"}, cancel)));
}

namespace
{
	std::wstring operationHead(const std::wstring& root, GitWorkspace::Operation operation, const std::atomic_bool& stop)
	{
		using namespace GitWorkspace;
		const auto name = operation == Operation::Merge ? L"MERGE_HEAD" :
			operation == Operation::Rebase ? L"REBASE_HEAD" :
			operation == Operation::CherryPick ? L"CHERRY_PICK_HEAD" : nullptr;
		if (!name) return {};
		auto value = runGit(root, {L"rev-parse", L"--verify", L"--quiet", name}, stop);
		if (value.exitCode == 1 && !value.cancelled && value.error.empty()) return {};
		return fromUtf8(trimLine(checkGit(std::move(value))));
	}

	void labelMerge(GitWorkspace::Snapshot& snapshot, const std::filesystem::path& directory,
		const std::vector<GitWorkspace::Ref>& refs)
	{
		if (snapshot.mergeHead.empty()) return;
		snapshot.mergeName = snapshot.mergeHead.substr(0, 10);
		if (snapshot.operation != GitWorkspace::Operation::Merge) return;
		std::ifstream input(directory / L"MERGE_MSG", std::ios::binary);
		std::string message;
		std::getline(input, message);
		const auto start = message.find('\'');
		const auto end = start == std::string::npos ? start : message.find('\'', start + 1);
		const auto preferred = end == std::string::npos ? std::wstring() : GitWorkspace::fromUtf8(message.substr(start + 1, end - start - 1));
		std::vector<std::wstring> local, remote;
		for (const auto& ref : refs) {
			if (ref.hash != snapshot.mergeHead || (!ref.local() && !ref.remote())) continue;
			const auto name = ref.shortName();
			if (name == preferred) { snapshot.mergeName = name; return; }
			(ref.local() ? local : remote).push_back(name);
		}
		const auto& choices = local.empty() ? remote : local;
		if (choices.size() == 1) snapshot.mergeName = choices.front();
	}

	std::unordered_map<std::wstring, std::string> conflictEntries(const std::wstring& root, bool resolved,
		const std::atomic_bool& stop, const std::wstring& index = {})
	{
		const auto data = checkGit(runGit(root, {L"ls-files", resolved ? L"--resolve-undo" : L"--unmerged", L"-z"}, stop, {}, index));
		std::unordered_map<std::wstring, std::string> result;
		for (size_t offset = 0; offset < data.size();) {
			const auto start = offset;
			field(data, offset, '\t');
			const auto path = GitWorkspace::fromUtf8(field(data, offset, '\0'));
			result[path].append(data, start, offset - start);
		}
		return result;
	}

	std::vector<GitWorkspace::Ref> repositoryRefs(const std::wstring& root, const std::atomic_bool& stop, bool includeTags)
	{
		using namespace GitWorkspace;
		std::vector<std::wstring> args{L"for-each-ref",
			L"--format=%(refname)%00%(objectname)%00%(objecttype)%00%(*objectname)%00%(*objecttype)%00%(upstream)%00"
			L"%(upstream:remotename)%00%(upstream:remoteref)%00%(push:remotename)%00%(push:remoteref)%00%(worktreepath)%00%(symref)",
			L"refs/heads", L"refs/remotes"};
		if (includeTags) args.push_back(L"refs/tags");
		const auto refs = query(root, std::move(args), stop);
		std::vector<Ref> result;
		for (size_t offset = 0; offset < refs.size();) {
			const auto next = [&] { return fromUtf8(field(refs, offset, '\0')); };
			Ref ref;
			ref.name = next();
			ref.hash = next();
			const auto type = next(), peeled = next(), peeledType = next();
			ref.upstream = next();
			ref.trackingRemote = next();
			ref.trackingRef = next();
			ref.pushRemote = next();
			ref.pushRef = next();
			ref.worktree = next();
			if (!trimLine(field(refs, offset, '\n')).empty()) continue;
			if (type != L"commit") {
				if (peeledType != L"commit") continue;
				ref.hash = peeled;
			}
			result.push_back(std::move(ref));
		}
		return result;
	}

	void readSnapshotState(GitWorkspace::Snapshot& result, const std::atomic_bool& cancel, bool full)
	{
		using namespace GitWorkspace;
		result.operation = operationAt(result.gitDirectory);
		if (full) result.remotes = remoteNames(result.root, cancel);
		auto status = query(result.root, {L"status", L"--porcelain=v2", L"-z", L"--branch", L"--untracked-files=all"}, cancel);
		size_t offset = 0;

		while (offset < status.size())
		{
			auto record = field(status, offset, '\0');
			if (record.compare(0, 14, "# branch.head ") == 0) result.branch = fromUtf8(record.substr(14));
			else if (record.compare(0, 13, "# branch.oid ") == 0 && record != "# branch.oid (initial)") result.head = fromUtf8(record.substr(13));
			if (record.empty() || record[0] == '#') continue;
			Change change;
			if (record[0] == '?') { change.path = fromUtf8(record.substr(2)); change.index = change.worktree = '?'; }
			else if (record[0] == '1' || record[0] == '2' || record[0] == 'u')
			{
				size_t cursor = 2;
				auto xy = field(record, cursor, ' ');
				if (xy.size() != 2) throw std::runtime_error("Invalid Git file status.");
				change.index = xy[0]; change.worktree = xy[1]; change.conflict = record[0] == 'u';
				int fields = record[0] == 'u' ? 8 : record[0] == '2' ? 7 : 6;
				for (int n = 0; n < fields; ++n) field(record, cursor, ' ');
				change.path = fromUtf8(record.substr(cursor));
				if (record[0] == '2') change.originalPath = fromUtf8(field(status, offset, '\0'));
			}
			else if (record[0] == '!') continue;
			else throw std::runtime_error("Unsupported Git status record.");
			result.changes.push_back(std::move(change));
		}
		if (result.operation != Operation::None) result.resolved = conflictEntries(result.root, true, cancel);
		if (full) result.refs = repositoryRefs(result.root, cancel, true);
		if (result.operation != Operation::None) {
			result.mergeHead = operationHead(result.root, result.operation, cancel);
			if (!full && result.operation == Operation::Merge && !result.mergeHead.empty()) {
				const auto refs = repositoryRefs(result.root, cancel, true);
				labelMerge(result, result.gitDirectory, refs);
			} else {
				labelMerge(result, result.gitDirectory, result.refs);
			}
		}
	}
}

GitWorkspace::Snapshot GitWorkspace::readRepository(const std::wstring& folder, const std::atomic_bool& cancel)
{
	Snapshot result;
	const auto paths = query(folder, {L"rev-parse", L"--show-toplevel", L"--absolute-git-dir", L"--git-common-dir"}, cancel);
	size_t nextPath = 0;
	result.root = fromUtf8(trimLine(field(paths, nextPath, '\n')));
	result.gitDirectory = fromUtf8(trimLine(field(paths, nextPath, '\n')));
	auto commonDirectory = std::filesystem::path(fromUtf8(trimLine(field(paths, nextPath, '\n'))));
	if (commonDirectory.is_relative())
		commonDirectory = std::filesystem::absolute(std::filesystem::path(folder) / commonDirectory);
	result.commonDirectory = commonDirectory.lexically_normal().wstring();
	readSnapshotState(result, cancel, true);
	return result;
}

GitWorkspace::Snapshot GitWorkspace::readWorkingState(const std::wstring& root, const std::wstring& gitDirectory,
	const std::atomic_bool& cancel)
{
	Snapshot result;
	result.root = root;
	result.gitDirectory = gitDirectory;
	readSnapshotState(result, cancel, false);
	return result;
}

bool GitWorkspace::repositoryRefsChanged(const std::wstring& root, const std::vector<Ref>& previous,
	const std::atomic_bool& cancel)
{
	const auto current = repositoryRefs(root, cancel, true);
	return !std::equal(current.begin(), current.end(), previous.begin(), previous.end(), [](const Ref& a, const Ref& b) {
		return a.name == b.name && a.hash == b.hash && a.upstream == b.upstream && a.worktree == b.worktree &&
			a.trackingRemote == b.trackingRemote && a.trackingRef == b.trackingRef && a.pushRemote == b.pushRemote && a.pushRef == b.pushRef;
	});
}

std::vector<std::wstring> GitWorkspace::logAuthors(const std::wstring& root, const std::atomic_bool& stop)
{
	const auto data = query(root, {L"shortlog", L"--summary", L"--all", L"--"}, stop);
	std::vector<std::wstring> users;
	for (size_t start = 0; start < data.size();) {
		const auto line = field(data, start, '\n');
		const auto name = line.find('\t');
		if (name != std::string::npos && name + 1 < line.size()) users.push_back(fromUtf8(line.substr(name + 1)));
	}
	return users;
}

std::vector<std::wstring> GitWorkspace::trackedPaths(const std::wstring& root, const std::atomic_bool& stop)
{
	const auto data = query(root, {L"ls-files", L"--cached", L"-z", L"--"}, stop);
	std::vector<std::wstring> paths;
	for (size_t start = 0; start < data.size();) {
		if (stop) throw std::runtime_error("Cancelled");
		auto path = fromUtf8(field(data, start, '\0'));
		if (paths.empty() || paths.back() != path) paths.push_back(std::move(path));
	}
	return paths;
}

std::shared_ptr<const GitWorkspace::LogHighlights> GitWorkspace::readLogHighlights(const std::wstring& root,
	const std::vector<std::wstring>& tips, const std::wstring& head, bool filtered, const std::wstring& cherryBase,
	const std::wstring& cherryTip, const std::atomic_bool& stop)
{
	auto marks = std::make_shared<LogHighlights>();
	marks->myEmail = authorEmail(root, stop);
	// An unfiltered log walks from HEAD incrementally. A filter may hide HEAD
	// or its children, so classify the remaining tips together in one walk.
	if (filtered && !head.empty() && !tips.empty()) {
		marks->classified = true;
		std::string input;
		for (const auto& tip : tips) if (tip != head) input += utf8(tip) + '\n';
		if (!input.empty()) {
			input += "^" + utf8(head) + '\n';
			auto outside = query(root, {L"rev-list", L"--stdin", L"--"}, stop, input);
			for (size_t offset = 0; offset < outside.size();)
				marks->outsideHead.emplace(fromUtf8(field(outside, offset, '\n')));
		}
	}
	if (!cherryBase.empty() && !cherryTip.empty()) {
		auto compared = query(root, {L"cherry", L"--abbrev=64", cherryBase, cherryTip}, stop);
		for (size_t offset = 0; offset < compared.size();) {
			auto change = field(compared, offset, '\n');
			if (change.compare(0, 2, "+ ") == 0) marks->notPicked.emplace(fromUtf8(change.substr(2)));
		}
	}
	return marks;
}

GitWorkspace::History GitWorkspace::readHistory(const std::wstring& root, const std::vector<std::wstring>& tips,
	const LogFilter& filter, size_t skip, const std::atomic_bool& cancel, std::shared_ptr<const FilteredGraph> graph, size_t batchSize)
{
	History result;
	if (tips.empty()) return result;
	// This is a fetch batch, not a history limit. The view asks for subsequent
	// batches while scrolling. Object IDs keep the page boundary stable when a
	// different Git client moves a branch during the query.
	// Do not ask Git to rewrite %P when a path filter hides part of the ancestry.
	const auto sort = filter.order == LogOrder::Topological ? L"--topo-order" : L"--date-order";
	std::vector<std::wstring> args{L"log", L"-z", L"--no-show-signature", L"--encoding=UTF-8", L"--date=iso-strict",
		L"--format=%H%x00%P%x00%an%x00%ad%x00%s%x00%D%x00%aE%x00%cd%x00%ct"};
	const auto hashes = graph ? std::set<std::wstring>{} : resolveLogHashes(root, filter.text, cancel);
	std::string revisions;
	if (!graph) {
		const auto distinct = hashes.empty() ? std::set<std::wstring>(tips.begin(), tips.end()) : hashes;
		for (const auto& tip : distinct) revisions += utf8(tip) + '\n';
		if (hashes.empty() && (filter.filtered() || filter.noMerges))
			graph = filteredGraph(root, revisions, filter, sort, cancel);
	}
	result.graph = graph;
	size_t expected = 0;
	if (graph) {
		if (skip >= graph->size()) return result;
		expected = (std::min)(batchSize, graph->size() - skip);
		result.more = expected < graph->size() - skip;
		revisions.clear();
		for (size_t i = 0; i < expected; ++i) revisions += (*graph)[skip + i].hash + '\n';
		args.insert(args.end(), {L"--no-walk=unsorted", L"--stdin", L"--"});
	} else {
		args.insert(args.end(), {sort, L"--max-count=" + std::to_wstring(batchSize + 1), L"--skip=" + std::to_wstring(skip)});
		if (!hashes.empty()) {
			if (!skip) result.exactTips.assign(hashes.begin(), hashes.end());
			args.insert(args.end(), {L"--no-walk=sorted", L"--stdin", L"--"});
		} else addFilter(args, filter, root, cancel);
	}
	auto history = query(root, args, cancel, revisions);
	size_t offset = 0;
	while (offset < history.size())
	{
		Commit commit;
		if (cancel) throw std::runtime_error("Cancelled");
		auto hash = field(history, offset, '\0');
		commit.hash = fromUtf8(hash);
		commit.parents = fromUtf8(field(history, offset, '\0'));
		commit.author = fromUtf8(field(history, offset, '\0'));
		commit.date = fromUtf8(field(history, offset, '\0'));
		commit.subject = fromUtf8(field(history, offset, '\0'));
		commit.refs = fromUtf8(field(history, offset, '\0'));
		commit.authorEmail = fromUtf8(field(history, offset, '\0'));
		commit.committedAt = fromUtf8(field(history, offset, '\0'));
		commit.timestamp = std::stoll(field(history, offset, '\0'));
		if (result.commits.size() == batchSize) { result.more = true; break; }
		if (graph) {
			const auto position = result.commits.size();
			if (position >= expected || (*graph)[skip + position].hash != hash)
				throw std::runtime_error("Commit history changed while filtering. Refresh the repository.");
			commit.graphParents = (*graph)[skip + position].parents;
		} else {
			std::wistringstream parents(commit.parents);
			for (std::wstring parent; parents >> parent;) {
				if (hashes.empty() || hashes.count(parent)) commit.graphParents.push_back({parent, false});
				if (filter.order == LogOrder::FirstParent) break;
			}
		}
		result.commits.push_back(std::move(commit));
	}
	if (graph && result.commits.size() != expected)
		throw std::runtime_error("Incomplete Git output.");
	return result;
}

namespace
{
	std::vector<GitWorkspace::CommitFile> changedFiles(const std::string& files, const std::wstring& before, const std::wstring& after)
	{
		using namespace GitWorkspace;
		std::vector<CommitFile> changes;
		for (size_t offset = 0; offset < files.size();) {
			CommitFile file;
			file.status = fromUtf8(field(files, offset, '\0'));
			file.path = fromUtf8(field(files, offset, '\0'));
			if (!file.status.empty() && (file.status.front() == L'R' || file.status.front() == L'C')) {
				file.originalPath = std::move(file.path);
				file.path = fromUtf8(field(files, offset, '\0'));
			}
			file.parent = before;
			file.revision = after;
			changes.push_back(std::move(file));
		}
		return changes;
	}
}

std::vector<GitWorkspace::CommitFile> GitWorkspace::compareRevisions(const std::wstring& root,
	const std::wstring& before, const std::wstring& after, const std::atomic_bool& cancel)
{
	std::vector<std::wstring> args{L"diff-tree", L"--no-ext-diff", L"--no-textconv", L"--root", L"--no-commit-id", L"-r", L"-z", L"--name-status", L"-M"};
	if (!before.empty()) args.push_back(before);
	args.push_back(after); args.push_back(L"--");
	return changedFiles(query(root, args, cancel), before, after);
}

std::vector<GitWorkspace::CommitFile> GitWorkspace::compareToWorkingTree(const std::wstring& root,
	const std::wstring& hash, const std::atomic_bool& stop)
{
	return changedFiles(query(root, {L"diff", L"--no-ext-diff", L"--no-textconv", L"-z", L"--name-status",
		L"-M", hash, L"--"}, stop), hash, {});
}

GitWorkspace::CommitDetails GitWorkspace::readCommitDetails(const std::wstring& root, const Commit& commit, const std::atomic_bool& cancel)
{
	CommitDetails result;
	// Log parents may be rewritten by a path filter. Read the actual parent
	// links and the fields used by the details panel from the same object.
	const auto raw = query(root, {L"show", L"--no-patch", L"--no-show-signature", L"--no-notes", L"--encoding=UTF-8",
		L"--format=%P%x00%an%x00%ae%x00%ai%x00%cn%x00%ce%x00%ci%x00%B%x00", commit.hash, L"--"}, cancel);
	size_t position = 0;
	std::wistringstream parents(fromUtf8(field(raw, position, '\0')));
	for (std::wstring parent; parents >> parent;) result.parents.push_back(parent);
	for (auto* value : {&result.author, &result.authorEmail, &result.authoredAt, &result.committer,
		&result.committerEmail, &result.committedAt, &result.message})
		*value = fromUtf8(field(raw, position, '\0'));
	auto bases = result.parents;
	if (bases.empty()) bases.push_back(L"");
	for (const auto& parent : bases) {
		auto changes = compareRevisions(root, parent, commit.hash, cancel);
		result.files.insert(result.files.end(), std::make_move_iterator(changes.begin()), std::make_move_iterator(changes.end()));
	}
	// The merge overview contains files changed relative to every parent.
	// Per-parent comparisons remain separate for Show Changes to Parents.
	std::map<std::wstring, std::vector<const CommitFile*>> byPath;
	for (const auto& file : result.files) byPath[file.path].push_back(&file);
	for (const auto& entry : byPath) {
		if (entry.second.size() != bases.size()) continue;
		CommitFile combined = *entry.second.front();
		combined.combined = bases.size() > 1;
		if (combined.combined) combined.parent.clear();
		auto kind = [](const CommitFile& file) { wchar_t value = file.status[0]; return value == L'A' || value == L'D' || value == L'R' ? value : L'M'; };
		wchar_t type = kind(combined); bool same = true, deleted = type == L'D', sameOrigin = true;
		for (const auto* file : entry.second) {
			same = same && kind(*file) == type; deleted = deleted || kind(*file) == L'D';
			sameOrigin = sameOrigin && file->originalPath == combined.originalPath;
		}
		if (!same || (type == L'R' && !sameOrigin)) {
			combined.status = deleted ? L"D" : L"M"; combined.originalPath.clear();
		}
		result.combinedFiles.push_back(std::move(combined));
	}
	return result;
}

GitWorkspace::DiffRequest GitWorkspace::commitDiff(const std::wstring& root, const CommitFile& file)
{
	const auto& parent = file.parent;
	const auto& revision = file.revision;
	DiffRequest request;
	request.root = root;
	request.combined = file.combined;
	request.left = {file.status.front() == L'A' ? L"" : parent, file.originalPath.empty() ? file.path : file.originalPath,
		file.combined ? L"Parents" : parent.empty() ? L"Empty" : parent.substr(0, 10)};
	request.right = {file.status.front() == L'D' && !file.combined ? L"" : revision, file.path, revision.substr(0, 10)};
	return request;
}

GitWorkspace::CommitDetails GitWorkspace::readSelectedCommits(const std::wstring& root,
	const std::vector<Commit>& commits, const std::atomic_bool& cancel)
{
	if (commits.empty()) return {};
	if (commits.size() == 1) return readCommitDetails(root, commits.front(), cancel);

	CommitDetails result;
	std::list<CommitFile> changes;
	std::vector<std::wstring> messages;
	std::map<std::wstring, std::list<std::list<CommitFile>::iterator>> afterPath;
	for (auto commit = commits.rbegin(); commit != commits.rend(); ++commit) {
		auto details = readCommitDetails(root, *commit, cancel);
		messages.push_back(commit->hash.substr(0, 8) + L"  " + details.author + L"  " + details.authoredAt + L"\n" + details.message);
		for (auto file : details.combinedFiles) {
			// For a selection, compose the first matching before/after paths in
			// log order. A selection can omit intervening commits or span branches.
			if (file.combined) {
				const auto first = std::find_if(details.files.begin(), details.files.end(), [&](const CommitFile& candidate) {
					return candidate.parent == details.parents.front() && candidate.path == file.path;
				});
				if (first != details.files.end()) file = *first;
			}
			auto from = file.status[0] == L'A' ? L"" :
				(file.originalPath.empty() ? file.path : file.originalPath);
			const auto to = file.status[0] == L'D' ? L"" : file.path;
			auto previous = from.empty() ? afterPath.end() : afterPath.find(from);
			if (previous != afterPath.end() && !previous->second.empty()) {
				const auto earlier = previous->second.front();
				previous->second.pop_front();
				from = earlier->status[0] == L'A' ? L"" :
					(earlier->originalPath.empty() ? earlier->path : earlier->originalPath);
				file.parent = earlier->parent;
				changes.erase(earlier);
			}
			if (from.empty() && to.empty()) continue;
			file.status = from.empty() ? L"A" : to.empty() ? L"D" : from == to ? L"M" : L"R";
			file.path = to.empty() ? from : to;
			file.originalPath = file.status == L"R" ? from : L"";
			changes.push_back(std::move(file));
			if (!to.empty()) afterPath[to].push_back(std::prev(changes.end()));
		}
	}
	for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
		if (it != messages.rbegin()) result.message += L"\n\n";
		result.message += *it;
	}
	result.combinedFiles.assign(std::make_move_iterator(changes.begin()), std::make_move_iterator(changes.end()));
	return result;
}

namespace
{
	namespace fs = std::filesystem;
	using namespace GitWorkspace;
	using Stop = const std::atomic_bool&;
	DiffContent shelfComparison(const DiffRequest& request, Stop stop);

	std::wstring gitPath(const std::wstring& root, const std::wstring& name, Stop stop)
	{
		return fromUtf8(trimLine(query(root, {L"rev-parse", L"--path-format=absolute", L"--git-path", name}, stop)));
	}

	std::string readBytes(const fs::path& path)
	{
		std::ifstream stream(path, std::ios::binary);
		if (!stream) throw std::runtime_error("Cannot read " + utf8(path.wstring()));
		return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
	}

	void putBytes(const fs::path& path, const std::string& data)
	{
		std::ofstream stream(path, std::ios::binary | std::ios::trunc);
		if (!stream.write(data.data(), data.size()).flush())
			throw std::runtime_error("Cannot write " + utf8(path.wstring()));
	}

	// Generated names are placed beside the real index. Git can reuse split-index
	// data here, including in linked worktrees, and the final rename stays atomic.
	class TemporaryIndex
	{
	public:
		explicit TemporaryIndex(const fs::path& index)
		{
			wchar_t name[MAX_PATH]{};
			if (!GetTempFileNameW(index.parent_path().c_str(), L"npp", 0, name)) throw std::runtime_error("Cannot create a temporary Git index.");
			path = name;
			if (!DeleteFileW(path.c_str())) throw std::runtime_error("Cannot initialize a temporary Git index.");
		}
		~TemporaryIndex() { DeleteFileW(path.c_str()); }
		TemporaryIndex(const TemporaryIndex&) = delete;
		TemporaryIndex& operator=(const TemporaryIndex&) = delete;
		std::wstring path;
	};

	class IndexTransaction
	{
	public:
		IndexTransaction(const std::wstring& root, Stop stop) :
			index(gitPath(root, L"index", stop)), lock(index + L".lock"), next(index)
		{
			auto handle = CreateFileW(lock.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (handle == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot lock the repository index. Check whether another Git operation is running.");
			CloseHandle(handle);
			try {
				if (fs::exists(index)) fs::copy_file(index, next.path);
			} catch (...) {
				DeleteFileW(lock.c_str());
				throw;
			}
		}
		~IndexTransaction() { if (!_installed) DeleteFileW(lock.c_str()); }
		IndexTransaction(const IndexTransaction&) = delete;
		IndexTransaction& operator=(const IndexTransaction&) = delete;

		void prepare()
		{
			if (!CopyFileW(next.path.c_str(), lock.c_str(), FALSE))
				throw std::runtime_error("Cannot prepare the replacement Git index.");
		}
		void install()
		{
			if (!MoveFileExW(lock.c_str(), index.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
				throw std::runtime_error("Cannot install the prepared Git index.");
			_installed = true;
		}

		const std::wstring index, lock;
		TemporaryIndex next;
	private:
		bool _installed = false;
	};

	std::string inIndex(const std::wstring& root, const std::wstring& index, std::vector<std::wstring> args,
		Stop stop, const std::string& input = {})
	{
		return checkGit(runGit(root, std::move(args), stop, input, index, true));
	}

	std::vector<std::wstring> pathsOf(const std::vector<FileChoice>& files)
	{
		std::set<std::wstring> seen;
		for (const auto& choice : files) {
			seen.insert(choice.change.path);
			if (!choice.change.originalPath.empty()) seen.insert(choice.change.originalPath);
		}
		return {seen.begin(), seen.end()};
	}

	std::string pathList(const std::vector<std::wstring>& paths)
	{
		std::string encoded;
		for (const auto& path : paths) encoded += utf8(path) + '\0';
		return encoded;
	}

	struct IndexEntry {
		std::string mode, hash;
		bool present() const { return !mode.empty(); }
		bool regular() const { return mode == "100644" || mode == "100755"; }
	};

	IndexEntry indexed(const std::wstring& root, const std::wstring& path, Stop stop, const std::wstring& index = {})
	{
		auto output = checkGit(runGit(root, {L"--literal-pathspecs", L"ls-files", L"--stage", L"-z", L"--", path}, stop, {}, index));
		if (output.empty()) return {};
		size_t cursor = 0;
		auto mode = field(output, cursor, ' ');
		auto hash = field(output, cursor, ' ');
		if (field(output, cursor, '\t') != "0") throw std::runtime_error("Resolve the file conflict first.");
		return {std::move(mode), std::move(hash)};
	}

	IndexEntry committed(const std::wstring& root, const std::wstring& revision, const std::wstring& path, Stop stop)
	{
		if (revision.empty()) return {};
		const auto output = query(root, {L"--literal-pathspecs", L"ls-tree", L"-z", revision, L"--", path}, stop);
		if (output.empty()) return {};
		size_t cursor = 0;
		auto mode = field(output, cursor, ' ');
		field(output, cursor, ' ');
		return {std::move(mode), field(output, cursor, '\t')};
	}

	std::string fileBytes(const std::wstring& root, const std::wstring& path, const IndexEntry& file, bool smudge, Stop stop)
	{
		if (!file.regular()) return {};
		auto hash = fromUtf8(file.hash);
		return smudge ? query(root, {L"cat-file", L"--filters", L"--path=" + path, hash}, stop) :
			query(root, {L"cat-file", L"blob", hash}, stop);
	}

	void verifyHead(const Snapshot& snapshot, Stop stop)
	{
		if (currentHead(snapshot.root, stop) != snapshot.head)
			throw std::runtime_error("HEAD changed. Review the selection again before retrying.");
	}

	void headIndex(const Snapshot& snapshot, const std::wstring& index, Stop stop)
	{
		inIndex(snapshot.root, index, {L"read-tree", snapshot.head.empty() ? L"--empty" : snapshot.head}, stop);
	}

	std::wstring indexTree(const Snapshot& snapshot, const std::wstring& index, Stop stop)
	{
		return fromUtf8(trimLine(inIndex(snapshot.root, index, {L"write-tree"}, stop)));
	}

	void applyChoices(const Snapshot& snapshot, const std::wstring& index, const std::vector<FileChoice>& files,
		ChangeSide side, Stop stop, std::wstring* workingTree = nullptr)
	{
		const auto paths = pathsOf(files);
		if (paths.empty()) return;
		const int hashLength = fromUtf8(trimLine(query(snapshot.root, {L"rev-parse", L"--show-object-format"}, stop))) == L"sha256" ? 64 : 40;
		std::string entries;
		for (const auto& path : paths) {
			const auto current = indexed(snapshot.root, path, stop, index);
			const auto attributes = GetFileAttributesW((fs::path(snapshot.root) / path).c_str());
			// git add -A rejects a pathspec which is absent from both disk and index.
			if (!current.present() && attributes == INVALID_FILE_ATTRIBUTES) continue;
			entries += utf8(path) + '\0';
		}
		if (!entries.empty() && side != ChangeSide::Staged)
			inIndex(snapshot.root, index, {L"--literal-pathspecs", L"add", L"-A", L"--pathspec-from-file=-", L"--pathspec-file-nul"}, stop, entries);

		if (workingTree) *workingTree = indexTree(snapshot, index, stop);
		entries.clear();
		for (const auto& file : files) {
			if (file.change.conflict) throw std::runtime_error("Resolve the file conflict first.");
			if (!file.partial) continue;
			const auto observed = readChange(snapshot, file.change, side, stop);
			if (!observed.text || observed.beforeEncoding != file.partial->beforeEncoding || observed.afterEncoding != file.partial->afterEncoding ||
				observed.before.bytes != file.partial->before || observed.after.bytes != file.partial->after)
				throw std::runtime_error("The file changed after lines were selected. Review the selection again.");
			const auto mode = side == ChangeSide::Staged ? indexed(snapshot.root, file.change.path, stop) :
				indexed(snapshot.root, file.change.path, stop, index);
			const auto beforePath = file.change.originalPath.empty() ? file.change.path : file.change.originalPath;
			const auto old = side == ChangeSide::Unstaged ? indexed(snapshot.root, beforePath, stop) :
				committed(snapshot.root, snapshot.head, beforePath, stop);
			if (!mode.present() && !old.present()) throw std::runtime_error("The selected file no longer exists.");
			if (file.partial->result.empty() && ((side == ChangeSide::Staged && !old.present()) || !mode.present())) {
				entries += "0 " + std::string(hashLength, '0') + "\t" + utf8(file.change.path) + '\0';
			} else {
				const bool canonical = side == ChangeSide::Staged;
				const auto blob = trimLine(query(snapshot.root, {L"hash-object", L"-w", canonical ? L"--no-filters" : L"--path=" + file.change.path, L"--stdin"},
					stop, encodeText(file.partial->result, observed.afterEncoding)));
				entries += (mode.present() ? mode.mode : old.mode) + " " + blob + "\t" + utf8(file.change.path) + '\0';
			}
		}
		if (!entries.empty()) inIndex(snapshot.root, index, {L"update-index", L"-z", L"--index-info"}, stop, entries);
	}

	void resetPaths(const Snapshot& snapshot, const std::wstring& index, const std::wstring& tree,
		const std::vector<std::wstring>& paths, Stop stop)
	{
		if (paths.empty()) return;
		inIndex(snapshot.root, index, {L"--literal-pathspecs", L"reset", L"-q", tree,
			L"--pathspec-from-file=-", L"--pathspec-file-nul"}, stop, pathList(paths));
	}

}

std::string GitWorkspace::gitCommand(const std::wstring& root, std::vector<std::wstring> arguments, Stop stop, const std::string& input)
{
	return checkGit(runGit(root, std::move(arguments), stop, input, {}, true));
}

std::wstring GitWorkspace::currentHead(const std::wstring& root, Stop stop)
{
	auto result = runGit(root, {L"rev-parse", L"--verify", L"--quiet", L"HEAD"}, stop);
	if (!result.cancelled && result.exitCode == 1 && result.error.empty()) return {};
	return fromUtf8(trimLine(checkGit(std::move(result))));
}

std::wstring GitWorkspace::resolveCommit(const std::wstring& root, const std::wstring& name, Stop stop, bool allowMissing)
{
	std::vector<std::wstring> args{L"rev-parse", L"--verify"};
	if (allowMissing) args.push_back(L"--quiet");
	args.insert(args.end(), {L"--end-of-options", name + L"^{commit}"});
	auto result = runGit(root, args, stop);
	if (allowMissing && !result.cancelled && result.exitCode == 1) return {};
	return fromUtf8(trimLine(checkGit(std::move(result))));
}

bool GitWorkspace::ancestorOf(const std::wstring& root, const std::wstring& from, const std::wstring& to, Stop stop)
{
	auto result = runGit(root, {L"merge-base", L"--is-ancestor", from, to}, stop);
	if (!result.cancelled && result.exitCode == 1) return false;
	checkGit(std::move(result));
	return true;
}

std::vector<GitWorkspace::Worktree> GitWorkspace::readWorktrees(const std::wstring& root, Stop stop)
{
	std::vector<Worktree> result;
	const auto bytes = query(root, {L"worktree", L"list", L"--porcelain", L"-z"}, stop);
	for (size_t offset = 0; offset < bytes.size();) {
		const auto value = fromUtf8(field(bytes, offset, '\0'));
		if (value.empty()) continue;
		const auto space = value.find(L' ');
		const auto key = value.substr(0, space);
		const auto text = space == std::wstring::npos ? L"" : value.substr(space + 1);
		if (key == L"worktree") {
			Worktree entry;
			entry.path = text;
			entry.main = result.empty();
			std::error_code error;
			entry.current = fs::equivalent(root, text, error);
			result.push_back(std::move(entry));
		} else if (!result.empty()) {
			auto& entry = result.back();
			if (key == L"HEAD") entry.hash = text;
			else if (key == L"branch") entry.ref = text;
			else if (key == L"locked") { entry.locked = true; entry.lockReason = text; }
			else if (key == L"prunable") { entry.prunable = true; entry.pruneReason = text; }
			else if (key == L"bare") entry.bare = true;
		}
	}
	return result;
}

std::vector<std::wstring> GitWorkspace::recentBranches(const Snapshot& source, Stop stop)
{
	if (source.head.empty()) return {};
	// The reflog belongs to this worktree. Branches may have been deleted or
	// renamed since the checkout, and a detached checkout has no local branch.
	auto history = runGit(source.root, {L"reflog", L"show", L"--max-count=50", L"--format=%gs",
		L"--grep-reflog=^checkout: moving from ", L"HEAD", L"--"}, stop);
	if (history.cancelled) throw std::runtime_error("Cancelled");
	if (history.exitCode) return {};
	std::unordered_set<std::wstring> available;
	for (const auto& ref : source.refs) if (ref.local()) available.insert(ref.name);
	std::vector<std::wstring> result;
	std::wstring previous;
	for (size_t offset = 0; offset < history.output.size() && result.size() < 5;) {
		const auto entry = fromUtf8(trimLine(field(history.output, offset, '\n')));
		const auto to = entry.rfind(L" to ");
		constexpr wchar_t from[] = L"checkout: moving from ";
		if (to == std::wstring::npos || entry.compare(0, std::size(from) - 1, from) != 0) continue;
		if (previous.empty()) previous = L"refs/heads/" + entry.substr(std::size(from) - 1, to - (std::size(from) - 1));
		auto name = L"refs/heads/" + entry.substr(to + 4);
		if (available.erase(name)) result.push_back(std::move(name));
	}
	if (result.size() < 5 && available.count(previous)) result.push_back(previous);
	return result;
}

std::set<std::wstring> GitWorkspace::myBranches(const Snapshot& snapshot, Stop stop)
{
	// A branch qualifies when its exclusive history is nonempty and entirely mine.
	// Propagate ownership from tips to parents in one topological traversal.
	const auto identity = fromUtf8(trimLine(query(snapshot.root, {L"var", L"GIT_AUTHOR_IDENT"}, stop)));
	const auto first = identity.rfind(L'<'), last = identity.rfind(L'>');
	if (first == std::wstring::npos || last <= first || last == std::wstring::npos)
		throw std::runtime_error("Configure your Git author identity to use Show My Branches.");
	auto lower = [](std::wstring name) {
		for (auto& ch : name) ch = static_cast<wchar_t>(std::towlower(ch));
		return name;
	};
	const auto email = lower(identity.substr(first + 1, last - first - 1));
	std::string tips;
	struct Owned { bool seen = false, mine = true; };
	std::vector<Owned> states;
	std::map<std::wstring, int> index;
	std::unordered_map<std::string, int> owners;
	for (const auto& ref : snapshot.refs) {
		if (ref.tag()) continue;
		const auto group = static_cast<int>(states.size());
		if (!index.emplace(ref.hash, group).second) continue;
		states.emplace_back();
		const auto id = utf8(ref.hash);
		owners.emplace(id, group);
		tips += id + "\n";
	}
	if (tips.empty()) return {};
	const auto log = query(snapshot.root, {L"log", L"--no-show-signature", L"--topo-order", L"-z",
		L"--format=%H%x00%P%x00%aE", L"--stdin", L"--"}, stop, tips);
	for (size_t offset = 0; offset < log.size();) {
		const auto hash = field(log, offset, '\0');
		std::istringstream parents(field(log, offset, '\0'));
		const auto author = field(log, offset, '\0');
		const auto it = owners.find(hash);
		if (it == owners.end()) continue;
		const int group = it->second;
		owners.erase(it);
		if (group >= 0) {
			states[group].seen = true;
			if (states[group].mine && lower(fromUtf8(author)) != email) states[group].mine = false;
		}
		for (std::string parent; parents >> parent;) {
			auto position = owners.emplace(parent, group).first;
			if (position->second != group) position->second = -1;
		}
	}
	std::set<std::wstring> result;
	for (const auto& ref : snapshot.refs) if (!ref.tag()) {
		const auto& entry = states[index.at(ref.hash)];
		if (entry.seen && entry.mine) result.insert(ref.name);
	}
	return result;
}

void GitWorkspace::updateOtherBranches(const Snapshot& source, const std::vector<Ref>& refs, Stop stop)
{
	std::map<std::wstring, std::vector<std::wstring>> fetches;
	std::vector<Ref> checkedOut;
	for (const auto& branch : refs) {
		if (!branch.local() || branch.shortName() == source.branch || branch.trackingRef.empty() || branch.trackingRemote.empty())
			throw std::runtime_error("Choose tracked local branches to update.");
		if (branch.worktree.empty()) fetches[branch.trackingRemote].push_back(branch.trackingRef + L":" + branch.name);
		else checkedOut.push_back(branch);
	}
	for (const auto& server : fetches) {
		checkRemote(source.root, server.first, stop);
		std::vector<std::wstring> args{L"fetch", L"--atomic", L"--", server.first};
		args.insert(args.end(), server.second.begin(), server.second.end());
		gitCommand(source.root, std::move(args), stop);
	}
	for (const auto& branch : checkedOut) {
		const auto& root = branch.worktree;
		auto checkBranch = [&] {
			if (fromUtf8(trimLine(query(root, {L"symbolic-ref", L"HEAD"}, stop))) != branch.name)
				throw std::runtime_error("A linked worktree changed branches. Refresh before updating.");
		};
		checkBranch();
		checkRemote(root, branch.trackingRemote, stop);
		gitCommand(root, {L"fetch", L"--", branch.trackingRemote, branch.trackingRef}, stop);
		checkBranch();
		gitCommand(root, {L"merge", L"--ff-only", L"--no-autostash", L"FETCH_HEAD"}, stop);
	}
}

void GitWorkspace::restoreFromBranch(const std::wstring& root, const std::wstring& hash,
	const std::vector<std::wstring>& paths, Stop stop)
{
	if (paths.empty()) return;
	gitCommand(root, {L"--literal-pathspecs", L"restore", L"--staged", L"--worktree", L"--source=" + hash,
		L"--pathspec-from-file=-", L"--pathspec-file-nul"}, stop, pathList(paths));
}

GitWorkspace::RemoteTarget GitWorkspace::readTarget(const std::wstring& root, const std::wstring& local,
	const std::wstring& revision, bool push, Stop stop)
{
	RemoteTarget target;
	target.root = root;
	target.remotes = remoteNames(root, stop);
	if (push) target.haveHook = fs::is_regular_file(gitPath(root, L"hooks/pre-push", stop));
	const auto hasRemote = [&](const std::wstring& name) {
		return std::find(target.remotes.begin(), target.remotes.end(), name) != target.remotes.end();
	};
	const auto head = runGit(root, {L"symbolic-ref", L"--quiet", L"HEAD"}, stop);
	if (head.cancelled || head.exitCode != 1) {
		const auto full = fromUtf8(trimLine(checkGit(head)));
		if (full.compare(0, 11, L"refs/heads/") == 0) target.current = full.substr(11);
	}
	target.local = local.empty() ? target.current : local;
	if (push && !revision.empty() && local.empty()) {
		// A log selection can belong to a branch other than the checked-out one.
		const auto containing = query(root, {L"for-each-ref", L"--contains=" + revision, L"--format=%(refname)", L"refs/heads"}, stop);
		target.local.clear();
		for (size_t offset = 0; offset < containing.size();) {
			const auto name = fromUtf8(trimLine(field(containing, offset, '\n'))).substr(11);
			if (target.local.empty() || name == target.current) target.local = name;
		}
	}
	std::wstring pushRemote, pushBranch;
	for (const auto& ref : repositoryRefs(root, stop, false)) {
		const auto& name = ref.name;
		if (name == L"refs/heads/" + target.local) {
			target.hash = ref.hash;
			if (hasRemote(ref.trackingRemote) && ref.trackingRef.compare(0, 11, L"refs/heads/") == 0) {
				target.trackingRemote = ref.trackingRemote;
				target.trackingBranch = ref.trackingRef.substr(11);
			}
			if (hasRemote(ref.pushRemote)) {
				pushRemote = ref.pushRemote;
				if (ref.pushRef.compare(0, 11, L"refs/heads/") == 0) pushBranch = ref.pushRef.substr(11);
			}
		} else if (ref.remote()) {
			const auto remoteRef = name.substr(13);
			auto slash = remoteRef.rfind(L'/');
			while (slash != std::wstring::npos) {
				const auto remote = remoteRef.substr(0, slash);
				if (hasRemote(remote)) {
					target.branches[remote][remoteRef.substr(slash + 1)] = ref.hash;
					break;
				}
				if (slash == 0) break;
				slash = remoteRef.rfind(L'/', slash - 1);
			}
		}
	}
	if (!revision.empty()) target.hash = revision;
	else if (target.local.empty()) target.hash = currentHead(root, stop);
	if (push && target.hash.empty()) throw std::runtime_error("There are no commits to push on this branch.");
	target.source = revision.empty() && !target.local.empty() ? L"refs/heads/" + target.local : target.hash;
	if (push && !pushBranch.empty()) {
		target.remote = pushRemote;
		target.branch = pushBranch;
	} else if (!target.trackingRemote.empty()) {
		target.remote = target.trackingRemote;
		target.branch = target.trackingBranch;
	} else {
		if (push && !pushRemote.empty()) target.remote = pushRemote;
		else if (!target.remotes.empty()) target.remote = hasRemote(L"origin") ? L"origin" : target.remotes.front();
		target.branch = target.local.empty() ? target.current : target.local;
		if (target.branch.empty() && push) {
			target.branch = L"detached";
			for (int i = 1; !target.tip().empty(); ++i) target.branch = L"detached" + std::to_wstring(i);
		}
	}
	return target;
}

std::vector<std::pair<std::wstring, std::wstring>> GitWorkspace::readRemotes(const std::wstring& root, Stop stop)
{
	const auto output = checkGit(runGit(root, {L"remote", L"-v"}, stop, {}, {}, false, false, {{L"LC_ALL", L"C"}}));
	std::vector<std::pair<std::wstring, std::wstring>> result;
	for (size_t pos = 0; pos < output.size();) {
		const auto line = fromUtf8(trimLine(field(output, pos, '\n')));
		const auto split = line.find(L'\t');
		if (split == std::wstring::npos) continue;
		const auto name = line.substr(0, split);
		if (result.empty() || result.back().first != name) result.emplace_back(name, L"");
		const auto end = line.rfind(L" (fetch)");
		if (end != std::wstring::npos) result.back().second = line.substr(split + 1, end - split - 1);
	}
	return result;
}

void GitWorkspace::checkRemote(const std::wstring& root, const std::wstring& remote, Stop stop)
{
	const auto names = remoteNames(root, stop);
	if (remote.empty() || std::find(names.begin(), names.end(), remote) == names.end())
		throw std::runtime_error("Select a configured Git remote.");
}

void GitWorkspace::validateTarget(const RemoteTarget& target, Stop stop)
{
	checkRemote(target.root, target.remote, stop);
	if (target.branch.empty() || target.branch[0] == L'-' || target.branch.find_first_of(L"\r\n") != std::wstring::npos)
		throw std::runtime_error("Enter a valid branch name.");
	auto format = runGit(target.root, {L"check-ref-format", L"refs/heads/" + target.branch}, stop);
	if (!format.cancelled && format.exitCode == 1) throw std::runtime_error("Invalid remote branch name.");
	checkGit(std::move(format));
}

GitWorkspace::PushCheck GitWorkspace::checkPush(const RemoteTarget& target, Stop stop)
{
	auto tip = target.tip();
	if (tip.empty()) return {};
	validateTarget(target, stop);
	const auto ref = L"refs/heads/" + target.branch;
	auto remote = runGit(target.root, {L"-c", L"credential.interactive=false", L"ls-remote", L"--heads", L"--", target.remote, ref},
		stop, {}, {}, false, false, {{L"GIT_ASKPASS", L"false"}, {L"SSH_ASKPASS", L"false"}});
	if (remote.cancelled) throw std::runtime_error("Cancelled");
	if (!remote.exitCode) {
		if (remote.output.empty()) return {};
		const auto hash = fromUtf8(remote.output.substr(0, remote.output.find('\t')));
		if (hash != tip) {
			const auto exists = runGit(target.root, {L"cat-file", L"-e", hash + L"^{commit}"}, stop);
			if (exists.exitCode != 0) return {true, {}, tip};
			tip = hash;
		}
	}
	const auto counts = trimLine(query(target.root, {L"rev-list", L"--left-right", L"--count", target.hash + L"..." + tip, L"--"}, stop));
	size_t pos = 0;
	const auto ahead = field(counts, pos, '\t');
	const auto behind = counts.substr(pos);
	return {false, ahead == "0" || behind == "0" ? L"" : fromUtf8(behind), tip};
}

std::wstring GitWorkspace::fetchBranch(const RemoteTarget& target, Stop stop)
{
	validateTarget(target, stop);
	const auto source = L"refs/heads/" + target.branch;
	const auto tracking = L"refs/remotes/" + target.remote + L"/" + target.branch;
	gitCommand(target.root, {L"fetch", L"--", target.remote, L"+" + source + L":" + tracking}, stop);
	return fromUtf8(trimLine(query(target.root, {L"rev-parse", L"--verify", tracking}, stop)));
}

GitWorkspace::PushResult GitWorkspace::pushCommits(const RemoteTarget& target, Stop stop)
{
	validateTarget(target, stop);
	if (target.hash.empty() || target.source.empty()) throw std::runtime_error("Choose a source commit to push.");
	if (target.branchSource()) {
		const auto tip = fromUtf8(trimLine(query(target.root, {L"rev-parse", L"--verify", target.source}, stop)));
		if (tip != target.hash) throw std::runtime_error("The local branch changed. Review the outgoing commits again.");
	}
	const auto destination = L"refs/heads/" + target.branch;
	std::vector<std::wstring> args{L"push", L"--porcelain"};
	if (target.branchSource() && (target.upstream || (target.tip().empty() && target.trackingRemote.empty())))
		args.push_back(L"--set-upstream");
	if (!target.tags.empty()) args.push_back(target.tags);
	if (target.skipHooks) args.push_back(L"--no-verify");
	if (target.force) {
		if (target.protectedBranch()) throw std::runtime_error("Force push is disabled on this protected branch.");
		args.push_back(L"--force-with-lease=" + destination + L":" + (target.lease.empty() ? target.tip() : target.lease));
	}
	args.insert(args.end(), {L"--", target.remote, target.source + L":" + destination});
	auto result = runGit(target.root, std::move(args), stop, {}, {}, true, false, {{L"LC_ALL", L"C"}});
	if (result.cancelled) throw std::runtime_error("Cancelled");
	if (result.exitCode) {
		const auto marker = "\t" + utf8(target.source + L":" + destination) + "\t[rejected] (";
		const bool behind = result.output.find(marker + "non-fast-forward)") != std::string::npos ||
			result.output.find(marker + "fetch first)") != std::string::npos;
		if (behind) return {true, fromUtf8(result.output + result.error)};
		throw std::runtime_error(result.output + result.error);
	}
	return {false, fromUtf8(result.output)};
}

std::wstring GitWorkspace::applySelectedCommits(const RemoteTarget& target, const std::vector<std::wstring>& hashes, bool fetch, Stop stop)
{
	validateTarget(target, stop);
	const auto& root = target.root;
	auto base = target.tip();
	if (fetch) {
		base = fetchBranch(target, stop);
	} else {
		if (base.empty()) throw std::runtime_error("Fetch the selected remote branch first.");
		base = fromUtf8(trimLine(query(root, {L"merge-base", target.hash, base}, stop)));
	}

	// Apply in parent-first order to an isolated index. Neither the working tree
	// nor the user's real index is involved, including when a patch conflicts.
	TemporaryIndex index(gitPath(root, L"index", stop));
	auto parent = base;
	std::wstring tree;
	for (auto it = hashes.rbegin(); it != hashes.rend(); ++it) {
		const auto& hash = *it;
		const auto raw = query(root, {L"show", L"-s", L"--no-notes", L"--no-show-signature", L"--encoding=UTF-8",
			L"--format=format:%P%x00%T%x00%an%x00%ae%x00%aI%x00%B", hash, L"--"}, stop);
		size_t pos = 0;
		const auto next = [&] { return fromUtf8(field(raw, pos, '\0')); };
		const auto parents = next(), originalTree = next();
		if (parents.find(L' ') != std::wstring::npos) throw std::runtime_error("Select non-merge commits.");
		if (parents == parent) {
			parent = hash;
			tree.clear();
			continue;
		}
		const auto author = next(), email = next(), date = next();
		if (tree.empty()) {
			inIndex(root, index.path, {L"read-tree", parent}, stop);
			tree = fromUtf8(trimLine(query(root, {L"rev-parse", L"--verify", parent + L"^{tree}"}, stop)));
		}
		if (originalTree == tree) continue;
		const auto patch = query(root, {L"diff-tree", L"--root", L"--no-commit-id", L"-r", L"-p", L"--binary",
			L"--full-index", L"--no-ext-diff", L"--no-textconv", L"-M", hash, L"--"}, stop);
		if (patch.empty()) continue;
		inIndex(root, index.path, {L"apply", L"--cached", L"--3way", L"-"}, stop, patch);
		const auto updated = fromUtf8(trimLine(inIndex(root, index.path, {L"write-tree"}, stop)));
		if (updated == tree) continue;
		tree = updated;
		parent = fromUtf8(trimLine(checkGit(runGit(root, {L"commit-tree", tree, L"-p", parent, L"-F", L"-"}, stop,
			raw.substr(pos), index.path, true, false, {{L"GIT_AUTHOR_NAME", author}, {L"GIT_AUTHOR_EMAIL", email}, {L"GIT_AUTHOR_DATE", date}}))));
	}
	if (parent == base) throw std::runtime_error("The selected changes are already on the target branch.");
	return parent;
}

void GitWorkspace::checkHistoryTarget(const Snapshot& snapshot, const std::wstring& first, Stop stop)
{
	if (first.empty() || snapshot.head.empty()) throw std::runtime_error("Select a commit on the current branch.");
	verifyHead(snapshot, stop);
	const auto branch = fromUtf8(trimLine(query(snapshot.root, {L"rev-parse", L"--abbrev-ref", L"HEAD"}, stop)));
	if (branch != (snapshot.branch == L"(detached)" ? L"HEAD" : snapshot.branch))
		throw std::runtime_error("The current branch changed. Refresh the history before editing it.");
	const auto dir = fromUtf8(trimLine(query(snapshot.root, {L"rev-parse", L"--absolute-git-dir"}, stop)));
	if (operationAt(dir) != Operation::None) throw std::runtime_error("Finish the current Git operation before editing history.");
	if (!ancestorOf(snapshot.root, first, snapshot.head, stop)) throw std::runtime_error("The selected commit is not in HEAD.");
	// Match IntelliJ's default remote protection rules. Local branch names
	// alone do not establish that a commit has been published.
	const auto protectedRef = trimLine(query(snapshot.root, {L"for-each-ref", L"--count=1", L"--format=%(refname:short)",
		L"--contains=" + first, L"refs/remotes/*/master", L"refs/remotes/*/main"}, stop));
	if (!protectedRef.empty())
		throw std::runtime_error("The selected commit belongs to protected remote branch " + protectedRef + ".");
}

GitWorkspace::RebasePlan GitWorkspace::readRebasePlan(const Snapshot& snapshot, const std::vector<std::wstring>& hashes,
	HistoryAction action, Stop stop)
{
	if (hashes.empty()) throw std::runtime_error("No commits selected.");
	RebasePlan result;
	result.first = hashes.back(); // The log is in child-before-parent order.
	checkHistoryTarget(snapshot, result.first, stop);
	const auto parent = trimLine(query(snapshot.root, {L"show", L"-s", L"--no-notes", L"--no-show-signature",
		L"--format=%P", result.first, L"--"}, stop));
	const bool headOnly = hashes.size() == 1 && result.first == snapshot.head;
	if (parent.find(' ') != std::string::npos && !(headOnly && action == HistoryAction::Reword))
		throw std::runtime_error("This action cannot edit a merge commit.");
	result.upstream = fromUtf8(parent.substr(0, parent.find(' ')));
	if (action == HistoryAction::Undo && (!headOnly || result.upstream.empty()))
		throw std::runtime_error("Undo Commit requires the latest commit and its parent.");

	const bool single = headOnly || action == HistoryAction::Fixup || action == HistoryAction::SquashInto;
	std::vector<std::wstring> args{L"log", L"-z", L"--no-notes", L"--no-show-signature", L"--encoding=UTF-8",
		L"--format=%H%x00%P%x00%s%x00%an%x00%B"};
	if (single) args.insert(args.end(), {L"-1", result.first});
	else {
		args.insert(args.end(), {L"--reverse", L"--topo-order", snapshot.head});
		if (!result.upstream.empty()) args.push_back(L"^" + result.upstream);
	}
	args.push_back(L"--");
	const auto raw = query(snapshot.root, std::move(args), stop);
	std::set<std::wstring> wanted(hashes.begin(), hashes.end());
	std::wstring previous = result.upstream;
	for (size_t pos = 0; pos < raw.size();) {
		RebaseEntry entry;
		entry.hash = fromUtf8(field(raw, pos, '\0'));
		const auto parents = fromUtf8(field(raw, pos, '\0'));
		entry.subject = fromUtf8(field(raw, pos, '\0'));
		entry.author = fromUtf8(field(raw, pos, '\0'));
		entry.message = fromUtf8(trimLine(field(raw, pos, '\0')));
		if (!single && parents != previous)
			throw std::runtime_error("The range crosses a merge. A linear rebase would change its parent links.");
		previous = entry.hash;
		entry.selected = wanted.erase(entry.hash) != 0;
		if (entry.selected && action == HistoryAction::Drop) entry.step = RebaseStep::Drop;
		result.entries.push_back(std::move(entry));
	}
	if (!wanted.empty() || result.entries.empty() || result.entries.front().hash != result.first ||
		(!single && result.entries.back().hash != snapshot.head))
		throw std::runtime_error("Select commits from one path in the current branch.");
	if (action == HistoryAction::Squash) {
		std::stable_partition(result.entries.begin(), result.entries.end(), [](const auto& entry) { return entry.selected; });
		for (auto& entry : result.entries) if (entry.selected && entry.hash != result.first) entry.step = RebaseStep::Fixup;
	}
	return result;
}

void GitWorkspace::rewordHead(const Snapshot& snapshot, const std::wstring& message, Stop stop)
{
	checkHistoryTarget(snapshot, snapshot.head, stop);
	gitCommand(snapshot.root, {L"commit", L"--amend", L"--only", L"--allow-empty", L"--file=-"}, stop, utf8(message));
}

void GitWorkspace::executeRebase(const Snapshot& snapshot, const RebasePlan& plan, bool autosquash, Stop stop)
{
	checkHistoryTarget(snapshot, plan.first, stop);
	std::vector<std::wstring> args{L"-c", L"rebase.missingCommitsCheck=error", L"rebase", L"--interactive",
		L"--no-update-refs", L"--no-autostash", L"--reapply-cherry-picks", L"--empty=keep", L"--no-fork-point",
		L"--reschedule-failed-exec", autosquash ? L"--autosquash" : L"--no-autosquash",
		autosquash ? L"--rebase-merges" : L"--no-rebase-merges",
		plan.upstream.empty() ? L"--root" : plan.upstream};
	if (autosquash) {
		gitCommand(snapshot.root, std::move(args), stop);
		return;
	}
	// The sequence editor reads the plan from a pipe. Rebase runs each edit
	// from its own todo file, so a conflict can be continued after a restart.
	// Neither subjects nor user-entered messages become shell commands.
	auto objectId = [](const std::string& text) {
		if ((text.size() != 40 && text.size() != 64) || text.find_first_not_of("0123456789abcdef") != std::string::npos)
			throw std::runtime_error("Git returned an invalid object ID.");
		return text;
	};
	std::string todo;
	bool previous = false;
	for (const auto& entry : plan.entries) {
		const auto step = entry.step;
		const bool fold = step == RebaseStep::Fixup || step == RebaseStep::Squash;
		if (!previous && fold) throw std::runtime_error("A fixup or squash needs a previous commit.");
		const auto command = step == RebaseStep::Drop ? "drop " : step == RebaseStep::Edit ? "edit " : fold ? "fixup " : "pick ";
		todo += command + objectId(utf8(entry.hash)) + "\n";
		if (step != RebaseStep::Drop) previous = true;
		if (step != RebaseStep::Reword && step != RebaseStep::Squash) continue;
		if (entry.message.find_first_not_of(L" \t\r\n") == std::wstring::npos)
			throw std::runtime_error("Enter a commit message.");
		const auto blob = objectId(trimLine(gitCommand(snapshot.root, {L"hash-object", L"-w", L"--stdin"}, stop, utf8(entry.message))));
		todo += "exec git cat-file blob " + blob + " | git commit --amend --only --allow-empty --file=-\n";
	}
	if (!previous && plan.upstream.empty()) throw std::runtime_error("Cannot drop the entire history of a branch.");
	verifyHead(snapshot, stop);
	checkGit(runGit(snapshot.root, std::move(args), stop, todo, {}, true, true));
}

std::wstring GitWorkspace::saveLocalChanges(const Snapshot& snapshot, const std::wstring& first, Stop stop)
{
	if (first.empty()) verifyHead(snapshot, stop);
	else checkHistoryTarget(snapshot, first, stop);
	const auto latest = std::vector<std::wstring>{L"stash", L"list", L"-1", L"--format=%H"};
	const auto previous = trimLine(query(snapshot.root, latest, stop));
	gitCommand(snapshot.root, {L"stash", L"push", L"--message", L"Local changes before updating " + snapshot.head.substr(0, 10)}, stop);
	const auto current = trimLine(query(snapshot.root, latest, stop));
	if (current == previous || current.empty()) throw std::runtime_error("No new stash was created. Review the working tree.");
	return fromUtf8(current);
}

void GitWorkspace::restoreLocalChanges(const std::wstring& root, const std::wstring& hash, Stop stop)
{
	const auto current = fromUtf8(trimLine(query(root, {L"stash", L"list", L"-1", L"--format=%H"}, stop)));
	if (current != hash) throw std::runtime_error("The stash list changed. Restore the saved changes from Git Stash.");
	gitCommand(root, {L"stash", L"pop", L"--index", L"stash@{0}"}, stop);
}

GitWorkspace::AmendDetails GitWorkspace::readAmendDetails(const Snapshot& snapshot, Stop stop)
{
	if (snapshot.head.empty()) throw std::runtime_error("There is no commit to amend.");
	const auto output = query(snapshot.root, {L"show", L"-s", L"--format=format:%an <%ae>%x00%B", L"--encoding=UTF-8", snapshot.head, L"--"}, stop);
	size_t position = 0;
	auto author = fromUtf8(field(output, position, '\0'));
	return {snapshot.head, std::move(author), fromUtf8(trimLine(output.substr(position)))};
}

std::wstring GitWorkspace::readCommitTemplate(const std::wstring& root, Stop stop)
{
	auto value = runGit(root, {L"config", L"--path", L"--get", L"commit.template"}, stop);
	if (!value.cancelled && value.exitCode == 1 && value.error.empty()) return {};
	auto path = fs::path(fromUtf8(trimLine(checkGit(std::move(value)))));
	if (path.is_relative()) path = fs::path(root) / path;
	return fromUtf8(readBytes(path));
}

// Keep the signature out of the first line, even if that line is excluded.
// Called only for Git content. The host already decoded its live document.
std::optional<GitWorkspace::GitEncoding> GitWorkspace::decodeText(std::string& bytes)
{
	if (bytes.compare(0, 2, "\xff\xfe") == 0 || bytes.compare(0, 2, "\xfe\xff") == 0) {
		if (bytes.size() % 2) return {};
		const bool little = bytes[0] == '\xff';
		std::wstring units(bytes.size() / 2 - 1, 0);
		const auto data = reinterpret_cast<const unsigned char*>(bytes.data() + 2);
		for (size_t i = 0; i < units.size(); ++i) {
			const unsigned low = data[2 * i + (little ? 0 : 1)];
			const unsigned high = data[2 * i + (little ? 1 : 0)];
			if (!(low | high)) return {};
			units[i] = static_cast<wchar_t>(low | (high << 8));
		}
		// WC_ERR_INVALID_CHARS rejects isolated UTF-16 surrogates.
		try { bytes = utf8(units); }
		catch (const std::runtime_error&) { return {}; }
		return little ? GitEncoding::Utf16LE : GitEncoding::Utf16BE;
	}
	if (!textBytes(bytes)) return {};
	if (bytes.compare(0, 3, "\xef\xbb\xbf") != 0) return GitEncoding::Utf8;
	bytes.erase(0, 3);
	return GitEncoding::Utf8Bom;
}

std::string GitWorkspace::encodeText(const std::string& text, GitEncoding mode)
{
	if (mode == GitEncoding::Utf8) return text;
	if (mode == GitEncoding::Utf8Bom) return "\xef\xbb\xbf" + text;
	const bool little = mode == GitEncoding::Utf16LE;
	const auto units = fromUtf8(text);
	std::string bytes(little ? "\xff\xfe" : "\xfe\xff");
	bytes.reserve(2 + units.size() * 2);
	for (const auto unit : units) {
		bytes.push_back(static_cast<char>(little ? unit & 0xff : unit >> 8));
		bytes.push_back(static_cast<char>(little ? unit >> 8 : unit & 0xff));
	}
	return bytes;
}

bool GitWorkspace::MergeFile::decode()
{
	if (!regular || !hasOurs || !hasTheirs) return false;
	std::string* versions[]{&base, &ours, &theirs};
	for (size_t i = 0; i < 3; ++i) {
		const auto mode = decodeText(*versions[i]);
		if (!mode) {
			// Whole-side binary acceptance must preserve every input byte.
			for (size_t j = 0; j < i; ++j)
				if (encodings[j] != GitEncoding::Utf8) *versions[j] = encodeText(*versions[j], encodings[j]);
			return false;
		}
		encodings[i] = *mode;
	}
	return true;
}

std::string GitWorkspace::MergeFile::output(const std::string& value, int accepted) const
{
	if (!text) return value;
	// A whole version keeps its own encoding. An edited result belongs to
	// the checked-out working side (stage 2), including during rebase.
	const int source = accepted == 1 ? 0 : accepted < 0 || (accepted == 0) != rebase ? 1 : 2;
	return encodeText(value, encodings[source]);
}

namespace
{
	FileContents readChangeAtIndex(const Snapshot& snapshot, const Change& file, ChangeSide side, const IndexEntry& index, Stop stop)
	{
		FileContents result;
		const auto mode = side == ChangeSide::Staged;
		const auto basePath = file.originalPath.empty() ? file.path : file.originalPath;
		const auto left = side == ChangeSide::Unstaged ? index :
			committed(snapshot.root, snapshot.head, basePath, stop);
		const auto right = mode ? index : IndexEntry{};
		if ((left.present() && !left.regular()) || (right.present() && !right.regular())) return result;
		const auto disk = fs::path(snapshot.root) / file.path;
		std::string after;
		if (mode) {
			after = fileBytes(snapshot.root, file.path, right, false, stop);
		} else {
			const auto attributes = GetFileAttributesW(disk.c_str());
			if (attributes != INVALID_FILE_ATTRIBUTES) {
				if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) return result;
				after = readBytes(disk);
			}
		}
		auto before = fileBytes(snapshot.root, side == ChangeSide::Unstaged ? file.path : basePath, left, !mode, stop);
		const auto oldEncoding = decodeText(before);
		const auto newEncoding = decodeText(after);
		if (!oldEncoding || !newEncoding) {
			result.before.bytes = oldEncoding ? encodeText(before, *oldEncoding) : std::move(before);
			result.after.bytes = newEncoding ? encodeText(after, *newEncoding) : std::move(after);
			return result;
		}
		result.text = true;
		result.beforeEncoding = *oldEncoding;
		result.afterEncoding = *newEncoding;
		result.before = DiffText(std::move(before));
		result.after = DiffText(std::move(after));
		result.blocks = compareLines(result.before, result.after, stop);
		return result;
	}
}

GitWorkspace::FileContents GitWorkspace::readChange(const Snapshot& snapshot, const Change& file, ChangeSide side, Stop stop)
{
	if (file.conflict) return FileContents();
	const auto index = side == ChangeSide::Working ? IndexEntry{} : indexed(snapshot.root, file.path, stop);
	return readChangeAtIndex(snapshot, file, side, index, stop);
}

GitWorkspace::DiffContent GitWorkspace::readDiff(const DiffRequest& request, const std::atomic_bool& cancelled)
{
	if (request.shelf) return shelfComparison(request, cancelled);
	if (request.combined) {
		auto patch = query(request.root, {L"--literal-pathspecs", L"show", L"--format=", L"--cc", L"--combined-all-paths",
			L"--no-color", L"--no-ext-diff", L"--no-textconv", request.right.revision, L"--", request.right.path}, cancelled);
		return {{}, std::move(patch)};
	}
	auto read = [&](const DiffRevision& side) -> std::string {
		if (side.revision.empty() || side.path.empty()) return {};
		if (!request.changelist.empty())
			return query(request.root, {L"cat-file", L"--filters", L"--path=" + side.path, side.revision + L":" + side.path}, cancelled);
		return query(request.root, {L"cat-file", L"blob", side.revision == L":" ? L":" + side.path : side.revision + L":" + side.path}, cancelled);
	};
	DiffContent content;
	if (const auto& staging = request.staging) {
		Snapshot snapshot;
		snapshot.root = request.root;
		snapshot.head = staging->head;
		const auto index = indexed(snapshot.root, staging->file.path, cancelled);
		if (staging->threeWay || staging->side == ChangeSide::Staged)
			content.staged = readChangeAtIndex(snapshot, staging->file, ChangeSide::Staged, index, cancelled);
		if (staging->threeWay || staging->side == ChangeSide::Unstaged)
			content.unstaged = readChangeAtIndex(snapshot, staging->file, ChangeSide::Unstaged, index, cancelled);
	}
	// Use the same blobs for display and hunk actions. Only the worktree side
	// requires checkout filters, even when both comparisons share the index.
	const auto& comparison = content.staged ? content.staged : content.unstaged;
	if (comparison && comparison->text) {
		content.left = comparison->before.bytes;
		if (request.workingFile.empty()) content.right = comparison->after.bytes;
	} else {
		content.left = read(request.left);
		if (request.workingFile.empty()) content.right = read(request.right);
	}
	return content;
}

std::string GitWorkspace::selectText(const FileContents& file, const std::vector<bool>& removed, const std::vector<bool>& added, bool remainder)
{
	std::string result;
	size_t cursor = 0;
	auto append = [&](const DiffText& side, size_t first, size_t last) {
		result.append(side.bytes, side.lines[first], side.lines[last] - side.lines[first]);
	};
	for (const auto& block : file.blocks) {
		if (remainder) append(file.after, cursor, block.rightBegin);
		else append(file.before, cursor, block.leftBegin);
		for (size_t i = block.leftBegin; i < block.leftEnd; ++i) if (removed[i] == remainder) append(file.before, i, i + 1);
		for (size_t i = block.rightBegin; i < block.rightEnd; ++i) if (added[i] != remainder) append(file.after, i, i + 1);
		cursor = remainder ? block.rightEnd : block.leftEnd;
	}
	if (remainder) append(file.after, cursor, file.after.count());
	else append(file.before, cursor, file.before.count());
	return result;
}

void GitWorkspace::updateStaging(const Snapshot& snapshot, const std::vector<FileChoice>& files, bool unstage, Stop stop)
{
	if (files.empty()) return;
	IndexTransaction transaction(snapshot.root, stop);
	verifyHead(snapshot, stop);
	std::vector<FileChoice> whole;
	if (unstage) {
		for (const auto& file : files) if (!file.partial) whole.push_back(file);
		if (!whole.empty()) {
			TemporaryIndex base(transaction.index);
			headIndex(snapshot, base.path, stop);
			resetPaths(snapshot, transaction.next.path, indexTree(snapshot, base.path, stop), pathsOf(whole), stop);
		}
		applyChoices(snapshot, transaction.next.path, files, ChangeSide::Staged, stop);
	} else {
		applyChoices(snapshot, transaction.next.path, files, ChangeSide::Unstaged, stop);
	}
	verifyHead(snapshot, stop);
	transaction.prepare();
	transaction.install();
}

void GitWorkspace::commitChanges(const Snapshot& snapshot, const std::vector<FileChoice>& files, const CommitOptions& options, Stop stop)
{
	auto args = std::vector<std::wstring>{L"commit", L"--file=-"};
	if (options.amend) args.push_back(L"--amend");
	if (options.signOff) args.push_back(L"--signoff");
	if (!options.runHooks) args.push_back(L"--no-verify");
	if (!options.author.empty()) args.push_back(L"--author=" + options.author);
	const auto description = utf8(options.message);
	if (options.staged) {
		verifyHead(snapshot, stop);
		gitCommand(snapshot.root, std::move(args), stop, description);
		return;
	}
	if (files.empty() && !options.amend) throw std::runtime_error("Select changes to commit.");
	IndexTransaction transaction(snapshot.root, stop);
	verifyHead(snapshot, stop);
	for (auto marker : {L"MERGE_HEAD", L"CHERRY_PICK_HEAD", L"REVERT_HEAD", L"rebase-merge", L"rebase-apply"})
		if (fs::exists(gitPath(snapshot.root, marker, stop)))
			throw std::runtime_error("Finish the active Git operation with the staging area.");
	TemporaryIndex selected(transaction.index);
	headIndex(snapshot, selected.path, stop);
	applyChoices(snapshot, selected.path, files, ChangeSide::Working, stop);
	const auto paths = pathsOf(files);
	const auto tree = indexTree(snapshot, selected.path, stop);
	resetPaths(snapshot, transaction.next.path, tree, paths, stop);
	if (!paths.empty()) transaction.prepare();
	verifyHead(snapshot, stop);
	inIndex(snapshot.root, selected.path, args, stop, description);

	if (paths.empty()) return;
	try {
		// Git hooks run with the candidate index. If a hook changed a selected
		// path, publish the revision Git actually committed for that path.
		const auto actual = fromUtf8(trimLine(query(snapshot.root, {L"rev-parse", L"HEAD^{tree}"}, stop)));
		if (actual != tree) {
			resetPaths(snapshot, transaction.next.path, actual, paths, stop);
			transaction.prepare();
		}
		transaction.install();
	} catch (const std::exception& error) {
		throw std::runtime_error(std::string("The commit succeeded. The staging area could not be synchronized: ") + error.what());
	}
}


namespace
{
	std::string unmerged(const Snapshot& snapshot, const std::wstring& path, Stop stop, const std::wstring& index = {})
	{
		return checkGit(runGit(snapshot.root, {L"--literal-pathspecs", L"ls-files", L"-u", L"-z", L"--", path}, stop, {}, index));
	}

	WorkingState workingState(const Snapshot& snapshot, const std::wstring& path);
	void requireWorkingState(const Snapshot& snapshot, const WorkingState& expected);

	void verifyMergeState(const Snapshot& snapshot, Stop stop)
	{
		verifyHead(snapshot, stop);
		if (snapshot.operation != operationAt(gitPath(snapshot.root, L".", stop)) ||
			snapshot.mergeHead != operationHead(snapshot.root, snapshot.operation, stop))
			throw std::runtime_error("The current Git operation changed. Open the conflicts again.");
	}

	MergeFile mergeInput(const Snapshot& snapshot, const std::wstring& path, const std::string& stages, Stop stop)
	{
		if (stages.empty()) throw std::runtime_error("The file is no longer conflicted.");
		MergeFile result;
		result.path = path;
		result.indexEntries = stages;
		result.rebase = snapshot.operation == Operation::Rebase;
		std::string* content[]{&result.base, &result.ours, &result.theirs};
		bool* exists[]{&result.hasBase, &result.hasOurs, &result.hasTheirs};
		for (size_t offset = 0; offset < stages.size();) {
			const auto record = field(stages, offset, '\0');
			size_t cursor = 0;
			IndexEntry entry{field(record, cursor, ' '), field(record, cursor, ' ')};
			const auto stage = field(record, cursor, '\t');
			if (stage.size() != 1 || stage[0] < '1' || stage[0] > '3') throw std::runtime_error("Invalid merge index entry.");
			const int side = stage[0] - '1';
			*exists[side] = true;
			result.regular = result.regular && entry.regular();
			*content[side] = fileBytes(snapshot.root, path, entry, true, stop);
		}
		if (result.regular) result.disk = workingState(snapshot, path);
		result.text = result.decode();
		return result;
	}

	void replaceDisk(const fs::path& path, const std::string& bytes)
	{
		fs::create_directories(path.parent_path());
		TemporaryIndex temp(path);
		putBytes(temp.path, bytes);
		if (!MoveFileExW(temp.path.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			throw std::runtime_error("Cannot replace the working file.");
	}

	bool relativeGitPath(const std::wstring& value);

	// Restore conflict markers away from the user's files. Git can fail
	// after writing some paths, and another editor can write at any time.
	class ConflictCheckout {
		std::vector<fs::path> outputs;
		std::set<fs::path, std::greater<fs::path>> parents;
	public:
		const fs::path root;
		ConflictCheckout(const std::wstring& index, const std::vector<std::wstring>& paths) : root(index + L".work") {
			for (const auto& path : paths) {
				if (!relativeGitPath(path)) throw std::runtime_error("Invalid conflict path.");
				outputs.push_back(root / path);
				for (auto folder = fs::path(path).parent_path(); !folder.empty(); folder = folder.parent_path())
					parents.insert(root / folder);
			}
			if (!CreateDirectoryW(root.c_str(), nullptr)) throw std::runtime_error("Cannot prepare a temporary directory for conflict markers.");
		}
		ConflictCheckout(const ConflictCheckout&) = delete;
		ConflictCheckout& operator=(const ConflictCheckout&) = delete;
		~ConflictCheckout() {
			for (const auto& path : outputs) DeleteFileW(path.c_str());
			for (const auto& folder : parents) RemoveDirectoryW(folder.c_str());
			RemoveDirectoryW(root.c_str());
		}
	};

	void installMerge(const Snapshot& snapshot, IndexTransaction& transaction,
		const std::vector<WorkingEdit>& edits, const std::vector<std::wstring>& stagePaths, Stop stop)
	{
		writeWorkingFiles(snapshot, edits, false);
		try {
			if (!stagePaths.empty()) inIndex(snapshot.root, transaction.next.path, {L"--literal-pathspecs", L"add", L"-A",
				L"--pathspec-from-file=-", L"--pathspec-file-nul"}, stop, pathList(stagePaths));
			verifyMergeState(snapshot, stop);
			for (const auto& edit : edits) requireWorkingState(snapshot, edit.after);
			transaction.prepare();
			transaction.install();
		} catch (const std::exception& error) {
			std::string message = error.what();
			for (const auto& edit : edits) {
				try { writeWorkingFiles(snapshot, {edit}, true); }
				catch (const std::exception& restoreError) { message += std::string("\n") + restoreError.what(); }
			}
			throw std::runtime_error(message);
		}
	}

}

std::vector<GitWorkspace::MergeFile> GitWorkspace::readConflicts(const Snapshot& snapshot,
	const std::vector<std::wstring>& paths, Stop stop)
{
	verifyMergeState(snapshot, stop);
	const auto stages = conflictEntries(snapshot.root, false, stop);
	std::vector<MergeFile> files;
	files.reserve(paths.size());
	for (const auto& path : paths) {
		const auto found = stages.find(path);
		if (found == stages.end()) throw std::runtime_error(utf8(path) + " is no longer conflicted.");
		auto input = mergeInput(snapshot, path, found->second, stop);
		if (!snapshot.mergeHead.empty() && !snapshot.head.empty()) {
			input.root = snapshot.root;
			input.history[input.rebase ? 1 : 0] = {snapshot.head, snapshot.mergeHead};
			input.history[input.rebase ? 0 : 1] = {snapshot.mergeHead, snapshot.operation == Operation::Merge ? snapshot.head : L""};
		}
		files.push_back(std::move(input));
	}
	return files;
}

void GitWorkspace::saveMerges(const Snapshot& snapshot, std::vector<MergeWrite> results, Stop stop)
{
	if (results.empty()) return;
	IndexTransaction transaction(snapshot.root, stop);
	verifyMergeState(snapshot, stop);
	const auto stages = conflictEntries(snapshot.root, false, stop);
	std::vector<WorkingEdit> edits;
	std::vector<std::wstring> paths;
	for (auto& result : results) {
		const auto& path = result.edit.before.path;
		const auto found = stages.find(path);
		if (found == stages.end() || found->second != result.indexEntries)
			throw std::runtime_error(utf8(path) + ": the Git conflict changed. Open the conflict again.");
		requireWorkingState(snapshot, result.edit.before);
		paths.push_back(path);
		edits.push_back(std::move(result.edit));
	}
	installMerge(snapshot, transaction, edits, paths, stop);
}

std::vector<GitWorkspace::ResolvedFile> GitWorkspace::readResolved(const Snapshot& snapshot,
	const std::vector<std::wstring>& paths, Stop stop)
{
	verifyMergeState(snapshot, stop);
	std::vector<ResolvedFile> files;
	for (const auto& path : paths) {
		const auto entry = indexed(snapshot.root, path, stop);
		if (!entry.regular() || !snapshot.resolved.count(path))
			throw std::runtime_error(utf8(path) + ": there is no resolved file to reopen.");
		files.push_back({workingState(snapshot, path), entry.mode, entry.hash});
	}
	return files;
}

void GitWorkspace::reopenConflicts(const Snapshot& snapshot, const std::vector<ResolvedFile>& files, Stop stop)
{
	if (files.empty()) return;
	IndexTransaction transaction(snapshot.root, stop);
	verifyMergeState(snapshot, stop);
	const auto undo = conflictEntries(snapshot.root, true, stop);
	std::vector<std::wstring> paths;
	for (const auto& file : files) {
		const auto& path = file.disk.path;
		const auto current = indexed(snapshot.root, path, stop, transaction.next.path);
		const auto found = undo.find(path);
		if (current.mode != file.mode || current.hash != file.hash || found == undo.end() || found->second != snapshot.resolved.at(path))
			throw std::runtime_error(utf8(path) + ": the resolved version changed. Review the files again.");
		requireWorkingState(snapshot, file.disk);
		paths.push_back(path);
	}
	ConflictCheckout preview(transaction.next.path, paths);
	inIndex(snapshot.root, transaction.next.path, {L"--work-tree=" + preview.root.wstring(), L"--literal-pathspecs",
		L"restore", L"--merge", L"--worktree", L"--pathspec-from-file=-", L"--pathspec-file-nul"}, stop, pathList(paths));
	const auto pending = conflictEntries(snapshot.root, false, stop, transaction.next.path);
	Snapshot temporary;
	temporary.root = preview.root.wstring();
	std::vector<WorkingEdit> edits;
	for (const auto& file : files) {
		const auto& path = file.disk.path;
		if (!pending.count(path) || pending.at(path) != snapshot.resolved.at(path))
			throw std::runtime_error(utf8(path) + ": Git did not restore the original conflict.");
		auto markers = workingState(temporary, path);
		if (!markers.present) throw std::runtime_error(utf8(path) + ": Git did not recreate the working version.");
		edits.push_back({file.disk, std::move(markers)});
	}
	verifyMergeState(snapshot, stop);
	installMerge(snapshot, transaction, edits, {}, stop);
}

namespace
{
	fs::path branchDisplayFile(const Snapshot& source)
	{
		if (source.gitDirectory.empty()) throw std::runtime_error("No Git directory for branch settings.");
		return fs::path(source.gitDirectory) / L"notepad-plus-plus" / L"branches";
	}
}

namespace
{
	bool sameDirectory(const std::wstring& a, const std::wstring& b)
	{
		return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
	}

	void insertRoot(std::vector<std::wstring>& paths, const std::wstring& value)
	{
		if (std::none_of(paths.begin(), paths.end(), [&](const auto& item) { return sameDirectory(item, value); }))
			paths.push_back(value);
	}

	// Read just the local project and module metadata. Do not evaluate IDE
	// variables or search the working tree for other repositories.
	std::wstring attribute(const TiXmlElement* node, const wchar_t* name)
	{
		const auto value = node->Attribute(name);
		return value ? value : L"";
	}

	TiXmlElement* projectComponent(TiXmlDocument& xml, const fs::path& file, const wchar_t* component)
	{
		auto body = fromUtf8(readBytes(file));
		if (!body.empty() && body.front() == 0xfeff) body.erase(0, 1);
		xml.Parse(body.c_str());
		if (xml.Error() || !xml.RootElement()) throw std::runtime_error("Invalid project XML: " + utf8(file.wstring()));
		for (auto node = xml.RootElement()->FirstChildElement(L"component"); node; node = node->NextSiblingElement(L"component"))
			if (attribute(node, L"name") == component) return node;
		return nullptr;
	}

	fs::path projectDirectory(std::wstring path, const fs::path& project, const fs::path& module)
	{
		if (path.compare(0, 7, L"file://") == 0) path.erase(0, 7);
		if (path.size() > 3 && path[0] == L'/' && path[2] == L':') path.erase(0, 1);
		if (path.compare(0, 13, L"$PROJECT_DIR$") == 0) path.replace(0, 13, project.wstring());
		else if (path.compare(0, 12, L"$MODULE_DIR$") == 0) path.replace(0, 12, module.wstring());
		const fs::path location(path);
		if (!location.is_absolute()) return {};
		return location.lexically_normal();
	}

	void moduleRoots(const fs::path& project, std::vector<fs::path>& roots)
	{
		const auto file = project / L".idea/modules.xml";
		if (!fs::is_regular_file(file)) return;
		TiXmlDocument modules;
		const auto manager = projectComponent(modules, file, L"ProjectModuleManager");
		const auto list = manager ? manager->FirstChildElement(L"modules") : nullptr;
		if (!list) return;
		for (auto node = list->FirstChildElement(L"module"); node; node = node->NextSiblingElement(L"module")) {
			auto path = attribute(node, L"filepath");
			if (path.empty()) path = attribute(node, L"fileurl");
			const auto iml = projectDirectory(path, project, project);
			if (iml.extension() != L".iml" || !fs::is_regular_file(iml)) continue;
			auto base = iml.parent_path();
			if (base.filename() == L".idea") base = base.parent_path();
			TiXmlDocument module;
			const auto model = projectComponent(module, iml, L"NewModuleRootManager");
			if (!model) continue;
			for (auto child = model->FirstChildElement(L"content"); child; child = child->NextSiblingElement(L"content")) {
				const auto content = projectDirectory(attribute(child, L"url"), project, base);
				if (!content.empty() && fs::exists(content / L".git")) roots.push_back(content);
			}
		}
	}

	// A worktree may contain several IDE projects. Keep local overrides
	// separate per project, even when their default worktree is the same.
	std::vector<std::wstring> rootOverrides(const ProjectRoots& project, std::string* other)
	{
		std::vector<std::wstring> result;
		if (!fs::exists(project.settings)) return result;
		std::istringstream input(readBytes(project.settings));
		std::string line;
		while (std::getline(input, line)) {
			const auto tab = line.find('\t');
			if (tab == std::string::npos || tab + 2 >= line.size() || (line[tab + 1] != '+' && line[tab + 1] != '-'))
				throw std::runtime_error("Invalid local Git repository mapping.");
			if (sameDirectory(fromUtf8(line.substr(0, tab)), project.folder)) result.push_back(fromUtf8(line.substr(tab + 1)));
			else if (other) *other += line + '\n';
		}
		return result;
	}
}

GitWorkspace::ProjectRoots GitWorkspace::readProjectRoots(const std::wstring& folder, bool comparison, Stop stop)
{
	ProjectRoots result;
	const fs::path project = fs::canonical(folder);
	result.folder = project.generic_wstring();
	if (comparison) {
		result.paths.push_back(result.folder);
		return result;
	}
	auto base = project;
	while (!base.empty() && !fs::exists(base / L".git")) {
		if (base == base.root_path()) { base.clear(); break; }
		base = base.parent_path();
	}
	const auto vcs = project / L".idea/vcs.xml";
	std::vector<fs::path> mapped;
	bool defaults = false;
	if (fs::is_regular_file(vcs)) {
		TiXmlDocument doc;
		const auto component = projectComponent(doc, vcs, L"VcsDirectoryMappings");
		if (component) for (auto node = component->FirstChildElement(L"mapping"); node; node = node->NextSiblingElement(L"mapping")) {
			if (attribute(node, L"vcs") != L"Git") continue;
			const auto raw = attribute(node, L"directory");
			if (raw.empty()) { defaults = true; continue; }
			const auto dir = projectDirectory(raw, project, project);
			if (dir.empty()) result.unavailable.push_back(raw);
			else mapped.push_back(dir);
		}
		if (defaults) moduleRoots(project, mapped);
	}
	if (!base.empty() && (defaults || mapped.empty())) insertRoot(result.detected, base.generic_wstring());
	for (const auto& entry : mapped) {
		if (stop) throw std::runtime_error("Cancelled");
		std::error_code error;
		const auto path = fs::canonical(entry, error);
		if (error || !fs::exists(path / L".git", error)) {
			result.unavailable.push_back(entry.generic_wstring());
			continue;
		}
		insertRoot(result.detected, path.generic_wstring());
	}
	if (result.detected.empty() && base.empty()) throw std::runtime_error("No Git working tree in this project.");
	const auto anchor = base.empty() ? result.detected.front() : base.generic_wstring();
	const auto admin = fs::path(anchor) / L".git";
	result.settings = fs::is_directory(admin) ? (admin / L"notepad-plus-plus/repositories").wstring() :
		gitPath(anchor, L"notepad-plus-plus/repositories", stop);
	result.paths = result.detected;
	for (const auto& item : rootOverrides(result, nullptr)) {
		const auto name = item.substr(1);
		if (item.front() == '-') {
			auto& paths = result.paths;
			paths.erase(std::remove_if(paths.begin(), paths.end(), [&](const auto& path) { return sameDirectory(path, name); }), paths.end());
		} else {
			std::error_code error;
			const auto path = fs::canonical(name, error);
			if (error || !fs::exists(path / L".git", error)) result.unavailable.push_back(name);
			else insertRoot(result.paths, path.generic_wstring());
		}
	}
	if (result.paths.empty()) throw std::runtime_error("No mapped Git repository is available. Check the project mappings.");
	return result;
}

void GitWorkspace::saveProjectRoots(const ProjectRoots& project, const std::vector<std::wstring>& paths)
{
	if (paths.empty()) throw std::runtime_error("A Git workspace needs at least one repository.");
	std::string data;
	const auto previous = rootOverrides(project, &data);
	const auto prefix = utf8(project.folder) + "\t";
	for (const auto& old : previous) {
		if (std::find(project.unavailable.begin(), project.unavailable.end(), old.substr(1)) != project.unavailable.end())
			data += prefix + utf8(old) + "\n";
	}
	for (const auto& path : project.detected)
		if (std::find(paths.begin(), paths.end(), path) == paths.end()) data += prefix + "-" + utf8(path) + "\n";
	for (const auto& path : paths)
		if (std::find(project.detected.begin(), project.detected.end(), path) == project.detected.end()) data += prefix + "+" + utf8(path) + "\n";
	replaceDisk(project.settings, data);
}

// Keep display preferences out of the working tree, Git config and distribution.
// Only a user change creates this file. A reference name cannot contain a newline.
GitWorkspace::BranchDisplay GitWorkspace::readBranchDisplay(const Snapshot& source)
{
	const auto path = branchDisplayFile(source);
	BranchDisplay settings;
	if (!fs::exists(path)) return settings;
	std::istringstream stream(readBytes(path));
	std::string header, name;
	std::getline(stream, header);
	std::istringstream fields(header);
	std::string version;
	if (!(fields >> version >> settings.group >> settings.tags >> settings.recent >> settings.actions
			>> settings.width >> settings.height) || version != "branches-1" || settings.width < 0 ||
		settings.height < 0 || !(fields >> std::ws).eof())
		throw std::runtime_error("Cannot read branch display settings.");
	settings.favorites.clear();
	while (std::getline(stream, name)) {
		if (name.compare(0, 5, "refs/") != 0) throw std::runtime_error("Invalid favorite reference.");
		settings.favorites.insert(fromUtf8(name));
	}
	return settings;
}

void GitWorkspace::saveBranchDisplay(const Snapshot& source, const BranchDisplay& settings)
{
	std::ostringstream stream;
	stream << "branches-1 " << settings.group << ' ' << settings.tags << ' ' << settings.recent << ' ' << settings.actions
		<< ' ' << settings.width << ' ' << settings.height << '\n';
	for (const auto& name : settings.favorites) stream << utf8(name) << '\n';
	replaceDisk(branchDisplayFile(source), stream.str());
}

namespace
{
	fs::path shelfRoot(const Snapshot& snapshot, Stop stop)
	{
		return gitPath(snapshot.root, L"notepad-plus-plus/shelf", stop);
	}

	fs::path shelfDirectory(const Snapshot& snapshot, const ShelfEntry& entry, Stop stop)
	{
		if (entry.id.empty() || entry.id.find_first_not_of(L"0123456789ABCDEF") != std::wstring::npos)
			throw std::runtime_error("Invalid Shelf entry.");
		return shelfRoot(snapshot, stop) / entry.id;
	}

	fs::path createShelfDirectory(const Snapshot& snapshot, Stop stop)
	{
		const auto root = shelfRoot(snapshot, stop);
		fs::create_directories(root);
		FILETIME now{};
		GetSystemTimeAsFileTime(&now);
		std::wostringstream id;
		id << std::hex << std::uppercase << now.dwHighDateTime << now.dwLowDateTime << GetCurrentProcessId();
		auto folder = root / id.str();
		if (!fs::create_directory(folder)) throw std::runtime_error("Cannot create a new Shelf entry.");
		return folder;
	}

	fs::path patchPath(const fs::path& directory, size_t number)
	{
		return directory / (std::to_wstring(number) + L".patch");
	}

	bool relativeGitPath(const std::wstring& value)
	{
		if (value.empty() || value.find_first_of(L"\\:") != std::wstring::npos) return false;
		const fs::path path(value);
		if (path.is_absolute() || path.has_root_name() || path.has_root_directory()) return false;
		for (const auto& piece : path) if (piece == L"." || piece == L"..") return false;
		return true;
	}

	void writeShelf(const fs::path& directory, const ShelfEntry& entry)
	{
		std::string manifest = "npp-shelf-1";
		manifest += '\0';
		manifest += entry.deleted ? 'D' : entry.restored ? 'R' : 'A';
		manifest += '\0';
		manifest += utf8(entry.name) + '\0';
		for (const auto& file : entry.files) {
			manifest += std::to_string(file.ordinal) + '\0';
			manifest += utf8(file.path) + '\0';
			manifest += utf8(file.originalPath) + '\0';
		}
		replaceDisk(directory / L"shelf", manifest);
	}

	ShelfEntry readShelfEntry(const fs::path& directory)
	{
		const auto manifest = readBytes(directory / L"shelf");
		size_t i = 0;
		if (field(manifest, i, '\0') != "npp-shelf-1") throw std::runtime_error("Unrecognized Shelf data.");
		const auto mode = field(manifest, i, '\0');
		ShelfEntry entry;
		entry.id = directory.filename().wstring();
		entry.restored = mode == "R"; entry.deleted = mode == "D";
		entry.name = fromUtf8(field(manifest, i, '\0'));
		while (i < manifest.size()) {
			const auto ordinal = field(manifest, i, '\0');
			if (ordinal.empty() || ordinal.find_first_not_of("0123456789") != std::string::npos)
				throw std::runtime_error("Invalid Shelf file number.");
			auto path = fromUtf8(field(manifest, i, '\0'));
			auto original = fromUtf8(field(manifest, i, '\0'));
			if (!relativeGitPath(path) || (!original.empty() && !relativeGitPath(original)))
				throw std::runtime_error("Invalid Shelf path.");
			const auto name = original.empty() ? path : original + L"  \u2192  " + path;
			entry.files.push_back({name, path, original, static_cast<size_t>(std::stoull(ordinal))});
		}
		return entry;
	}

	struct SavedPatch {
		std::string data;
		Change change;
		std::string removal;
		std::wstring worktree;
	};

	std::vector<SavedPatch> buildPatches(const Snapshot& snapshot, const std::vector<FileChoice>& files, Stop stop)
	{
		verifyHead(snapshot, stop);
		const auto index = gitPath(snapshot.root, L"index", stop);
		TemporaryIndex selected(index);
		headIndex(snapshot, selected.path, stop);
		const auto before = indexTree(snapshot, selected.path, stop);
		const bool partial = std::any_of(files.begin(), files.end(), [](const FileChoice& item) { return item.remainder.has_value(); });
		std::wstring worktree, remaining;
		applyChoices(snapshot, selected.path, files, ChangeSide::Working, stop, partial ? &worktree : nullptr);
		const auto after = indexTree(snapshot, selected.path, stop);

		// A patch from HEAD to the checked lines need not apply in reverse to
		// a file containing adjacent unchecked edits. Build both diffs from
		// the same selection, keeping checkout filters and rename paths intact.
		if (partial) {
			headIndex(snapshot, selected.path, stop);
			std::string entries;
			for (const auto& choice : files) if (choice.remainder) {
				const auto& file = choice.change;
				const auto& path = file.originalPath.empty() ? file.path : file.originalPath;
				auto mode = committed(snapshot.root, before, path, stop);
				if (!mode.present()) {
					if (choice.remainder->empty()) continue;
					mode = committed(snapshot.root, worktree, file.path, stop);
				}
				if (!mode.regular()) throw std::runtime_error("The selected file is no longer a regular file.");
				const auto hash = trimLine(query(snapshot.root, {L"hash-object", L"-w", L"--path=" + path, L"--stdin"}, stop, *choice.remainder));
				entries += mode.mode + " " + hash + "\t" + utf8(path) + '\0';
			}
			if (!entries.empty()) inIndex(snapshot.root, selected.path, {L"update-index", L"-z", L"--index-info"}, stop, entries);
			remaining = indexTree(snapshot, selected.path, stop);
		}
		std::vector<SavedPatch> result;
		std::set<std::wstring> visited;
		for (const auto& choice : files) {
			const auto& file = choice.change;
			if (!visited.insert(file.path).second) continue;
			auto diff = [&](const std::wstring& base, const std::wstring& target) {
				std::vector<std::wstring> args{L"--literal-pathspecs", L"diff", L"--binary", L"--full-index", L"--no-color",
					L"--no-ext-diff", L"--no-textconv", L"--src-prefix=a/", L"--dst-prefix=b/", L"-M", base, target, L"--", file.path};
				if (!file.originalPath.empty()) args.push_back(file.originalPath);
				return query(snapshot.root, std::move(args), stop);
			};
			auto data = diff(before, after);
			if (data.empty()) continue;
			SavedPatch patch{std::move(data), file};
			if (choice.remainder) {
				patch.removal = diff(remaining, worktree);
				if (patch.removal.empty()) throw std::runtime_error("The selected lines are no longer present in the working file.");
				patch.worktree = worktree;
			}
			result.push_back(std::move(patch));
		}
		if (result.empty()) throw std::runtime_error("No changes to save.");
		return result;
	}

	void publishShelf(const Snapshot& snapshot, const std::wstring& name, const std::vector<SavedPatch>& patches, Stop stop)
	{
		const auto directory = createShelfDirectory(snapshot, stop);
		ShelfEntry entry;
		entry.name = name; entry.id = directory.filename().wstring();
		for (const auto& item : patches) {
			const auto ordinal = entry.files.size();
			const auto& path = item.change.path;
			const auto& original = item.change.originalPath;
			putBytes(patchPath(directory, ordinal), item.data);
			entry.files.push_back({original.empty() ? path : original + L"  \u2192  " + path, path, original, ordinal});
		}
		writeShelf(directory, entry);
	}

	void reversePatches(const Snapshot& snapshot, const std::vector<SavedPatch>& patches, Stop stop)
	{
		std::string all;
		for (const auto& patch : patches) all += patch.removal.empty() ? patch.data : patch.removal;
		IndexTransaction transaction(snapshot.root, stop);
		verifyHead(snapshot, stop);
		// A selected patch may include worktree-only lines. In that case it
		// doesn't apply to the index, where Git may contain independent changes.
		bool changedIndex = false;
		for (const auto& patch : patches) {
			if (!fs::exists(transaction.next.path)) break;
			bool sameAsWorktree = false;
			if (!patch.removal.empty()) {
				std::vector<std::wstring> compare{L"--literal-pathspecs", L"diff", L"--cached", L"--quiet", L"--no-ext-diff",
					patch.worktree, L"--", patch.change.path};
				if (!patch.change.originalPath.empty()) compare.push_back(patch.change.originalPath);
				auto state = runGit(snapshot.root, std::move(compare), stop, {}, transaction.next.path);
				if (state.cancelled || (state.exitCode != 0 && state.exitCode != 1)) checkGit(std::move(state));
				sameAsWorktree = state.exitCode == 0;
			}
			const auto& data = sameAsWorktree ? patch.removal : patch.data;
			auto check = runGit(snapshot.root, {L"apply", L"--cached", L"--reverse", L"--check", L"-"},
				stop, data, transaction.next.path);
			if (check.cancelled) checkGit(std::move(check));
			if (check.exitCode) continue;
			inIndex(snapshot.root, transaction.next.path, {L"apply", L"--cached", L"--reverse", L"-"}, stop, data);
			changedIndex = true;
		}
		if (changedIndex) transaction.prepare();
		gitCommand(snapshot.root, {L"apply", L"--reverse", L"--check", L"-"}, stop, all);
		gitCommand(snapshot.root, {L"apply", L"--reverse", L"-"}, stop, all);
		if (!changedIndex) return;
		try { transaction.install(); }
		catch (const std::exception& error) {
			try { gitCommand(snapshot.root, {L"apply", L"-"}, stop, all); }
			catch (const std::exception& restore) {
				throw std::runtime_error(std::string(error.what()) + "\nCould not restore the worktree: " + restore.what());
			}
			throw;
		}
	}

	std::vector<size_t> patchStarts(const std::string& bytes, const std::string& line)
	{
		std::vector<size_t> start;
		for (size_t i = 0; i < bytes.size();) {
			if (bytes.compare(i, line.size(), line) == 0) start.push_back(i);
			auto end = bytes.find('\n', i);
			if (end == std::string::npos) break;
			i = end + 1;
		}
		return start;
	}
}

std::vector<GitWorkspace::StashInfo> GitWorkspace::readStashes(const std::wstring& root, Stop stop)
{
	const auto output = query(root, {L"stash", L"list", L"-z", L"--format=%gd%x00%H%x00%P%x00%s"}, stop);
	std::vector<StashInfo> items;
	for (size_t pos = 0; pos < output.size();) {
		StashInfo item;
		item.id = fromUtf8(field(output, pos, '\0'));
		item.hash = fromUtf8(field(output, pos, '\0'));
		std::wistringstream parents(fromUtf8(field(output, pos, '\0')));
		std::wstring index;
		if (!(parents >> item.base >> index)) throw std::runtime_error("Incomplete stash parents.");
		parents >> item.untracked;
		item.subject = fromUtf8(field(output, pos, '\0'));
		items.push_back(std::move(item));
	}
	return items;
}

std::vector<GitWorkspace::CommitFile> GitWorkspace::stashFiles(const std::wstring& root, const StashInfo& item, Stop stop)
{
	auto files = compareRevisions(root, item.base, item.hash, stop);
	if (!item.untracked.empty()) {
		auto extra = compareRevisions(root, {}, item.untracked, stop);
		files.insert(files.end(), std::make_move_iterator(extra.begin()), std::make_move_iterator(extra.end()));
	}
	return files;
}

void GitWorkspace::checkStash(const std::wstring& root, const StashInfo& item, Stop stop)
{
	const auto hash = query(root, {L"rev-parse", L"--verify", L"--end-of-options", item.id}, stop);
	if (fromUtf8(trimLine(hash)) != item.hash)
		throw std::runtime_error("The stash list changed. Select the stash again.");
}

std::vector<GitWorkspace::ShelfEntry> GitWorkspace::readShelf(const Snapshot& snapshot, Stop stop)
{
	std::vector<ShelfEntry> result;
	const auto root = shelfRoot(snapshot, stop);
	if (!fs::exists(root)) return result;
	for (const auto& entry : fs::directory_iterator(root))
		if (entry.is_directory() && fs::is_regular_file(entry.path() / L"shelf"))
			result.push_back(readShelfEntry(entry.path()));
	std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.id > b.id; });
	return result;
}

void GitWorkspace::shelve(const Snapshot& snapshot, const std::map<std::wstring, std::vector<FileChoice>>& batches,
	const std::vector<FileChoice>& combined, bool keep, Stop stop)
{
	std::vector<SavedPatch> patches;
	if (!keep && batches.size() > 1) patches = buildPatches(snapshot, combined, stop);
	for (const auto& batch : batches) {
		auto files = buildPatches(snapshot, batch.second, stop);
		publishShelf(snapshot, batch.first, files, stop);
		if (!keep && batches.size() == 1) patches = std::move(files);
	}
	if (keep || patches.empty()) return;
	try { reversePatches(snapshot, patches, stop); }
	catch (const std::exception& error) {
		throw std::runtime_error(std::string("Changes were saved to Shelf. Git could not remove them from the worktree:\n") + error.what());
	}
}

void GitWorkspace::rollbackFiles(const Snapshot& snapshot, const std::vector<FileChoice>& files, Stop stop)
{
	reversePatches(snapshot, buildPatches(snapshot, files, stop), stop);
}

void GitWorkspace::changeShelf(const Snapshot& snapshot, const ShelfEntry& entry, const std::wstring& name, int state, Stop stop)
{
	const auto directory = shelfDirectory(snapshot, entry, stop);
	auto current = readShelfEntry(directory);
	if (!name.empty()) current.name = name;
	if (state >= 0) { current.restored = state == 1; current.deleted = state == 2; }
	writeShelf(directory, current);
}

std::string GitWorkspace::shelfPatchContents(const Snapshot& snapshot, const std::vector<ShelfEntry>& entries, Stop stop)
{
	std::string data;
	for (const auto& entry : entries) {
		const auto folder = shelfDirectory(snapshot, entry, stop);
		for (const auto& file : entry.files) {
			if (stop.load()) throw std::runtime_error("Cancelled");
			data += readBytes(patchPath(folder, file.ordinal));
		}
	}
	return data;
}

void GitWorkspace::finishUnshelve(const Snapshot& snapshot, const ShelfEntry& entry, const std::vector<size_t>& applied, Stop stop)
{
	if (applied.empty()) return;
	const auto directory = shelfDirectory(snapshot, entry, stop);
	auto current = readShelfEntry(directory);
	ShelfEntry restored = current;
	std::vector<ShelfFile> remaining;
	restored.files.clear();
	for (const auto& file : current.files) {
		auto& target = std::find(applied.begin(), applied.end(), file.ordinal) == applied.end() ? remaining : restored.files;
		target.push_back(file);
	}
	restored.deleted = false; restored.restored = true;
	if (remaining.empty()) { writeShelf(directory, restored); return; }
	const auto history = createShelfDirectory(snapshot, stop);
	restored.id = history.filename().wstring();
	for (const auto& file : restored.files) fs::copy_file(patchPath(directory, file.ordinal), patchPath(history, file.ordinal));
	writeShelf(history, restored);
	current.files = std::move(remaining);
	writeShelf(directory, current);
}

namespace
{
	WorkingState workingState(const Snapshot& snapshot, const std::wstring& path)
	{
		if (!relativeGitPath(path)) throw std::runtime_error("Invalid working file path.");
		const auto name = fs::path(snapshot.root) / path;
		const auto attributes = GetFileAttributesW(name.c_str());
		if (attributes == INVALID_FILE_ATTRIBUTES) {
			const auto code = GetLastError();
			if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND)
				throw std::runtime_error("Cannot inspect " + utf8(path));
			return {path, false, {}};
		}
		if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
			throw std::runtime_error("Cannot overwrite a directory or symbolic link.");
		return {path, true, readBytes(name)};
	}

	// With --numstat -z, git apply reports the destination even for a rename.
	// Reverse the query for the source instead of splitting quoted patch headers.
	Change describePatch(const std::wstring& root, const std::string& bytes, Stop stop)
	{
		auto path = [&](bool reverse) {
			std::vector<std::wstring> args{L"apply", L"--numstat", L"-z"};
			if (reverse) args.push_back(L"--reverse");
			args.push_back(L"-");
			const auto stat = query(root, std::move(args), stop, bytes);
			size_t offset = 0;
			field(stat, offset, '\t');
			field(stat, offset, '\t');
			auto result = fromUtf8(field(stat, offset, '\0'));
			if (offset != stat.size() || !relativeGitPath(result))
				throw std::runtime_error("Cannot identify a single file in this patch.");
			return result;
		};
		Change change;
		change.path = path(false);
		if (bytes.find("\nrename from ") != std::string::npos || bytes.find("\nrename old ") != std::string::npos)
			change.originalPath = path(true);
		return change;
	}

	struct PatchVersions {
		WorkingState base, shelved;
	};

	PatchVersions reconstructPatch(const Snapshot& snapshot, const ShelfFile& file, const std::string& bytes, Stop stop)
	{
		const auto& root = snapshot.root;
		TemporaryIndex index(gitPath(root, L"index", stop));
		// Use the patch's pre-image even when HEAD has moved. A plain unified
		// patch without object IDs can still be checked against the current tree.
		if (bytes.find("\nindex ") == std::string::npos && bytes.find("\nnew file mode ") == std::string::npos) {
			Snapshot base;
			base.root = root;
			base.head = snapshot.head.empty() ? currentHead(root, stop) : snapshot.head;
			headIndex(base, index.path, stop);
		} else {
			query(root, {L"apply", L"--numstat", L"-z", L"--build-fake-ancestor=" + index.path, L"-"}, stop, bytes);
		}
		auto state = [&](const std::wstring& path) {
			const auto item = indexed(root, path, stop, index.path);
			if (item.present() && !item.regular()) throw std::runtime_error("This patch does not contain a regular file.");
			return WorkingState{path, item.present(), fileBytes(root, path, item, true, stop)};
		};
		auto before = state(file.originalPath.empty() ? file.path : file.originalPath);
		inIndex(root, index.path, {L"apply", L"--cached", L"-"}, stop, bytes);
		return {std::move(before), state(file.path)};
	}

	DiffContent shelfComparison(const DiffRequest& request, Stop stop)
	{
		Snapshot source;
		source.root = request.root;
		ShelfEntry entry;
		entry.id = request.shelf->id;
		const auto bytes = readBytes(patchPath(shelfDirectory(source, entry, stop), request.shelf->ordinal));
		const auto change = describePatch(source.root, bytes, stop);
		if (change.path != request.right.path || (change.originalPath.empty() ? change.path : change.originalPath) != request.left.path)
			throw std::runtime_error("The patch paths changed. Open the file from Shelf again.");
		const ShelfFile file{change.path, change.path, change.originalPath, request.shelf->ordinal};
		PatchVersions versions;
		try { versions = reconstructPatch(source, file, bytes, stop); }
		catch (const std::runtime_error&) {
			if (stop.load() || request.shelf->withLocal || bytes.find("\n@@ ") == std::string::npos) throw;
			// With no common revision, display only the original patch hunks.
			// Keep their headers so omitted parts are clearly distinguishable.
			DiffContent context;
			for (size_t p = bytes.find("\n@@ ") + 1; p < bytes.size();) {
				const auto newline = bytes.find('\n', p);
				const auto next = newline == std::string::npos ? bytes.size() : newline + 1;
				const char kind = bytes[p];
				if (bytes.compare(p, 3, "@@ ") == 0) {
					context.left.append(bytes, p, next - p);
					context.right.append(bytes, p, next - p);
				} else {
					if (kind == '-' || kind == ' ') context.left.append(bytes, p + 1, next - p - 1);
					if (kind == '+' || kind == ' ') context.right.append(bytes, p + 1, next - p - 1);
				}
				p = next;
			}
			return context;
		}
		if (request.shelf->withLocal) {
			versions.base = workingState(source, change.path);
			if (!versions.base.present && !change.originalPath.empty()) versions.base = workingState(source, change.originalPath);
		}
		return {std::move(versions.base.bytes), std::move(versions.shelved.bytes)};
	}

	void requireWorkingState(const Snapshot& snapshot, const WorkingState& expected)
	{
		if (!(workingState(snapshot, expected.path) == expected))
			throw std::runtime_error(utf8(expected.path) + " changed during this operation. It was not overwritten.");
	}
}

void GitWorkspace::writeWorkingFiles(const Snapshot& snapshot, const std::vector<WorkingEdit>& edits, bool undo)
{
	// Treat both paths of a rename as one operation. Install content before
	// removing the other name, and leave later edits by another program alone.
	std::vector<const WorkingEdit*> order;
	for (const auto& edit : edits) {
		if (edit.before == edit.after) continue;
		requireWorkingState(snapshot, undo ? edit.after : edit.before);
		order.push_back(&edit);
	}
	if (order.size() == 2 && !(undo ? order.front()->before : order.front()->after).present)
		std::swap(order.front(), order.back());
	auto install = [&](const WorkingEdit& edit, bool reverse) {
		const auto& target = reverse ? edit.before : edit.after;
		const auto name = fs::path(snapshot.root) / target.path;
		requireWorkingState(snapshot, reverse ? edit.after : edit.before);
		if (target.present) replaceDisk(name, target.bytes);
		else if (!fs::remove(name)) throw std::runtime_error("Cannot remove " + utf8(target.path));
	};
	size_t done = 0;
	try {
		for (; done < order.size(); ++done) install(*order[done], undo);
	} catch (const std::exception& error) {
		try { while (done) install(*order[--done], !undo); }
		catch (const std::exception& repair) {
			throw std::runtime_error(std::string(error.what()) + "\nCould not restore the previous file: " + repair.what());
		}
		throw;
	}
}

GitWorkspace::ShelfApplication GitWorkspace::restoreShelfFile(const Snapshot& snapshot, const ShelfEntry& entry,
	const ShelfFile& file, Stop stop)
{
	const auto contents = readBytes(patchPath(shelfDirectory(snapshot, entry, stop), file.ordinal));
	const auto parsed = describePatch(snapshot.root, contents, stop);
	if (parsed.path != file.path || parsed.originalPath != file.originalPath)
		throw std::runtime_error("The patch no longer matches the selected Shelf file.");
	ShelfApplication result;
	result.edits.push_back({workingState(snapshot, file.path), {}});
	if (!file.originalPath.empty() && file.originalPath != file.path)
		result.edits.push_back({workingState(snapshot, file.originalPath), {}});

	auto direct = runGit(snapshot.root, {L"apply", L"-"}, stop, contents, {}, true);
	if (direct.cancelled) checkGit(std::move(direct));
	if (!direct.exitCode) {
		for (auto& edit : result.edits) edit.after = workingState(snapshot, edit.before.path);
		return result;
	}

	// Give Git an isolated index representing the local files. A clean
	// three-way result can be written immediately without opening a viewer.
	for (const auto& edit : result.edits) requireWorkingState(snapshot, edit.before);
	TemporaryIndex temporary(gitPath(snapshot.root, L"index", stop));
	headIndex(snapshot, temporary.path, stop);
	Change current;
	current.path = file.path;
	current.originalPath = file.originalPath;
	applyChoices(snapshot, temporary.path, {{current, {}}}, ChangeSide::Working, stop);
	auto merge = runGit(snapshot.root, {L"apply", L"--cached", L"--3way", L"-"}, stop, contents, temporary.path, true);
	if (merge.cancelled) checkGit(std::move(merge));
	const auto stages = unmerged(snapshot, file.path, stop, temporary.path);
	if (!stages.empty()) {
		result.conflict = mergeInput(snapshot, file.path, stages, stop);
		result.conflict->rebase = false;
	} else if (merge.exitCode) {
		// Delete/modify, add/add and rename collisions need not leave conflict
		// stages. Reconstruct the two patch versions before offering either side.
		const auto versions = reconstructPatch(snapshot, file, contents, stop);
		auto& destination = result.edits.front();
		const bool rename = result.edits.size() == 2;
		if (rename && destination.before.present && result.edits.back().before.present &&
			!(result.edits.back().before == versions.base))
			throw std::runtime_error("Both names of this rename have local changes. Resolve the destination before applying the patch.");
		const auto& local = rename && !destination.before.present ? result.edits.back().before : destination.before;
		if (!rename && versions.base.present && versions.shelved.present && local.present && textBytes(versions.base.bytes) &&
			textBytes(versions.shelved.bytes) && textBytes(local.bytes))
			checkGit(std::move(merge));
		MergeFile conflict;
		conflict.path = file.path;
		conflict.hasBase = versions.base.present;
		conflict.base = versions.base.bytes;
		conflict.hasOurs = local.present;
		conflict.ours = local.bytes;
		conflict.hasTheirs = versions.shelved.present;
		conflict.theirs = versions.shelved.bytes;
		conflict.text = conflict.decode();
		destination.after = versions.shelved;
		if (rename) result.edits.back().after = {file.originalPath, false, {}};
		result.conflict = std::move(conflict);
		return result;
	}
	for (auto& edit : result.edits) {
		const auto& path = edit.before.path;
		edit.after.path = path;
		if (path == file.path && result.conflict) continue;
		const auto merged = indexed(snapshot.root, path, stop, temporary.path);
		if (merged.present() && !merged.regular()) throw std::runtime_error("Cannot merge this file type.");
		edit.after.present = merged.present();
		edit.after.bytes = fileBytes(snapshot.root, path, merged, true, stop);
	}
	if (!result.conflict) writeWorkingFiles(snapshot, result.edits, false);
	return result;
}

std::string GitWorkspace::patchContents(const Snapshot& snapshot, const std::vector<FileChoice>& files, Stop stop)
{
	const auto patches = buildPatches(snapshot, files, stop);
	std::string contents;
	for (const auto& patch : patches) contents += patch.data;
	return contents;
}

void GitWorkspace::exportPatch(const std::wstring& destination, const std::string& bytes)
{
	replaceDisk(destination, bytes);
}

std::wstring GitWorkspace::excludePath(const std::wstring& root, Stop stop)
{
	return gitPath(root, L"info/exclude", stop);
}

void GitWorkspace::ignoreFiles(const std::wstring& destination, const std::vector<std::wstring>& files)
{
	const fs::path path(destination);
	const auto attributes = GetFileAttributesW(path.c_str());
	std::string data;
	if (attributes == INVALID_FILE_ATTRIBUTES) {
		const auto code = GetLastError();
		if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND)
			throw std::runtime_error("Cannot inspect the ignore file.");
	} else {
		if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_READONLY))
			throw std::runtime_error("Expected a writable, regular ignore file.");
		data = readBytes(path);
		if (data.find('\0') != std::string::npos) throw std::runtime_error("Cannot append patterns to a binary or UTF-16 ignore file.");
	}
	const auto newline = data.find("\r\n") == std::string::npos ? "\n" : "\r\n";
	if (!data.empty() && data.back() != '\n' && data != "\xef\xbb\xbf") data += newline;
	for (const auto& file : files) {
		if (!relativeGitPath(file) || file.find_first_of(L"\r\n") != std::wstring::npos)
			throw std::runtime_error("Invalid path for an ignore rule.");
		// Anchor to the root and quote metacharacters so a single file never becomes a glob.
		data += '/';
		for (const auto ch : utf8(file)) {
			if (ch == '*' || ch == '?' || ch == '[' || ch == ']' || ch == '\\' || ch == ' ') data += '\\';
			data += ch;
		}
		data += newline;
	}
	replaceDisk(path, data);
}

void GitWorkspace::importPatch(const Snapshot& snapshot, const std::wstring& path, Stop stop)
{
	const auto bytes = readBytes(path);
	auto starts = patchStarts(bytes, "diff --git ");
	if (starts.empty()) starts = patchStarts(bytes, "Index: ");
	if (starts.empty()) starts.push_back(0);
	starts.push_back(bytes.size());
	std::vector<SavedPatch> patches;
	for (size_t i = 0; i + 1 < starts.size(); ++i) {
		auto patch = bytes.substr(starts[i], starts[i + 1] - starts[i]);
		auto file = describePatch(snapshot.root, patch, stop);
		patches.push_back({std::move(patch), std::move(file)});
	}
	publishShelf(snapshot, fs::path(path).stem().wstring(), patches, stop);
}

