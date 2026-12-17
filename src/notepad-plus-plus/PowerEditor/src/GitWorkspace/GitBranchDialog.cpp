// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "GitBranches.h"
#include "GitDialog.h"
#include "GitWorkspacePage.h"
#include "GitRemote.h"
#include <filesystem>

namespace GitWorkspace
{
	namespace
	{
		using Stop = const std::atomic_bool&;
		const Ref* findRef(const Snapshot& source, const std::wstring& name)
		{
			const auto it = std::find_if(source.refs.begin(), source.refs.end(), [&](const auto& item) { return item.name == name; });
			return it == source.refs.end() ? nullptr : &*it;
		}

		void checkRef(const Snapshot& current, const Ref& ref)
		{
			const auto* fresh = findRef(current, ref.name);
			if (!fresh || fresh->hash != ref.hash || fresh->worktree != ref.worktree)
				throw std::runtime_error("The selected reference or its worktree changed. Refresh and try again.");
		}
	}

	std::pair<std::wstring, std::wstring> remoteBranch(const Snapshot& source, const Ref& ref)
	{
		const auto name = ref.shortName();
		std::wstring server;
		for (const auto& candidate : source.remotes)
			if (candidate.size() > server.size() && name.compare(0, candidate.size() + 1, candidate + L"/") == 0)
				server = candidate;
		if (server.empty()) return {};
		return {server, name.substr(server.size() + 1)};
	}

	bool planCheckout(HWND owner, const Snapshot& source, const Ref& ref, CheckoutPlan& plan)
	{
		if (ref.tag()) {
			if (!confirm(owner, L"Checkout Tag", L"Check out " + ref.shortName() + L" in detached HEAD?", L"Checkout")) return false;
			plan.args = {L"switch", L"--detach", L"--", ref.hash};
			return true;
		}
		if (ref.local()) {
			plan.local = ref.shortName();
			plan.localHash = ref.hash;
			plan.openPath = ref.worktree;
			plan.args = {L"switch", L"--", plan.local};
			return true;
		}
		plan.local = remoteBranch(source, ref).second;
		const auto* local = findRef(source, L"refs/heads/" + plan.local);
		if (plan.local.empty() || (local && !local->upstream.empty() && local->upstream != ref.name)) {
			std::vector<std::pair<std::wstring, std::wstring>> fields{{L"New local branch name", plan.local}};
			if (!prompt(owner, L"Checkout " + ref.shortName(), L"Choose a new local name for this remote branch.", fields, L"Checkout"))
				return false;
			plan.local = fields.front().second;
			if (plan.local.empty() || findRef(source, L"refs/heads/" + plan.local))
				throw std::runtime_error("Enter an unused local branch name.");
			local = nullptr;
		}
		if (!local) {
			plan.args = {L"switch", L"-c", plan.local, L"--track", ref.name};
			return true;
		}
		if (!local->worktree.empty() && plan.local != source.branch) {
			plan.openPath = local->worktree;
			return true;
		}
		plan.localHash = local->hash;
		if (local->upstream.empty()) plan.upstream = ref.name;
		bool reset = true;
		if (ref.hash != local->hash && !runOperation<bool>(owner, L"Check Local Commits",
			[root = source.root, from = local->hash, to = ref.hash](Stop stop) { return ancestorOf(root, from, to, stop); })) {
			const auto choice = chooseAction(owner, L"Checkout Remote Branch", L"Branch " + plan.local +
				L" has local commits missing from " + ref.shortName() + L". Rebase them on the remote branch or drop them?",
				L"Checkout and Rebase", L"Drop Local Commits", L"Cancel");
			if (choice == IDCANCEL) return false;
			if (choice == IDYES) { reset = false; plan.rebase = ref.hash; }
		}
		plan.args = reset ? std::vector<std::wstring>{L"switch", L"-C", plan.local, ref.hash} :
			std::vector<std::wstring>{L"switch", L"--", plan.local};
		return true;
	}

	std::string checkout(const Snapshot& source, const Ref& ref, const CheckoutPlan& plan, Stop stop)
	{
		const auto current = readRepository(source.root, stop);
		if (current.operation != Operation::None || current.head != source.head || current.branch != source.branch)
			throw std::runtime_error("The current branch changed. Review the checkout again.");
		checkRef(current, ref);
		if (!plan.localHash.empty()) {
			const auto* local = findRef(current, L"refs/heads/" + plan.local);
			if (!local || local->hash != plan.localHash || (local->shortName() != current.branch && !local->worktree.empty()))
				throw std::runtime_error("The local branch changed. Refresh before checking it out.");
		}
		auto result = gitCommand(source.root, plan.args, stop);
		if (!plan.upstream.empty())
			gitCommand(source.root, {L"branch", L"--set-upstream-to=" + plan.upstream, L"--", plan.local}, stop);
		if (!plan.rebase.empty()) result += gitCommand(source.root, {L"rebase", L"--no-autostash", L"--", plan.rebase}, stop);
		return result;
	}

