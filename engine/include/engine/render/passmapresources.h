#pragma once

#include <engine/render/interface/common.h>
#include <engine/render/renderpassstatus.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>


namespace render {

enum class EPassMapResource : uint8_t
{
	kNone,
	kVisibleInstances,
	kDrawArguments,
	kOpaqueDrawIndices,
	kDepth,
	kGBufferAlbedo,
	kGBufferNormal,
	kGBufferMaterial,
	kGBufferMotion,
	kShadowVisibility,
	kPointShadowDepth,
	kSsao,
	kPointLightTiles,
	kRsmCaptureDepth,
	kRsmCaptureReflectance,
	kRsmCaptureNormal,
	kSsgiSource,
	kLightingHdr,
	kRsmIndirect,
	kSsgiIndirect,
	kSsgiRaw,
	kSoftwareGiIndirect,
	kReflectionHits,
	kSoftwareSpecular,
	kSpecularIbl,
	kSpecularResponse,
	kOpaqueColor,
	kReflectionSources,
	kSoftwareSpecularContribution,
	kPostprocessInput,
	kTemporalColor,
	kAutoExposure,
	kToneMappedColor,
	kDiffuseSkyIrradiance,
	kCount,
};

inline constexpr size_t kPassMapResourceCount = static_cast<size_t>(EPassMapResource::kCount);

struct PassMapResourceInfo
{
	ETextureFormat format = ETextureFormat::kUnknown;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t layers = 0;
	size_t buffer_bytes = 0;
	uint32_t buffer_stride = 0;
	bool indirect_arguments = false;

	bool isTexture() const { return width != 0 && height != 0; }
};

using PassMapResourceInfos = std::array<PassMapResourceInfo, kPassMapResourceCount>;
using PassMapPassMask = uint32_t;
static_assert(kRenderPassCount <= 32);


struct PassMapResourceAccess
{
	PassMapPassMask writers = 0;
	PassMapPassMask readers = 0;
	ERenderPass producer = ERenderPass::kCount;
};


struct PassMapConnection
{
	ERenderPass source;
	ERenderPass target;
	EPassMapResource resource;
};


class PassMapFrameGraph
{
public:
	std::span<const PassMapConnection> getConnections() const { return connections_; }
	const PassMapResourceAccess& getAccess(EPassMapResource resource) const { return accesses_[static_cast<size_t>(resource)]; }

	void reset()
	{
		accesses_.fill({});
		connections_.clear();
	}

	void read(ERenderPass pass, std::initializer_list<EPassMapResource> resources)
	{
		for (EPassMapResource resource : resources)
		{
			PassMapResourceAccess& access = accesses_[static_cast<size_t>(resource)];
			access.readers |= PassMapPassMask{ 1 } << static_cast<unsigned>(pass);
			if (access.producer != ERenderPass::kCount && access.producer != pass)
			{
				connections_.push_back({ access.producer, pass, resource });
			}
		}
	}

	void write(ERenderPass pass, std::initializer_list<EPassMapResource> resources)
	{
		for (EPassMapResource resource : resources)
		{
			PassMapResourceAccess& access = accesses_[static_cast<size_t>(resource)];
			access.writers |= PassMapPassMask{ 1 } << static_cast<unsigned>(pass);
			access.producer = pass;
		}
	}

private:
	std::array<PassMapResourceAccess, kPassMapResourceCount> accesses_{};
	std::vector<PassMapConnection> connections_;
};

}  // namespace render
