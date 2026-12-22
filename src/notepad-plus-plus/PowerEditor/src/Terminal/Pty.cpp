// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "Pty.h"
#include "Diagnostics.h"

#include <algorithm>
#include <array>
#include <climits>
#include <condition_variable>
#include <cwchar>
#include <deque>
#include <exception>
#include <map>
#include <new>
#include <mutex>
#include <thread>
#include <utility>

namespace terminal
{
namespace
{
constexpr size_t pipeChunk = 16 * 1024;
constexpr size_t outputBatch = 32 * 1024;
constexpr size_t outputCapacity = 512 * 1024;

enum class PtyPhase : LONG64
{
	starting = 1,
	running,
	closingConsole,
	joiningReader,
	joiningWriter,
	completed
};

class Handle
{
public:
	explicit Handle(HANDLE handle = nullptr) : _handle(handle) {}
	~Handle() { reset(); }
	Handle(Handle&& other) noexcept : _handle(std::exchange(other._handle, nullptr)) {}
	Handle(const Handle&) = delete;
	Handle& operator=(const Handle&) = delete;

	HANDLE get() const { return _handle; }
	HANDLE* receive() { return &_handle; }
	void reset()
	{
		if (_handle) ::CloseHandle(std::exchange(_handle, nullptr));
	}

private:
	HANDLE _handle;
};

struct ConsoleBackend
{
	decltype(&::CreatePseudoConsole) create;
	decltype(&::ResizePseudoConsole) resize;
	decltype(&::ClosePseudoConsole) close;
};

bool supportsBundledConsole()
{
	using GetVersion = LONG (WINAPI*)(OSVERSIONINFOW*);
	const auto query = reinterpret_cast<GetVersion>(
		::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
	OSVERSIONINFOW version{};
	version.dwOSVersionInfoSize = sizeof(version);
	return query && query(&version) == 0 &&
		(version.dwMajorVersion > 10 || (version.dwMajorVersion == 10 && version.dwBuildNumber >= 19041));
}

USHORT nativeConsoleMachine()
{
	using GetProcessMachines = BOOL (WINAPI*)(HANDLE, USHORT*, USHORT*);
	const auto query = reinterpret_cast<GetProcessMachines>(
		::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "IsWow64Process2"));
	USHORT process = 0, native = 0;
	return query && query(::GetCurrentProcess(), &process, &native) ? native : 0;
}

std::wstring terminalModuleDirectory()
{
	static const wchar_t moduleAddress = 0;
	HMODULE self = nullptr;
	if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		&moduleAddress, &self))
		return {};

	std::wstring path(MAX_PATH, L'\0');
	constexpr size_t maxPath = 32768;
	for (;;)
	{
		const DWORD length = ::GetModuleFileNameW(self, path.data(), static_cast<DWORD>(path.size()));
		if (!length) return {};
		if (length < path.size())
		{
			const auto slash = path.rfind(L'\\', length - 1);
			if (slash == std::wstring::npos) return {};
			path.resize(slash + 1);
			return path;
		}
		if (path.size() == maxPath) return {};
		path.resize((std::min)(path.size() * 2, maxPath));
	}
}

bool isNativeConsoleHost(const std::wstring& path, USHORT machine)
{
	const HANDLE opened = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
		nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (opened == INVALID_HANDLE_VALUE) return false;
	const Handle file(opened);

	IMAGE_DOS_HEADER dos{};
	DWORD bytes = 0;
	if (!::ReadFile(file.get(), &dos, sizeof(dos), &bytes, nullptr) || bytes != sizeof(dos) ||
		dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(dos)))
		return false;

	LARGE_INTEGER offset{};
	offset.QuadPart = dos.e_lfanew;
	struct { DWORD signature; IMAGE_FILE_HEADER header; } pe{};
	return ::SetFilePointerEx(file.get(), offset, nullptr, FILE_BEGIN) &&
		::ReadFile(file.get(), &pe, sizeof(pe), &bytes, nullptr) && bytes == sizeof(pe) &&
		pe.signature == IMAGE_NT_SIGNATURE && pe.header.Machine == machine &&
		(pe.header.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE) && !(pe.header.Characteristics & IMAGE_FILE_DLL);
}

