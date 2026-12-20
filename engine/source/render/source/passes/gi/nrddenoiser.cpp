#include "nrddenoiser.hpp"

#if defined(BOREAL_NRD)
#include "softwaregipass.hpp"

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
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#endif


namespace render {

#if defined(BOREAL_NRD)
namespace {

using State = EResourceState;
constexpr nrd::Identifier kDenoiser = 0;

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
	uint32_t gather_divisor;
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

	ITexture* allocate(ETextureFormat format, uint32_t scale, const char* name)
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
		if (ITexture* texture = resources.createTexture(desc))
		{
			SET_RENDER_OBJECT_DEBUG_NAME(*texture, name);
			owned.push_back(texture);
			return texture;
		}
		return nullptr;
	}

	bool allocatePool(const nrd::TextureDesc* descriptions, uint32_t count, std::vector<ITexture*>& pool, const char* label)
	{
		for (uint32_t index = 0; index < count; ++index)
		{
			const auto& desc = descriptions[index];
			const auto name = std::string(label) + std::to_string(index);
			ITexture* texture = allocate(translateFormat(desc.format), desc.downsampleFactor, name.c_str());
			if (!texture)
			{
				return false;
			}
			pool.push_back(texture);
		}
		return true;
	}

	ITexture* resolve(const nrd::ResourceDesc& description) const
	{
		switch (description.type)
		{
			case nrd::ResourceType::IN_DIFF_CONFIDENCE:
			case nrd::ResourceType::IN_SPEC_CONFIDENCE: return confidence;
			case nrd::ResourceType::IN_MV: return motion;
			case nrd::ResourceType::IN_NORMAL_ROUGHNESS: return normal;
			case nrd::ResourceType::IN_VIEWZ: return depth;
			case nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST:
			case nrd::ResourceType::IN_SPEC_RADIANCE_HITDIST: return noisy;
			case nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST:
			case nrd::ResourceType::OUT_SPEC_RADIANCE_HITDIST: return filtered;
			case nrd::ResourceType::PERMANENT_POOL:
				return description.indexInPool < permanent.size() ? permanent[description.indexInPool] : nullptr;
			case nrd::ResourceType::TRANSIENT_POOL:
				return description.indexInPool < transient.size() ? transient[description.indexInPool] : nullptr;
			default: return nullptr;
		}
	}

	~Textures()
	{
		for (ITexture* texture : owned)
		{
			resources.releaseTexture(*texture);
		}
	}

	GpuResourceManager& resources;
	uint32_t width;
	uint32_t height;
	ITexture* confidence = nullptr;
	ITexture* noisy = nullptr;
	ITexture* normal = nullptr;
	ITexture* motion = nullptr;
	ITexture* depth = nullptr;
	ITexture* filtered = nullptr;
	std::vector<ITexture*> owned;
	std::vector<ITexture*> permanent;
	std::vector<ITexture*> transient;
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
		DescriptorResource radiance, ITexture* resolve_surface, uint32_t sample_count, uint32_t gather_divisor,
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
	IPipelineState* prepare_texture_inputs = nullptr;
	std::vector<IPipelineState*> pipelines;
	std::unique_ptr<Textures> textures;
	nrd::CommonSettings previous{};
	math::Vector2 previous_uv_jitter{};
	bool history_valid = false;
	bool responsive_history = false;
	LightEdit edit{};
	uint32_t edit_frames = 0;
};


bool NrdDenoiser::Impl::configurePixelHistory(bool responsive)
{
	// Shorten accumulation during lighting changes without discarding the denoised frame.
	constexpr uint32_t kMovingFrames = 6;
	constexpr uint32_t kFastFrames = 3;
	if (reblur)
	{
		nrd::ReblurSettings settings{};
		if (input == EInput::kSoftwareSpecular)
		{
			// A GGX sample below the geometric surface has no hit distance.
			settings.hitDistanceReconstructionMode = nrd::HitDistanceReconstructionMode::AREA_3X3;
		}
		else if (!responsive)
		{
			// Diffuse paths sampled once per pixel can change sharply when a ray finds a bright surface.
			settings.maxFastAccumulatedFrameNum = 12;
			settings.antilagSettings.luminanceSigmaScale = 4.0f;
		}
		if (responsive)
		{
			settings.maxAccumulatedFrameNum = kMovingFrames;
			settings.maxFastAccumulatedFrameNum = kFastFrames;
			settings.maxStabilizedFrameNum = 2;
			settings.historyFixFrameNum = 2;
		}
		return set_denoiser_settings(*instance, kDenoiser, &settings) == nrd::Result::SUCCESS;
	}

	nrd::RelaxSettings settings{};
	if (responsive)
	{
		settings.diffuseMaxAccumulatedFrameNum = kMovingFrames;
		settings.diffuseMaxFastAccumulatedFrameNum = kFastFrames;
		settings.historyFixFrameNum = 2;
	}
	return set_denoiser_settings(*instance, kDenoiser, &settings) == nrd::Result::SUCCESS;
}


