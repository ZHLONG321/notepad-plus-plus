// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include "GitRepository.h"
#include <stdexcept>

namespace GitWorkspace
{
	// The cursor belongs to the Git walk, not the combined table. Other
	// repositories may have rows left over when the table fills a page.
	struct HistorySource {
		std::wstring root, head, base, tip;
		std::vector<std::wstring> tips;
		LogFilter filter;
		bool filtered = false;
		size_t fetched = 0, cursor = 0;
		std::shared_ptr<const History> buffer;
		std::shared_ptr<const LogHighlights> highlights;

		bool available() const {
			return !tips.empty() && (!buffer || cursor < buffer->commits.size() || buffer->more);
		}
		const Commit* front(size_t batch, const std::atomic_bool& stop) {
			if (!available()) return nullptr;
			if (!buffer || cursor == buffer->commits.size()) {
				auto page = readHistory(root, tips, filter, fetched, stop, buffer ? buffer->graph : nullptr, batch);
				if (!fetched && !page.commits.empty())
					highlights = readLogHighlights(root, page.exactTips.empty() ? tips : page.exactTips,
						head, filtered, base, tip, stop);
				cursor = 0;
				fetched += page.commits.size();
				buffer = std::make_shared<History>(std::move(page));
			}
			return cursor < buffer->commits.size() ? &buffer->commits[cursor] : nullptr;
		}
	};

	struct ProjectHistory {
		std::vector<HistorySource> sources;
		History page;
	};

	// Merge only the next available commit from each Git walk. Sorting a
	// flattened list by date would put parents ahead of children on clock skew.
	inline ProjectHistory readProjectHistory(std::vector<HistorySource> sources, size_t batch, const std::atomic_bool& stop)
	{
		History page;
		while (page.commits.size() < batch) {
			if (stop) throw std::runtime_error("Cancelled");
			const Commit* newest = nullptr;
			size_t selected = 0;
			for (size_t i = 0; i < sources.size(); ++i) {
				const auto* next = sources[i].front(batch, stop);
				if (next && (!newest || next->timestamp > newest->timestamp)) {
					newest = next;
					selected = i;
				}
			}
			if (!newest) break;
			page.commits.push_back(*newest);
			page.commits.back().repository = selected;
			++sources[selected].cursor;
		}
		for (const auto& source : sources) if (source.available()) page.more = true;
		return {std::move(sources), std::move(page)};
	}
}
