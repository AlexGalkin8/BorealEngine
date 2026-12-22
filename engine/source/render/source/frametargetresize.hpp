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

	void allocate(UniqueTexture& target, const ITexture::Desc& desc, const char* name)
	{
		stage({ .owner = &target }, desc, name);
	}

	// An empty replacement retires the previous generation only when the whole batch succeeds.
	void requireColorTarget(UniqueTexture& target, bool needed, uint32_t width, uint32_t height, ETextureFormat format, const char* name)
	{
		if (!needed)
		{
			if (target)
			{
				replacements_.push_back({ .owner = &target });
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
			allocate(target, desc, name);
		}
	}

	// Legacy targets still release their last generation explicitly.
	void allocate(ITexture*& target, const ITexture::Desc& desc, const char* name)
	{
		stage({ .slot = &target }, desc, name);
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
			if (replacement.owner)
			{
				releases.retire(std::move(*replacement.owner), last_use);
				*replacement.owner = std::move(replacement.texture);
				continue;
			}
			ITexture*& target = *replacement.slot;
			if (target)
			{
				resources_.retireTexture(*target, last_use);
			}
			target = replacement.texture.release();
		}
		replacements_.clear();
		return true;
	}

private:
	struct Replacement
	{
		UniqueTexture* owner = nullptr;
		ITexture** slot = nullptr;
		UniqueTexture texture;
	};

	void stage(Replacement replacement, const ITexture::Desc& desc, const char* name)
	{
		if (failed_)
		{
			return;
		}

		replacement.texture = resources_.createUniqueTexture(desc);
		if (!replacement.texture)
		{
			failed_ = true;
			return;
		}

		SET_RENDER_OBJECT_DEBUG_NAME(*replacement.texture, name);
		replacements_.push_back(std::move(replacement));
	}

	GpuResourceManager& resources_;
	std::vector<Replacement> replacements_;
	bool failed_ = false;
};

}  // namespace render