ConsoleBackend loadConsoleBackend()
{
	const ConsoleBackend inbox{::CreatePseudoConsole, ::ResizePseudoConsole, ::ClosePseudoConsole};
	if (!supportsBundledConsole()) return inbox;

	const USHORT machine = nativeConsoleMachine();
	const wchar_t* hostFolder = nullptr;
	switch (machine)
	{
	case IMAGE_FILE_MACHINE_I386: hostFolder = L"x86\\"; break;
	case IMAGE_FILE_MACHINE_AMD64: hostFolder = L"x64\\"; break;
	case IMAGE_FILE_MACHINE_ARM64: hostFolder = L"arm64\\"; break;
	default: return inbox;
	}
	const auto directory = terminalModuleDirectory();
	if (directory.empty()) return inbox;

	// The shim looks beside itself before checking the native architecture folder.
	const auto flatHost = directory + L"OpenConsole.exe";
	if (::GetFileAttributesW(flatHost.c_str()) != INVALID_FILE_ATTRIBUTES) return inbox;
	const DWORD flatHostError = ::GetLastError();
	if (flatHostError != ERROR_FILE_NOT_FOUND && flatHostError != ERROR_PATH_NOT_FOUND) return inbox;
	if (!isNativeConsoleHost(directory + hostFolder + L"OpenConsole.exe", machine)) return inbox;

	const auto dllPath = directory + L"conpty.dll";
	const HMODULE bundled = ::LoadLibraryExW(dllPath.c_str(), nullptr,
		LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!bundled) return inbox;

	const ConsoleBackend api{
		reinterpret_cast<decltype(ConsoleBackend::create)>(::GetProcAddress(bundled, "ConptyCreatePseudoConsole")),
		reinterpret_cast<decltype(ConsoleBackend::resize)>(::GetProcAddress(bundled, "ConptyResizePseudoConsole")),
		reinterpret_cast<decltype(ConsoleBackend::close)>(::GetProcAddress(bundled, "ConptyClosePseudoConsole"))
	};
	if (api.create && api.resize && api.close)
		return api; // Detached coordinator threads may use the DLL until process exit.

	::FreeLibrary(bundled);
	return inbox;
}

const ConsoleBackend& consoleBackend()
{
	static const auto backend = loadConsoleBackend();
	return backend;
}

struct Failure
{
	const char* operation;
	DWORD error;
};

void check(BOOL result, const char* operation)
{
	if (!result) throw Failure{operation, ::GetLastError()};
}

std::string errorText(const Failure& failure)
{
	return "\r\n[Terminal: " + std::string(failure.operation) + " failed (Windows error " +
		std::to_string(failure.error) + ").]\r\n";
}

COORD consoleSize(int cols, int rows)
{
	return {static_cast<SHORT>(std::clamp(cols, 1, SHRT_MAX)),
		static_cast<SHORT>(std::clamp(rows, 1, SHRT_MAX))};
}

class AttributeList
{
public:
	AttributeList()
	{
		SIZE_T bytes = 0;
		::InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
		_storage.resize(bytes);
		_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(_storage.data());
		check(::InitializeProcThreadAttributeList(_list, 2, 0, &bytes), "initialize process attributes");
	}

	~AttributeList() { ::DeleteProcThreadAttributeList(_list); }

	void set(DWORD_PTR attribute, void* value, size_t size)
	{
		check(::UpdateProcThreadAttribute(_list, 0, attribute, value, size, nullptr, nullptr),
			"set process attributes");
	}

	LPPROC_THREAD_ATTRIBUTE_LIST get() const { return _list; }

private:
	std::vector<unsigned char> _storage;
	LPPROC_THREAD_ATTRIBUTE_LIST _list = nullptr;
};

struct EnvironmentNameLess
{
	bool operator()(const std::wstring& left, const std::wstring& right) const
	{
		return ::CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
	}
};

