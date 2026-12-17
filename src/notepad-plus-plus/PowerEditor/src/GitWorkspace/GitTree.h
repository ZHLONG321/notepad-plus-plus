// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitControls.h"
#include "GitRepository.h"
#include <map>

namespace GitWorkspace
{
	// Keep painting, pointer hit-testing and keyboard disclosure on the same rows.
	struct TreeLayout {
		int arrow, check, content;
		TreeLayout(int depth, bool withCheck, int left = 0)
			: arrow(left + pixels(10 + depth * 19)), check(left + pixels(25 + depth * 19)),
			  content(left + pixels((withCheck ? 47 : 25) + depth * 19)) {}
		bool hitArrow(int x) const { return abs(x - arrow) <= pixels(8); }
		bool hitCheck(int x) const { return x >= check - pixels(2) && x < check + pixels(18); }
	};

	inline Icon fileIcon(const std::wstring& name)
	{
		const auto dot = name.find_last_of(L'.');
		if (dot == std::wstring::npos) return Icon::Document;
		const auto extension = name.c_str() + dot + 1;
		static const std::pair<const wchar_t*, Icon> types[] {
			{L"cpp", Icon::CodeFile}, {L"cc", Icon::CodeFile}, {L"cxx", Icon::CodeFile}, {L"c", Icon::C},
			{L"h", Icon::Header}, {L"hpp", Icon::Header}, {L"cs", Icon::CS}, {L"java", Icon::Java},
			{L"js", Icon::Js}, {L"jsx", Icon::Js}, {L"ts", Icon::Ts}, {L"tsx", Icon::Ts},
			{L"py", Icon::PythonFile}, {L"pyi", Icon::PythonFile}, {L"kt", Icon::KotlinFile}, {L"kts", Icon::KotlinFile},
			{L"html", Icon::Html}, {L"htm", Icon::Html}, {L"css", Icon::Css}, {L"json", Icon::DataFile},
			{L"xml", Icon::Xml}, {L"yaml", Icon::Yaml}, {L"yml", Icon::Yaml}, {L"toml", Icon::Toml},
			{L"ini", Icon::Config}, {L"cfg", Icon::Config}, {L"csv", Icon::Csv}, {L"sql", Icon::Sql},
			{L"md", Icon::Markdown}, {L"markdown", Icon::Markdown}, {L"rst", Icon::Rst},
			{L"txt", Icon::TextFile}, {L"log", Icon::TextFile}, {L"gitignore", Icon::GitIgnore},
			{L"sh", Icon::Shell}, {L"bash", Icon::Shell}, {L"zip", Icon::Archive}, {L"jar", Icon::Archive},
			{L"patch", Icon::Patch}, {L"diff", Icon::Patch}, {L"bin", Icon::Binary},
			{L"png", Icon::ImageFile}, {L"jpg", Icon::ImageFile}, {L"jpeg", Icon::ImageFile},
			{L"gif", Icon::ImageFile}, {L"bmp", Icon::ImageFile}, {L"svg", Icon::ImageFile}, {L"webp", Icon::ImageFile}
		};
		for (const auto& type : types) if (_wcsicmp(extension, type.first) == 0) return type.second;
		return Icon::Document;
	}

	struct Tree
	{
		enum class Kind { Folder, Directory, Reference, File, Head, Action, Repository };
		struct Node {
			std::wstring name;
			std::vector<int> children;
			int parent = 0, index = -1;
			Kind kind = Kind::Folder;
			bool expanded = true;
			size_t fileCount = 0;
			Icon icon = Icon::None, badge = Icon::None;
			size_t repository = SIZE_MAX;
		};
		struct Row { int node, depth; };

		std::vector<Node> nodes{Node{}};
		std::vector<Row> rows;

		int add(int parent, std::wstring name, Kind kind, int index = -1, bool expanded = true)
		{
			const int id = static_cast<int>(nodes.size());
			nodes.push_back({std::move(name), {}, parent, index, kind, expanded});
			if (kind == Kind::File) nodes.back().icon = fileIcon(nodes.back().name);
			nodes[parent].children.push_back(id);
			if (kind == Kind::File)
				for (int branch = parent; branch != 0; branch = nodes[branch].parent) ++nodes[branch].fileCount;
			return id;
		}

		void append(int id, int depth, std::vector<int>& indices)
		{
			indices[id] = static_cast<int>(rows.size());
			rows.push_back({id, depth});
			if (nodes[id].expanded) {
				for (int child : nodes[id].children) append(child, depth + 1, indices);
			}
		}

		std::vector<int> rebuild(Rows& list)
		{
			list.treeRows = true;
			rows.clear();
			std::vector<int> indices(nodes.size(), -1);
			for (int root : nodes.front().children) append(root, 0, indices);
			list.setCount(static_cast<int>(rows.size()));
			return indices;
		}

