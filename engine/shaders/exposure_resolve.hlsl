#include "exposure_common.hlsli"

Texture2D<float> gHistogram : register(t0);
RWTexture2D<float> gTargetEv : register(u0);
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
    gTargetEv[uint2(0, 0)] = total > 0 ? clamp(log2(0.18) - mean_log_luminance, -8.0, 8.0) : 0.0;
}