std::vector<wchar_t> environmentBlock(const std::vector<std::wstring>& overrides)
{
	if (overrides.empty()) return {};
	std::unique_ptr<wchar_t, decltype(&::FreeEnvironmentStringsW)> inherited(
		::GetEnvironmentStringsW(), ::FreeEnvironmentStringsW);
	check(inherited != nullptr, "read environment");

	std::map<std::wstring, std::wstring, EnvironmentNameLess> entries;
	for (const auto* value = inherited.get(); *value; value += std::wcslen(value) + 1)
	{
		const std::wstring entry(value);
		const auto split = entry.find(L'=', entry.front() == L'=' ? 1 : 0);
		if (split != std::wstring::npos) entries[entry.substr(0, split)] = entry.substr(split + 1);
	}
	for (const auto& entry : overrides)
	{
		const auto split = entry.find(L'=');
		if (split == 0 || split == std::wstring::npos || entry.find(L'\0') != std::wstring::npos)
			throw Failure{"apply environment override", ERROR_INVALID_PARAMETER};
		entries[entry.substr(0, split)] = entry.substr(split + 1);
	}

	std::vector<wchar_t> result;
	for (const auto& [name, value] : entries)
	{
		result.insert(result.end(), name.begin(), name.end());
		result.push_back(L'=');
		result.insert(result.end(), value.begin(), value.end());
		result.push_back(L'\0');
	}
	result.push_back(L'\0');
	return result;
}

bool pipeClosed(DWORD error)
{
	return error == ERROR_BROKEN_PIPE || error == ERROR_NO_DATA;
}
}

struct Pty::State
{
	State(HWND target, UINT message, std::shared_ptr<PtyDiagnosticCounters> counters)
		: notify(target), notification(message), diagnostics(std::move(counters))
	{
		setPhase(PtyPhase::starting);
		*stopEvent.receive() = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if (!stopEvent.get() && diagnostics)
			diagnostics->startError.set(::GetLastError());
		*resizeEvent.receive() = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (!resizeEvent.get() && stopEvent.get() && diagnostics)
			diagnostics->startError.set(::GetLastError());
	}

	std::mutex mutex;
	std::condition_variable inputReady;
	std::condition_variable outputSpace;
	HWND notify;
	const UINT notification;
	bool notified = false;
	bool ending = false;
	bool cancelled = false;
	bool complete = false;
	bool cleanExit = false;
	std::optional<DWORD> childExitCode;

	// The coordinator can outlive Pty and its notification window.
	const std::shared_ptr<PtyDiagnosticCounters> diagnostics;
	Handle stopEvent;
	Handle resizeEvent;
	COORD desiredSize{};
	std::deque<std::string> pendingInput;
	std::deque<std::string> pendingOutput;
	size_t outputBytes = 0;
	size_t readOffset = 0;

	void setPhase(PtyPhase phase)
	{
		if (diagnostics)
		{
			diagnostics->phaseTick.tick();
			diagnostics->phase.set(static_cast<LONG64>(phase));
		}
	}

	void append(const char* bytes, size_t count)
	{
		std::unique_lock lock(mutex);
		const bool waiting = diagnostics && notify && outputBytes + count > outputCapacity;
		if (waiting) diagnostics->outputBlocked.add(1);
		outputSpace.wait(lock, [&] { return !notify || outputBytes + count <= outputCapacity; });
		if (waiting) diagnostics->outputBlocked.add(-1);
		// Closing an older ConPTY can emit a final frame. Keep draining its pipe
		// after our window is gone, without keeping any of the discarded bytes.
		if (!notify) return;
		pendingOutput.emplace_back(bytes, count);
		outputBytes += count;
		if (diagnostics) diagnostics->outputQueuedBytes.set(static_cast<LONG64>(outputBytes));
		notifyOutput();
	}

	// Called with mutex held. Completion uses the same notification as output.
	void notifyOutput()
	{
		if (!notify || notified) return;
		notified = ::PostMessageW(notify, notification, 0, 0) != FALSE;
		if (diagnostics)
		{
			if (notified)
			{
				diagnostics->posts.add(1);
				diagnostics->lastPostTick.tick();
			}
			else
			{
				const DWORD code = ::GetLastError();
				diagnostics->postError.set(code);
				diagnostics->postErrorTick.tick();
				diagnostics->postFailures.add(1);
			}
		}
	}

	void finish(std::optional<DWORD> code, bool clean)
	{
		std::lock_guard lock(mutex);
		childExitCode = code;
		cleanExit = clean && !cancelled;
		complete = true;
		setPhase(PtyPhase::completed);
		notifyOutput();
	}

