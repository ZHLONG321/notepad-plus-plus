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
	Counter group;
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
};

// Keep the live V3 layouts in sync with terminal_status.py. The window IDs
// are numeric identifiers. Never publish pointers, strings, terminal data,
// key codes or connection details.
constexpr LONG64 diagnosticBottomPanel = -1;
constexpr LONG64 diagnosticUnknownGroup = -2;

struct Diagnostics
{
	Counter version;
	Counter size;
	Counter startedTick;
	Counter owner;
	Counter ssh;
	Counter dispatches;
	Counter lastDispatchTick;
	PtyDiagnosticCounters pty;
};
static_assert(sizeof(Diagnostics) == 256, "Terminal diagnostic layout changed");

struct PaneDiagnostics
{
	Counter version;
	Counter size;
	Counter receiver;
	PaneDiagnosticCounters counters;
};
static_assert(sizeof(PaneDiagnostics) == 184, "Terminal pane diagnostic layout changed");

inline DWORD diagnosticWindowId(HWND window) noexcept
{
	return static_cast<DWORD>(reinterpret_cast<UINT_PTR>(window));
}

template<class Record, class Initialize>
std::shared_ptr<Record> createDiagnosticMapping(const wchar_t* name, Initialize initialize) noexcept
{
	const HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
		0, static_cast<DWORD>(sizeof(Record)), name);
	if (!mapping) return {};
	// Never write to an object that was already present under this name.
	if (GetLastError() == ERROR_ALREADY_EXISTS) {
		CloseHandle(mapping);
		return {};
	}
	void* view = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Record));
	if (!view) {
		CloseHandle(mapping);
		return {};
	}
	auto* data = new (view) Record{};
	data->size.set(sizeof(Record));
	initialize(*data);
	data->version.set(3);
	try {
		return std::shared_ptr<Record>(data, [mapping](Record* record) noexcept {
			record->version.set(0);
			UnmapViewOfFile(record);
			CloseHandle(mapping);
		});
	} catch (const std::bad_alloc&) {
		// The shared_ptr constructor invokes its deleter on allocation failure.
		return {};
	}
}

inline std::shared_ptr<Diagnostics> createDiagnostics(HWND receiver, HWND owner) noexcept
{
	wchar_t name[96]{};
	swprintf_s(name, L"Local\\Npp.Terminal.v3.%lu.%lu", GetCurrentProcessId(), diagnosticWindowId(receiver));
	return createDiagnosticMapping<Diagnostics>(name, [owner](Diagnostics& record) noexcept {
		record.startedTick.tick();
		record.owner.set(diagnosticWindowId(owner));
	});
}

inline std::shared_ptr<PaneDiagnosticCounters> createPaneDiagnostics(HWND window, HWND receiver) noexcept
{
	wchar_t name[96]{};
	swprintf_s(name, L"Local\\Npp.Terminal.Pane.v3.%lu.%lu", GetCurrentProcessId(), diagnosticWindowId(window));
	auto record = createDiagnosticMapping<PaneDiagnostics>(name, [receiver](PaneDiagnostics& pane) noexcept {
		pane.receiver.set(diagnosticWindowId(receiver));
		pane.counters.group.set(diagnosticUnknownGroup);
	});
	return record ? std::shared_ptr<PaneDiagnosticCounters>(record, &record->counters) : nullptr;
}
}
