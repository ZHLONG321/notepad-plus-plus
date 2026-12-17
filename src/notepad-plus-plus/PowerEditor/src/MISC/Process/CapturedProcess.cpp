// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "CapturedProcess.h"
#include <windows.h>
#include <stdexcept>
#include <memory>
#include <algorithm>
#include <thread>
#include <exception>
#include <functional>

namespace
{
	class Handle
	{
	public:
		explicit Handle(HANDLE value = nullptr) : value(value) {}
		~Handle() { reset(); }
		Handle(const Handle&) = delete;
		Handle& operator=(const Handle&) = delete;
		void reset(HANDLE next = nullptr) { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); value = next; }
		HANDLE value;
	};

	[[noreturn]] void fail(const char* operation)
	{
		throw std::runtime_error(std::string(operation) + " (Windows error " + std::to_string(GetLastError()) + ")");
	}

	std::wstring quote(const std::wstring& argument)
	{
		std::wstring result = L"\"";
		size_t slashes = 0;
		for (wchar_t c : argument)
		{
			if (c == L'\\') { ++slashes; continue; }
			result.append(slashes * (c == L'"' ? 2 : 1), L'\\');
			if (c == L'"') result += L'\\';
			result += c;
			slashes = 0;
		}
		result.append(slashes * 2, L'\\');
		return result + L'"';
	}

	struct IgnoreCase
	{
		bool operator()(const std::wstring& a, const std::wstring& b) const { return _wcsicmp(a.c_str(), b.c_str()) < 0; }
	};

	std::vector<wchar_t> environmentBlock(const std::map<std::wstring, std::wstring>& overrides)
	{
		std::map<std::wstring, std::wstring, IgnoreCase> values;
		LPWCH block = GetEnvironmentStringsW();
		if (!block) fail("GetEnvironmentStrings");
		for (const wchar_t* p = block; *p; p += wcslen(p) + 1)
		{
			std::wstring entry(p);
			auto split = entry.find(L'=', entry[0] == L'=' ? 1 : 0);
			if (split != std::wstring::npos) values[entry.substr(0, split)] = entry.substr(split + 1);
		}
		FreeEnvironmentStringsW(block);
		for (const auto& item : overrides)
		{
			if (item.second.empty()) values.erase(item.first);
			else values[item.first] = item.second;
		}
		std::vector<wchar_t> result;
		for (const auto& item : values)
		{
			std::wstring entry = item.first + L'=' + item.second;
			result.insert(result.end(), entry.begin(), entry.end());
			result.push_back(0);
		}
		result.push_back(0);
		if (result.size() == 1) result.push_back(0);
		return result;
	}

	// A full anonymous pipe blocks the child. Keep both readers waiting for
	// bytes independently so cancellation polling never throttles a stream.
	void drain(HANDLE pipe, std::string& output, HANDLE job, std::exception_ptr& failure) noexcept
	{
		try {
			char buffer[32768];
			for (;;) {
				DWORD count = 0;
				if (!ReadFile(pipe, buffer, sizeof(buffer), &count, nullptr)) {
					if (GetLastError() == ERROR_BROKEN_PIPE) return;
					fail("ReadFile");
				}
				output.append(buffer, count);
			}
		} catch (...) {
			failure = std::current_exception();
			TerminateJobObject(job, ERROR_READ_FAULT);
		}
	}
}

