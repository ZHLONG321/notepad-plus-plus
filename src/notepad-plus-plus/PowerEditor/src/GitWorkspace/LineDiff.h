// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include <algorithm>
#include <atomic>
#include <stdexcept>
#include <string>
#include <vector>

namespace GitWorkspace
{
	struct DiffBlock { size_t leftBegin, leftEnd, rightBegin, rightEnd; };
	struct DiffText
	{
		std::string bytes;
		std::vector<size_t> lines{0};
		std::vector<std::string> keys;
		explicit DiffText(std::string text = {}) : bytes(std::move(text)) {
			for (size_t i = 0; i < bytes.size(); ++i) if (bytes[i] == '\n' || bytes[i] == '\r') {
				if (bytes[i] == '\r' && i + 1 < bytes.size() && bytes[i + 1] == '\n') ++i;
				lines.push_back(i + 1);
			}
			if (lines.back() != bytes.size()) lines.push_back(bytes.size());
			for (size_t i = 0; i < count(); ++i) {
				size_t end = lines[i + 1]; bool terminated = end > lines[i] && (bytes[end - 1] == '\n' || bytes[end - 1] == '\r');
				if (end > lines[i] && bytes[end - 1] == '\n') --end;
				if (end > lines[i] && bytes[end - 1] == '\r') --end;
				keys.push_back(bytes.substr(lines[i], end - lines[i]) + (terminated ? "\n" : ""));
			}
		}
		size_t count() const { return lines.size() - 1; }
	};

	inline size_t correspondingLine(const std::vector<DiffBlock>& changes, size_t line, bool fromRight)
	{
		// Both sets of ranges are ordered. Only the last change starting
		// at or before this line can affect its position in the other pane.
		const auto next = std::upper_bound(changes.begin(), changes.end(), line,
			[fromRight](size_t n, const DiffBlock& b) { return n < (fromRight ? b.rightBegin : b.leftBegin); });
		if (next == changes.begin()) return line;
		const auto& change = *(next - 1);
		const auto begin = fromRight ? change.rightBegin : change.leftBegin;
		const auto end = fromRight ? change.rightEnd : change.leftEnd;
		const auto otherBegin = fromRight ? change.leftBegin : change.rightBegin;
		const auto otherEnd = fromRight ? change.leftEnd : change.rightEnd;
		if (line < end) return otherBegin + (std::min)(line - begin, otherEnd - otherBegin);
		return otherEnd + (line - end);
	}

	// Myers' bidirectional shortest-edit-path search. Work is split on the
	// middle overlap, so frontier storage is linear in the input line count.
	// An explicit stack avoids recursion proportional to document length.
	inline std::vector<DiffBlock> compareLines(const DiffText& left, const DiffText& right, const std::atomic_bool& cancel)
	{
		std::vector<DiffBlock> pending{{0, left.count(), 0, right.count()}}, result;
		auto equal = [&](size_t a, size_t b) { return left.keys[a] == right.keys[b]; };
		while (!pending.empty()) {
			if (cancel) throw std::runtime_error("Cancelled");
			auto range = pending.back(); pending.pop_back();
			while (range.leftBegin < range.leftEnd && range.rightBegin < range.rightEnd && equal(range.leftBegin, range.rightBegin)) {
				++range.leftBegin; ++range.rightBegin;
			}
			while (range.leftBegin < range.leftEnd && range.rightBegin < range.rightEnd && equal(range.leftEnd - 1, range.rightEnd - 1)) {
				--range.leftEnd; --range.rightEnd;
			}
			if (range.leftBegin == range.leftEnd || range.rightBegin == range.rightEnd) {
				if (range.leftBegin != range.leftEnd || range.rightBegin != range.rightEnd) result.push_back(range);
				continue;
			}
			using Index = ptrdiff_t;
			Index n = static_cast<Index>(range.leftEnd - range.leftBegin), m = static_cast<Index>(range.rightEnd - range.rightBegin);
			Index limit = (n + m + 1) / 2, base = limit + 1, delta = n - m;
			std::vector<Index> forward(static_cast<size_t>(2 * limit + 3), -1), reverse(forward.size(), -1);
			forward[base + 1] = reverse[base + 1] = 0;
			bool split = false;
			Index splitX = 0, splitY = 0;
			for (Index distance = 0; distance <= limit && !split; ++distance) {
				if (cancel) throw std::runtime_error("Cancelled");
				for (Index k = -distance; k <= distance; k += 2) {
					Index x = k == -distance || (k != distance && forward[base + k - 1] < forward[base + k + 1]) ?
						forward[base + k + 1] : forward[base + k - 1] + 1;
					Index y = x - k;
					while (x < n && y < m && x >= 0 && y >= 0 && equal(range.leftBegin + x, range.rightBegin + y)) { ++x; ++y; }
					forward[base + k] = x;
					Index opposite = delta - k;
					if (delta % 2 && opposite >= -(distance - 1) && opposite <= distance - 1 && reverse[base + opposite] >= 0 && x + reverse[base + opposite] >= n) {
						split = true; splitX = x; splitY = y; break;
					}
				}
				if (split) break;
				for (Index k = -distance; k <= distance; k += 2) {
					Index x = k == -distance || (k != distance && reverse[base + k - 1] < reverse[base + k + 1]) ?
						reverse[base + k + 1] : reverse[base + k - 1] + 1;
					Index y = x - k;
					while (x < n && y < m && x >= 0 && y >= 0 && equal(range.leftEnd - x - 1, range.rightEnd - y - 1)) { ++x; ++y; }
					reverse[base + k] = x;
					Index opposite = delta - k;
					if (!(delta % 2) && opposite >= -distance && opposite <= distance && forward[base + opposite] >= 0 && x + forward[base + opposite] >= n) {
						split = true; splitX = forward[base + opposite]; splitY = splitX - opposite; break;
					}
				}
			}
			// With no common line, the shortest path can meet at an endpoint.
			if (!split || (splitX == 0 && splitY == 0) || (splitX == n && splitY == m)) { result.push_back(range); continue; }
			size_t a = range.leftBegin + splitX, b = range.rightBegin + splitY;
			pending.push_back({a, range.leftEnd, b, range.rightEnd});
			pending.push_back({range.leftBegin, a, range.rightBegin, b});
		}
		std::vector<DiffBlock> merged;
		for (const auto& block : result) {
			if (!merged.empty() && merged.back().leftEnd == block.leftBegin && merged.back().rightEnd == block.rightBegin) {
				merged.back().leftEnd = block.leftEnd; merged.back().rightEnd = block.rightEnd;
			} else merged.push_back(block);
		}
		return merged;
	}

