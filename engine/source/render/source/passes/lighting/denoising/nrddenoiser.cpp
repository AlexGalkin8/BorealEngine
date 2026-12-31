#include "nrddenoiser.hpp"

#if defined(BOREAL_NRD)
#include "passes/lighting/diffuse/softwaregipass.hpp"

#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/utility.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>

#include <NRD.h>
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#endif


namespace render {

#if defined(BOREAL_NRD)
namespace {

constexpr nrd::Identifier kDenoiser = 0;

#if defined(BOREAL_PROFILING)
// Extra timestamp queries flush pending barriers. Keep them out of normal frame timings.
bool profileNrdStages()
{
	static const bool enabled = []
	{
		char mode[2]{};
		size_t length = 0;
		return getenv_s(&length, mode, sizeof(mode), "BOREAL_PROFILE_NRD") == 0 && mode[0] == '1';
	}();
	return enabled;
}


std::string stageName(const nrd::DispatchDesc* dispatches, uint32_t index)
{
	const auto& dispatch = dispatches[index];
	// NRD prefixes stage names with the denoiser. The parent zone already identifies it.
	const std::string_view name = dispatch.name ? dispatch.name : "";
	const auto separator = name.find(" - ");
	std::string label = name.empty() ? "Pipeline " + std::to_string(dispatch.pipelineIndex) :
		std::string(name.substr(separator == name.npos ? 0 : separator + 3));
	std::ranges::replace(label, '/', '-');

	// Count only matches so a history clear cannot renumber the regular passes.
	uint32_t occurrence = 1;
	for (uint32_t i = 0; i < index; ++i)
	{
		const auto& previous = dispatches[i];
		const std::string_view previous_name = previous.name ? previous.name : "";
		if (previous_name == name && (!name.empty() || previous.pipelineIndex == dispatch.pipelineIndex)) ++occurrence;
	}
	if (occurrence > 1) label += " " + std::to_string(occurrence);
	return label;
}
#endif


struct LightEdit
{
	math::Vector3 old_position{};
	float old_radius = 0.0f;
	math::Vector3 new_position{};
	float new_radius = 0.0f;
	float strength = 0.0f;
};

struct InputConstants
{
	uint32_t width;
	uint32_t height;
	uint32_t sample_count;
	float near_plane;
	float far_plane;
	uint32_t reblur;
	uint32_t padding;
	uint32_t specular_anti_aliasing;
	math::Matrix4x4 inverse_view_projection;
	LightEdit edit;
};

ETextureFormat translateFormat(nrd::Format format)
{
	switch (format)
	{
		case nrd::Format::R8_UNORM: return ETextureFormat::kR8_Unorm;
		case nrd::Format::R8_UINT: return ETextureFormat::kR8_Uint;
		case nrd::Format::RGBA8_UNORM: return ETextureFormat::kRGBA8_Unorm;
		case nrd::Format::R10_G10_B10_A2_UNORM: return ETextureFormat::kRGB10A2_Unorm;
		case nrd::Format::R16_UINT: return ETextureFormat::kR16_Uint;
		case nrd::Format::R16_SFLOAT: return ETextureFormat::kR16_Float;
		case nrd::Format::R32_UINT: return ETextureFormat::kR32_Uint;
		case nrd::Format::R32_SFLOAT: return ETextureFormat::kR32_Float;
		case nrd::Format::RGBA16_SFLOAT: return ETextureFormat::kRGBA16_Float;
		default: return ETextureFormat::kUnknown;
	}
}

void copyMatrix(const math::Matrix4x4& source, float (&destination)[16])
{
	for (uint32_t column = 0; column < 4; ++column)
	{
		for (uint32_t row = 0; row < 4; ++row)
		{
			destination[column * 4 + row] = source.at(row, column);
		}
	}
}

struct Textures
{
	explicit Textures(GpuResourceManager& resources, uint32_t width, uint32_t height)
		: resources(resources), width(width), height(height) {}