CapturedProcess::Result CapturedProcess::run(const std::wstring& executable,
	const std::vector<std::wstring>& arguments, const std::wstring& directory,
	const std::map<std::wstring, std::wstring>& environment, const std::atomic_bool& cancelled, const std::string& standardInput)
{
	Result result;
	if (cancelled) { result.cancelled = true; return result; }
	SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
	Handle outRead, outWrite, errRead, errWrite;
	if (!CreatePipe(&outRead.value, &outWrite.value, &security, 0) ||
		!CreatePipe(&errRead.value, &errWrite.value, &security, 0)) fail("CreatePipe");
	if (!SetHandleInformation(outRead.value, HANDLE_FLAG_INHERIT, 0) ||
		!SetHandleInformation(errRead.value, HANDLE_FLAG_INHERIT, 0)) fail("SetHandleInformation");
	Handle input, inputWrite;
	if (standardInput.empty()) {
		input.reset(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, 0, nullptr));
		if (input.value == INVALID_HANDLE_VALUE) fail("Open standard input");
	}
	else {
		if (!CreatePipe(&input.value, &inputWrite.value, &security, 0)) fail("Create standard input pipe");
		if (!SetHandleInformation(inputWrite.value, HANDLE_FLAG_INHERIT, 0)) fail("Set input handle information");
	}

	SIZE_T bytes = 0;
	InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
	std::vector<unsigned char> attributes(bytes);
	auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
	if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes)) fail("InitializeProcThreadAttributeList");
	struct ReleaseAttributes { LPPROC_THREAD_ATTRIBUTE_LIST list; ~ReleaseAttributes() { DeleteProcThreadAttributeList(list); } } release{list};
	HANDLE inherited[]{input.value, outWrite.value, errWrite.value};
	if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), nullptr, nullptr))
		fail("UpdateProcThreadAttribute");
	STARTUPINFOEXW startup{};
	startup.StartupInfo.cb = sizeof(startup);
	startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	startup.StartupInfo.hStdInput = input.value;
	startup.StartupInfo.hStdOutput = outWrite.value;
	startup.StartupInfo.hStdError = errWrite.value;
	startup.lpAttributeList = list;
	Handle job(CreateJobObjectW(nullptr, nullptr));
	if (!job.value) fail("CreateJobObject");
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
	limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	if (!SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) fail("SetInformationJobObject");
	std::wstring command = quote(executable);
	for (const auto& argument : arguments) command += L' ' + quote(argument);
	auto env = environmentBlock(environment);
	PROCESS_INFORMATION process{};
	if (!CreateProcessW(executable.c_str(), &command[0], nullptr, nullptr, TRUE,
		CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
		env.data(), directory.c_str(), &startup.StartupInfo, &process)) fail("CreateProcess");
	Handle processHandle(process.hProcess), threadHandle(process.hThread);
	if (!AssignProcessToJobObject(job.value, process.hProcess))
	{
		DWORD error = GetLastError();
		TerminateProcess(process.hProcess, error);
		WaitForSingleObject(process.hProcess, INFINITE);
		SetLastError(error);
		fail("AssignProcessToJobObject");
	}
	if (ResumeThread(process.hThread) == static_cast<DWORD>(-1)) fail("ResumeThread");
	outWrite.reset(); errWrite.reset(); input.reset(); threadHandle.reset();
	// Feeding stdin and draining stdout must happen concurrently: Git can emit
	// output before it has consumed a large revision list.
	DWORD inputError = ERROR_SUCCESS;
	std::exception_ptr outputFailure, errorFailure;
	struct PipeThreads {
		HANDLE job;
		std::thread out, err, in;
		void join() {
			if (out.joinable()) out.join();
			if (err.joinable()) err.join();
			if (in.joinable()) in.join();
		}
		~PipeThreads() {
			if (out.joinable() || err.joinable() || in.joinable()) {
				TerminateJobObject(job, ERROR_CANCELLED);
				join();
			}
		}
	} pipes{job.value, {}, {}, {}};
	pipes.out = std::thread(drain, outRead.value, std::ref(result.output), job.value, std::ref(outputFailure));
	pipes.err = std::thread(drain, errRead.value, std::ref(result.error), job.value, std::ref(errorFailure));
	if (!standardInput.empty()) pipes.in = std::thread([&]() {
		size_t offset = 0;
		while (offset < standardInput.size()) {
			DWORD written = 0;
			if (!WriteFile(inputWrite.value, standardInput.data() + offset,
				static_cast<DWORD>((std::min)(standardInput.size() - offset, size_t{16384})), &written, nullptr)) {
				inputError = GetLastError(); break;
			}
			offset += written;
		}
		inputWrite.reset();
	});
	// Helpers can keep an inherited pipe open after the direct child exits.
	// Keep cancellation active until the process and both readers finish.
	HANDLE handles[]{process.hProcess, pipes.out.native_handle(), pipes.err.native_handle()};
	for (;;) {
		if (cancelled) {
			TerminateJobObject(job.value, ERROR_CANCELLED);
			WaitForSingleObject(process.hProcess, INFINITE);
			pipes.join();
			result.cancelled = true;
			result.exitCode = ERROR_CANCELLED;
			return result;
		}
		const DWORD state = WaitForMultipleObjects(3, handles, TRUE, 20);
		if (state == WAIT_FAILED) fail("WaitForMultipleObjects");
		if (state != WAIT_TIMEOUT) break;
	}
	pipes.join();
	if (outputFailure) std::rethrow_exception(outputFailure);
	if (errorFailure) std::rethrow_exception(errorFailure);
	if (!GetExitCodeProcess(process.hProcess, &result.exitCode)) fail("GetExitCodeProcess");
	if (!result.exitCode && inputError) { SetLastError(inputError); fail("Write standard input"); }
	return result;
}
