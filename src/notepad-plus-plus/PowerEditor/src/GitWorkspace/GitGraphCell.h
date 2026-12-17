// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitControls.h"
#include "GitGraph.h"

namespace GitWorkspace
{
	struct GraphTarget
	{
		bool element = false;
		size_t chain = SIZE_MAX, span = SIZE_MAX;
		Graph::Part arrow = Graph::Part::Line;
		std::wstring jump, subject;

		bool actionable() const { return chain != SIZE_MAX || !jump.empty(); }
		bool operator==(const GraphTarget& other) const {
			return element == other.element && chain == other.chain && span == other.span && arrow == other.arrow;
		}
	};

	// Paint and hit-test the same clipped segments, including arrowheads.
	class GraphCell
	{
		using Part = Graph::Part;
		LogRows& _rows;
		size_t _index;
		const GraphRow& _row;
		RECT _cell;
		bool _longEdges;
		int _middle;

		int x(size_t lane) const { return _cell.left + pixels(8 + static_cast<int>(lane) * 14); }
		POINT center() const { return {x(_row.node), _middle}; }

		static double distanceSquared(POINT p, POINT a, POINT b) {
			const double dx = b.x - a.x, dy = b.y - a.y;
			const double px = p.x - a.x, py = p.y - a.y;
			const double length = dx * dx + dy * dy;
			const double t = length ? std::clamp((px * dx + py * dy) / length, 0.0, 1.0) : 0;
			const double rx = px - dx * t, ry = py - dy * t;
			return rx * rx + ry * ry;
		}

		template<class Visit>
		void segments(Visit visit) const {
			for (bool incoming : {true, false}) {
				for (const auto& edge : incoming ? _row.incoming : _row.outgoing) {
					const auto part = _rows.graph.part(edge, _index, incoming, _rows.size(), _longEdges);
					if (part == Part::Hidden) continue;
					POINT from{x(edge.from), incoming ? _cell.top : _middle};
					POINT to{x(edge.to), incoming ? _middle : _cell.bottom};
					if (part == Part::Up || part == Part::Down) {
						const int direction = part == Part::Down ? 1 : -1;
						auto& tip = incoming ? to : from;
						tip.y = _middle + direction * pixels(2);
						for (int side : {-1, 1}) {
							POINT wing{tip.x + side * pixels(4), tip.y - direction * pixels(4)};
							visit(edge, part, wing, tip);
						}
					}
					visit(edge, part, from, to);
				}
			}
		}

	public:
		GraphCell(LogRows& rows, size_t index, RECT cell, bool longEdges)
			: _rows(rows), _index(index), _row(rows.row(index)), _cell(cell), _longEdges(longEdges),
			  _middle((cell.top + cell.bottom) / 2) {
			const auto width = (std::min)(pixels(static_cast<int>(rows.width()) * 14 + 10),
				(std::max)(pixels(21), static_cast<int>(cell.right - cell.left) / 3));
			_cell.right = (std::min)(cell.right, cell.left + width);
		}

		LONG right() const { return _cell.right; }

		GraphTarget hit(POINT point) const {
			GraphTarget result;
			if (!PtInRect(&_cell, point)) return result;
			const auto node = center();
			const auto radius = pixels(4);
			if (distanceSquared(point, node, node) <= radius * radius) {
				result.element = true;
				result.chain = _rows.nodeChain(_index);
				return result;
			}
			const GraphEdge* closest = nullptr;
			const auto tolerance = pixels(3);
			double best = tolerance * tolerance;
			segments([&](const GraphEdge& edge, Part part, POINT a, POINT b) {
				const double distance = distanceSquared(point, a, b);
				if (distance > best) return;
				best = distance;
				closest = &edge;
				result.arrow = part;
			});
			if (!closest) return result;
			result.element = true;
			if (result.arrow == Part::Line) {
				result.chain = _rows.edgeChain(*closest);
			} else {
				result.span = closest->span;
				const auto target = _rows.graph.endpoint(*closest, result.arrow == Part::Down);
				if (target < _rows.size()) {
					result.jump = _rows[target].key();
					result.subject = _rows[target].subject;
				} else result.jump = _rows.graph.pendingTarget(*closest);
			}
			return result;
		}

		void draw(HDC dc, const GraphTarget& hover) const {
			constexpr COLORREF light[]{RGB(43,107,181), RGB(43,139,75), RGB(155,89,182), RGB(194,111,26), RGB(194,69,90), RGB(28,138,151)};
			constexpr COLORREF dark[]{RGB(107,171,241), RGB(95,190,126), RGB(190,139,224), RGB(231,170,85), RGB(237,125,148), RGB(91,195,207)};
			const bool night = NppDarkMode::isEnabled();
			const auto mark = night ? RGB(255,255,255) : RGB(0,0,0);
			const auto color = [&](size_t lane) { return night ? dark[lane % 6] : light[lane % 6]; };
			const bool chain = hover.chain != SIZE_MAX;
			const bool markedNode = chain && _rows.inChain(_index, hover.chain);
			const auto node = center();
			const auto saved = SaveDC(dc);
			IntersectClipRect(dc, _cell.left, _cell.top, _cell.right, _cell.bottom);
			// Paint the entire outline before restoring the lane colors. This
			// avoids a dark seam where a line joins the center of a node.
			auto paint = [&](bool selected, bool outline) {
				segments([&](const GraphEdge& edge, Part part, POINT a, POINT b) {
					const bool marked = chain ? _rows.edgeChain(edge) == hover.chain :
						hover.span != SIZE_MAX && edge.span == hover.span && part == hover.arrow;
					if (selected == marked)
						graphEdge(dc, outline ? mark : color(edge.color), a.x, a.y, b.x, b.y, edge.collapsed && part == Part::Line, outline);
				});
				if (selected == markedNode) graphNode(dc, outline ? mark : color(_row.color), node.x, node.y, outline);
			};
			paint(false, false);
			if (hover.actionable()) {
				paint(true, true);
				paint(true, false);
			}
			RestoreDC(dc, saved);
		}
	};
}