	UniqueTexture allocate(ETextureFormat format, uint32_t scale, const char* name)
	{
		if (format == ETextureFormat::kUnknown || scale == 0)
		{
			return nullptr;
		}
		ITexture::Desc desc{};
		desc.width = (width + scale - 1) / scale;
		desc.height = (height + scale - 1) / scale;
		desc.format = format;
		desc.unordered_access = true;
		auto texture = resources.createUniqueTexture(desc, EGpuMemoryGroup::kDenoising);
		if (texture)
		{
			SET_RENDER_OBJECT_DEBUG_NAME(*texture, name);
		}
		return texture;
	}

	bool allocatePool(const nrd::TextureDesc* descriptions, uint32_t count, std::vector<UniqueTexture>& pool, const char* label)
	{
		pool.reserve(count);
		for (uint32_t index = 0; index < count; ++index)
		{
			const auto& desc = descriptions[index];
			const auto name = std::string(label) + std::to_string(index);
			pool.push_back(allocate(translateFormat(desc.format), desc.downsampleFactor, name.c_str()));
			if (!pool.back())
			{
				return false;
			}
		}
		return true;
	}

	ITexture* resolve(const nrd::ResourceDesc& description) const
	{
		switch (description.type)
		{
			case nrd::ResourceType::IN_DIFF_CONFIDENCE:
			case nrd::ResourceType::IN_SPEC_CONFIDENCE: return confidence.get();
			case nrd::ResourceType::IN_MV: return motion.get();
			case nrd::ResourceType::IN_NORMAL_ROUGHNESS: return normal.get();
			case nrd::ResourceType::IN_VIEWZ: return depth.get();
			case nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST:
			case nrd::ResourceType::IN_SPEC_RADIANCE_HITDIST: return noisy.get();
			case nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST:
			case nrd::ResourceType::OUT_SPEC_RADIANCE_HITDIST: return filtered.get();
			case nrd::ResourceType::PERMANENT_POOL:
				return description.indexInPool < permanent.size() ? permanent[description.indexInPool].get() : nullptr;
			case nrd::ResourceType::TRANSIENT_POOL:
				return description.indexInPool < transient.size() ? transient[description.indexInPool].get() : nullptr;
			default: return nullptr;
		}
	}

	GpuResourceManager& resources;
	uint32_t width;
	uint32_t height;
	UniqueTexture confidence;
	UniqueTexture noisy;
	UniqueTexture normal;
	UniqueTexture motion;
	UniqueTexture depth;
	UniqueTexture filtered;
	std::vector<UniqueTexture> permanent;
	std::vector<UniqueTexture> transient;
};

}  // namespace


struct NrdDenoiser::Impl
{
	explicit Impl(IRenderDevice& device, bool reblur, EInput input) : device(device), reblur(reblur), input(input) {}
	~Impl()
	{
		if (instance)
		{
			destroy(*instance);
		}
		if (module)
		{
			FreeLibrary(module);
		}
	}

	bool createPipelines();
	bool configurePixelHistory(bool responsive);
	bool recordDispatches(ICommandList& commands, const nrd::CommonSettings& settings);
	ITexture* denoise(ICommandList& commands, const scene::Camera& camera, bool use_history);
	void prepareInputs(ICommandList& commands, const scene::Camera& camera, const NrdGuides& guides,
		DescriptorResource radiance, ITexture* resolve_surface, uint32_t sample_count,
		const ITexture* specular_response = nullptr, bool specular_anti_aliasing = false);

