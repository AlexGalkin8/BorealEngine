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

	// False for invalid, pending, failed and skipped jobs.
	bool succeeded() const;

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

	// The owner drains accepted work before releasing resources borrowed by workers.
	void shutdown();

	JobManager(const JobManager&) = delete;
	JobManager& operator=(const JobManager&) = delete;

	JobHandle schedule(std::string_view name, std::function<void()> work, std::span<const JobHandle> dependencies = {});

	// A false result skips dependent work once all its prerequisites have finished.
	JobHandle scheduleChecked(std::string_view name, std::function<bool()> work, std::span<const JobHandle> dependencies = {});

private:
	explicit JobManager(uint32_t worker_count);
	JobHandle enqueue(std::string_view name, std::shared_ptr<JobHandle::State> job, std::span<const JobHandle> dependencies);

private:
	struct Implementation;
	std::unique_ptr<Implementation> implementation_;
};

}  // namespace core
