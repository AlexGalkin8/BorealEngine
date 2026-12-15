#include "ambientocclusionpass.hpp"

#include "deferredrenderformats.hpp"
#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/profiler.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/scene/camera.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <initializer_list>
#include <string>

#include "../../../../shaders/xegtao/XeGTAOTypes.hlsli"


namespace render {

namespace {

constexpr uint32_t kQualityCount = 4;
constexpr uint32_t kMinimumDepthSize = 1u << (XE_GTAO_DEPTH_MIP_LEVELS - 1);
constexpr const char* kDenoisePassNames[] = { "Denoise pass 1", "Denoise pass 2", "Denoise pass 3" };
static_assert(std::size(kDenoisePassNames) == static_cast<size_t>(EXeGtaoDenoise::kSoft));
static_assert(XeGtaoTuning{}.radius_multiplier == XE_GTAO_DEFAULT_RADIUS_MULTIPLIER);
static_assert(XeGtaoTuning{}.falloff_range == XE_GTAO_DEFAULT_FALLOFF_RANGE);
static_assert(XeGtaoTuning{}.sample_distribution_power == XE_GTAO_DEFAULT_SAMPLE_DISTRIBUTION_POWER);
static_assert(XeGtaoTuning{}.thin_occluder_compensation == XE_GTAO_DEFAULT_THIN_OCCLUDER_COMPENSATION);
static_assert(XeGtaoTuning{}.final_power == XE_GTAO_DEFAULT_FINAL_VALUE_POWER);
static_assert(XeGtaoTuning{}.depth_mip_sampling_offset == XE_GTAO_DEFAULT_DEPTH_MIP_SAMPLING_OFFSET);

struct XeGtaoConstants
{
	XeGTAO::GTAOConstants gtao;
	math::Matrix4x4 view;
	uint32_t final_denoise;
};

static_assert(offsetof(XeGtaoConstants, view) == 96);
static_assert(offsetof(XeGtaoConstants, final_denoise) == 160);
static_assert(sizeof(XeGtaoConstants) == 41 * sizeof(uint32_t));

struct XeGtaoSamplingPipelines
{
	IPipelineState* prefilter;
	std::array<IPipelineState*, kQualityCount> main;
};

struct XeGtaoPipelines
{
	XeGtaoSamplingPipelines defaults;
	XeGtaoSamplingPipelines tuned;
	IPipelineState& denoise;
	IPipelineState& resolve;
};

class XeGtaoPass final : public IAmbientOcclusionPass
{
public:
	XeGtaoPass(IRenderDevice& render_device, const XeGtaoPipelines& pipelines)
		: render_device_(render_device)
		, pipelines_(pipelines)
	{}

	~XeGtaoPass() override { releaseTargets(); }

	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets) override
	{
		ITexture::Desc desc = {};
		desc.width = std::max(width, kMinimumDepthSize);
		desc.height = std::max(height, kMinimumDepthSize);
		desc.mipCount = XE_GTAO_DEPTH_MIP_LEVELS;
		desc.format = ETextureFormat::kR32_Float;
		desc.unordered_access = true;
		targets.allocate(depth_pyramid_, desc, "XeGTAO View Depth");

		desc.width = width;
		desc.height = height;
		desc.mipCount = 1;
		desc.format = ETextureFormat::kR8_Uint;
		targets.allocate(raw_term_, desc, "XeGTAO Raw Term");
		targets.allocate(denoised_term_, desc, "XeGTAO Denoised Term");
		targets.allocate(denoise_scratch_, desc, "XeGTAO Denoise Scratch");
		desc.format = ETextureFormat::kR8_Unorm;
		targets.allocate(edges_, desc, "XeGTAO Edges");
		desc.format = kAmbientOcclusionFormat;
		targets.allocate(raw_output_, desc, "XeGTAO Raw Visibility");
		targets.allocate(output_, desc, "XeGTAO Visibility");
	}

	void releaseTargets() override
	{
		GpuResourceManager& resources = render_device_.getResourceManager();
		const std::array targets = { &depth_pyramid_, &raw_term_, &denoised_term_, &denoise_scratch_, &edges_, &raw_output_, &output_ };
		for (ITexture** target : targets)
		{
			if (*target)
			{
				resources.releaseTexture(**target);
				*target = nullptr;
			}
		}
	}