	IRenderDevice& device;
	bool reblur;
	EInput input;
	HMODULE module = nullptr;
	nrd::Instance* instance = nullptr;
	decltype(&nrd::DestroyInstance) destroy = nullptr;
	decltype(&nrd::SetDenoiserSettings) set_denoiser_settings = nullptr;
	decltype(&nrd::SetCommonSettings) set_common_settings = nullptr;
	decltype(&nrd::GetComputeDispatches) get_dispatches = nullptr;
	const nrd::InstanceDesc* description = nullptr;
	IPipelineState* prepare_inputs = nullptr;
	std::vector<IPipelineState*> pipelines;
	std::unique_ptr<Textures> textures;
	nrd::CommonSettings previous{};
	math::Vector2 previous_uv_jitter{};
	bool history_valid = false;
	NrdTuning tuning{};
	bool configured = false;
	bool responsive_history = false;
	LightEdit edit{};
	uint32_t edit_frames = 0;
};


bool NrdDenoiser::Impl::configurePixelHistory(bool responsive)
{
	const auto& t = tuning;
	const auto history = std::min(t.history, responsive ? t.moving_history : t.history);
	const auto fast = std::min({ history, t.fast_history, responsive ? t.moving_fast : t.fast_history });
	const auto fix = std::min({ t.history_fix, fast ? fast - 1 : 0u, responsive ? 2u : 3u });
	if (reblur)
	{
		nrd::ReblurSettings settings{};
		settings.maxAccumulatedFrameNum = history;
		settings.maxFastAccumulatedFrameNum = fast;
		settings.maxStabilizedFrameNum = responsive ? std::min({ t.stabilization, history, 2u }) : t.stabilization;
		settings.historyFixFrameNum = fix;
		settings.fastHistoryClampingSigmaScale = t.clamp_sigma;
		settings.enableAntiFirefly = t.anti_firefly;
		settings.fireflySuppressorMinRelativeScale = t.firefly_scale;
		settings.minBlurRadius = std::min(t.min_radius, t.max_radius);
		settings.maxBlurRadius = t.max_radius;
		settings.planeDistanceSensitivity = t.plane_distance;
		settings.minHitDistanceWeight = std::clamp(t.min_hit_distance_weight, .001f, .2f);
		settings.lobeAngleFraction = std::clamp(t.lobe_angle_fraction, .01f, 1.f);
		settings.antilagSettings.luminanceSigmaScale = responsive ? std::min(2.f, t.antilag_sigma) : t.antilag_sigma;
		if (input == EInput::kSoftwareSpecular)
		{
			settings.specularPrepassBlurRadius = t.prepass_radius;
			settings.hitDistanceReconstructionMode = nrd::HitDistanceReconstructionMode::AREA_3X3;
		}
		else settings.diffusePrepassBlurRadius = t.prepass_radius;
		return set_denoiser_settings(*instance, kDenoiser, &settings) == nrd::Result::SUCCESS;
	}

	nrd::RelaxSettings settings{};
	settings.diffuseMaxAccumulatedFrameNum = history;
	settings.diffuseMaxFastAccumulatedFrameNum = fast;
	settings.historyFixFrameNum = fix;
	settings.fastHistoryClampingSigmaScale = t.clamp_sigma;
	settings.diffusePrepassBlurRadius = t.prepass_radius;
	settings.enableAntiFirefly = t.anti_firefly;
	settings.atrousIterationNum = t.iterations;
	settings.diffusePhiLuminance = t.luminance;
	settings.depthThreshold = t.depth_threshold;
	settings.historyFixEdgeStoppingNormalPower = t.normal_power;
	return set_denoiser_settings(*instance, kDenoiser, &settings) == nrd::Result::SUCCESS;
}


bool NrdDenoiser::configure(const NrdTuning& tuning)
{
	if (impl_->configured && impl_->tuning == tuning) return true;
	impl_->tuning = tuning;
	impl_->configured = impl_->configurePixelHistory(impl_->responsive_history && tuning.responsive);
	if (!tuning.responsive) impl_->responsive_history = false;
	impl_->history_valid = false;
	return impl_->configured;
}


bool NrdDenoiser::Impl::createPipelines()
{
	auto& manager = device.getPipelineStateManager();
	const auto create_input = [&](const wchar_t* define, uint32_t uavs, uint32_t srvs = 5)
	{
		ComputePipelineDesc input{};
		input.shader_state.shader_name = "lighting/denoising/nrd_denoiser_input";
		if (define)
		{
			input.shader_state.addDefine(define, L"1");
		}
		input.resource_layout_state[0] = RootParameter::makeDescriptorTable({
			DescriptorRange{ DescriptorType::kSRV, 0, srvs }, DescriptorRange{ DescriptorType::kUAV, 0, uavs }
		});
		input.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(InputConstants) / sizeof(uint32_t));
		return manager.createPipelineState(input);
	};
	// Each denoiser instance has exactly one input layout.
	switch (input)
	{
	case EInput::kPixelGi: prepare_inputs = create_input(nullptr, 6); break;
	case EInput::kSoftwareSpecular: prepare_inputs = create_input(L"NRD_SPECULAR_INPUT", 6, 6); break;
	case EInput::kXeGtao: prepare_inputs = create_input(L"NRD_XEGTAO_INPUT", 4); break;
	case EInput::kSky: prepare_inputs = create_input(L"NRD_SKY_INPUT", 4); break;
	}
	if (!prepare_inputs)
	{
		return false;
	}