		int nodeAt(int row) const
		{
			return row >= 0 && static_cast<size_t>(row) < rows.size() ? rows[row].node : -1;
		}

		void toggle(Rows& list, int row)
		{
			const int changed = nodeAt(row);
			if (changed < 0 || rows.size() != static_cast<size_t>(list.size())) return;
			const int cursor = nodeAt(list.cursor()), anchor = nodeAt(list.anchor()), first = nodeAt(list.first());
			std::vector<int> selection;
			for (int selected : list.selection()) selection.push_back(nodeAt(selected));
			nodes[changed].expanded = !nodes[changed].expanded;
			const auto indices = rebuild(list);
			const auto visible = [&](int node) {
				if (node < 0) return -1;
				return indices[node] < 0 ? indices[changed] : indices[node];
			};
			std::vector<int> selected;
			for (int id : selection) selected.push_back(visible(id));
			list.restoreSelection(selected, visible(cursor), visible(anchor), visible(first));
		}

		bool disclosure(Rows& list, int row, int keyOrX, bool keyboard)
		{
			if (!list.valid(row) || nodeAt(row) < 0) return false;
			const auto entry = rows[row];
			auto& node = nodes[entry.node];
			if (!keyboard) {
				const TreeLayout layout(entry.depth, false, list.frame ? 1 : 0);
				if (node.children.empty() || !layout.hitArrow(keyOrX)) return false;
				toggle(list, row);
				return true;
			}
			if (keyOrX == VK_RIGHT && !node.children.empty()) {
				if (node.expanded) list.select(row + 1);
				else toggle(list, row);
			} else if (keyOrX == VK_LEFT) {
				if (node.expanded && !node.children.empty()) toggle(list, row);
				else if (node.parent != 0) {
					for (int parent = row - 1; parent >= 0; --parent) {
						if (rows[parent].node == node.parent) { list.select(parent); break; }
					}
				}
			}
			return true;
		}

		template<class Visit> void visitFiles(int node, const Visit& visit) const
		{
			const auto& item = nodes[node];
			if (item.kind == Kind::File) visit(item.index);
			for (int child : item.children) visitFiles(child, visit);
		}

		void addFiles(int node, std::vector<bool>& seen, std::vector<int>& result) const
		{
			visitFiles(node, [&](int index) {
				if (seen[index]) return;
				seen[index] = true;
				result.push_back(index);
			});
		}

		std::vector<int> filesUnder(const std::vector<int>& selected, size_t count) const
		{
			std::vector<int> result;
			if (selected.empty()) return result;
			std::vector<bool> seen(count);
			for (int row : selected) {
				const int node = nodeAt(row);
				if (node < 0) return {};
				addFiles(node, seen, result);
			}
			return result;
		}

		void sortFiles(bool sortRoots = true)
		{
			// Collapse only uninterrupted file paths. Changelists, shelves and
			// branch categories keep their own identities and expansion controls.
			for (size_t id = 1; id < nodes.size(); ++id) {
				auto& folder = nodes[id];
				if (folder.kind != Kind::Directory) continue;
				while (folder.children.size() == 1) {
					auto& child = nodes[folder.children.front()];
					if (child.kind != Kind::Directory) break;
					folder.name += L"/" + child.name;
					folder.children = std::move(child.children);
					for (int index : folder.children) nodes[index].parent = static_cast<int>(id);
				}
			}
			for (auto& node : nodes) {
				if (!sortRoots && &node == &nodes.front()) continue;
				std::stable_sort(node.children.begin(), node.children.end(), [&](int lhs, int rhs) {
					const auto& left = nodes[lhs];
					const auto& right = nodes[rhs];
					if ((left.kind == Kind::File) != (right.kind == Kind::File)) return right.kind == Kind::File;
					return left.name < right.name;
				});
			}
		}

		int fileAt(int row) const
		{
			const int id = nodeAt(row);
			if (id < 0) return -1;
			const auto& node = nodes[id];
			return node.kind == Kind::File ? node.index : -1;
		}
	};

	inline int addPath(Tree& tree, std::map<std::pair<int, std::wstring>, int>& directories,
		int root, const std::wstring& path, Tree::Kind kind, int index)
	{
		int parent = root;
		size_t start = 0;
		for (size_t slash = path.find(L'/'); slash != std::wstring::npos; slash = path.find(L'/', start)) {
			auto directory = path.substr(start, slash - start);
			const auto position = directories.emplace(std::make_pair(parent, directory), 0);
			if (position.second) position.first->second = tree.add(parent, std::move(directory),
				kind == Tree::Kind::File ? Tree::Kind::Directory : Tree::Kind::Folder);
			parent = position.first->second;
			start = slash + 1;
		}
		return tree.add(parent, path.substr(start), kind, index);
	}

