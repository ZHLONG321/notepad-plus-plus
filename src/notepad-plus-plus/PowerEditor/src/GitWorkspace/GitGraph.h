// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitProjectLog.h"
#include <algorithm>
#include <sstream>

namespace GitWorkspace
{
	struct GraphEdge
	{
		size_t from, to, color;
		bool collapsed;
		size_t span;
	};
	struct GraphRow
	{
		size_t node = 0, color = 0, width = 1;
		std::vector<GraphEdge> incoming, outgoing;
		std::vector<GraphParent> foldedParents;
	};

	class Graph
	{
		struct Lane { std::wstring hash; size_t color; bool collapsed; size_t span; };
		struct Span { size_t start, parent, end = SIZE_MAX; };
		std::vector<Lane> _lanes;
		std::vector<Span> _spans;
		size_t _nextColor = 0;
	public:
		enum class Part { Line, Hidden, Up, Down };

		Part part(const GraphEdge& edge, size_t row, bool incoming, size_t loaded, bool showLongEdges) const {
			if (showLongEdges || edge.span == SIZE_MAX) return Part::Line;
			const auto& link = _spans[edge.span];
			if ((std::min)(loaded, link.end) - link.start < 30) return Part::Line;
			if (row == link.start || row == link.end) return Part::Line;
			if (incoming && row == link.start + 1) return Part::Down;
			if (!incoming && row + 1 == link.end) return Part::Up;
			return Part::Hidden;
		}

		size_t endpoint(const GraphEdge& edge, bool down) const {
			const auto& link = _spans[edge.span];
			return down ? link.end : link.start;
		}

		size_t parentIndex(const GraphEdge& edge) const { return _spans[edge.span].parent; }

		std::wstring pendingTarget(const GraphEdge& edge) const {
			for (const auto& lane : _lanes) if (lane.span == edge.span) return lane.hash;
			return {};
		}

		// Only open lanes survive between batches. Joined branches end the
		// preceding span so a long edge cannot hide an intervening junction.
		void append(size_t index, GraphRow& row, const Commit& commit, const std::vector<GraphParent>& parents)
		{
			const auto key = commit.key();
			auto position = std::find_if(_lanes.begin(), _lanes.end(), [&](const Lane& lane) { return lane.hash == key; });
			row.node = static_cast<size_t>(position - _lanes.begin());
			const bool newTip = position == _lanes.end();
			if (newTip) _lanes.push_back({key, _nextColor++, false, SIZE_MAX});
			else _spans[position->span].end = index;
			row.color = _lanes[row.node].color;
			const auto before = _lanes;
			for (size_t i = 0; i < before.size(); ++i)
				if (!(newTip && i == row.node)) row.incoming.push_back({i, i, before[i].color, before[i].collapsed, before[i].span});
			_lanes.erase(_lanes.begin() + row.node);
			for (size_t i = 0; i < parents.size(); ++i) {
				const auto& parent = parents[i];
				const auto parentKey = commit.parentKey(parent.hash);
				auto lane = std::find_if(_lanes.begin(), _lanes.end(), [&](const Lane& value) { return value.hash == parentKey; });
				if (lane != _lanes.end()) {
					_spans[lane->span].end = index;
					lane->span = _spans.size();
				} else {
					const size_t slot = (std::min)(row.node + i, _lanes.size());
					_lanes.insert(_lanes.begin() + slot, {parentKey, i ? _nextColor++ : row.color, parent.collapsed, _spans.size()});
				}
				_spans.push_back({index, i});
			}
			for (size_t i = 0; i < _lanes.size(); ++i) {
				const auto& lane = _lanes[i];
				auto old = std::find_if(before.begin(), before.end(), [&](const Lane& value) { return value.hash == lane.hash; });
				if (old != before.end() && static_cast<size_t>(old - before.begin()) != row.node)
					row.outgoing.push_back({static_cast<size_t>(old - before.begin()), i, lane.color, old->collapsed, lane.span});
				auto parent = std::find_if(parents.begin(), parents.end(), [&](const GraphParent& value) { return commit.parentKey(value.hash) == lane.hash; });
				if (parent != parents.end()) row.outgoing.push_back({row.node, i, lane.color, parent->collapsed, lane.span});
			}
			row.width = (std::max)(before.size(), _lanes.size());
		}
	};

	// Folding changes only the projection. Git operations use the original
	// commit IDs and parents, and pagination counts every loaded commit.
	class LogRows
	{
		std::vector<Commit> _all;
		std::vector<size_t> _visible, _chain;
		struct Bounds { size_t top, bottom; };
		std::unordered_map<size_t, Bounds> _bounds;
		std::vector<GraphRow> _rows;
		std::unordered_map<std::wstring, size_t> _positions;
		std::unordered_set<std::wstring> _current, _exceptions;
		bool _fold = false;
		size_t _width = 1;

		void add(size_t source, const std::vector<size_t>* skip = nullptr) {
			const auto& commit = _all[source];
			_visible.push_back(source);
			auto& row = _rows.emplace_back();
			if (skip) for (const auto& parent : commit.graphParents) {
				auto target = _positions.find(commit.parentKey(parent.hash));
				if (target == _positions.end() || (*skip)[target->second] == target->second) continue;
				if (row.foldedParents.empty()) row.foldedParents = commit.graphParents;
				auto& edge = row.foldedParents[&parent - commit.graphParents.data()];
				edge = {_all[(*skip)[target->second]].hash, true};
			}
			graph.append(_rows.size() - 1, row, commit, row.foldedParents.empty() ? commit.graphParents : row.foldedParents);
			_width = (std::max)(_width, row.width);
		}