	for (uint32_t index = 0; index < description->pipelinesNum; ++index)
	{
		const auto& source = description->pipelines[index];
		if (!source.computeShaderDXIL.bytecode || source.computeShaderDXIL.size == 0)
		{
			return false;
		}
		const auto* bytecode = static_cast<const uint8_t*>(source.computeShaderDXIL.bytecode);
		ComputePipelineDesc desc{};
		desc.shader_state.shader_name = std::string("NRD/") + source.shaderIdentifier;
		desc.shader_bytecode.assign(bytecode, bytecode + source.computeShaderDXIL.size);
		RootParameter::DescriptorTable table;
		for (uint32_t range = 0; range < source.resourceRangesNum; ++range)
		{
			const auto& resources = source.resourceRanges[range];
			const auto type = resources.descriptorType == nrd::DescriptorType::TEXTURE ? DescriptorType::kSRV : DescriptorType::kUAV;
			table[range] = { type, description->resourcesBaseRegisterIndex, resources.descriptorsNum, description->resourcesSpaceIndex };
		}
		desc.resource_layout_state[0] = RootParameter::makeDescriptorTable(table);
		if (source.hasConstantData)
		{
			desc.resource_layout_state[1] = RootParameter::makeCBVDescriptor(description->constantBufferRegisterIndex,
				description->constantBufferAndSamplersSpaceIndex);
		}
		for (uint32_t sampler = 0; sampler < description->samplersNum; ++sampler)
		{
			desc.resource_layout_state.addStaticClampSampler({ description->samplersBaseRegisterIndex + sampler,
				description->constantBufferAndSamplersSpaceIndex, description->samplers[sampler] == nrd::Sampler::LINEAR_CLAMP });
		}
		IPipelineState* pipeline = manager.createPipelineState(desc);
		if (!pipeline)
		{
			return false;
		}
		pipelines.push_back(pipeline);
	}
	return true;
}


bool NrdDenoiser::Impl::recordDispatches(ICommandList& commands, const nrd::CommonSettings& settings)
{
	const nrd::DispatchDesc* dispatches = nullptr;
	uint32_t count = 0;
	if (set_common_settings(*instance, settings) != nrd::Result::SUCCESS ||
		get_dispatches(*instance, &kDenoiser, 1, dispatches, count) != nrd::Result::SUCCESS || count == 0)
	{
		return false;
	}
	std::vector<DescriptorResource> bindings;
	UploadAllocation constants{};
	for (uint32_t index = 0; index < count; ++index)
	{
		const auto& dispatch = dispatches[index];
#if defined(BOREAL_PROFILING)
		// Leave room for the rest of the command list, including resampling and fallbacks.
		std::optional<GpuProfileScope> timing;
		if (profileNrdStages() && index < kMaxTimeQueries / 2) timing.emplace(commands, stageName(dispatches, index));
#endif
		bindings.clear();
		for (uint32_t slot = 0; slot < dispatch.resourcesNum; ++slot)
		{
			const auto& resource = dispatch.resources[slot];
			ITexture* texture = textures->resolve(resource);
			if (!texture)
			{
				return false;
			}
			if (resource.descriptorType == nrd::DescriptorType::TEXTURE)
			{
				bindings.push_back(DescriptorResource::textureSRV(texture));
			}
			else
			{
				bindings.push_back(DescriptorResource::textureUAV(*texture));
			}
		}
		// Rebind on every PSO, but reuse the upload when NRD reports identical consecutive constants.
		if (!dispatch.constantBufferDataSize)
		{
			constants = {};
		}
		else if (!dispatch.constantBufferDataMatchesPreviousDispatch || !constants.isValid())
		{
			constexpr size_t kConstantAlignment = 256;
			const size_t size = (dispatch.constantBufferDataSize + kConstantAlignment - 1) & ~(kConstantAlignment - 1);
			constants = commands.allocateUpload(size, kConstantAlignment);
			if (!constants.isValid())
			{
				return false;
			}
			std::memcpy(constants.data, dispatch.constantBufferData, dispatch.constantBufferDataSize);
		}

		commands.setPipelineState(*pipelines[dispatch.pipelineIndex]);
		commands.setDescriptorSet(0, bindings);
		if (constants.isValid())
		{
			commands.setComputeRootConstantBuffer(1, constants);
		}
		commands.dispatch(dispatch.gridWidth, dispatch.gridHeight, 1);
		if (commands.hasDescriptorBindingFailure())
		{
			return false;
		}
	}
	return true;
}


