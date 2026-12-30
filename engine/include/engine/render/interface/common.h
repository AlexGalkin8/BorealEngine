#pragma once

#include <engine/core/utility/assert.h>
#include <engine/core/utility/utility.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <atomic>
#include <limits>
#include <mutex>
#include <format>
#include <utility>


namespace render {

enum class ERenderAPI
{
	kD3D12 = 0,
	//kVulkan,
};

enum class ETextureFormat
{
	kUnknown = 0,

	kRG8_Unorm,
	kRGBA8_Unorm,
	kRGBA8_Unorm_Srgb,
	kRGBA8_Snorm,

	kRG16_Float,
	kRGBA16_Float,
	kRGBA16_SNorm,

	kRG32_Float,
	kRGB32_Float,
	kRGBA32_Float,

	D16_Unorm,
	D24_Unorm_S8_Uint,
	D32_Float,
	kR32_Float,

	kBC1_Unorm,
	kBC1_Unorm_Srgb,
	kBC2_Unorm,
	kBC2_Unorm_Srgb,
	kBC3_Unorm,
	kBC3_Unorm_Srgb,
	kBC4_Unorm,
	kBC4_Snorm,
	kBC5_Unorm,
	kBC5_Snorm,
	kBC6H_Uf16,
	kBC6H_Sf16,
	kBC7_Unorm,
	kBC7_Unorm_Srgb,
	kR8_Unorm,
	kR8_Uint,
	kR16_Uint,
	kR16_Float,
	kRGB10A2_Unorm,
	kR32_Uint,
};

enum class EShaderType
{
	kVertex = 0,
	kPixel,
	kDomain,
	kHull,
	kGeometry,

	kCompute,

	kAmplification,
	kMesh
};

enum class EPrimitiveTopology
{
	kPoint = 0,
	kLine,
	kTriangle,
	kPatch
};


enum class ECommandListType
{
	kDirect = 0,
	kCompute,
	kCopy
};


using FenceValue = uint64_t;
inline constexpr FenceValue kInvalidFenceValue = std::numeric_limits<FenceValue>::max();


// A point on one device queue's timeline. Values from different queues
// are unrelated. Zero denotes no work, UINT64_MAX denotes failure.
struct QueueFence
{
	ECommandListType queue = ECommandListType::kDirect;
	FenceValue value = 0;

	bool empty() const { return value == 0; }
	bool valid() const { return value != 0 && value != kInvalidFenceValue; }
};

inline constexpr uint32_t kMaxRenderTargets = 8;

inline constexpr uint32_t kBackBufferCount = 3;
inline constexpr ETextureFormat kBackBufferFormat = ETextureFormat::kRGBA8_Unorm;


constexpr bool isBlockCompressedTextureFormat(ETextureFormat format)
{
	switch (format)
	{
		case ETextureFormat::kBC1_Unorm:
		case ETextureFormat::kBC1_Unorm_Srgb:
		case ETextureFormat::kBC2_Unorm:
		case ETextureFormat::kBC2_Unorm_Srgb:
		case ETextureFormat::kBC3_Unorm:
		case ETextureFormat::kBC3_Unorm_Srgb:
		case ETextureFormat::kBC4_Unorm:
		case ETextureFormat::kBC4_Snorm:
		case ETextureFormat::kBC5_Unorm:
		case ETextureFormat::kBC5_Snorm:
		case ETextureFormat::kBC6H_Uf16:
		case ETextureFormat::kBC6H_Sf16:
		case ETextureFormat::kBC7_Unorm:
		case ETextureFormat::kBC7_Unorm_Srgb:
			return true;
		default:
			return false;
	}
}


inline bool isDepthTextureFormat(ETextureFormat format)
{
	switch (format)
	{
		case ETextureFormat::D16_Unorm:
		case ETextureFormat::D24_Unorm_S8_Uint:
		case ETextureFormat::D32_Float:
			return true;
		default:
			return false;
	}
}


class GpuResourceManager;
enum class EGpuMemoryGroup : uint8_t;

namespace internal {

using ResourceID = uint64_t;
inline constexpr ResourceID kInvalidResourceID = (std::numeric_limits<ResourceID>::max)();


class RenderObject : public utility::NonCopyable
{
public:
	const std::string& getName() const { return name_; }
	ResourceID getID() const { return id_; }

	void setName(const std::string& name)
	{
#ifndef BOREAL_DEPLOY
		// Worker-created resources may be named while the memory inspector takes a snapshot.
		const std::lock_guard lock(name_mutex_);
#endif
		name_ = name;
#ifdef USE_DEBUG_NAMES
		setGpuDebugName();
#endif
	}

protected:
	RenderObject()
		: id_(++next_id_)
	{
#ifdef USE_DEBUG_NAMES
		name_ = "UnnamedRenderObject[id=" + std::to_string(id_) + "]";
#endif
	}

	virtual ~RenderObject() = default;

	// For debug purposes, sets the name of the resource in the GPU API (e.g., D3D12) for easier identification in graphics debuggers.
	virtual void setGpuDebugName() = 0;

private:
#ifndef BOREAL_DEPLOY
	friend class render::GpuResourceManager;
	mutable std::mutex name_mutex_;
#endif
	std::string name_;
	ResourceID id_;
	inline static std::atomic<ResourceID> next_id_{ 0 };
};


class IResource : public RenderObject
{
public:
	uint64_t defaultHeapBytes() const
	{
#ifndef BOREAL_DEPLOY
		return default_heap_bytes_;
#else
		return 0;
#endif
	}

	void markRetired([[maybe_unused]] FenceValue fence)
	{
#ifndef BOREAL_DEPLOY
		retirement_fence_.store(fence);
#endif
	}

protected:
#ifndef BOREAL_DEPLOY
	friend class render::GpuResourceManager;
	EGpuMemoryGroup memory_group_{};
	uint64_t default_heap_bytes_ = 0;
	uint64_t allocation_serial_ = 0;
	std::atomic<FenceValue> retirement_fence_ = 0;
#endif
	IResource() = default;
	virtual ~IResource() = default;
};

#ifdef USE_DEBUG_NAMES

template<typename TObject>
inline void setRenderObjectDebugNameImpl(TObject& obj, std::string_view name)
{
	obj.setName(std::string(name));
}


template<typename TObject, typename... TArgs>
inline void setRenderObjectDebugNameImpl(TObject& obj, std::format_string<TArgs...> fmt, TArgs&&... args)
{
	obj.setName(std::format(fmt, std::forward<TArgs>(args)...));
}

#endif // USE_DEBUG_NAMES

}  // namespace internal

#ifdef USE_DEBUG_NAMES

#define SET_RENDER_OBJECT_DEBUG_NAME(obj, ...) \
	do { ::render::internal::setRenderObjectDebugNameImpl((obj), __VA_ARGS__); } while (0)

#else

#define SET_RENDER_OBJECT_DEBUG_NAME(obj, ...) \
	do { (void)(obj); } while (0)

#endif // USE_DEBUG_NAMES



}  // namespace render