	inline void treeLabel(HDC dc, RECT rect, const std::wstring& name, COLORREF fg, size_t count = 0, HFONT bold = nullptr)
	{
		const auto previous = bold ? SelectObject(dc, bold) : nullptr;
		Appearance::label(dc, rect, name, fg);
		if (count) {
			SIZE extent{};
			GetTextExtentPoint32W(dc, name.c_str(), static_cast<int>(name.size()), &extent);
			rect.left += extent.cx + pixels(6);
		}
		if (previous) SelectObject(dc, previous);
		if (count && rect.left < rect.right) {
			const auto suffix = std::to_wstring(count) + (count == 1 ? L" file" : L" files");
			SIZE width{};
			GetTextExtentPoint32W(dc, suffix.c_str(), static_cast<int>(suffix.size()), &width);
			if (width.cx <= rect.right - rect.left)
				Appearance::label(dc, rect, suffix, RGB(115, 118, 124));
		}
	}

	inline void drawTree(const Tree& tree, const std::vector<CommitFile>& visibleFiles, HDC dc, int row, RECT rect,
		COLORREF fg, COLORREF, bool withCheck = false, bool counts = false)
	{
		const auto entry = tree.rows[row];
		const auto& node = tree.nodes[entry.node];
		const auto layout = TreeLayout(entry.depth, withCheck, rect.left);
		if (!node.children.empty()) chevron(dc, layout.arrow, (rect.top + rect.bottom) / 2, node.expanded);
		rect.left = layout.content;
		rect.right -= pixels(5);
		auto icon = node.icon;
		auto name = node.name;
		if (node.kind == Tree::Kind::File) {
			const auto& file = visibleFiles[node.index];
			const wchar_t state = file.status.empty() ? L'M' : file.status.front();
			fg = Appearance::fileColor(state);
			if (!file.originalPath.empty()) {
				const auto old = file.originalPath.substr(file.originalPath.find_last_of(L'/') + 1);
				name = old + L"  \u2192  " + name;
			}
		} else if (node.kind == Tree::Kind::Directory) {
			icon = Icon::Folder;
		} else if (node.kind == Tree::Kind::Reference) {
			if (icon == Icon::None) icon = Icon::Branch;
		}
		if (icon != Icon::None) {
			drawIcon(dc, {rect.left, rect.top, rect.left + pixels(16), rect.bottom}, icon);
			rect.left += pixels(20);
		}
		if (node.badge != Icon::None) {
			drawIcon(dc, {rect.right - pixels(16), rect.top, rect.right, rect.bottom}, node.badge);
			rect.right -= pixels(20);
		}
		treeLabel(dc, rect, name, fg, counts && node.kind != Tree::Kind::File ? node.fileCount : 0);
	}

	inline void populateTree(Tree& tree, Rows& list, const std::vector<CommitFile>& files, const std::wstring& root = {})
	{
		tree = {};
		std::map<std::pair<int, std::wstring>, int> directories;
		const int parent = !root.empty() && !files.empty() ? tree.add(0, root, Tree::Kind::Folder) : 0;
		for (size_t i = 0; i < files.size(); ++i)
			addPath(tree, directories, parent, files[i].path, Tree::Kind::File, static_cast<int>(i));
		tree.sortFiles();
		tree.rebuild(list);
	}

	// A file number belongs to the caller's list. Expanding a directory only
	// changes the visible row numbers, never the inclusion or preview target.
	class FileSelector
	{
		Tree _tree;
		std::vector<CommitFile> _files;
		Button _expand, _collapse, _group;
		Hint _hint;
		bool _grouped = true;

		int nodeState(int id) const {
			const auto& node = _tree.nodes[id];
			if (node.kind == Tree::Kind::File) return state(node.index);
			int value = -1;
			for (int child : node.children) {
				int next = nodeState(child);
				if (value != -1 && value != next) return 1;
				value = next;
			}
			return (std::max)(0, value);
		}

		void notify() {
			if (onSelect) onSelect(cursor());
		}


		void toggle(int row) {
			if (!state || !include || row < 0 || row >= rows.size()) return;
			const int node = _tree.rows[row].node;
			std::vector<bool> seen(_files.size());
			std::vector<int> files;
			_tree.addFiles(node, seen, files);
			include(files, nodeState(node) != 2);
			rows.repaint();
		}

		void rebuild(int selected) {
			if (_grouped) populateTree(_tree, rows, _files);
			else {
				_tree = {};
				for (size_t i = 0; i < _files.size(); ++i)
					_tree.add(0, _files[i].path, Tree::Kind::File, static_cast<int>(i));
				_tree.rebuild(rows);
			}
			const bool folders = _tree.nodes.size() > _files.size() + 1;
			EnableWindow(_expand.window(), folders);
			EnableWindow(_collapse.window(), folders);
			_group.checked = _grouped;
			_group.repaint();
			if (!select(selected)) notify();
		}