	void read(HANDLE pipe, DWORD& error)
	{
		try
		{
			std::array<char, pipeChunk> buffer;
			for (;;)
			{
				DWORD count = 0;
				if (!::ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr))
				{
					const DWORD code = ::GetLastError();
					if (diagnostics) diagnostics->readError.set(code);
					if (!pipeClosed(code)) error = code;
					break;
				}
				if (count)
				{
					if (diagnostics)
					{
						diagnostics->readBytes.add(count);
						diagnostics->lastReadTick.tick();
					}
					append(buffer.data(), count);
				}
			}
		}
		catch (const std::bad_alloc&)
		{
			error = ERROR_NOT_ENOUGH_MEMORY;
			if (diagnostics) diagnostics->readError.set(error);
			// Return so the read end closes and the console is free to shut down.
		}
		::SetEvent(stopEvent.get());
	}

	void write(HANDLE pipe, DWORD& error)
	{
		for (;;)
		{
			std::string bytes;
			{
				std::unique_lock lock(mutex);
				inputReady.wait(lock, [&] { return ending || !pendingInput.empty(); });
				if (ending) return;
				bytes = std::move(pendingInput.front());
				pendingInput.pop_front();
				if (diagnostics) diagnostics->inputQueuedBytes.add(-static_cast<LONG64>(bytes.size()));
			}
			for (size_t offset = 0; offset < bytes.size();)
			{
				{
					std::lock_guard lock(mutex);
					if (ending) return;
				}
				const auto length = static_cast<DWORD>((std::min)(pipeChunk, bytes.size() - offset));
				DWORD written = 0;
				if (diagnostics) diagnostics->writePendingTick.tick();
				const BOOL ok = ::WriteFile(pipe, bytes.data() + offset, length, &written, nullptr);
				const DWORD code = ok ? ERROR_SUCCESS : ::GetLastError();
				if (diagnostics)
				{
					if (!ok)
						diagnostics->writeError.set(code);
					else if (written)
					{
						diagnostics->writtenBytes.add(written);
						diagnostics->lastWriteTick.tick();
					}
					diagnostics->writePendingTick.set(0);
				}
				if (!ok)
				{
					if (!pipeClosed(code))
					{
						error = code;
						::SetEvent(stopEvent.get());
					}
					return;
				}
				offset += written;
			}
		}
	}

	void run(std::wstring command, const std::wstring& directory, const std::vector<std::wstring>& environment,
		COORD initialSize)
	{
		Handle input, output, consoleInput, consoleOutput, process, primaryThread;
		Handle job;
		HPCON console = nullptr;
		const ConsoleBackend* backend = nullptr;
		std::thread reader, writer;
		DWORD readError = 0, writeError = 0, exitCode = 0;
		Failure failure{};
		const char* status = nullptr;
		bool exited = false;
		bool started = false;

		try
		{
			*job.receive() = ::CreateJobObjectW(nullptr, nullptr);
			check(job.get() != nullptr, "create process job");
			JOBOBJECT_EXTENDED_LIMIT_INFORMATION options{};
			options.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
			check(::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &options, sizeof(options)),
				"configure process job");

			auto variables = environmentBlock(environment);
			check(::CreatePipe(consoleInput.receive(), input.receive(), nullptr, 0), "create input pipe");
			check(::CreatePipe(output.receive(), consoleOutput.receive(), nullptr, 0), "create output pipe");
			backend = &consoleBackend();
			const HRESULT created = backend->create(initialSize, consoleInput.get(), consoleOutput.get(), 0, &console);
			if (FAILED(created)) throw Failure{"create pseudoconsole", static_cast<DWORD>(created)};

			// The reader owns the pipe so that a read or queue failure closes
			// it even when the coordinator is already closing the console.
			reader = std::thread([&, pipe = std::move(output)] { read(pipe.get(), readError); });

			AttributeList attributes;
			attributes.set(PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, console, sizeof(console));
			HANDLE jobHandle = job.get();
			attributes.set(PROC_THREAD_ATTRIBUTE_JOB_LIST, &jobHandle, sizeof(jobHandle));
			STARTUPINFOEXW startup{};
			startup.StartupInfo.cb = sizeof(startup);
			startup.lpAttributeList = attributes.get();

			if (::WaitForSingleObject(stopEvent.get(), 0) != WAIT_OBJECT_0)
			{
				PROCESS_INFORMATION information{};
				check(::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
					EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
					variables.empty() ? nullptr : variables.data(), directory.empty() ? nullptr : directory.c_str(),
					&startup.StartupInfo, &information), "start process");
				*process.receive() = information.hProcess;
				*primaryThread.receive() = information.hThread;
				if (diagnostics) diagnostics->childPid.set(information.dwProcessId);

				// The pseudoconsole owns the far ends once the process is attached.
				consoleInput.reset();
				consoleOutput.reset();
				writer = std::thread([&] { write(input.get(), writeError); });
				if (::WaitForSingleObject(stopEvent.get(), 0) != WAIT_OBJECT_0)
				{
					if (::ResumeThread(primaryThread.get()) == DWORD(-1))
						throw Failure{"resume process", ::GetLastError()};
					started = true;
					setPhase(PtyPhase::running);
					HANDLE events[]{process.get(), stopEvent.get(), resizeEvent.get()};
					for (;;)
					{
						const auto ready = ::WaitForMultipleObjects(3, events, FALSE, INFINITE);
						if (ready == WAIT_OBJECT_0 + 2)
						{
							COORD size;
							{
								std::lock_guard lock(mutex);
								size = desiredSize;
							}
							const HRESULT resized = backend->resize(console, size);
							if (FAILED(resized))
							{
								const auto message = errorText({"resize pseudoconsole", static_cast<DWORD>(resized)});
								append(message.data(), message.size());
							}
							continue;
						}
						if (ready == WAIT_OBJECT_0 || (ready == WAIT_OBJECT_0 + 1 &&
							::WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0))
						{
							check(::GetExitCodeProcess(process.get(), &exitCode), "read process exit code");
							exited = true;
							if (diagnostics)
							{
								diagnostics->exitCode.set(exitCode);
								diagnostics->exited.set(1);
							}
						}
						else if (ready == WAIT_OBJECT_0 + 1)
							status = "\r\n[Terminal connection closed.]\r\n";
						else
							throw Failure{"wait for process", ::GetLastError()};
						break;
					}
				}
			}
		}
		catch (const Failure& error)
		{
			failure = error;
			if (!started && diagnostics) diagnostics->startError.set(error.error);
		}
		catch (const std::exception&)
		{
			status = "\r\n[Terminal: could not start the I/O workers.]\r\n";
		}

		{
			std::lock_guard lock(mutex);
			ending = true;
		}
		inputReady.notify_one();
		setPhase(PtyPhase::closingConsole);
		job.reset();
		consoleInput.reset();
		consoleOutput.reset();
		// Win10 ClosePseudoConsole waits. Leave the read worker draining while
		// it closes, or close the read end first when no reader could be started.
		if (!reader.joinable()) output.reset();
		if (console) backend->close(console);
		if (reader.joinable())
		{
			setPhase(PtyPhase::joiningReader);
			reader.join();
		}
		if (writer.joinable())
		{
			setPhase(PtyPhase::joiningWriter);
			writer.join();
		}

		try
		{
			std::string report;
			if (failure.operation) report = errorText(failure);
			if (readError) report += errorText({"read pseudoconsole output", readError});
			if (writeError) report += errorText({"write pseudoconsole input", writeError});
			if (exited) report += "\r\n[Terminal exited with code " + std::to_string(exitCode) + ".]\r\n";
			else if (status) report += status;
			if (!report.empty()) append(report.data(), report.size());
		}
		catch (const std::bad_alloc&)
		{
			// Cleanup is complete even if a diagnostic cannot be queued.
		}
		finish(exited ? std::optional<DWORD>{exitCode} : std::nullopt,
			exited && exitCode == 0 && !failure.operation && !status && !readError && !writeError);
	}
};