	bool canDeleteRefs(const Snapshot& source, const std::vector<Ref>& selection)
	{
		if (selection.empty()) return false;
		for (const auto& ref : selection) {
			if (ref.local() && (ref.shortName() == source.branch || !ref.worktree.empty())) return false;
			if (ref.remote()) {
				const auto target = remoteBranch(source, ref);
				if (target.first.empty() || target.second.empty() || target.second == L"main" || target.second == L"master") return false;
			}
		}
		return true;
	}

	void deleteRefs(const Snapshot& source, const std::vector<Ref>& selection, Stop stop)
	{
		const auto current = readRepository(source.root, stop);
		if (!canDeleteRefs(current, selection)) throw std::runtime_error("The selected references cannot be deleted.");
		std::map<std::wstring, std::vector<Ref>> remotes;
		std::vector<std::wstring> branches{L"branch", L"-d", L"--"}, tags{L"tag", L"-d", L"--"};
		for (const auto& ref : selection) {
			checkRef(current, ref);
			if (ref.remote()) {
				const auto target = remoteBranch(current, ref);
				if (target != remoteBranch(source, ref)) throw std::runtime_error("The remote changed. Refresh the branch list.");
				remotes[target.first].push_back(ref);
			} else (ref.local() ? branches : tags).push_back(ref.shortName());
		}
		if (branches.size() > 3) gitCommand(source.root, std::move(branches), stop);
		if (tags.size() > 3) gitCommand(source.root, std::move(tags), stop);
		for (const auto& group : remotes) {
			std::vector<std::wstring> args{L"push"};
			std::vector<std::wstring> names;
			for (const auto& ref : group.second) {
				const auto branch = L"refs/heads/" + remoteBranch(current, ref).second;
				args.push_back(L"--force-with-lease=" + branch + L":" + ref.hash);
				names.push_back(L":" + branch);
			}
			args.insert(args.end(), {L"--", group.first});
			args.insert(args.end(), names.begin(), names.end());
			gitCommand(source.root, std::move(args), stop);
		}
	}