		void identifyChains() {
			_chain.assign(_all.size(), SIZE_MAX);
			_bounds.clear();
			std::vector<size_t> child(_all.size(), SIZE_MAX);
			std::vector<unsigned> count(_all.size());
			for (size_t i = 0; i < _all.size(); ++i) for (const auto& parent : _all[i].graphParents) {
				auto it = _positions.find(_all[i].parentKey(parent.hash));
				if (it != _positions.end()) { child[it->second] = parent.collapsed ? SIZE_MAX : i; ++count[it->second]; }
			}
			for (size_t i = 0; i < _all.size(); ++i) {
				const auto& c = _all[i];
				if (count[i] != 1 || c.graphParents.size() != 1 || !c.refs.empty() || c.parents.find(L' ') != std::wstring::npos) continue;
				const auto parent = _positions.find(c.parentKey(c.graphParents.front().hash));
				// A dotted link created by a filter has no hidden rows to reveal.
				if (c.graphParents.front().collapsed || parent == _positions.end() || parent->second <= i || child[i] >= i) continue;
				_chain[i] = _chain[child[i]] == SIZE_MAX ? i : _chain[child[i]];
				if (_chain[i] == i) _bounds.emplace(i, Bounds{child[i], parent->second});
				else _bounds.at(_chain[i]).bottom = parent->second;
			}
		}

		bool hidden(size_t i) const {
			return _chain[i] != SIZE_MAX && (_fold != (_exceptions.count(_all[_chain[i]].key()) != 0));
		}

		void rebuild() {
			if (_chain.size() != _all.size()) identifyChains();
			_rows.clear(); _visible.clear(); _width = 1; graph = {};
			std::vector<size_t> skip(_all.size());
			for (size_t n = _all.size(); n > 0; --n) {
				const size_t i = n - 1;
				skip[i] = hidden(i) ? skip[_positions.at(_all[i].parentKey(_all[i].graphParents.front().hash))] : i;
			}
			for (size_t i = 0; i < skip.size(); ++i) if (skip[i] == i) add(i, &skip);
		}

		void invert(size_t chain) {
			const auto id = _all[chain].key();
			if (!_exceptions.erase(id)) _exceptions.insert(id);
			rebuild();
		}

	public:
		Graph graph;
		size_t size() const { return _visible.size(); }
		size_t loaded() const { return _all.size(); }
		size_t width() const { return _width; }
		const Commit& operator[](size_t i) const { return _all[_visible[i]]; }
		const auto& all() const { return _all; }
		const GraphRow& row(size_t i) const { return _rows[i]; }
		const std::vector<GraphParent>& parents(size_t i) const {
			return _rows[i].foldedParents.empty() ? (*this)[i].graphParents : _rows[i].foldedParents;
		}
		bool folding() const { return _fold || !_exceptions.empty(); }
		void clear() {
			_all.clear(); _positions.clear(); _visible.clear(); _rows.clear(); _chain.clear(); _bounds.clear();
			_current.clear(); _exceptions.clear(); _width = 1; graph = {};
		}
		void append(History& page, const std::vector<HistorySource>& sources) {
			for (auto& commit : page.commits) {
				const auto& source = sources[commit.repository];
				const auto& marks = source.highlights;
				const auto key = commit.key();
				if (marks && marks->classified) commit.onCurrentBranch = !marks->outsideHead.count(commit.hash);
				else {
					commit.onCurrentBranch = _current.erase(key) || commit.hash == source.head;
					if (commit.onCurrentBranch) {
						std::wistringstream stream(commit.parents);
						for (std::wstring parent; stream >> parent;) _current.emplace(commit.parentKey(parent));
					}
				}
				const auto index = _all.size();
				_positions.emplace(key, index);
				_all.push_back(std::move(commit));
				if (!folding()) add(index);
			}
			if (folding()) rebuild();
		}
		void foldAll(bool value) { _fold = value; _exceptions.clear(); rebuild(); }
		// Resolve a branch by the actual parent of the painted span. The row
		// under the pointer can belong to an entirely different branch.
		size_t edgeChain(const GraphEdge& edge) {
			if (_chain.size() != _all.size()) identifyChains();
			const auto source = _visible[graph.endpoint(edge, false)];
			if (_chain[source] != SIZE_MAX) return _chain[source];
			const auto& parent = _all[source].graphParents[graph.parentIndex(edge)];
			const auto found = _positions.find(_all[source].parentKey(parent.hash));
			return found == _positions.end() ? SIZE_MAX : _chain[found->second];
		}
		size_t nodeChain(size_t row) {
			if (_chain.size() != _all.size()) identifyChains();
			const auto source = _visible[row];
			const auto& cell = _rows[row];
			for (const auto& edge : cell.incoming) {
				if (edge.to != cell.node || !edge.collapsed) continue;
				const auto chain = edgeChain(edge);
				if (chain != SIZE_MAX && _bounds.at(chain).bottom == source) return chain;
			}
			if (_chain[source] != SIZE_MAX) return _chain[source];
			for (const auto& edge : cell.outgoing) {
				if (edge.from != cell.node) continue;
				const auto chain = edgeChain(edge);
				if (chain != SIZE_MAX) return chain;
			}
			return SIZE_MAX;
		}
		bool inChain(size_t row, size_t chain) const {
			const auto bounds = _bounds.find(chain);
			if (bounds == _bounds.end()) return false;
			const auto source = _visible[row];
			return _chain[source] == chain || bounds->second.top == source || bounds->second.bottom == source;
		}
		bool toggleChain(size_t chain) {
			if (_chain.size() != _all.size() || !_bounds.count(chain)) return false;
			invert(chain);
			return true;
		}
		bool reveal(const std::wstring& id) {
			auto it = _positions.find(id);
			if (!folding() || it == _positions.end() || !hidden(it->second)) return false;
			invert(_chain[it->second]);
			return true;
		}
	};
}