	struct WordSpan { size_t line, start, end; };
	struct LineComparison {
		std::vector<DiffBlock> blocks, localBlocks;
		std::vector<WordSpan> words[2];
	};

	inline DiffText tokenizeDiffLine(const DiffText& source, size_t line)
	{
		const auto start = source.lines[line];
		auto length = source.lines[line + 1] - start;
		while (length && (source.bytes[start + length - 1] == '\r' || source.bytes[start + length - 1] == '\n')) --length;
		DiffText result;
		result.lines[0] = start;
		const auto kind = [](unsigned char value) {
			if (value == ' ' || value == '\t') return 0;
			if (value >= 0x80 || (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
				(value >= '0' && value <= '9') || value == '_') return 1;
			return 2;
		};
		for (size_t begin = 0; begin < length;) {
			const auto type = kind(source.bytes[start + begin]);
			size_t end = begin + 1;
			if (type != 2) while (end < length && kind(source.bytes[start + end]) == type) ++end;
			result.keys.push_back(source.bytes.substr(start + begin, end - begin));
			result.lines.push_back(start + end);
			begin = end;
		}
		return result;
	}

	inline LineComparison compareForDisplay(DiffText left, DiffText right, int policy, bool highlight, const std::atomic_bool& stopped,
		std::vector<DiffBlock> knownBlocks = {})
	{
		if (policy) for (auto* side : {&left, &right}) for (auto& line : side->keys) {
			if (stopped) throw std::runtime_error("Cancelled");
			if (policy == 2) {
				line.erase(std::remove_if(line.begin(), line.end(), [](char c) { return c == ' ' || c == '\t'; }), line.end());
			} else {
				const bool newline = !line.empty() && line.back() == '\n';
				if (newline) line.pop_back();
				auto first = line.find_first_not_of(" \t"), last = line.find_last_not_of(" \t");
				line = first == std::string::npos ? std::string() : line.substr(first, last - first + 1);
				if (newline) line += '\n';
			}
		}
		LineComparison result;
		result.blocks = !policy && !knownBlocks.empty() ? std::move(knownBlocks) : compareLines(left, right, stopped);
		if (!highlight) return result;
		for (const auto& block : result.blocks) {
			for (size_t a = block.leftBegin, b = block.rightBegin; a < block.leftEnd && b < block.rightEnd; ++a, ++b) {
				auto tokensLeft = tokenizeDiffLine(left, a), tokensRight = tokenizeDiffLine(right, b);
				for (const auto& span : compareLines(tokensLeft, tokensRight, stopped)) {
					if (span.leftBegin != span.leftEnd)
						result.words[0].push_back({a, tokensLeft.lines[span.leftBegin], tokensLeft.lines[span.leftEnd]});
					if (span.rightBegin != span.rightEnd)
						result.words[1].push_back({b, tokensRight.lines[span.rightBegin], tokensRight.lines[span.rightEnd]});
				}
			}
		}
		return result;
	}

	// Each interval is half-open in document lines. Scintilla always keeps line zero visible.
	template<class Hide> void collapseContext(const std::vector<DiffBlock>& blocks, int side, size_t lines, Hide hide)
	{
		size_t visibleUntil = 0;
		for (const auto& block : blocks) {
			const auto first = side ? block.rightBegin : block.leftBegin;
			const auto last = side ? block.rightEnd : block.leftEnd;
			const size_t keep = first > 3 ? first - 3 : 0;
			const size_t begin = (std::max)(size_t{1}, visibleUntil);
			if (keep > begin) hide(begin, keep);
			visibleUntil = last + 3;
		}
		const size_t begin = (std::max)(size_t{1}, visibleUntil);
		if (!blocks.empty() && begin < lines) hide(begin, lines);
	}
}
