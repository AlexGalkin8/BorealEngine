#include "rendergraph/rendergraph.hpp"
#include "ambientocclusionpass.hpp"

#include "deferredrenderformats.hpp"
#include "passes/lighting/denoising/denoiser.hpp"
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
#include <optional>
#include <string>

#include "../../../../../../shaders/xegtao/XeGTAOTypes.hlsli"


namespace render {

namespace {

constexpr uint32_t kQualityCount = kShaderGtaoQualities;
constexpr uint32_t kMinimumDepthSize = 1u << (XE_GTAO_DEPTH_MIP_LEVELS - 1);
constexpr const char* kDenoisePassNames[] = { "Denoise pass 1", "Denoise pass 2", "Denoise pass 3" };
static_assert(std::size(kDenoisePassNames) == static_cast<size_t>(EXeGtaoDenoise::kSoft));
static_assert(XeGtaoTuning{}.radius_multiplier == XE_GTAO_DEFAULT_RADIUS_MULTIPLIER);
static_assert(XeGtaoTuning{}.falloff_range == XE_GTAO_DEFAULT_FALLOFF_RANGE);
static_assert(XeGtaoTuning{}.sample_distribution_power == XE_GTAO_DEFAULT_SAMPLE_DISTRIBUTION_POWER);
static_assert(XeGtaoTuning{}.thin_occluder_compensation == XE_GTAO_DEFAULT_THIN_OCCLUDER_COMPENSATION);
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
	IPipelineState& resolve_nrd;
};

struct XeGtaoHistorySettings
{
	float radius;
	uint32_t quality;
	XeGtaoTuning tuning;

	bool operator==(const XeGtaoHistorySettings&) const = default;
};

class XeGtaoPass final : public IAmbientOcclusionPass
{
public:
	XeGtaoPass(IRenderDevice& render_device, const XeGtaoPipelines& pipelines)
		: render_device_(render_device)
		, pipelines_(pipelines)
	{}

	~XeGtaoPass() override
	{
		if (last_nrd_use_)
		{
			render_device_.waitForDirectQueue(last_nrd_use_);
		}
	}

