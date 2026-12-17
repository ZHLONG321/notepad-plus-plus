// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#pragma once
#include "GitRepository.h"
#include <memory>
#include <mutex>
#include <thread>

namespace GitWorkspace
{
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
		std::thread([state, work = std::move(work)]() mutable {
			T result = T();
			std::wstring error;
			try { result = work(state->cancelled); }
			catch (const std::exception& e) {
				try { error = fromUtf8(e.what()); }
				catch (...) { error = L"The operation returned an unreadable error message."; }
			}
			std::lock_guard<std::mutex> guard(state->mutex);
			state->value = std::move(result); state->error = std::move(error); state->done = true;
		}).detach();
		return state;
	}

	template<class T> void cancel(std::shared_ptr<Pending<T>>& state)
	{
		if (state) state->cancelled = true;
		state.reset();
	}
}