Pty::Pty() = default;

Pty::~Pty()
{
	if (!_state) return;
	{
		std::lock_guard lock(_state->mutex);
		_state->notify = nullptr;
		_state->ending = true;
		if (!_state->complete && _state->diagnostics) _state->diagnostics->cancelled.set(1);
	}
	_state->inputReady.notify_one();
	_state->outputSpace.notify_all();
	if (_state->stopEvent.get()) ::SetEvent(_state->stopEvent.get());
}

void Pty::start(HWND notify, UINT msg, const std::wstring& command, const std::wstring& directory,
	const std::vector<std::wstring>& environment, int cols, int rows,
	std::shared_ptr<PtyDiagnosticCounters> diagnostics)
{
	if (_state) return;
	_state = std::make_shared<State>(notify, msg, std::move(diagnostics));
	const auto size = consoleSize(cols, rows);
	_state->desiredSize = size;
	if (!_state->stopEvent.get() || !_state->resizeEvent.get())
	{
		const std::string error = "\r\n[Terminal: could not create I/O events.]\r\n";
		_state->ending = true;
		_state->append(error.data(), error.size());
		_state->finish(std::nullopt, false);
		return;
	}
	try
	{
		// The document-page DLL stays loaded for the lifetime of the host.
		// The coordinator owns its state until both pipe workers have exited.
		std::thread([state = _state, command, directory, environment, size]() mutable {
			state->run(std::move(command), directory, environment, size);
		}).detach();
	}
	catch (const std::exception&)
	{
		const std::string error = "\r\n[Terminal: could not start the process worker.]\r\n";
		_state->ending = true;
		_state->append(error.data(), error.size());
		_state->finish(std::nullopt, false);
	}
}

