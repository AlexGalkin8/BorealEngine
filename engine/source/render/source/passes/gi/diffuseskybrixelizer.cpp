#include "diffuseskybrixelizer.hpp"

#include <engine/render/renderer.h>

#ifdef BOREAL_BRIXELIZER

#include "interface/buffer.h"
#include "interface/commandlist.h"
#include "interface/d3d12/d3d12buffer.hpp"
#include "interface/d3d12/d3d12commandlist.hpp"
#include "interface/d3d12/d3d12common.hpp"
#include "interface/d3d12/d3d12renderdevice.hpp"
#include "interface/d3d12/d3d12texture.hpp"
#include "interface/gpuresourcemanager.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/core/utility/utility.h>

#include <FidelityFX/host/ffx_brixelizer.h>
#include <FidelityFX/host/backends/dx12/ffx_dx12.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <vector>


namespace render {

namespace {

constexpr uint32_t kCascadeCount = 6;
constexpr uint32_t kGroupSize = 8;
constexpr std::array<uint32_t, kCascadeCount> kInitialCascadeUpdates = { 0, 1, 2, 4, 8, 16 };
constexpr uint32_t kContextBufferSize = (sizeof(FfxBrixelizerContextInfo) + 255u) & ~255u;
constexpr uint32_t kViewCount = 8 + 2 * kCascadeCount;
using State = EResourceState;

struct TraceConstants
{
	math::Matrix4x4 inverse_view_projection;
	float trace_distance;
	uint32_t rays_per_pixel;
};

static_assert(sizeof(TraceConstants) == 18 * sizeof(uint32_t));

std::filesystem::path getRuntimePath()
{
	return std::filesystem::path(utility::getExecutableDirectory()) / L"boreal-brixelizer.dll";
}

bool checkFfx(FfxErrorCode result, const char* operation)
{
	if (result == FFX_OK)
	{
		return true;
	}
	LOG_WARNING("Diffuse IBL", "Brixelizer {} failed ({:#x}).", operation, static_cast<uint32_t>(result));
	return false;
}

template<class Proc>
bool bindExport(HMODULE module, Proc& proc, const char* name)
{
	const FARPROC address = GetProcAddress(module, name);
	static_assert(sizeof(proc) == sizeof(address));
	std::memcpy(&proc, &address, sizeof(proc));
	return proc != nullptr;
}

}  // namespace


struct DiffuseSkyBrixelizer::Impl
{
	struct Frame
	{
		IBuffer* info = nullptr;
		FenceValue fence = 0;
	};

	explicit Impl(D3D12RenderDevice& device, IPipelineState& pipeline)
		: device(device)
		, resources(device.getResourceManager())
		, pipeline(pipeline)
	{}

	~Impl()
	{
		clearGeometry();
		for (const Frame& frame : frames)
		{
			releaseBuffer(frame.info);
		}
		for (IBuffer* storage : trees)
		{
			releaseBuffer(storage);
		}
		for (IBuffer* storage : maps)
		{
			releaseBuffer(storage);
		}
		releaseBuffer(bricks);
		releaseBuffer(scratch);
		if (atlas)
		{
			resources.releaseTexture(*atlas);
		}
		if (module)
		{
			FreeLibrary(module);
		}
	}

	void releaseBuffer(IBuffer* buffer)
	{
		if (buffer)
		{
			resources.releaseBuffer(*buffer);
		}
	}