std::unique_ptr<NrdDenoiser> NrdDenoiser::createForPixelGi(IRenderDevice& device, ESoftwareGiDenoiser denoiser)
{
	return create(device, denoiser, EInput::kPixelGi);
}


std::unique_ptr<NrdDenoiser> NrdDenoiser::createForSoftwareSpecular(IRenderDevice& device)
{
	return create(device, ESoftwareGiDenoiser::kReblur, EInput::kSoftwareSpecular);
}


std::unique_ptr<NrdDenoiser> NrdDenoiser::createForXeGtao(IRenderDevice& device)
{
	return create(device, ESoftwareGiDenoiser::kRelax, EInput::kXeGtao);
}


std::unique_ptr<NrdDenoiser> NrdDenoiser::createForSky(IRenderDevice& device)
{
	return create(device, ESoftwareGiDenoiser::kRelax, EInput::kSky);
}


std::unique_ptr<NrdDenoiser> NrdDenoiser::create(IRenderDevice& device, ESoftwareGiDenoiser denoiser, EInput input)
{
	const auto directory = utility::getExecutableDirectory();
	if (directory.empty())
	{
		return nullptr;
	}
	auto impl = std::make_unique<Impl>(device, denoiser == ESoftwareGiDenoiser::kReblur, input);
	const auto path = std::filesystem::path(directory) / L"NRD.dll";
	impl->module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
	if (!impl->module)
	{
		return nullptr;
	}
	const auto bind = [module = impl->module]<typename Proc>(Proc& proc, const char* name)
	{
		const FARPROC address = GetProcAddress(module, name);
		static_assert(sizeof(proc) == sizeof(address));
		std::memcpy(&proc, &address, sizeof(proc));
		return proc != nullptr;
	};
	decltype(&nrd::CreateInstance) create_instance = nullptr;
	decltype(&nrd::GetLibraryDesc) get_library = nullptr;
	decltype(&nrd::GetInstanceDesc) get_instance = nullptr;
	if (!bind(create_instance, "CreateInstance") || !bind(get_library, "GetLibraryDesc") || !bind(get_instance, "GetInstanceDesc") ||
		!bind(impl->destroy, "DestroyInstance") || !bind(impl->set_common_settings, "SetCommonSettings") ||
		!bind(impl->get_dispatches, "GetComputeDispatches"))
	{
		return nullptr;
	}
	const auto& library = *get_library();
	if (library.versionMajor != NRD_VERSION_MAJOR || library.versionMinor != NRD_VERSION_MINOR ||
		library.versionBuild != NRD_VERSION_BUILD || library.normalEncoding != nrd::NormalEncoding::R10_G10_B10_A2_UNORM ||
		library.roughnessEncoding != nrd::RoughnessEncoding::LINEAR)
	{
		return nullptr;
	}
	const auto algorithm = input == EInput::kSoftwareSpecular ? nrd::Denoiser::REBLUR_SPECULAR
		: (impl->reblur ? nrd::Denoiser::REBLUR_DIFFUSE : nrd::Denoiser::RELAX_DIFFUSE);
	const nrd::DenoiserDesc request{ kDenoiser, algorithm };
	if (create_instance({ {}, &request, 1 }, impl->instance) != nrd::Result::SUCCESS)
	{
		return nullptr;
	}
	if (!bind(impl->set_denoiser_settings, "SetDenoiserSettings")) return nullptr;
	impl->description = get_instance(*impl->instance);
	if (!impl->createPipelines())
	{
		return nullptr;
	}
	return std::unique_ptr<NrdDenoiser>(new NrdDenoiser(std::move(impl)));
}