void Pty::input(std::string bytes)
{
	if (!_state || bytes.empty()) return;
	{
		std::lock_guard lock(_state->mutex);
		if (_state->ending) return;
		const auto size = static_cast<LONG64>(bytes.size());
		_state->pendingInput.push_back(std::move(bytes));
		if (_state->diagnostics)
		{
			_state->diagnostics->inputAcceptedBytes.add(size);
			_state->diagnostics->inputQueuedBytes.add(size);
		}
	}
	_state->inputReady.notify_one();
}

void Pty::resize(int cols, int rows)
{
	if (!_state || cols <= 0 || rows <= 0) return;
	const auto size = consoleSize(cols, rows);
	{
		std::lock_guard lock(_state->mutex);
		if (_state->ending || (size.X == _state->desiredSize.X && size.Y == _state->desiredSize.Y)) return;
		_state->desiredSize = size;
	}
	::SetEvent(_state->resizeEvent.get());
}

void Pty::cancel()
{
	if (!_state) return;
	{
		std::lock_guard lock(_state->mutex);
		if (_state->complete) return;
		_state->cancelled = true;
		_state->ending = true;
		if (_state->diagnostics) _state->diagnostics->cancelled.set(1);
	}
	_state->inputReady.notify_one();
	if (_state->stopEvent.get()) ::SetEvent(_state->stopEvent.get());
}

bool Pty::finished() const
{
	if (!_state) return false;
	std::lock_guard lock(_state->mutex);
	return _state->complete;
}

std::optional<DWORD> Pty::exitCode() const
{
	if (!_state) return std::nullopt;
	std::lock_guard lock(_state->mutex);
	return _state->childExitCode;
}

bool Pty::normalExitAndDrained() const
{
	if (!_state) return false;
	std::lock_guard lock(_state->mutex);
	return _state->cleanExit && _state->outputBytes == 0;
}

std::string Pty::takeOutput()
{
	if (!_state) return {};
	auto& state = *_state;
	std::string text;
	{
		std::lock_guard lock(state.mutex);
		state.notified = false;
		const auto count = (std::min)(state.outputBytes, outputBatch);
		text.reserve(count);
		while (text.size() < count)
		{
			const auto& chunk = state.pendingOutput.front();
			const auto length = (std::min)(chunk.size() - state.readOffset, count - text.size());
			text.append(chunk, state.readOffset, length);
			state.readOffset += length;
			if (state.readOffset == chunk.size())
			{
				state.pendingOutput.pop_front();
				state.readOffset = 0;
			}
		}
		state.outputBytes -= count;
		if (state.diagnostics && count)
		{
			state.diagnostics->outputQueuedBytes.set(static_cast<LONG64>(state.outputBytes));
			state.diagnostics->takenBytes.add(static_cast<LONG64>(count));
			state.diagnostics->lastTakenTick.tick();
		}
	}
	state.outputSpace.notify_all();
	return text;
}
}
