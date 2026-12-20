// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once

#include <windows.h>
#include <cwchar>
#include <memory>
#include <new>

namespace terminal
{
// Live numeric samples only. Readers never acquire a PTY or GUI lock. An
// individual update is atomic, but different fields can be a sample apart.
struct alignas(8) Counter
{
	volatile LONG64 value = 0;
	void set(LONG64 n) noexcept { InterlockedExchange64(&value, n); }
	void add(LONG64 n) noexcept { InterlockedExchangeAdd64(&value, n); }
	void tick() noexcept { set(static_cast<LONG64>(GetTickCount64())); }
};

struct PtyDiagnosticCounters
{
	Counter childPid;
	Counter phase;
	Counter phaseTick;
	Counter exited;
	Counter exitCode;
	Counter cancelled;
	Counter inputAcceptedBytes;
	Counter inputQueuedBytes;
	Counter writePendingTick;
	Counter writtenBytes;
	Counter lastWriteTick;
	Counter writeError;
	Counter readBytes;
	Counter lastReadTick;
	Counter readError;
	Counter outputQueuedBytes;
	Counter outputBlocked;
	Counter takenBytes;
	Counter lastTakenTick;
	Counter posts;
	Counter lastPostTick;
	Counter postFailures;
	Counter postError;
	Counter postErrorTick;
	Counter startError;
};

struct PaneDiagnosticCounters
{
	Counter present;
	Counter side;
	Counter visible;
	Counter ready;
	Counter focused;
	Counter focusTick;
	Counter lastInputTick;
	Counter inputBytes;
	Counter sentBatches;
	Counter sentBytes;
	Counter lastSendTick;
	Counter ackedBatches;
	Counter lastAckTick;
	Counter outstanding;
	Counter failed;
	Counter paintCount;
	Counter lastPaintTick;
	Counter resizeCount;
	Counter lastResizeTick;
	Counter postError;

	void reset() noexcept
	{
		// This slot belongs to the UI thread. Retire it before reusing it.
		present.set(0);
		side.set(0);
		visible.set(0);
		ready.set(0);
		focused.set(0);
		focusTick.set(0);
		lastInputTick.set(0);
		inputBytes.set(0);
		sentBatches.set(0);
		sentBytes.set(0);
		lastSendTick.set(0);
		ackedBatches.set(0);
		lastAckTick.set(0);
		outstanding.set(0);
		failed.set(0);
		paintCount.set(0);
		lastPaintTick.set(0);
		resizeCount.set(0);
		lastResizeTick.set(0);
		postError.set(0);
	}
};

// Keep the V2 layout in sync with terminal_status.py. Never place pointers,
// strings, terminal data, key codes or connection details in this mapping.
struct Diagnostics
{
	Counter version;
	Counter size;
	Counter startedTick;
	Counter ssh;
	Counter dispatches;
	Counter lastDispatchTick;
	PtyDiagnosticCounters pty;
	PaneDiagnosticCounters panes[2];
};
static_assert(sizeof(Diagnostics) == 568, "Terminal diagnostic layout changed");

inline std::shared_ptr<Diagnostics> createDiagnostics(HWND receiver) noexcept
{
	wchar_t name[96]{};
	swprintf_s(name, L"Local\\Npp.Terminal.v2.%lu.%lu", GetCurrentProcessId(),
		static_cast<DWORD>(reinterpret_cast<UINT_PTR>(receiver)));
	const HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
		0, sizeof(Diagnostics), name);
	if (!mapping) return {};
	// Never write to an object that was already present under this name.
	if (GetLastError() == ERROR_ALREADY_EXISTS) {
		CloseHandle(mapping);
		return {};
	}
	void* view = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Diagnostics));
	if (!view) {
		CloseHandle(mapping);
		return {};
	}
	auto* data = new (view) Diagnostics{};
	data->size.set(sizeof(Diagnostics));
	data->startedTick.tick();
	data->version.set(2);
	try {
		return std::shared_ptr<Diagnostics>(data, [mapping](Diagnostics* record) noexcept {
			record->version.set(0);
			UnmapViewOfFile(record);
			CloseHandle(mapping);
		});
	} catch (const std::bad_alloc&) {
		// The shared_ptr constructor invokes its deleter on allocation failure.
		return {};
	}
}
}