void NrdDenoiser::releaseTextures(uint64_t last_use)
{
	impl_->device.getResourceManager().deferredReleases().retire(std::move(impl_->textures), last_use);
	impl_->history_valid = false;
}


bool NrdDenoiser::resize(uint32_t width, uint32_t height, float far_plane, uint64_t previous_fence)
{
	// NRD accepts R16F view depth. The background marker in nrd_denoiser_input.hlsl must also fit (2 * far).
	constexpr float kMaxHalf = 65504.f;
	const bool half_depth = impl_->input != EInput::kXeGtao && far_plane > 0.f && far_plane <= .5f * kMaxHalf;
	const auto depth_format = half_depth ? ETextureFormat::kR16_Float : ETextureFormat::kR32_Float;
	if (impl_->textures && impl_->textures->width == width && impl_->textures->height == height &&
		impl_->textures->depth->getDesc().format == depth_format)
	{
		return true;
	}
	auto next = std::make_unique<Textures>(impl_->device.getResourceManager(), width, height);
	const bool specular = impl_->input == EInput::kSoftwareSpecular;
	if (impl_->input == EInput::kPixelGi || specular)
	{
		next->confidence = next->allocate(ETextureFormat::kR8_Unorm, 1, "NrdLightConfidence");
		if (!next->confidence)
		{
			return false;
		}
	}
	next->noisy = next->allocate(ETextureFormat::kRGBA16_Float, 1, specular ? "NrdSpecularRadiance" : "NrdDiffuseRadiance");
	next->normal = next->allocate(ETextureFormat::kRGB10A2_Unorm, 1, "NrdNormalRoughness");
	next->motion = next->allocate(ETextureFormat::kRG16_Float, 1, "NrdMotion");
	next->depth = next->allocate(depth_format, 1, "NrdViewZ");
	next->filtered = next->allocate(ETextureFormat::kRGBA16_Float, 1, specular ? "NrdSpecularOutput" : "NrdDiffuseOutput");
	const auto& desc = *impl_->description;
	if (!next->noisy || !next->normal || !next->motion || !next->depth || !next->filtered ||
		!next->allocatePool(desc.permanentPool, desc.permanentPoolSize, next->permanent, "NrdPermanent") ||
		!next->allocatePool(desc.transientPool, desc.transientPoolSize, next->transient, "NrdTransient"))
	{
		return false;
	}
	releaseTextures(previous_fence);
	impl_->textures = std::move(next);
	return true;
}


void NrdDenoiser::Impl::prepareInputs(ICommandList& commands, const scene::Camera& camera, const NrdGuides& guides,
	DescriptorResource radiance, ITexture* resolve_surface, uint32_t sample_count,
	const ITexture* specular_response, bool specular_anti_aliasing)
{
#if defined(BOREAL_PROFILING)
	std::optional<GpuProfileScope> timing;
	if (profileNrdStages()) timing.emplace(commands, "Pack inputs");
#endif
	const auto& buffers = *textures;
	const std::array all_outputs{ buffers.noisy.get(), buffers.normal.get(), buffers.motion.get(), buffers.depth.get(),
		resolve_surface, buffers.confidence.get() };
	const auto outputs = std::span(all_outputs).first(resolve_surface ? 6 : 4);
	commands.setPipelineState(*prepare_inputs);
	std::array<DescriptorResource, 12> bindings = { DescriptorResource::textureSRV(&guides.depth), DescriptorResource::textureSRV(&guides.normal),
		DescriptorResource::textureSRV(&guides.material), DescriptorResource::textureSRV(&guides.motion), radiance };
	size_t binding_count = 5;
	if (specular_response)
	{
		bindings[binding_count++] = DescriptorResource::textureSRV(specular_response);
	}
	for (ITexture* output : outputs)
	{
		bindings[binding_count++] = DescriptorResource::textureUAV(*output);
	}
	commands.setDescriptorSet(0, std::span(bindings).first(binding_count));
	const InputConstants input{ buffers.width, buffers.height, sample_count, camera.getNearPlane(), camera.getFarPlane(),
		reblur ? 1u : 0u, 0u, specular_anti_aliasing ? 1u : 0u,
		camera.buildInverseViewProjection(camera.getPosition()), edit };
	commands.setComputeRoot32BitConstants(1, sizeof(input) / sizeof(uint32_t), &input);
	commands.dispatch((buffers.width + 7) / 8, (buffers.height + 7) / 8, 1);
}