	void execute(const scene::Camera& camera, ITexture& depth, const ITexture& world_normal, const RenderPassSettings& passes) const override
	{
		PROFILE_CPU("XeGTAO");
		const uint32_t width = raw_output_->getWidth();
		const uint32_t height = raw_output_->getHeight();
		const uint32_t denoise_passes = static_cast<uint32_t>(std::min(passes.xegtao_denoise, EXeGtaoDenoise::kSoft));
		XeGTAO::GTAOSettings settings;
		settings.Radius = std::max(0.01f, passes.xegtao_radius);
		settings.DenoisePasses = static_cast<int>(denoise_passes);
		const XeGtaoTuning& tuning = passes.xegtao_tuning;
		settings.RadiusMultiplier = std::clamp(tuning.radius_multiplier, 0.3f, 3.0f);
		settings.FalloffRange = std::clamp(tuning.falloff_range, 0.01f, 1.0f);
		settings.SampleDistributionPower = std::clamp(tuning.sample_distribution_power, 1.0f, 3.0f);
		settings.ThinOccluderCompensation = std::clamp(tuning.thin_occluder_compensation, 0.0f, 0.7f);
		settings.FinalValuePower = std::clamp(tuning.final_power, 0.5f, 5.0f);
		settings.DepthMIPSamplingOffset = std::clamp(tuning.depth_mip_sampling_offset, 2.0f, 6.0f);
		constexpr XeGtaoTuning kDefaults;
		const bool default_sampling = settings.RadiusMultiplier == kDefaults.radius_multiplier &&
			settings.FalloffRange == kDefaults.falloff_range && settings.SampleDistributionPower == kDefaults.sample_distribution_power &&
			settings.ThinOccluderCompensation == kDefaults.thin_occluder_compensation;
		const XeGtaoSamplingPipelines& sampling = default_sampling ? pipelines_.defaults : pipelines_.tuned;
		const math::Matrix4x4& projection = camera.getProjectionMatrix();
		XeGtaoConstants constants = { {}, camera.getViewMatrix(), 0 };
		// The Intel helper expects DirectX row-vector matrix storage, equivalent to Boreal's column-vector flat array.
		XeGTAO::GTAOUpdateConstants(constants.gtao, static_cast<int>(width), static_cast<int>(height), settings, projection.flat, true, 0);
		constants.gtao.NDCToViewAdd.x -= projection.m02 * constants.gtao.CameraTanHalfFOV.x;
		constants.gtao.NDCToViewAdd.y -= projection.m12 * constants.gtao.CameraTanHalfFOV.y;

		ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "XeGTAO");
		constexpr EResourceState kRead = EResourceState::kShaderResource;
		constexpr EResourceState kWrite = EResourceState::kUnorderedAccess;
		const auto dispatch = [&](IPipelineState& pipeline, const char* name, std::initializer_list<DescriptorResource> descriptors,
			uint32_t group_width, uint32_t group_height)
		{
			PROFILE_GPU(commands, name);
			commands.setPipelineState(pipeline);
			commands.setDescriptorSet(0, descriptors);
			commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
			commands.dispatch((width + group_width - 1) / group_width, (height + group_height - 1) / group_height, 1);
		};

		commands.transitionTexture(depth, EResourceState::kDepthWrite, kRead);
		commands.transitionTexture(*depth_pyramid_, kRead, kWrite);
		dispatch(*sampling.prefilter, "Prefilter depth", { DescriptorResource::textureSRV(&depth),
			DescriptorResource::textureUAV(*depth_pyramid_, 0), DescriptorResource::textureUAV(*depth_pyramid_, 1),
			DescriptorResource::textureUAV(*depth_pyramid_, 2), DescriptorResource::textureUAV(*depth_pyramid_, 3),
			DescriptorResource::textureUAV(*depth_pyramid_, 4) }, 16, 16);
		commands.transitionTexture(*depth_pyramid_, kWrite, kRead);

		commands.transitionTexture(*raw_term_, kRead, kWrite);
		commands.transitionTexture(*edges_, kRead, kWrite);
		const uint32_t quality = std::min(passes.xegtao_quality, kQualityCount - 1);
		dispatch(*sampling.main[quality], "Integrate horizons", { DescriptorResource::textureSRV(depth_pyramid_),
			DescriptorResource::textureSRV(&world_normal), DescriptorResource::textureSRV(&depth),
			DescriptorResource::textureUAV(*raw_term_), DescriptorResource::textureUAV(*edges_) }, 8, 8);
		commands.transitionTexture(*edges_, kWrite, kRead);
		commands.transitionTexture(*raw_term_, kWrite, kRead);

