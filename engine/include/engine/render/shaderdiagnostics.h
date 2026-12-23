#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>


namespace render {

// Immutable DXIL metadata survives both hot reload and frozen graph snapshots.
struct ShaderDiagnostics
{
	std::string source;
	std::string entry;
	std::string profile;
	std::string defines;
	uint64_t bytecode_id = 0;
	size_t bytes = 0;
	uint32_t instructions = 0;
	uint32_t resources = 0;
	uint32_t constant_buffers = 0;
	uint32_t texture_ops = 0;
	uint32_t branches = 0;
	uint32_t threads[3]{};
	bool reflected = false;
	struct Slot
	{
		std::string name;
		std::string type;
		char prefix;
		uint32_t index;
		uint32_t space;
		uint32_t count;
	};
	std::vector<Slot> slots;
};

using ShaderProfiles = std::vector<std::shared_ptr<const ShaderDiagnostics>>;

struct CommandRecording
{
	using Clock = std::chrono::steady_clock;
	std::string thread;
	Clock::time_point begin;
	Clock::time_point end;
	struct Binding
	{
		std::shared_ptr<const ShaderDiagnostics> shader;
		std::string zone;
	};
	std::vector<Binding> shaders;
	std::vector<std::string> zones;
};

// Each parallel lane writes only its own log until the owner joins it.
class CommandRecordingScope final
{
public:
	explicit CommandRecordingScope(CommandRecording* target) : previous_(std::exchange(active_, target))
	{
		if (target) target->begin = CommandRecording::Clock::now();
	}

	~CommandRecordingScope()
	{
		if (active_) active_->end = CommandRecording::Clock::now();
		active_ = previous_;
	}

	CommandRecordingScope(const CommandRecordingScope&) = delete;
	CommandRecordingScope& operator=(const CommandRecordingScope&) = delete;

	static void pushZone(std::string_view name)
	{
		if (active_) active_->zones.emplace_back(name);
	}

	static void popZone()
	{
		if (active_ && !active_->zones.empty()) active_->zones.pop_back();
	}

	static void bind(const ShaderProfiles& shaders)
	{
		if (!active_) return;
		auto& used = active_->shaders;
		for (const auto& shader : shaders)
		{
			const auto zone = active_->zones.empty() ? std::string_view{} : std::string_view(active_->zones.front());
			const auto matches = [&](const auto& binding)
			{
				return binding.shader->bytecode_id == shader->bytecode_id && binding.zone == zone;
			};
			if (std::ranges::none_of(used, matches)) used.push_back({ shader, std::string(zone) });
		}
	}

private:
	inline static thread_local CommandRecording* active_ = nullptr;
	CommandRecording* previous_;
};

}  // namespace render
