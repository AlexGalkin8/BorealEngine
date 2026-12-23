#include "shared/culling.hlsli"
#include "geometry/culling/frustum_culling.hlsli"

StructuredBuffer<CullingAABB> gCandidateBounds : register(t0);
RWStructuredBuffer<uint> gVisibleIndices : register(u0);
RWBuffer<uint> gVisibleCount : register(u1);

ConstantBuffer<GpuCullingConstants> gCull : register(b0);

[numthreads(kMeshCullingGroupSize, 1, 1)]
void computeShader(uint3 thread_id : SV_DispatchThreadID)
{
    const uint candidate_index = thread_id.x;
    bool visible = false;
    if (candidate_index < gCull.candidate_count)
    {
        visible = isVisible(gCandidateBounds[candidate_index], gCull.frustum);
    }

    const uint wave_count = WaveActiveCountBits(visible); // сколько активных потоков в текущем wave передали true
    if (wave_count == 0)
    {
        return; // Если в данном вейве во всех тредах не было видимых инстансов
    }

    // Cколько видимых объектов перед текущим потоком. Поэтому для видимого объекта это его индекс внутри уплотнённого списка wave, начиная с нуля.
    const uint local_index = WavePrefixCountBits(visible);
    uint wave_offset = 0;
    //  один раз инкрементим счётчик видимых инстансов. Счётчик находится в первом элементе gVisibleCount
    if (WaveIsFirstLane())
    {
        InterlockedAdd(gVisibleCount[0], wave_count, wave_offset);
    }
    wave_offset = WaveReadLaneFirst(wave_offset); // получаем глобальный индекс в массиве gVisibleCount

    if (visible)
    {
        gVisibleIndices[wave_offset + local_index] = candidate_index;
    }
}
