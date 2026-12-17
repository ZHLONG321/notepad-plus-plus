// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include <atomic>
#include <map>
#include <string>
#include <vector>

namespace CapturedProcess
{
	struct Result
	{
		unsigned long exitCode = 0;
		bool cancelled = false;
		std::string output;
		std::string error;
	};

	// Runs without a shell or a console. Cancellation terminates this owned job.
	// Environment values are overrides; an empty value removes that variable.
	Result run(const std::wstring& executable, const std::vector<std::wstring>& arguments,
		const std::wstring& directory, const std::map<std::wstring, std::wstring>& environment,
		const std::atomic_bool& cancelled, const std::string& standardInput = {});
}