	bool loadRuntime()
	{
		module = LoadLibraryExW(getRuntimePath().c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
		return module &&
			bindExport(module, get_scratch_size, "ffxGetScratchMemorySizeDX12") &&
			bindExport(module, get_interface, "ffxGetInterfaceDX12") &&
			bindExport(module, get_device, "ffxGetDeviceDX12") &&
			bindExport(module, get_resource, "ffxGetResourceDX12") &&
			bindExport(module, get_description, "ffxGetResourceDescriptionDX12") &&
			bindExport(module, get_command_list, "ffxGetCommandListDX12") &&
			bindExport(module, create_context, "ffxBrixelizerContextCreate") &&
			bindExport(module, destroy_context, "ffxBrixelizerContextDestroy") &&
			bindExport(module, get_context_info, "ffxBrixelizerGetContextInfo") &&
			bindExport(module, bake_update, "ffxBrixelizerBakeUpdate") &&
			bindExport(module, update_context, "ffxBrixelizerUpdate") &&
			bindExport(module, register_buffers, "ffxBrixelizerRegisterBuffers") &&
			bindExport(module, create_instances, "ffxBrixelizerCreateInstances");
	}

	IBuffer* allocateBuffer(size_t size, EBufferUsage usage, [[maybe_unused]] const char* name)
	{
		IBuffer* buffer = resources.createBuffer({ size, 0, sizeof(uint32_t), usage });
		if (buffer)
		{
			SET_RENDER_OBJECT_DEBUG_NAME(*buffer, "{}", name);
		}
		return buffer;
	}

	bool createField()
	{
		constexpr EBufferUsage kStorage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
		ITexture::Desc desc{};
		desc.width = desc.height = desc.depth = 512;
		desc.format = ETextureFormat::kR8_Unorm;
		desc.unordered_access = true;
		atlas = resources.createTexture(desc);
		if (!atlas)
		{
			return false;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*atlas, "Brixelizer SDF atlas");
		bricks = allocateBuffer(FFX_BRIXELIZER_BRICK_AABBS_SIZE, kStorage, "Brixelizer brick bounds");
		if (!bricks)
		{
			return false;
		}
		for (uint32_t i = 0; i < kCascadeCount; ++i)
		{
			trees[i] = allocateBuffer(FFX_BRIXELIZER_CASCADE_AABB_TREE_SIZE, kStorage, "Brixelizer cascade tree");
			maps[i] = allocateBuffer(FFX_BRIXELIZER_CASCADE_BRICK_MAP_SIZE, kStorage, "Brixelizer cascade map");
			if (!trees[i] || !maps[i])
			{
				return false;
			}
		}
		for (Frame& frame : frames)
		{
			frame.info = allocateBuffer(kContextBufferSize, EBufferUsage::kConstant, "Brixelizer context info");
			if (!frame.info)
			{
				return false;
			}
		}
		return true;
	}

	void clearGeometry()
	{
		if (last_use != 0)
		{
			device.waitForDirectQueue(last_use);
		}
		if (context)
		{
			destroy_context(context.get());
			context.reset();
		}
		releaseBuffer(positions);
		releaseBuffer(indices);
		positions = nullptr;
		indices = nullptr;
		update_count = 0;
		active_cascades = 0;
		geometry_ready = false;
	}

	FfxResource wrap(ID3D12Resource& native, const wchar_t* name, FfxResourceStates state, uint32_t stride = 0)
	{
		FfxResourceDescription desc = get_description(&native, FFX_RESOURCE_USAGE_READ_ONLY);
		if (stride != 0)
		{
			desc.stride = stride;
		}
		return get_resource(&native, desc, name, state);
	}

	FfxResource wrapBuffer(IBuffer& buffer, const wchar_t* name, FfxResourceStates state)
	{
		return wrap(*static_cast<D3D12Buffer&>(buffer).getResource(), name, state, sizeof(uint32_t));
	}

	bool prepareGeometry(std::span<const StaticMeshDraw> draws, uint64_t revision, const math::Vector3& center)
	{
		if (revision == geometry_revision)
		{
			return geometry_ready;
		}
		PROFILE_CPU("Prepare Brixelizer sky geometry");
		clearGeometry();
		geometry_revision = revision;

		struct Offsets
		{
			uint32_t positions;
			uint32_t indices;
		};
		std::unordered_map<const asset::LoadedMeshData*, Offsets> offsets;
		std::vector<math::Vector3> vertices;
		std::vector<uint32_t> elements;
		std::vector<FfxBrixelizerInstanceDescription> instances;
		for (const StaticMeshDraw& draw : draws)
		{
			if (!draw.mesh.source_geometry || draw.mesh.alpha_mode != asset::EAlphaMode::kOpaque)
			{
				continue;
			}
			const asset::LoadedMeshData& mesh = *draw.mesh.source_geometry;
			const size_t index_count = mesh.indices.size() - mesh.indices.size() % 3;
			if (mesh.vertices.empty() || index_count == 0)
			{
				continue;
			}
			if (instances.size() == FFX_BRIXELIZER_MAX_INSTANCES)
			{
				return false;
			}
			const auto [it, added] = offsets.try_emplace(&mesh, Offsets{
				static_cast<uint32_t>(vertices.size() * sizeof(math::Vector3)),
				static_cast<uint32_t>(elements.size() * sizeof(uint32_t)) });
			if (added)
			{
				if (mesh.vertices.size() > UINT32_MAX / sizeof(math::Vector3) - vertices.size() ||
					index_count > UINT32_MAX / sizeof(uint32_t) - elements.size())
				{
					return false;
				}
				for (const auto& vertex : mesh.vertices)
				{
					vertices.emplace_back(vertex.position[0], vertex.position[1], vertex.position[2]);
				}
				for (const uint32_t index : std::span(mesh.indices).first(index_count))
				{
					if (index >= mesh.vertices.size())
					{
						return false;
					}
					elements.push_back(index);
				}
			}
			FfxBrixelizerInstanceDescription& instance = instances.emplace_back();
			const math::Matrix4x4& world = draw.world;
			const float rows[] = { world.m00, world.m01, world.m02, world.m03, world.m10, world.m11, world.m12, world.m13,
				world.m20, world.m21, world.m22, world.m23 };
			std::memcpy(instance.transform, rows, sizeof(rows));

			const math::Vector3& c = draw.mesh.bounds_center;
			const math::Vector3& e = draw.mesh.bounds_half_extents;
			const math::Vector4 bounds_center = world * math::Vector4(c.x, c.y, c.z, 1.0f);
			const float world_center[] = { bounds_center.x, bounds_center.y, bounds_center.z };
			for (uint32_t axis = 0; axis < 3; ++axis)
			{
				const float* row = rows + 4 * axis;
				const float extent = std::abs(row[0]) * e.x + std::abs(row[1]) * e.y + std::abs(row[2]) * e.z;
				instance.aabb.min[axis] = world_center[axis] - extent;
				instance.aabb.max[axis] = world_center[axis] + extent;
			}
			instance.maxCascade = kCascadeCount - 1;
			instance.indexFormat = FFX_INDEX_TYPE_UINT32;
			instance.indexBufferOffset = it->second.indices;
			instance.triangleCount = static_cast<uint32_t>(index_count / 3);
			instance.vertexBufferOffset = it->second.positions;
			instance.vertexStride = sizeof(math::Vector3);
			instance.vertexCount = static_cast<uint32_t>(mesh.vertices.size());
			instance.vertexFormat = FFX_SURFACE_FORMAT_R32G32B32_FLOAT;
		}
		if (instances.empty() || !createContext(center))
		{
			return false;
		}

		const size_t vertex_bytes = vertices.size() * sizeof(math::Vector3);
		const size_t index_bytes = elements.size() * sizeof(uint32_t);
		positions = allocateBuffer(vertex_bytes, EBufferUsage::kRaw, "Brixelizer positions");
		indices = allocateBuffer(index_bytes, EBufferUsage::kRaw, "Brixelizer indices");
		if (!positions || !indices)
		{
			return false;
		}
		ICommandList& commands = device.acquireCommandList(ECommandListType::kDirect, "Upload Brixelizer sky geometry");
		const bool uploaded = commands.uploadBuffer(*positions, vertices.data(), vertex_bytes) &&
			commands.uploadBuffer(*indices, elements.data(), index_bytes);
		if (uploaded)
		{
			commands.transitionBuffer(*positions, State::kShaderResource, State::kCommon);
			commands.transitionBuffer(*indices, State::kShaderResource, State::kCommon);
		}
		device.submitCommandList(commands);
		used_this_frame = true;
		if (!uploaded)
		{
			return false;
		}

		uint32_t positions_id = 0;
		uint32_t indices_id = 0;
		const FfxBrixelizerBufferDescription buffers[] = {
			{ wrapBuffer(*positions, L"Brixelizer positions", FFX_RESOURCE_STATE_COMPUTE_READ), &positions_id },
			{ wrapBuffer(*indices, L"Brixelizer indices", FFX_RESOURCE_STATE_COMPUTE_READ), &indices_id },
		};
		if (!checkFfx(register_buffers(context.get(), buffers, static_cast<uint32_t>(std::size(buffers))), "register geometry"))
		{
			return false;
		}
		std::vector<FfxBrixelizerInstanceID> ids(instances.size());
		for (size_t i = 0; i < instances.size(); ++i)
		{
			instances[i].vertexBuffer = positions_id;
			instances[i].indexBuffer = indices_id;
			instances[i].outInstanceID = &ids[i];
		}
		geometry_ready = checkFfx(create_instances(context.get(), instances.data(), static_cast<uint32_t>(instances.size())),
			"create instances");
		return geometry_ready;
	}

	bool createContext(const math::Vector3& center)
	{
		FfxBrixelizerContextDescription desc{};
		desc.sdfCenter[0] = center.x;
		desc.sdfCenter[1] = center.y;
		desc.sdfCenter[2] = center.z;
		desc.numCascades = kCascadeCount;
		for (uint32_t i = 0; i < kCascadeCount; ++i)
		{
			desc.cascadeDescs[i].flags = FFX_BRIXELIZER_CASCADE_STATIC;
			desc.cascadeDescs[i].voxelSize = 0.2f * static_cast<float>(1u << i);
		}
		backend_memory.assign(get_scratch_size(FFX_BRIXELIZER_CONTEXT_COUNT), std::byte{});
		if (!checkFfx(get_interface(&desc.backendInterface, get_device(device.getD3D12Device()), backend_memory.data(),
			backend_memory.size(), FFX_BRIXELIZER_CONTEXT_COUNT), "initialize DX12 backend"))
		{
			return false;
		}
		auto pending = std::make_unique<FfxBrixelizerContext>();
		if (!checkFfx(create_context(&desc, pending.get()), "create context"))
		{
			return false;
		}
		context = std::move(pending);
		return true;
	}

	bool updateField(const math::Vector3& center, Frame& frame)
	{
		constexpr FfxResourceStates kUav = FFX_RESOURCE_STATE_UNORDERED_ACCESS;
		FfxBrixelizerUpdateDescription desc{};
		desc.resources.sdfAtlas = wrap(*static_cast<D3D12Texture&>(*atlas).getResource(), L"Brixelizer SDF atlas", kUav);
		desc.resources.brickAABBs = wrapBuffer(*bricks, L"Brixelizer brick bounds", kUav);
		for (uint32_t i = 0; i < kCascadeCount; ++i)
		{
			desc.resources.cascadeResources[i].aabbTree = wrapBuffer(*trees[i], L"Brixelizer cascade tree", kUav);
			desc.resources.cascadeResources[i].brickMap = wrapBuffer(*maps[i], L"Brixelizer cascade map", kUav);
		}
		// Initialize each cascade once before returning to the SDK's variable update rate.
		desc.frameIndex = update_count < kCascadeCount ? kInitialCascadeUpdates[update_count] : 17 + update_count - kCascadeCount;
		desc.sdfCenter[0] = center.x;
		desc.sdfCenter[1] = center.y;
		desc.sdfCenter[2] = center.z;
		desc.maxReferences = 32u << 20;
		desc.triangleSwapSize = 300u << 20;
		desc.maxBricksPerBake = 1u << 14;
		size_t scratch_size = 0;
		desc.outScratchBufferSize = &scratch_size;
		if (!checkFfx(bake_update(context.get(), &desc, update.get()), "prepare SDF update"))
		{
			return false;
		}
		if (!scratch || scratch->getDesc().size < scratch_size)
		{
			if (last_use != 0)
			{
				device.waitForDirectQueue(last_use);
			}
			releaseBuffer(scratch);
			scratch = allocateBuffer(scratch_size, EBufferUsage::kUnorderedAccess, "Brixelizer update scratch");
			if (!scratch)
			{
				return false;
			}
		}

		ICommandList& commands = device.acquireCommandList(ECommandListType::kDirect, "Brixelizer sky SDF update");
		commands.transitionTexture(*atlas, State::kShaderResource, State::kUnorderedAccess);
		commands.transitionBuffer(*scratch, State::kCommon, State::kUnorderedAccess);
		transitionField(commands, State::kCommon, State::kUnorderedAccess);
		const FfxResource workspace = wrapBuffer(*scratch, L"Brixelizer update scratch", kUav);
		const FfxCommandList native = get_command_list(static_cast<D3D12CommandList&>(commands).getD3D12CommandList());
		const bool updated = checkFfx(update_context(context.get(), update.get(), workspace, native), "update SDF");
		transitionField(commands, State::kUnorderedAccess, State::kCommon);
		commands.transitionBuffer(*scratch, State::kUnorderedAccess, State::kCommon);
		commands.transitionTexture(*atlas, State::kUnorderedAccess, State::kShaderResource);
		device.submitCommandList(commands);
		used_this_frame = true;

		FfxBrixelizerContextInfo info{};
		if (!updated || !checkFfx(get_context_info(context.get(), &info), "read cascade data"))
		{
			return false;
		}
		const uint32_t cascade = desc.frameIndex == 0 ? kCascadeCount - 1 : std::countr_zero(desc.frameIndex);
		if (update_count < kCascadeCount)
		{
			active_cascades |= 1u << cascade;
		}
		++update_count;
		for (uint32_t i = 0; i < kCascadeCount; ++i)
		{
			if ((active_cascades & (1u << i)) == 0)
			{
				info.cascades[i].is_enabled = 0;
			}
		}
		frame.info->upload(&info, sizeof(info));
		return true;
	}

	void transitionField(ICommandList& commands, State from, State to)
	{
		commands.transitionBuffer(*bricks, from, to);
		for (uint32_t i = 0; i < kCascadeCount; ++i)
		{
			commands.transitionBuffer(*trees[i], from, to);
			commands.transitionBuffer(*maps[i], from, to);
		}
	}

	D3D12RenderDevice& device;
	GpuResourceManager& resources;
	IPipelineState& pipeline;
	HMODULE module = nullptr;
	decltype(&ffxGetScratchMemorySizeDX12) get_scratch_size = nullptr;
	decltype(&ffxGetInterfaceDX12) get_interface = nullptr;
	decltype(&ffxGetDeviceDX12) get_device = nullptr;
	decltype(&ffxGetResourceDX12) get_resource = nullptr;
	decltype(&ffxGetResourceDescriptionDX12) get_description = nullptr;
	decltype(&ffxGetCommandListDX12) get_command_list = nullptr;
	decltype(&ffxBrixelizerContextCreate) create_context = nullptr;
	decltype(&ffxBrixelizerContextDestroy) destroy_context = nullptr;
	decltype(&ffxBrixelizerGetContextInfo) get_context_info = nullptr;
	decltype(&ffxBrixelizerBakeUpdate) bake_update = nullptr;
	decltype(&ffxBrixelizerUpdate) update_context = nullptr;
	decltype(&ffxBrixelizerRegisterBuffers) register_buffers = nullptr;
	decltype(&ffxBrixelizerCreateInstances) create_instances = nullptr;
	std::vector<std::byte> backend_memory;
	std::unique_ptr<FfxBrixelizerContext> context;
	std::unique_ptr<FfxBrixelizerBakedUpdateDescription> update = std::make_unique<FfxBrixelizerBakedUpdateDescription>();
	std::array<Frame, kBackBufferCount> frames{};
	std::array<IBuffer*, kCascadeCount> trees{};
	std::array<IBuffer*, kCascadeCount> maps{};
	ITexture* atlas = nullptr;
	IBuffer* bricks = nullptr;
	IBuffer* scratch = nullptr;
	IBuffer* positions = nullptr;
	IBuffer* indices = nullptr;
	uint64_t geometry_revision = UINT64_MAX;
	FenceValue last_use = 0;
	uint32_t slot = 0;
	uint32_t update_count = 0;
	uint32_t active_cascades = 0;
	bool geometry_ready = false;
	bool used_this_frame = false;
};


bool DiffuseSkyBrixelizer::isAvailable()
{
	std::error_code error;
	return std::filesystem::is_regular_file(getRuntimePath(), error);
}


std::unique_ptr<DiffuseSkyBrixelizer> DiffuseSkyBrixelizer::create(IRenderDevice& device)
{
	auto* d3d12 = dynamic_cast<D3D12RenderDevice*>(&device);
	if (!d3d12 || !isAvailable())
	{
		return nullptr;
	}
	ComputePipelineDesc desc{};
	desc.shader_state.shader_name = "gi/diffuse_sky_brixelizer";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 6 + 2 * kCascadeCount },
		DescriptorRange{ DescriptorType::kUAV, 0, 1 },
		DescriptorRange{ DescriptorType::kCBV, 1, 1 },
	});
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(TraceConstants) / sizeof(uint32_t));
	IPipelineState* pipeline = device.getPipelineStateManager().createPipelineState(desc);
	if (!pipeline)
	{
		return nullptr;
	}
	auto impl = std::make_unique<Impl>(*d3d12, *pipeline);
	if (!impl->loadRuntime() || !impl->createField())
	{
		return nullptr;
	}
	return std::unique_ptr<DiffuseSkyBrixelizer>(new DiffuseSkyBrixelizer(std::move(impl)));
}


