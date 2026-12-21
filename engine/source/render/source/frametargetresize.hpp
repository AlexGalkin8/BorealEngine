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

	void allocate(OwnedTexture& target, const ITexture::Desc& desc, const char* name)
	{
		stage({ .owner = &target }, desc, name);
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

		for (Replacement& replacement : replacements_)
		{
			if (replacement.owner)
			{
				*replacement.owner = std::move(replacement.texture);
				continue;
			}
			ITexture*& target = *replacement.slot;
			if (target)
			{
				resources_.releaseTexture(*target);
			}
			target = replacement.texture.release();
		}
		replacements_.clear();
		return true;
	}

private:
	struct Replacement
	{
		OwnedTexture* owner = nullptr;
		ITexture** slot = nullptr;
		OwnedTexture texture;
	};

	void stage(Replacement replacement, const ITexture::Desc& desc, const char* name)
	{
		if (failed_)
		{
			return;
		}

		replacement.texture = resources_.createOwnedTexture(desc);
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
