// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include <windows.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace terminal
{
struct PtyDiagnosticCounters;

class Pty
{
public:
	Pty();
	~Pty();
	Pty(const Pty&) = delete;
	Pty& operator=(const Pty&) = delete;

	// Call on the UI thread. Keep the notification window alive until destruction.
	void start(HWND notify, UINT msg, const std::wstring& command, const std::wstring& directory,
		const std::vector<std::wstring>& environment, int cols, int rows,
		std::shared_ptr<PtyDiagnosticCounters> diagnostics = {});
	void input(std::string bytes);
	void resize(int cols, int rows);
	void cancel();

	// Read up to 32 KiB of UTF-8/VT bytes. Byte sequences can span calls.
	std::string takeOutput();
	// Completion follows pipe teardown and queuing the final diagnostic.
	bool finished() const;
	std::optional<DWORD> exitCode() const;
	bool normalExitAndDrained() const;

private:
	struct State;
	std::shared_ptr<State> _state;
};
}