bool DiffuseSkyBrixelizer::execute(std::span<const StaticMeshDraw> draws, uint64_t geometry_version,
	const math::Matrix4x4& inverse_view_projection, const math::Vector3& camera_position, ITexture& depth,
	const ITexture& normal, const ITexture& geometric_normal, const ITexture& radiance, ITexture& output,
	uint32_t rays_per_pixel, float trace_distance)
{
	Impl& impl = *impl_;
	Impl::Frame& frame = impl.frames[impl.slot];
	if (frame.fence != 0 && !impl.device.isDirectQueueComplete(frame.fence))
	{
		impl.device.waitForDirectQueue(frame.fence);
	}
	if (!impl.prepareGeometry(draws, geometry_version, camera_position) || !impl.updateField(camera_position, frame))
	{
		return false;
	}

	std::array<DescriptorResource, kViewCount> descriptors = {
		DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&normal),
		DescriptorResource::textureSRV(&geometric_normal), DescriptorResource::textureSRV(&radiance),
		DescriptorResource::textureSRV(impl.atlas), DescriptorResource::bufferSRV(impl.bricks),
	};
	for (uint32_t i = 0; i < kCascadeCount; ++i)
	{
		descriptors[6 + i] = DescriptorResource::bufferSRV(impl.trees[i]);
		descriptors[6 + kCascadeCount + i] = DescriptorResource::bufferSRV(impl.maps[i]);
	}
	descriptors[kViewCount - 2] = DescriptorResource::textureUAV(output);
	descriptors[kViewCount - 1] = DescriptorResource::bufferCBV(frame.info);

	ICommandList& commands = impl.device.acquireCommandList(ECommandListType::kDirect, "Diffuse IBL sky Brixelizer");
	commands.setPipelineState(impl.pipeline);
	commands.setDescriptorSet(0, descriptors);
	const bool valid = !commands.hasDescriptorBindingFailure();
	if (valid)
	{
		commands.transitionTexture(depth, State::kDepthWrite, State::kShaderResource);
		commands.transitionTexture(output, State::kShaderResource, State::kUnorderedAccess);
		impl.transitionField(commands, State::kCommon, State::kShaderResource);
		const TraceConstants constants{ inverse_view_projection, trace_distance, rays_per_pixel };
		commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
		commands.dispatch((depth.getWidth() + kGroupSize - 1) / kGroupSize, (depth.getHeight() + kGroupSize - 1) / kGroupSize, 1);
		impl.transitionField(commands, State::kShaderResource, State::kCommon);
		commands.transitionTexture(output, State::kUnorderedAccess, State::kShaderResource);
		commands.transitionTexture(depth, State::kShaderResource, State::kDepthWrite);
	}
	impl.device.submitCommandList(commands);
	return valid;
}


