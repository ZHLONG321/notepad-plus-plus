// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once
#include "GitRepository.h"
#include <memory>
#include <mutex>
#include <thread>
#include <list>
#include <windows.h>

namespace GitWorkspace
{
	// Only the UI thread starts and reaps workers. Closing a page cancels
	// its jobs without blocking the UI. Shutdown waits outside DllMain.
	struct Worker {
		std::weak_ptr<std::atomic_bool> cancelled;
		std::thread thread;
	};
	inline std::list<Worker> workers;

	inline void joinWorkers()
	{
		for (auto& job : workers) if (auto stop = job.cancelled.lock()) *stop = true;
		for (auto& job : workers) if (job.thread.joinable()) job.thread.join();
		workers.clear();
	}

	template<class T> struct Pending
	{
		std::atomic_bool cancelled{false};
		std::mutex mutex;
		bool done = false;
		T value;
		std::wstring error;
	};

	template<class T, class Work> std::shared_ptr<Pending<T>> start(Work work)
	{
		auto state = std::make_shared<Pending<T>>();
		workers.remove_if([](Worker& job) {
			if (!job.thread.joinable()) return true;
			if (WaitForSingleObject(job.thread.native_handle(), 0) != WAIT_OBJECT_0) return false;
			job.thread.join();
			return true;
		});
		auto& job = workers.emplace_back();
		job.cancelled = std::shared_ptr<std::atomic_bool>(state, &state->cancelled);
		job.thread = std::thread([state, work = std::move(work)]() mutable {
			T result = T();
			std::wstring error;
			try { result = work(state->cancelled); }
			catch (const std::exception& e) {
				try { error = fromUtf8(e.what()); }
				catch (...) { error = L"The operation returned an unreadable error message."; }
			}
			std::lock_guard<std::mutex> guard(state->mutex);
			state->value = std::move(result); state->error = std::move(error); state->done = true;
		});
		return state;
	}

	template<class T> void cancel(std::shared_ptr<Pending<T>>& state)
	{
		if (state) state->cancelled = true;
		state.reset();
	}
}