		void expand(bool value) {
			const int selected = cursor();
			for (auto& node : _tree.nodes) node.expanded = value;
			_tree.rebuild(rows);
			if (!select(selected)) notify();
		}

	public:
		Rows rows;
		std::function<int(int)> state;
		std::function<void(const std::vector<int>&, bool)> include;
		std::function<void(int)> onSelect, open;

		int cursor() const { return _tree.fileAt(rows.cursor()); }
		int next(bool forward) const {
			for (int row = rows.cursor() + (forward ? 1 : -1); row >= 0 && row < rows.size(); row += forward ? 1 : -1) {
				const int index = _tree.fileAt(row);
				if (index >= 0) return index;
			}
			return -1;
		}

		bool select(int file, bool reveal = false) {
			if (file < 0) return false;
			if (reveal) {
				bool changed = false;
				for (const auto& leaf : _tree.nodes) if (leaf.kind == Tree::Kind::File && leaf.index == file) {
					for (int id = leaf.parent; id != 0; id = _tree.nodes[id].parent) {
						if (!_tree.nodes[id].expanded) changed = _tree.nodes[id].expanded = true;
					}
					break;
				}
				if (changed) _tree.rebuild(rows);
			}
			for (int row = 0; row < rows.size(); ++row) if (_tree.fileAt(row) == file) {
				rows.select(row);
				return true;
			}
			return false;
		}

		std::vector<int> selected() const {
			return _tree.filesUnder(rows.selection(), _files.size());
		}

		void files(std::vector<CommitFile> values, int wanted = 0) {
			_files = std::move(values);
			rebuild(wanted);
		}

		void create(HWND parent, HINSTANCE instance, HFONT font, int id, const wchar_t* name) {
			rows.create(parent, instance, id, name, true);
			rows.font(font);
			rows.drawRow = [this](HDC dc, int row, RECT rect, COLORREF fg, COLORREF bg) {
				if (state) {
					drawCheckBox(dc, TreeLayout(_tree.rows[row].depth, true, rect.left).check, (rect.top + rect.bottom) / 2, nodeState(_tree.rows[row].node));
				}
				drawTree(_tree, _files, dc, row, rect, fg, bg, static_cast<bool>(state), true);
			};
			rows.onSelection = [this](int) { notify(); };
			rows.onSpace = [this](int row) {
				if (!state || !include) return;
				const auto files = selected();
				if (files.empty()) { toggle(row); return; }
				include(files, std::any_of(files.begin(), files.end(), [&](int file) { return state(file) != 2; }));
				rows.repaint();
			};
			rows.hitCheck = [this](int row, int x) {
				if (!state || !include) return false;
				return TreeLayout(_tree.rows[row].depth, true, rows.frame ? 1 : 0).hitCheck(x);
			};
			rows.onCheck = [this](int row) {
				toggle(row);
				if (rows.cursor() != row) rows.select(row);
			};
			rows.onDisclosure = [this](int row, int x, bool keyboard) {
				const auto previous = cursor();
				if (!_tree.disclosure(rows, row, x, keyboard)) return false;
				if (previous != cursor() && cursor() < 0) notify();
				return true;
			};
			rows.onOpen = [this](int row) {
				const auto file = _tree.fileAt(row);
				if (file >= 0) { if (open) open(file); }
				else if (row >= 0 && row < rows.size()) { _tree.toggle(rows, row); notify(); }
			};
			_hint.create(parent, instance);

			button(parent, instance, font, _expand, 30, L"Expand All", Icon::ExpandAll, [this] { expand(true); });
			button(parent, instance, font, _collapse, 31, L"Collapse All", Icon::CollapseAll, [this] { expand(false); });
			button(parent, instance, font, _group, 32, L"Group by Directory", Icon::Group, [this] { _grouped = !_grouped; rebuild(cursor()); });
		}

		void button(HWND parent, HINSTANCE instance, HFONT font, Button& control, int number, const wchar_t* label,
			Icon icon, std::function<void()> action) {
			control.create(parent, instance, number, label, icon);
			control.font(font);
			control.action = std::move(action);
			control.hover = [this, &control, label, font](bool show) {
				if (show) _hint.show(control.window(), label, font);
				else _hint.hide();
			};
		}

		void layoutTools(int x, int y) {
			for (auto* action : {&_expand, &_collapse, &_group}) {
				place(action->window(), x, y, pixels(25), pixels(24));
				x += pixels(26);
			}
		}

		bool handle(GitCommand id) {
			if (id == GitCommand::ExpandFiles || id == GitCommand::CollapseFiles) expand(id == GitCommand::ExpandFiles);
			else if (id == GitCommand::GroupFiles) _group.action();
			else return false;
			return true;
		}
	};
}