void DiffuseSkyBrixelizer::recordSubmission(FenceValue fence)
{
	Impl& impl = *impl_;
	if (impl.used_this_frame && fence != 0)
	{
		impl.last_use = fence;
		impl.frames[impl.slot].fence = fence;
		impl.slot = (impl.slot + 1) % kBackBufferCount;
		impl.used_this_frame = false;
	}
}

#else

namespace render {

struct DiffuseSkyBrixelizer::Impl {};

bool DiffuseSkyBrixelizer::isAvailable()
{
	return false;
}

std::unique_ptr<DiffuseSkyBrixelizer> DiffuseSkyBrixelizer::create(IRenderDevice&)
{
	return nullptr;
}

bool DiffuseSkyBrixelizer::execute(std::span<const StaticMeshDraw>, uint64_t, const math::Matrix4x4&, const math::Vector3&,
	ITexture&, const ITexture&, const ITexture&, const ITexture&, ITexture&, uint32_t, float)
{
	return false;
}

void DiffuseSkyBrixelizer::recordSubmission(FenceValue) {}

#endif


DiffuseSkyBrixelizer::DiffuseSkyBrixelizer(std::unique_ptr<Impl> impl)
	: impl_(std::move(impl))
{}

DiffuseSkyBrixelizer::~DiffuseSkyBrixelizer() = default;

bool isBrixelizerSkyVisibilityAvailable()
{
	return DiffuseSkyBrixelizer::isAvailable();
}

}  // namespace render