	std::wstring createWorkingTree(HWND owner, const Snapshot& source, const Ref& initial)
	{
		namespace fs = std::filesystem;
		Modal dialog;
		Menu menu;
		Button from, create, browse, ok, cancel;
		HWND edits[3]{};
		RECT frames[3]{};
		const wchar_t* labels[]{L"Branch name", L"Project name", L"Location"};
		const fs::path base(source.root);
		const auto suggest = [&](const std::wstring& name) {
			auto suggestion = base.filename().wstring() + L"-" + name;
			std::replace(suggestion.begin(), suggestion.end(), L'/', L'-');
			return suggestion;
		};
		Ref ref = initial;
		std::wstring path, error, suggested;
		auto choose = [&](const Ref& next) {
			const bool automaticName = editorText(edits[1]).empty() || editorText(edits[1]) == suggested;
			ref = next;
			from.setContent(ref.shortName().c_str());
			if (automaticName) {
				const auto local = create.checked ? editorText(edits[0]) : std::wstring{};
				suggested = suggest(local.empty() ? ref.shortName() : local);
				editorText(edits[1], suggested);
			}
		};
		dialog.init = [&] {
			menu.create(dialog.window, dialog.instance);
			dialog.button(from, 5, L"From", [&] {
				std::vector<Menu::Item> items;
				for (const auto& candidate : source.refs) {
					auto label = candidate.shortName();
					if (candidate.tag()) label += L"  (tag)";
					items.push_back({Caption(label, candidate.worktree.empty() ? Icon::None : Icon::Worktree), true, [&, candidate] { choose(candidate); }});
				}
				menu.open(below(from.window()), from.window(), std::move(items), dialog.font);
			});
			from.framed = from.combo = true;
			dialog.button(create, 3, L"New branch", [&] {
				create.checked = !create.checked; create.repaint();
				EnableWindow(edits[0], create.checked);
				if (create.checked) focus(edits[0]);
				InvalidateRect(dialog.window, nullptr, FALSE);
			});
			create.checkbox = true;
			for (int i = 0; i < 3; ++i) {
				edits[i] = createText(dialog.window, dialog.instance, 10 + i, labels[i]);
				textStyle(edits[i], dialog.font);
				dialog.bindInput(edits[i]);
			}
			EnableWindow(edits[0], FALSE);
			dialog.button(browse, 4, L"Browse for Location", [&] {
				const auto folder = chooseGitFolder(dialog.window, L"Select Worktree Location");
				if (!folder.empty()) editorText(edits[2], folder);
			});
			browse.framed = true;
			browse.setContent(Icon::Folder);
			choose(ref);
			from.repaint();
			editorText(edits[2], base.parent_path().wstring());
			dialog.button(ok, IDOK, L"Create and Open Worktree", dialog.accept);
			ok.primary = true;
			dialog.button(cancel, IDCANCEL, L"Cancel", [&] { dialog.finish(false); });
			cancel.framed = true;
		};
		dialog.layout = [&] {
			RECT r{}; GetClientRect(dialog.window, &r);
			const int x = pixels(132), width = r.right - x - pixels(14);
			place(from.window(), x, pixels(12), width, pixels(26));
			place(create.window(), pixels(10), pixels(48), x - pixels(14), pixels(24));
			for (int i = 0; i < 3; ++i) {
				const int y = pixels(48 + i * 37);
				frames[i] = {x, y, x + width, y + pixels(24)};
				const int h = static_cast<int>(SendMessageW(edits[i], SCI_TEXTHEIGHT, 0, 0));
				place(edits[i], x + pixels(5), y + (pixels(24) - h) / 2, width - pixels(i == 2 ? 36 : 10), h);
			}
			place(browse.window(), frames[2].right - pixels(26), frames[2].top + 1, pixels(24), pixels(24) - 2);
			place(ok.window(), r.right - pixels(308), r.bottom - pixels(38), pixels(201), pixels(27));
			place(cancel.window(), r.right - pixels(98), r.bottom - pixels(38), pixels(84), pixels(27));
		};
		dialog.paint = [&](HDC dc) {
			Appearance::label(dc, {pixels(14), pixels(12), pixels(126), pixels(38)}, L"From branch", Appearance::text());
			const auto brush = CreateSolidBrush(Appearance::border());
			for (int i = 0; i < 3; ++i) {
				const auto& r = frames[i];
				if (i) Appearance::label(dc, {pixels(14), r.top, r.left, r.bottom}, labels[i], Appearance::text());
				FrameRect(dc, &r, brush);
			}
			DeleteObject(brush);
			if (!error.empty()) Appearance::label(dc, {pixels(14), pixels(154), frames[2].right, pixels(194)}, error, Appearance::changeColor(L'D'));
			else {
				const auto pathText = (fs::path(editorText(edits[2])) / editorText(edits[1])).wstring();
				Appearance::label(dc, {frames[2].left, pixels(152), frames[2].right, pixels(171)}, L"The worktree will be created in", Appearance::muted());
				RECT destination{frames[2].left, pixels(171), frames[2].right, pixels(193)};
				SetTextColor(dc, Appearance::muted());
				SetBkMode(dc, TRANSPARENT);
				DrawTextW(dc, pathText.c_str(), -1, &destination, DT_PATH_ELLIPSIS | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
			}
		};
		dialog.event = [&](UINT msg, WPARAM, LPARAM param) {
			if (msg != WM_NOTIFY) return false;
			const auto& notice = *reinterpret_cast<SCNotification*>(param);
			if (notice.nmhdr.code == SCN_MODIFIED && (notice.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) {
				error.clear();
				if (notice.nmhdr.hwndFrom == edits[0] && create.checked && editorText(edits[1]) == suggested) {
					const auto branch = editorText(edits[0]);
					suggested = suggest(branch.empty() ? ref.shortName() : branch);
					editorText(edits[1], suggested);
				}
				InvalidateRect(dialog.window, nullptr, FALSE);
			}
			return false;
		};
		dialog.accept = [&] {
			const auto branch = editorText(edits[0]), name = editorText(edits[1]), folder = editorText(edits[2]);
			const auto local = create.checked ? branch : ref.remote() ? remoteBranch(source, ref).second : std::wstring{};
			if (ref.name.empty()) error = L"Select a branch or tag.";
			else if ((create.checked || ref.remote()) && (local.empty() || local[0] == L'-' || findRef(source, L"refs/heads/" + local)))
				error = L"Choose an unused local branch name.";
			else if (name.empty() || name == L"." || name == L".." || name.find_first_of(L"<>:\"/\\|?*\r\n") != std::wstring::npos)
				error = L"Enter a valid project name.";
			else if (!fs::path(folder).is_absolute()) error = L"Enter an absolute parent directory.";
			else {
				const auto destination = (fs::path(folder) / name).wstring();
				std::vector<std::wstring> args{L"worktree", L"add"};
				if (!local.empty()) {
					args.insert(args.end(), {L"-b", local});
					if (ref.remote()) args.push_back(L"--track");
				} else if (ref.tag()) args.push_back(L"--detach");
				else if (!ref.worktree.empty()) {
					if (!confirm(dialog.window, L"Branch Already Checked Out", L"Branch " + ref.shortName() + L" is in use at " +
						ref.worktree + L". Check it out in a second worktree? Changes to the branch affect both worktrees.", L"Checkout")) return;
					args.push_back(L"--force");
				}
				args.insert(args.end(), {L"--", destination, !local.empty() || ref.tag() ? ref.name : ref.shortName()});
				try {
					runOperation<std::string>(dialog.window, L"Create Worktree", [root = source.root, ref, args](Stop stop) {
						checkRef(readRepository(root, stop), ref);
						return gitCommand(root, args, stop);
					});
					path = destination;
					dialog.finish(true);
					return;
				} catch (const std::exception& failure) {
					showDetails(dialog.window, L"Create Worktree", L"Git could not create this worktree.", fromUtf8(failure.what()));
					return;
				}
			}
			InvalidateRect(dialog.window, nullptr, FALSE);
		};
		if (!dialog.run(owner, L"New Worktree", 600, 282)) return {};
		return path;
	}
}