		ITexture* denoise_source = raw_term_;
		for (uint32_t pass_index = 0; pass_index < denoise_passes; ++pass_index)
		{
			const uint32_t remaining_passes = denoise_passes - pass_index;
			// Alternate targets so the last iteration always writes to the denoised term.
			ITexture& destination = remaining_passes % 2 != 0 ? *denoised_term_ : *denoise_scratch_;
			constants.final_denoise = remaining_passes == 1 ? 1u : 0u;
			commands.transitionTexture(destination, kRead, kWrite);
			dispatch(pipelines_.denoise, kDenoisePassNames[pass_index], { DescriptorResource::textureSRV(denoise_source),
				DescriptorResource::textureSRV(edges_), DescriptorResource::textureUAV(destination) }, 16, 8);
			commands.transitionTexture(destination, kWrite, kRead);
			denoise_source = &destination;
		}

		commands.transitionTexture(*raw_output_, kRead, kWrite);
		commands.transitionTexture(*output_, kRead, kWrite);
		dispatch(pipelines_.resolve, "Resolve visibility", { DescriptorResource::textureSRV(raw_term_),
			DescriptorResource::textureSRV(denoise_source), DescriptorResource::textureSRV(&depth),
			DescriptorResource::textureUAV(*raw_output_), DescriptorResource::textureUAV(*output_) }, 8, 8);
		commands.transitionTexture(*raw_output_, kWrite, kRead);
		commands.transitionTexture(*output_, kWrite, kRead);
		commands.transitionTexture(depth, kRead, EResourceState::kDepthWrite);
		render_device_.submitCommandList(commands);
	}

	ITexture& getOutput(bool filtered) const override { return filtered ? *output_ : *raw_output_; }

private:
	IRenderDevice& render_device_;
	XeGtaoPipelines pipelines_;
	ITexture* depth_pyramid_ = nullptr;
	ITexture* raw_term_ = nullptr;
	ITexture* denoised_term_ = nullptr;
	ITexture* denoise_scratch_ = nullptr;
	ITexture* edges_ = nullptr;
	ITexture* raw_output_ = nullptr;
	ITexture* output_ = nullptr;
};

}  // namespace


template<>
std::unique_ptr<IAmbientOcclusionPass> IAmbientOcclusionPass::create<EAmbientOcclusion::kXeGtao>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	const auto create_pipeline = [&](uint32_t stage, uint32_t srvs, uint32_t uavs, uint32_t quality = 0, bool tuned = false)
	{
		ComputePipelineDesc desc = {};
		desc.shader_state.shader_name = "xegtao";
		desc.shader_state.addDefine(L"XE_GTAO_PASS", std::to_wstring(stage));
		if (tuned)
		{
			desc.shader_state.addDefine(L"XE_GTAO_USE_DEFAULT_CONSTANTS", L"0");
		}
		if (stage == 1)
		{
			desc.shader_state.addDefine(L"XE_GTAO_QUALITY", std::to_wstring(quality));
		}
		desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
			DescriptorRange{ DescriptorType::kSRV, 0, srvs }, DescriptorRange{ DescriptorType::kUAV, 0, uavs }
		});
		desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(XeGtaoConstants) / sizeof(uint32_t));
		return pipeline_state_manager.createPipelineState(desc);
	};
	IPipelineState* denoise = create_pipeline(2, 2, 1);
	IPipelineState* resolve = create_pipeline(3, 3, 2);
	ASSERT_MSG_RETURN_NULL(denoise && resolve, "Failed to initialize XeGTAO denoise and resolve stages");
	const auto create_sampling = [&](XeGtaoSamplingPipelines& sampling, bool tuned)
	{
		sampling.prefilter = create_pipeline(0, 1, XE_GTAO_DEPTH_MIP_LEVELS, 0, tuned);
		ASSERT_MSG_RETURN(sampling.prefilter, false, "Failed to initialize XeGTAO depth prefilter");
		for (uint32_t quality = 0; quality < kQualityCount; ++quality)
		{
			sampling.main[quality] = create_pipeline(1, 3, 2, quality, tuned);
			ASSERT_MSG_RETURN(sampling.main[quality], false, "Failed to initialize XeGTAO quality level %u", quality);
		}
		return true;
	};
	XeGtaoPipelines pipelines = { {}, {}, *denoise, *resolve };
	if (!create_sampling(pipelines.defaults, false) || !create_sampling(pipelines.tuned, true))
	{
		return nullptr;
	}
	return std::make_unique<XeGtaoPass>(render_device, pipelines);
}

}  // namespace render
