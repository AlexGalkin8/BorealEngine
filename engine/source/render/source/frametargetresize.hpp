#pragma once

#include "interface/gpuresourcemanager.h"

#include <vector>


namespace render {

class FrameTargetResize
{
public:
	explicit FrameTargetResize(GpuResourceManager& resources)
		: resources_(resources)
	{}

	~FrameTargetResize()
	{
		for (const Replacement& replacement : replacements_)
		{
			resources_.releaseTexture(*replacement.texture);
		}
	}

	FrameTargetResize(const FrameTargetResize&) = delete;
	FrameTargetResize& operator=(const FrameTargetResize&) = delete;

	void allocate(ITexture*& target, const ITexture::Desc& desc, const char* name)
	{
		if (failed_)
		{
			return;
		}

		ITexture* texture = resources_.createTexture(desc);
		if (!texture)
		{
			failed_ = true;
			return;
		}

		replacements_.push_back({ target, texture });
		SET_RENDER_OBJECT_DEBUG_NAME(*texture, name);
	}

	bool apply()
	{
		if (failed_)
		{
			return false;
		}

		for (const Replacement& replacement : replacements_)
		{
			if (replacement.target)
			{
				resources_.releaseTexture(*replacement.target);
			}
			replacement.target = replacement.texture;
		}
		replacements_.clear();
		return true;
	}

private:
	struct Replacement
	{
		ITexture*& target;
		ITexture* texture;
	};

	GpuResourceManager& resources_;
	std::vector<Replacement> replacements_;
	bool failed_ = false;
};

}  // namespace render
