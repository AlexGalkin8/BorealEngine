#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>


namespace core {

class JobManager;


class JobHandle
{
public:
	JobHandle() = default;

	explicit operator bool() const { return state_ != nullptr; }
	bool isFinished() const;

	// A job must express waits as dependencies when it is scheduled.
	void wait() const;

private:
	struct State;
	explicit JobHandle(std::shared_ptr<State> state);

	friend class JobManager;

private:
	std::shared_ptr<State> state_;
};


class JobManager
{
public:
	static bool isWorkerThread();
	static std::unique_ptr<JobManager> create(uint32_t worker_count);

	~JobManager();

	JobManager(const JobManager&) = delete;
	JobManager& operator=(const JobManager&) = delete;

	JobHandle schedule(std::string_view name, std::function<void()> work, std::span<const JobHandle> dependencies = {});

private:
	explicit JobManager(uint32_t worker_count);

private:
	struct Implementation;
	std::unique_ptr<Implementation> implementation_;
};

}  // namespace core
