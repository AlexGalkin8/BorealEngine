#ifndef BOREAL_COLOR_HLSLI
#define BOREAL_COLOR_HLSLI

static const float3 kLinearRec709LuminanceWeights = float3(0.2126, 0.7152, 0.0722);

static const float kSrgbLinearThreshold = 0.0031308;
static const float kSrgbLinearScale = 12.92;
static const float kSrgbPowerScale = 1.055;
static const float kSrgbPowerOffset = 0.055;
static const float kSrgbExponent = 1.0 / 2.4;

float3 encodeSrgb(float3 linear_color)
{
    return lerp(kSrgbLinearScale * linear_color, kSrgbPowerScale * pow(linear_color, kSrgbExponent) - kSrgbPowerOffset,
        step(kSrgbLinearThreshold, linear_color));
}

#endif // BOREAL_COLOR_HLSLI
