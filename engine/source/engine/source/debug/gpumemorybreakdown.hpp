#pragma once

#include <engine/render/interface/gpuresourcemanager.h>

#include <array>
#include <optional>
#include <unordered_set>


namespace engine {

class GpuMemoryBreakdown final
{
public:
	void sample(const render::GpuResourceManager& resources);
	void markBaseline() { baseline_ = live_.totals; }
	void clearBaseline() { baseline_.reset(); }
	void draw(render::GpuResourceManager& resources, uint64_t default_heap_bytes);

private:
	static constexpr size_t kGroupCount = static_cast<size_t>(render::EGpuMemoryGroup::kCount);
	struct Snapshot
	{
		void update(std::vector<render::GpuMemoryEntry> entries);

		std::array<std::vector<render::GpuMemoryEntry>, kGroupCount> groups;
		render::GpuMemoryTotals totals{};
		uint64_t bytes = 0;
	};

	std::unordered_set<uint64_t> live_ids_;
	Snapshot live_;
	Snapshot peak_;
	render::GpuMemoryTotals group_peaks_{};
	std::optional<render::GpuMemoryTotals> baseline_;
	render::FenceValue last_submission_ = 0;
	bool show_peak_ = false;
	char search_[96]{};
};

}  // namespace engine
