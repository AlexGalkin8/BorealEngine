#ifndef BOREAL_TAA_HISTORY_HLSLI
#define BOREAL_TAA_HISTORY_HLSLI

#include "shared/debug_views.hlsli"

// TAA stores rejection codes and accepted history weights in the unused history alpha channel.
static const float kTaaNoHistory = -1.0;
static const float kTaaHistoryOffScreen = -2.0;
static const float kTaaHistoryDepthMismatch = -3.0;
static const float kTaaClampedHistoryOffset = 2.0;

float3 visualizeTaaHistory(float encoded_history, ETaaDebugView debug_view)
{
    const bool history_clamped = encoded_history >= kTaaClampedHistoryOffset;
    if (debug_view == ETaaDebugView::kHistoryWeight)
    {
        const float weight = encoded_history - (history_clamped ? kTaaClampedHistoryOffset : 0.0);
        return saturate(weight).xxx;
    }
    if (encoded_history == kTaaNoHistory)
    {
        return float3(0.4, 0.4, 0.4);
    }
    if (encoded_history == kTaaHistoryOffScreen)
    {
        return float3(0.1, 0.45, 1.0);
    }
    if (encoded_history == kTaaHistoryDepthMismatch)
    {
        return float3(1.0, 0.15, 0.1);
    }
    return history_clamped ? float3(1.0, 0.8, 0.1) : float3(0.15, 0.8, 0.2);
}

#endif // BOREAL_TAA_HISTORY_HLSLI
