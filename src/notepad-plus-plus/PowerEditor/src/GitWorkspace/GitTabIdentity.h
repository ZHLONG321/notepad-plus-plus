// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include <limits>
#include <stdexcept>
#include <string>

namespace GitWorkspace
{
	inline void packField(std::wstring& value, const std::wstring& field)
	{
		value += std::to_wstring(field.size()) + L":" + field;
	}

	inline size_t readNumber(const std::wstring& value, size_t& offset)
	{
		const auto end = value.find(L':', offset);
		if (end == std::wstring::npos || end == offset)
			throw std::runtime_error("Invalid saved Git comparison.");
		size_t number = 0;
		for (; offset < end; ++offset) {
			const auto ch = value[offset];
			if (ch < L'0' || ch > L'9' || number > ((std::numeric_limits<size_t>::max)() - (ch - L'0')) / 10)
				throw std::runtime_error("Invalid saved Git comparison.");
			number = number * 10 + ch - L'0';
		}
		++offset;
		return number;
	}

	inline std::wstring readField(const std::wstring& value, size_t& offset)
	{
		const auto length = readNumber(value, offset);
		if (length > value.size() - offset)
			throw std::runtime_error("Incomplete saved Git comparison.");
		auto field = value.substr(offset, length);
		offset += length;
		return field;
	}

}
