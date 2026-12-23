#include "common/color.hlsli"
#include "postprocess/exposure/exposure_common.hlsli"

Texture2D<float4> gColor : register(t0);
RWTexture2D<float> gHistogram : register(u0);
groupshared uint gBins[kExposureBins];

[numthreads(kExposureBins, 1, 1)]
void computeShader(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    gBins[lane] = 0;
    GroupMemoryBarrierWithGroupSync();

    uint width, height;
    gColor.GetDimensions(width, height);
    for (uint index = group.x * kExposureBins + lane; index < width * height; index += kExposureGroups * kExposureBins)
    {
        const float3 color = gColor.Load(int3(index % width, index / width, 0)).rgb;
        if (!all(isfinite(color)))
            continue;

        const float luminance = dot(max(color, 0.0), kLinearRec709LuminanceWeights);
        const float log_luminance = log2(max(luminance, exp2(kMinLogLuminance)));
        const float bin_position = saturate((log_luminance - kMinLogLuminance) / kLogLuminanceRange);
        const uint bin = min(uint(bin_position * kExposureBins), kExposureBins - 1);
        InterlockedAdd(gBins[bin], 1);
    }

    GroupMemoryBarrierWithGroupSync();
    gHistogram[uint2(lane, group.x)] = float(gBins[lane]);
}