bool NrdDenoiser::Impl::createPipelines()
{
	auto& manager = device.getPipelineStateManager();
	const auto create_input = [&](const wchar_t* define, uint32_t uavs, uint32_t srvs = 5)
	{
		ComputePipelineDesc input{};
		input.shader_state.shader_name = "gi/nrd_denoiser_input";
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
	const bool uses_buffer = input == EInput::kDiffuseLighting || input == EInput::kPixelGi || input == EInput::kSoftwareSpecular;
	const wchar_t* texture_define = L"NRD_RSM_INPUT";
	switch (input)
	{
	case EInput::kDiffuseLighting:
	case EInput::kPixelGi: prepare_inputs = create_input(nullptr, 6); break;
	case EInput::kSoftwareSpecular: prepare_inputs = create_input(L"NRD_SPECULAR_INPUT", 6, 6); break;
	case EInput::kXeGtao: texture_define = L"NRD_XEGTAO_INPUT"; break;
	case EInput::kSky: texture_define = L"NRD_SKY_INPUT"; break;
	}
	if (input != EInput::kSoftwareSpecular)
	{
		prepare_texture_inputs = create_input(texture_define, 4);
	}
	if ((uses_buffer && !prepare_inputs) || (input != EInput::kSoftwareSpecular && !prepare_texture_inputs))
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
	std::vector<ITexture*> outputs;
	for (uint32_t index = 0; index < count; ++index)
	{
		const auto& dispatch = dispatches[index];
		bindings.clear();
		outputs.clear();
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
				if (std::ranges::find(outputs, texture) == outputs.end())
				{
					outputs.push_back(texture);
				}
			}
		}
		UploadAllocation constants{};
		if (dispatch.constantBufferDataSize)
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

		for (ITexture* output : outputs)
		{
			commands.transitionTexture(*output, State::kShaderResource, State::kUnorderedAccess);
		}
		commands.setPipelineState(*pipelines[dispatch.pipelineIndex]);
		commands.setDescriptorSet(0, bindings);
		if (constants.isValid())
		{
			commands.setComputeRootConstantBuffer(1, constants);
		}
		commands.dispatch(dispatch.gridWidth, dispatch.gridHeight, 1);
		for (ITexture* output : outputs)
		{
			// Finish UAV writes before the next dispatch reads or rewrites these textures.
			commands.transitionTexture(*output, State::kUnorderedAccess, State::kShaderResource);
		}
		if (commands.hasDescriptorBindingFailure())
		{
			return false;
		}
	}
	return true;
}


std::unique_ptr<NrdDenoiser> NrdDenoiser::create(IRenderDevice& device, ESoftwareGiDenoiser denoiser)
{
	return create(device, denoiser, EInput::kDiffuseLighting);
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
	if (input == EInput::kPixelGi || input == EInput::kSoftwareSpecular)
	{
		if (!bind(impl->set_denoiser_settings, "SetDenoiserSettings") || !impl->configurePixelHistory(false))
		{
			return nullptr;
		}
	}
	else if (input == EInput::kXeGtao || input == EInput::kSky)
	{
		nrd::RelaxSettings settings{};
		settings.diffusePrepassBlurRadius = 0.0f;
		settings.diffuseMaxAccumulatedFrameNum = 12;
		settings.atrousIterationNum = 3;
		// An unoccluded ray can occasionally sample a much brighter HDR sky texel.
		settings.enableAntiFirefly = input == EInput::kSky;
		if (!bind(impl->set_denoiser_settings, "SetDenoiserSettings") ||
			impl->set_denoiser_settings(*impl->instance, kDenoiser, &settings) != nrd::Result::SUCCESS)
		{
			return nullptr;
		}
	}
	impl->description = get_instance(*impl->instance);
	if (!impl->createPipelines())
	{
		return nullptr;
	}
	return std::unique_ptr<NrdDenoiser>(new NrdDenoiser(std::move(impl)));
}


bool NrdDenoiser::resize(uint32_t width, uint32_t height, uint64_t previous_fence)
{
	if (impl_->textures && impl_->textures->width == width && impl_->textures->height == height)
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
	next->depth = next->allocate(ETextureFormat::kR32_Float, 1, "NrdViewZ");
	next->filtered = next->allocate(ETextureFormat::kRGBA16_Float, 1, specular ? "NrdSpecularOutput" : "NrdDiffuseOutput");
	const auto& desc = *impl_->description;
	if (!next->noisy || !next->normal || !next->motion || !next->depth || !next->filtered ||
		!next->allocatePool(desc.permanentPool, desc.permanentPoolSize, next->permanent, "NrdPermanent") ||
		!next->allocatePool(desc.transientPool, desc.transientPoolSize, next->transient, "NrdTransient"))
	{
		return false;
	}
	if (impl_->textures && previous_fence != 0)
	{
		impl_->device.waitForDirectQueue(previous_fence);
	}
	impl_->textures = std::move(next);
	impl_->history_valid = false;
	return true;
}


