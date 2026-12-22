#pragma once

#include "interface/gpuresourcemanager.h"

#include <utility>
#include <vector>


namespace render {

class FrameTargetResize
{
public:
	explicit FrameTargetResize(GpuResourceManager& resources)
		: resources_(resources)
	{}

	FrameTargetResize(const FrameTargetResize&) = delete;
	FrameTargetResize& operator=(const FrameTargetResize&) = delete;

	void allocate(UniqueTexture& target, const ITexture::Desc& desc, const char* name, EGpuMemoryGroup group = EGpuMemoryGroup::kFrame)
	{
		if (failed_)
		{
			return;
		}

		auto texture = resources_.createUniqueTexture(desc, group);
		if (!texture)
		{
			failed_ = true;
			return;
		}

		SET_RENDER_OBJECT_DEBUG_NAME(*texture, name);
		replacements_.push_back({ target, std::move(texture) });
	}

	// An empty replacement retires the previous generation only when the whole batch succeeds.
	void requireColorTarget(UniqueTexture& target, bool needed, uint32_t width, uint32_t height, ETextureFormat format,
		const char* name, EGpuMemoryGroup group = EGpuMemoryGroup::kFrame)
	{
		if (!needed)
		{
			if (target)
			{
				replacements_.push_back({ target, {} });
			}
			return;
		}
		if (!target || target->getWidth() != width || target->getHeight() != height || target->getDesc().format != format)
		{
			ITexture::Desc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = format;
			desc.render_target = true;
			allocate(target, desc, name, group);
		}
	}

	bool apply()
	{
		if (failed_)
		{
			return false;
		}

		auto& releases = resources_.deferredReleases();
		const FenceValue last_use = releases.lastSubmission();
		for (Replacement& replacement : replacements_)
		{
			releases.retire(std::move(replacement.owner), last_use);
			replacement.owner = std::move(replacement.texture);
		}
		replacements_.clear();
		return true;
	}

private:
	struct Replacement
	{
		UniqueTexture& owner;
		UniqueTexture texture;
	};

	GpuResourceManager& resources_;
	std::vector<Replacement> replacements_;
	bool failed_ = false;
};

}  // namespace render
