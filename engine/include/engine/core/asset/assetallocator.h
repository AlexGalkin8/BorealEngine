#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#ifndef BOREAL_DEPLOY
#include <engine/core/utility/debugstats.h>
#endif

#ifdef BOREAL_PROFILING
#include <engine/core/utility/profilerinterface.h>
#endif


namespace asset {

enum class EAssetMemoryPool
{
	kMesh,
	kTexture,
};

#ifndef BOREAL_DEPLOY

inline constexpr char kMeshMemoryPool[] = "CPU mesh data";
inline constexpr char kTextureMemoryPool[] = "CPU texture data";

template <class T, EAssetMemoryPool pool>
class AssetAllocator
{
public:
	using value_type = T;

	template <class U>
	struct rebind
	{
		using other = AssetAllocator<U, pool>;
	};

	AssetAllocator() = default;

	template <class U>
	AssetAllocator(const AssetAllocator<U, pool>&) noexcept {}

	T* allocate(size_t count)
	{
		T* data = std::allocator<T>{}.allocate(count);
		getMemoryStat().add(static_cast<int64_t>(count * sizeof(T)));
#ifdef BOREAL_PROFILING
		core::IProfiler* profiler = core::IProfiler::get();
		if (profiler && count != 0)
		{
			profiler->recordMemoryAllocation(pool == EAssetMemoryPool::kMesh ? kMeshMemoryPool : kTextureMemoryPool, data, count * sizeof(T));
		}
#endif
		return data;
	}

	void deallocate(T* data, size_t count) noexcept
	{
		getMemoryStat().add(-static_cast<int64_t>(count * sizeof(T)));
#ifdef BOREAL_PROFILING
		core::IProfiler* profiler = core::IProfiler::get();
		if (profiler && count != 0)
		{
			profiler->recordMemoryFree(data);
		}
#endif
		std::allocator<T>{}.deallocate(data, count);
	}

	template <class U>
	bool operator==(const AssetAllocator<U, pool>&) const noexcept { return true; }

private:
	static core::DebugStat& getMemoryStat()
	{
		static core::DebugStat& stat = core::DebugStats::registerStat(
			"CPU memory for GPU resources", pool == EAssetMemoryPool::kMesh ? kMeshMemoryPool : kTextureMemoryPool, core::EDebugStatType::kMemory);
		return stat;
	}
};

template <class T, EAssetMemoryPool pool>
using AssetVector = std::vector<T, AssetAllocator<T, pool>>;

#else

template <class T, EAssetMemoryPool pool>
using AssetVector = std::vector<T>;

#endif

using TexturePixels = AssetVector<uint8_t, EAssetMemoryPool::kTexture>;

}  // namespace asset