	bool addPasses(const scene::Camera& camera, AmbientOcclusionInputs inputs, const RenderPassSettings& passes, GraphTextureHandle& output) override
	{
		auto& graph = inputs.targets.graph;
		const auto& size = graph.getTexture(inputs.targets.depth)->desc;
		const auto normal = inputs.targets.colors[1];
		PROFILE_CPU("XeGTAO");
		const uint32_t width = size.width;
		const uint32_t height = size.height;
		const uint32_t spatial_passes = static_cast<uint32_t>(std::min(passes.ambient_occlusion.xegtao_denoise, EXeGtaoDenoise::kSoft));
		const bool use_nrd = passes.ambient_occlusion.xegtao_denoise == EXeGtaoDenoise::kNrdRelax &&
			passes.geometry.gbuffer && std::min(width, height) >= kMinimumDepthSize;
		const uint32_t quality = std::min(passes.ambient_occlusion.xegtao_quality, kQualityCount - 1);
		XeGTAO::GTAOSettings settings;
		settings.Radius = std::max(0.01f, passes.ambient_occlusion.xegtao_radius);
		settings.DenoisePasses = static_cast<int>(spatial_passes);
		const XeGtaoTuning& tuning = passes.ambient_occlusion.xegtao_tuning;
		const XeGtaoHistorySettings history_settings{ settings.Radius, quality, tuning };
		const bool continue_history = use_nrd && history_settings_ == history_settings;
		if (!continue_history)
		{
			invalidateHistory();
		}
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
		XeGTAO::GTAOUpdateConstants(constants.gtao, static_cast<int>(width), static_cast<int>(height), settings, projection.flat, true,
			nrd_frame_index_);
		constants.gtao.NDCToViewAdd.x -= projection.m02 * constants.gtao.CameraTanHalfFOV.x;
		constants.gtao.NDCToViewAdd.y -= projection.m12 * constants.gtao.CameraTanHalfFOV.y;

		constexpr EResourceState kRead = EResourceState::kShaderResource;
		constexpr EResourceState kWrite = EResourceState::kUnorderedAccess;
		const auto dispatch = [width, height, constants](ICommandList& commands, IPipelineState& pipeline, const char* name, std::initializer_list<DescriptorResource> descriptors,
			uint32_t group_width, uint32_t group_height, bool final = false)
		{
			auto data = constants;
			data.final_denoise = final ? 1u : 0u;
			PROFILE_GPU(commands, name);
			commands.setPipelineState(pipeline);
			commands.setDescriptorSet(0, descriptors);
			commands.setComputeRoot32BitConstants(1, sizeof(data) / sizeof(uint32_t), &data);
			commands.dispatch((width + group_width - 1) / group_width, (height + group_height - 1) / group_height, 1);
		};

		const auto depth = inputs.targets.depth;
		ITexture::Desc desc{};
		desc.width = std::max(width, kMinimumDepthSize);
		desc.height = std::max(height, kMinimumDepthSize);
		desc.mipCount = XE_GTAO_DEPTH_MIP_LEVELS;
		desc.format = ETextureFormat::kR32_Float;
		desc.unordered_access = true;
		const auto pyramid = graph.createTexture("XeGTAO View Depth", desc, EGpuMemoryGroup::kAO);
		desc.width = width;
		desc.height = height;
		desc.mipCount = 1;
		desc.format = ETextureFormat::kR8_Uint;
		const auto raw = graph.createTexture("XeGTAO Raw Term", desc, EGpuMemoryGroup::kAO);
		desc.format = ETextureFormat::kR8_Unorm;
		const auto edges = graph.createTexture("XeGTAO Edges", desc, EGpuMemoryGroup::kAO);
		if (!graph.addPass("XeGTAO", [&](RenderGraphBuilder& builder)
		{
			inputs.declare(builder);
			builder.read(depth, kRead);
			builder.singleDispatch();
			builder.write(pyramid, kWrite);
		}, [=, this](RenderGraphContext& context)
		{
			auto& texture = context.getTexture(pyramid);
			dispatch(context.commands, *sampling.prefilter, "Prefilter depth", { DescriptorResource::textureSRV(&context.getTexture(depth)),
				DescriptorResource::textureUAV(texture, 0), DescriptorResource::textureUAV(texture, 1),
				DescriptorResource::textureUAV(texture, 2), DescriptorResource::textureUAV(texture, 3),
				DescriptorResource::textureUAV(texture, 4) }, 16, 16);
		})) return false;
		if (!graph.addPass("XeGTAO horizons", [&](RenderGraphBuilder& builder)
		{
			inputs.declare(builder);
			builder.read(depth);
			builder.read(normal);
			builder.read(pyramid, kRead);
			builder.singleDispatch();
			builder.write(raw, kWrite);
			builder.write(edges, kWrite);
		}, [=, this](RenderGraphContext& context)
		{
			dispatch(context.commands, *sampling.main[quality], "Integrate horizons", {
				DescriptorResource::textureSRV(&context.getTexture(pyramid)), DescriptorResource::textureSRV(&context.getTexture(normal)),
				DescriptorResource::textureSRV(&context.getTexture(depth)), DescriptorResource::textureUAV(context.getTexture(raw)),
				DescriptorResource::textureUAV(context.getTexture(edges)) }, 8, 8);
		})) return false;

		const auto nrd = std::make_shared<const ITexture*>(nullptr);
		const auto filtered_value = graph.createValue("XeGTAO NRD result");
		if (use_nrd && !graph.addPass("XeGTAO NRD", [&](RenderGraphBuilder& builder)
		{
			inputs.declare(builder);
			builder.read(raw, kRead);
			builder.read(depth);
			builder.read(inputs.targets.colors[3]);
			builder.read(inputs.targets.colors[2]);
			builder.read(normal);
			builder.write(filtered_value);
		}, [=, this, &camera, &passes](RenderGraphContext& context)
		{
			// A traced sky can suppress this fallback after graph compilation. Only retain history for actual AO work.
			if (!denoiser_.prepare(render_device_, width, height, camera.getFarPlane(), last_nrd_use_, passes)) return;

			recorded_nrd_ = true;
			*nrd = denoiser_.filterTexture(context.commands, camera,
				{ context.getTexture(depth), context.getTexture(normal), context.getTexture(inputs.targets.colors[2]), context.getTexture(inputs.targets.colors[3]) },
				context.getTexture(raw), continue_history);
		})) return false;

		// Declare the fallback up front. A successful NRD filter bypasses its dispatches.
		auto filtered = raw;
		desc.format = ETextureFormat::kR8_Uint;
		for (uint32_t i = 0; i < spatial_passes; ++i)
		{
			const auto source = filtered;
			filtered = graph.createTexture("XeGTAO Denoised Term", desc, EGpuMemoryGroup::kAO);
			if (!graph.addPass("XeGTAO spatial", [&](RenderGraphBuilder& builder)
			{
				if (inputs.sky_handle) builder.read(*inputs.sky_handle);
				builder.when([inputs, nrd] { return inputs.needed() && !*nrd; });
				if (use_nrd) builder.read(filtered_value);
				builder.read(source, kRead);
				builder.read(edges, kRead);
				builder.singleDispatch();
				builder.write(filtered, kWrite);
			}, [=, this](RenderGraphContext& context)
			{
				dispatch(context.commands, pipelines_.denoise, kDenoisePassNames[i], {
					DescriptorResource::textureSRV(&context.getTexture(source)), DescriptorResource::textureSRV(&context.getTexture(edges)),
					DescriptorResource::textureUAV(context.getTexture(filtered)) }, 16, 8, i + 1 == spatial_passes);
			})) return false;
		}
		desc.format = kAmbientOcclusionFormat;
		const auto raw_mask = graph.createTexture("XeGTAO Raw Visibility", desc, EGpuMemoryGroup::kAO);
		const auto mask = graph.createTexture("XeGTAO Visibility", desc, EGpuMemoryGroup::kAO);
		const auto result = passes.ambient_occlusion.xegtao_denoise == EXeGtaoDenoise::kOff ? raw_mask : mask;
		if (!graph.addPass("XeGTAO resolve", [&](RenderGraphBuilder& builder)
		{
			inputs.declare(builder);
			builder.read(raw, kRead);
			if (use_nrd) builder.read(filtered_value);
			builder.read(filtered, kRead);
			builder.read(normal);
			builder.read(depth);
			builder.singleDispatch();
			builder.write(raw_mask, kWrite);
			builder.write(mask, kWrite);
		}, [=, this](RenderGraphContext& context)
		{
			auto& commands = context.commands;
			const auto input = DescriptorResource::textureSRV(&context.getTexture(raw));
			const auto depth_srv = DescriptorResource::textureSRV(&context.getTexture(depth));
			const auto first = DescriptorResource::textureUAV(context.getTexture(raw_mask));
			const auto second = DescriptorResource::textureUAV(context.getTexture(mask));
			if (*nrd)
			{
				dispatch(commands, pipelines_.resolve_nrd, "Resolve NRD visibility", { input, DescriptorResource::textureSRV(*nrd),
					depth_srv, DescriptorResource::textureSRV(&context.getTexture(normal)), first, second }, 8, 8);
				history_settings_ = history_settings;
				++nrd_frame_index_;
			}
			else
			{
				invalidateHistory();
				dispatch(commands, pipelines_.resolve, "Resolve visibility", { input,
					DescriptorResource::textureSRV(&context.getTexture(filtered)), depth_srv, first, second }, 8, 8, spatial_passes != 0);
			}
		})) return false;
		output = result;
		return true;
	}