ITexture* NrdDenoiser::execute(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	IBuffer& radiance, ITexture& surface, uint32_t sample_count, History history,
	const SoftwareGiLights& previous, const SoftwareGiLights& current, bool specular_anti_aliasing)
{
	if (!impl_->textures || !impl_->textures->confidence)
	{
		return nullptr;
	}
	const bool changed = history == History::kResponsive;
	const float movement = (previous.point_position - current.point_position).length();
	const bool moving_point = changed && previous.point_radius > 0 && current.point_radius > 0 &&
		movement > 0 && movement <= 0.25f * current.point_radius && previous.point_gain == current.point_gain &&
		previous.point_radius == current.point_radius;
	const bool moving_sun = changed && previous.sun_direction != current.sun_direction;
	const bool point_changed = movement > 0.f || previous.point_radius != current.point_radius ||
		previous.point_gain != current.point_gain || previous.point_shadows != current.point_shadows;
	const bool responsive = impl_->tuning.responsive && (moving_point || moving_sun);
	if (changed && point_changed && !moving_point)
	{
		// Keep both influence volumes when disabling a light selects a different active light.
		const float gain = std::max(previous.point_gain.length(), current.point_gain.length());
		const float radius = std::max(previous.point_radius, current.point_radius);
		const float delta = (previous.point_gain - current.point_gain).length() / std::max(gain, 1e-5f) +
			(movement + std::abs(previous.point_radius - current.point_radius)) / std::max(radius, 1e-5f);
		const float strength = previous.point_shadows != current.point_shadows ? 1.0f : std::min(1.0f, 3.0f * delta);
		impl_->edit = { previous.point_position, previous.point_radius, current.point_position, current.point_radius, strength };
		impl_->edit_frames = strength >= 0.9f ? 4u : 1u;
	}
	else if (history == History::kReset || moving_point || impl_->edit_frames == 0)
	{
		impl_->edit = {};
		impl_->edit_frames = 0;
	}
	if (impl_->responsive_history != responsive)
	{
		if (!impl_->configurePixelHistory(responsive))
		{
			return nullptr;
		}
		impl_->responsive_history = responsive;
	}
	const bool specular = impl_->input == EInput::kSoftwareSpecular;
	PROFILE_GPU(commands, specular ? "NRD REBLUR Specular" : (impl_->reblur ? "NRD REBLUR Diffuse" : "NRD RELAX Diffuse"));
	impl_->prepareInputs(commands, camera, { receivers.depth, receivers.normal, receivers.material, receivers.motion },
		DescriptorResource::bufferSRV(&radiance), &surface, sample_count, specular ? receivers.specular_response : nullptr,
		specular && specular_anti_aliasing);
	auto* result = impl_->denoise(commands, camera, history != History::kReset);
	if (impl_->edit_frames > 0)
	{
		--impl_->edit_frames;
	}
	return result;
}


ITexture* NrdDenoiser::execute(ICommandList& commands, const scene::Camera& camera, const NrdGuides& guides,
	const ITexture& radiance, bool use_history)
{
	if (!impl_->textures || impl_->textures->confidence)
	{
		return nullptr;
	}
	PROFILE_GPU(commands, impl_->reblur ? "NRD REBLUR Diffuse" : "NRD RELAX Diffuse");
	impl_->prepareInputs(commands, camera, guides, DescriptorResource::textureSRV(&radiance), nullptr, 1);
	return impl_->denoise(commands, camera, use_history);
}


const ITexture* NrdDenoiser::noisyInput() const
{
	return impl_->textures ? impl_->textures->noisy.get() : nullptr;
}