void NrdDenoiser::Impl::prepareInputs(ICommandList& commands, const scene::Camera& camera, const NrdGuides& guides,
	DescriptorResource radiance, ITexture* resolve_surface, uint32_t sample_count, uint32_t gather_divisor,
	const ITexture* specular_response, bool specular_anti_aliasing)
{
	const auto& buffers = *textures;
	const std::array all_outputs{ buffers.noisy, buffers.normal, buffers.motion, buffers.depth, resolve_surface, buffers.confidence };
	const auto outputs = std::span(all_outputs).first(resolve_surface ? 6 : 4);
	for (ITexture* output : outputs)
	{
		commands.transitionTexture(*output, State::kShaderResource, State::kUnorderedAccess);
	}
	commands.setPipelineState(resolve_surface ? *prepare_inputs : *prepare_texture_inputs);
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
		reblur ? 1u : 0u, gather_divisor, specular_anti_aliasing ? 1u : 0u,
		camera.buildInverseViewProjection(camera.getPosition()), edit };
	commands.setComputeRoot32BitConstants(1, sizeof(input) / sizeof(uint32_t), &input);
	commands.dispatch((buffers.width + 7) / 8, (buffers.height + 7) / 8, 1);
	for (ITexture* output : outputs)
	{
		commands.transitionTexture(*output, State::kUnorderedAccess, State::kShaderResource);
	}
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
	const bool responsive = changed && previous.point_radius > 0 && current.point_radius > 0 &&
		movement > 0 && movement <= 0.25f * current.point_radius && previous.point_gain == current.point_gain &&
		previous.point_radius == current.point_radius;
	if (changed && !responsive)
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
	else if (history == History::kReset || responsive || impl_->edit_frames == 0)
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
	commands.transitionTexture(receivers.depth, State::kDepthWrite, State::kShaderResource);
	commands.transitionBuffer(radiance, State::kCommon, State::kShaderResource);
	impl_->prepareInputs(commands, camera, { receivers.depth, receivers.normal, receivers.material, receivers.motion },
		DescriptorResource::bufferSRV(&radiance), &surface, sample_count, 0, specular ? receivers.specular_response : nullptr,
		specular && specular_anti_aliasing);
	commands.transitionBuffer(radiance, State::kShaderResource, State::kCommon);
	commands.transitionTexture(receivers.depth, State::kShaderResource, State::kDepthWrite);
	auto* result = impl_->denoise(commands, camera, history != History::kReset);
	if (impl_->edit_frames > 0)
	{
		--impl_->edit_frames;
	}
	return result;
}


ITexture* NrdDenoiser::execute(ICommandList& commands, const scene::Camera& camera, const NrdGuides& guides,
	const ITexture& radiance, uint32_t gather_divisor, bool use_history)
{
	PROFILE_GPU(commands, impl_->reblur ? "NRD REBLUR Diffuse" : "NRD RELAX Diffuse");
	impl_->prepareInputs(commands, camera, guides, DescriptorResource::textureSRV(&radiance), nullptr, 1, gather_divisor);
	return impl_->denoise(commands, camera, use_history);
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
	return history_valid ? textures->filtered : nullptr;
}

#else

struct NrdDenoiser::Impl {};

std::unique_ptr<NrdDenoiser> NrdDenoiser::create(IRenderDevice&, ESoftwareGiDenoiser) { return nullptr; }
std::unique_ptr<NrdDenoiser> NrdDenoiser::createForPixelGi(IRenderDevice&, ESoftwareGiDenoiser) { return nullptr; }
std::unique_ptr<NrdDenoiser> NrdDenoiser::createForXeGtao(IRenderDevice&) { return nullptr; }
std::unique_ptr<NrdDenoiser> NrdDenoiser::createForSky(IRenderDevice&) { return nullptr; }
std::unique_ptr<NrdDenoiser> NrdDenoiser::createForSoftwareSpecular(IRenderDevice&) { return nullptr; }
bool NrdDenoiser::resize(uint32_t, uint32_t, uint64_t) { return false; }
ITexture* NrdDenoiser::execute(ICommandList&, const scene::Camera&, const SoftwareGiReceivers&,
	IBuffer&, ITexture&, uint32_t, History, const SoftwareGiLights&, const SoftwareGiLights&, bool) { return nullptr; }
ITexture* NrdDenoiser::execute(ICommandList&, const scene::Camera&, const NrdGuides&,
	const ITexture&, uint32_t, bool) { return nullptr; }

#endif


NrdDenoiser::NrdDenoiser(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
NrdDenoiser::~NrdDenoiser() = default;

}  // namespace render
