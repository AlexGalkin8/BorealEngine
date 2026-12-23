#include "postprocess/exposure/exposure_common.hlsli"

Texture2D<float> gHistogram : register(t0);
Texture2D<float4> gPreviousExposure : register(t1);
RWTexture2D<float4> gExposure : register(u0);

cbuffer ExposureResolveConstants : register(b0)
{
    float gDeltaSeconds;
    float gBrightenRate;
    float gDarkenRate;
    uint gHasPreviousExposure;
}

groupshared uint gBins[kExposureBins];

[numthreads(kExposureBins, 1, 1)]
void computeShader(uint lane : SV_GroupIndex)
{
    uint bin_count = 0;
    for (uint group = 0; group < kExposureGroups; ++group)
        bin_count += uint(gHistogram.Load(int3(lane, group, 0)));

    gBins[lane] = bin_count;
    GroupMemoryBarrierWithGroupSync();

    if (lane != 0)
        return;

    uint total = 0;
    for (uint bin = 0; bin < kExposureBins; ++bin)
        total += gBins[bin];

    float4 previous_exposure = 0.0;
    [branch]
    if (gHasPreviousExposure != 0)
        previous_exposure = gPreviousExposure.Load(int3(0, 0, 0));

    if (total == 0)
    {
        gExposure[uint2(0, 0)] = float4(previous_exposure.x, 0.0, 0.0, previous_exposure.w);
        return;
    }

    // Weight each bin by its overlap with the retained percentile range.
    const float lower_rank = float(total) * 0.10;
    const float upper_rank = float(total) * 0.90;
    uint cumulative_count = 0;
    float weighted_log_luminance = 0.0;
    for (uint bin = 0; bin < kExposureBins; ++bin)
    {
        const float begin_rank = float(cumulative_count);
        cumulative_count += gBins[bin];
        const float count = max(0.0, min(float(cumulative_count), upper_rank) - max(begin_rank, lower_rank));
        const float log_luminance = kMinLogLuminance + (float(bin) + 0.5) * kLogLuminanceRange / kExposureBins;
        weighted_log_luminance += count * log_luminance;
    }

    const float retained_count = upper_rank - lower_rank;
    const float mean_log_luminance = weighted_log_luminance / max(retained_count, 1e-6);
    const float target_ev = clamp(log2(0.18) - mean_log_luminance, -8.0, 8.0);

    float current_ev = target_ev;
    if (previous_exposure.w > 0.0)
    {
        const float rate = target_ev > previous_exposure.x ? gBrightenRate : gDarkenRate;
        const float weight = 1.0 - exp(-rate * gDeltaSeconds);
        current_ev = lerp(previous_exposure.x, target_ev, weight);
    }

    // Store current EV, target EV, mean log luminance and history validity.
    gExposure[uint2(0, 0)] = float4(current_ev, target_ev, mean_log_luminance, 1.0);
}