	bool usedNrd() const override { return history_settings_.has_value(); }

	void invalidateHistory() override
	{
		history_settings_.reset();
		nrd_frame_index_ = 0;
	}

	void recordSubmission(FenceValue fence) override
	{
		denoiser_.recordSubmission(fence);
		if (recorded_nrd_)
		{
			if (fence)
			{
				last_nrd_use_ = fence;
			}
			else
			{
				invalidateHistory();
			}
		}
		recorded_nrd_ = false;
	}

private:
	IRenderDevice& render_device_;
	XeGtaoPipelines pipelines_;
	Denoiser denoiser_{ Denoiser::Signal::kXeGtao };
	std::optional<XeGtaoHistorySettings> history_settings_;
	FenceValue last_nrd_use_ = 0;
	uint32_t nrd_frame_index_ = 0;
	bool recorded_nrd_ = false;
};

}  // namespace


template<>
std::unique_ptr<IAmbientOcclusionPass> IAmbientOcclusionPass::create<EAmbientOcclusion::kXeGtao>(
	IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	const auto create_pipeline = [&](uint32_t stage, uint32_t srvs, uint32_t uavs, uint32_t quality = 0, bool tuned = false)
	{
		ComputePipelineDesc desc = {};
		desc.shader_state.shader_name = "lighting/ambientocclusion/xegtao";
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
	IPipelineState* resolve_nrd = create_pipeline(4, 4, 2);
	ASSERT_MSG_RETURN_NULL(denoise && resolve && resolve_nrd, "Failed to initialize XeGTAO denoise and resolve stages");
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
	XeGtaoPipelines pipelines = { {}, {}, *denoise, *resolve, *resolve_nrd };
	if (!create_sampling(pipelines.defaults, false) || !create_sampling(pipelines.tuned, true))
	{
		return nullptr;
	}
	return std::make_unique<XeGtaoPass>(render_device, pipelines);
}

}  // namespace render