ITexture* NrdDenoiser::Impl::denoise(ICommandList& commands, const scene::Camera& camera, bool use_history)
{
	const bool continue_history = use_history && history_valid;
	auto projection = camera.getProjectionMatrix();
	nrd::CommonSettings settings{};
	settings.isHistoryConfidenceAvailable = continue_history && edit.strength > 0.0f;
	settings.accumulationMode = continue_history ? nrd::AccumulationMode::CONTINUE : nrd::AccumulationMode::CLEAR_AND_RESTART;
	settings.frameIndex = continue_history ? previous.frameIndex + 1 : 0;
	settings.denoisingRange = camera.getFarPlane();
	settings.resourceSize[0] = settings.rectSize[0] = static_cast<uint16_t>(textures->width);
	settings.resourceSize[1] = settings.rectSize[1] = static_cast<uint16_t>(textures->height);
	const math::Vector2 uv_jitter{ projection.m02 * 0.5f, -projection.m12 * 0.5f };
	// A fixed trace buffer can exceed the G-buffer size. Keep NRD's pixel jitter inside its supported range.
	settings.cameraJitter[0] = std::clamp(uv_jitter.x * textures->width, -0.5f, 0.5f);
	settings.cameraJitter[1] = std::clamp(uv_jitter.y * textures->height, -0.5f, 0.5f);
	projection.m02 = 0.0f;
	projection.m12 = 0.0f;
	copyMatrix(projection, settings.viewToClipMatrix);
	copyMatrix(camera.getViewMatrix(), settings.worldToViewMatrix);
	const nrd::CommonSettings& reprojection = continue_history ? previous : settings;
	std::ranges::copy(reprojection.viewToClipMatrix, settings.viewToClipMatrixPrev);
	std::ranges::copy(reprojection.worldToViewMatrix, settings.worldToViewMatrixPrev);
	std::ranges::copy(reprojection.resourceSize, settings.resourceSizePrev);
	std::ranges::copy(reprojection.rectSize, settings.rectSizePrev);
	std::ranges::copy(reprojection.cameraJitter, settings.cameraJitterPrev);
	// G-buffer motion is previous UV minus current UV, including both projections' jitter.
	if (continue_history)
	{
		settings.motionVectorBias[0] = uv_jitter.x - previous_uv_jitter.x;
		settings.motionVectorBias[1] = uv_jitter.y - previous_uv_jitter.y;
	}

	history_valid = !commands.hasDescriptorBindingFailure() && recordDispatches(commands, settings);
	previous = settings;
	previous_uv_jitter = uv_jitter;
	return history_valid ? textures->filtered.get() : nullptr;
}

#else

struct NrdDenoiser::Impl {};

std::unique_ptr<NrdDenoiser> NrdDenoiser::createForPixelGi(IRenderDevice&, ESoftwareGiDenoiser) { return nullptr; }
std::unique_ptr<NrdDenoiser> NrdDenoiser::createForXeGtao(IRenderDevice&) { return nullptr; }
std::unique_ptr<NrdDenoiser> NrdDenoiser::createForSky(IRenderDevice&) { return nullptr; }
std::unique_ptr<NrdDenoiser> NrdDenoiser::createForSoftwareSpecular(IRenderDevice&) { return nullptr; }
void NrdDenoiser::releaseTextures(uint64_t) {}
const ITexture* NrdDenoiser::noisyInput() const { return nullptr; }
bool NrdDenoiser::configure(const NrdTuning&) { return false; }
bool NrdDenoiser::resize(uint32_t, uint32_t, float, uint64_t) { return false; }
ITexture* NrdDenoiser::execute(ICommandList&, const scene::Camera&, const SoftwareGiReceivers&,
	IBuffer&, ITexture&, uint32_t, History, const SoftwareGiLights&, const SoftwareGiLights&, bool) { return nullptr; }
ITexture* NrdDenoiser::execute(ICommandList&, const scene::Camera&, const NrdGuides&,
	const ITexture&, bool) { return nullptr; }

#endif


NrdDenoiser::NrdDenoiser(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
NrdDenoiser::~NrdDenoiser() = default;

}  // namespace render
