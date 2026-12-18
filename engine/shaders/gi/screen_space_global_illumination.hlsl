#include "fullscreen_triangle.hlsli"
#include "hemisphere_sampling.hlsli"
#include "normal_encoding.hlsli"
#include "screen_space_noise.hlsli"
#include "screen_space_trace.hlsli"
#include "fidelityfx_sssr_trace.hlsli"
#include "gi/ssgi_material.hlsli"

Texture2D<float> gDepth : register(t0);
Texture2D<float4> gWorldNormal : register(t1);
Texture2D<float4> gSsgiSourceLighting : register(t2);
Texture2D<float4> gBaseColor : register(t3);
Texture2D<float2> gMaterial : register(t4);
Texture2D<float2> gGeometricNormal : register(t5);
Texture2D<float4> gEmissive : register(t6);
Texture2D<float4> gSpecular : register(t7);
Texture2D<float> gDepthPyramid : register(t8);
#ifdef SSGI_RSM_SOURCE
Texture2D<float4> gRsmSourceLighting : register(t9);
#endif

cbuffer GlobalIlluminationConstants : register(b0)
{
    float4x4 gInverseViewProjection;
    float4x4 gViewProjection;
    float gNearPlane;
    float gFarPlane;
    uint gNoisePattern;
    uint gRayCount;
    float gMaxTraceDistance;
    uint gSequenceFrame;
    uint gPyramidMips;
}

static const float kStepLength = 0.10;
static const uint kRefinementSteps = 5;
static const float kHitThickness = 0.03;
static const float kOriginBias = 0.01;
static const float kGoldenAngleFraction = 0.38196601125;
static const float kElevationSequenceStep = 0.75487766625;
static const float kConfidenceEdgeFade = 0.05;

bool traceSsgiRay(float3 ray_origin, float3 ray_direction, int2 receiver_pixel, ScreenSpaceTraceView trace_view,
    uint probe_count, bool origin_in_front, out int3 hit_coordinates, out float confidence)
{
    hit_coordinates = 0;
    confidence = 0.0;
    if (gPyramidMips != 0)
    {
        ScreenSpaceHit hit;
        if (origin_in_front && traceFidelityFxSssr(gDepthPyramid, trace_view, gPyramidMips,
            ray_origin, ray_direction, gMaxTraceDistance, hit) && hit.depth_delta <= kHitThickness)
        {
            const int2 hit_pixel = int2(hit.uv * trace_view.dimensions);
            const int3 coordinates = int3(hit_pixel, 0);
            if (any(hit_pixel != receiver_pixel) &&
                dot(decodeOctahedralNormal(gGeometricNormal.Load(coordinates)), ray_direction) < 0.0)
            {
#ifdef SSGI_RSM_SOURCE
                const float2 edge_distance = min(hit.uv, 1.0 - hit.uv);
                confidence = smoothstep(0.0, kConfidenceEdgeFade, min(edge_distance.x, edge_distance.y));
#endif
                hit_coordinates = coordinates;
                return true;
            }
        }
        return false;
    }
    float previous_distance = 0.0;
    bool previous_in_front = origin_in_front;
    // Ищем переход от свободного пространства за видимую поверхность.
    for (uint step = 1; step <= probe_count; ++step)
    {
        const float distance = min(float(step) * kStepLength, gMaxTraceDistance);
        ScreenSpaceProbe probe;
        const bool valid = sampleScreenSpaceDepth(gDepth, trace_view, ray_origin + ray_direction * distance, probe) && probe.has_surface;
        if (valid && previous_in_front && probe.depth_delta >= 0.0)
        {
            // Уточняем интервал смены знака перед чтением освещения с поверхности.
            ScreenSpaceHit hit;
            if (refineScreenSpaceHit(gDepth, trace_view, ray_origin, ray_direction,
                previous_distance, distance, probe, kRefinementSteps, kHitThickness, hit))
            {
                const int2 hit_pixel = int2(hit.uv * trace_view.dimensions);
                const int3 coordinates = int3(hit_pixel, 0);
                // Читаем свет с видимой стороны попадания и пропускаем сам пиксель-приёмник.
                if (any(hit_pixel != receiver_pixel) &&
                    dot(decodeOctahedralNormal(gGeometricNormal.Load(coordinates)), ray_direction) < 0.0)
                {
#ifdef SSGI_RSM_SOURCE
                    // Fade valid hits near the viewport boundary before they can disappear.
                    const float2 edge_distance = min(hit.uv, 1.0 - hit.uv);
                    confidence = smoothstep(0.0, kConfidenceEdgeFade, min(edge_distance.x, edge_distance.y));
#endif
                    hit_coordinates = coordinates;
                    return true;
                }
            }
        }

        // После фона или выхода за кадр начинаем поиск пары проб заново.
        previous_in_front = valid && probe.depth_delta < 0.0;
        previous_distance = distance;
    }

    return false;
}

float3 getSsgiDiffuseReflectance(int3 pixel)
{
    // В альфе emissive хранится материальный AO. Отрицательное значение обозначает Unlit.
    const float occlusion = gEmissive.Load(pixel).a;
    if (occlusion <= 0.0)
    {
        return 0.0;
    }

    return calculateSsgiDiffuseReflectance(gBaseColor.Load(pixel).rgb, gMaterial.Load(pixel).g, gSpecular.Load(pixel), occlusion);
}

float3 sampleSsgiDirection(uint ray_index, float inverse_ray_count, float rotation, float elevation_offset,
    float3 tangent, float3 bitangent, float3 world_normal)
{
    // Равные интервалы u покрывают равные площади диска. Золотой угол разносит лучи по азимуту.
    const float u = (float(ray_index) + elevation_offset) * inverse_ray_count;
    const float radius = sqrt(u);
    const float angle = 2.0 * kPi * frac(float(ray_index) * kGoldenAngleFraction + rotation);
    float sine, cosine;
    sincos(angle, sine, cosine);

    // Поднимаем точку диска на единичную полусферу и переводим направление в мировые координаты.
    return tangent * (radius * cosine) + bitangent * (radius * sine) + world_normal * sqrt(1.0 - u);
}

struct TraceOutput
{
    float4 lighting : SV_Target0;
#ifdef SSGI_RSM_SOURCE
    float4 rsm_lighting : SV_Target1;
#endif
};

TraceOutput pixelShader(float4 position : SV_POSITION)
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float depth = gDepth.Load(pixel);
    if (depth >= 1.0)
    {
        return (TraceOutput)0;
    }

    const float3 normal = gWorldNormal.Load(pixel).xyz;
    const float3 diffuse_reflectance = getSsgiDiffuseReflectance(pixel);
    if (dot(normal, normal) <= 0.0 || all(diffuse_reflectance <= 0.0))
    {
        return (TraceOutput)0;
    }

    uint width, height;
    gDepth.GetDimensions(width, height);
    const float2 dimensions = float2(width, height);
    const float3 world_position = reconstructWorldPosition(position.xy, depth, dimensions, gInverseViewProjection);
    const float3 world_normal = normalize(normal);
    const float3 face_normal = decodeOctahedralNormal(gGeometricNormal.Load(pixel));
    // Смещаем начало по геометрической нормали, чтобы первая проба вышла из поверхности.
    const float3 ray_origin = world_position + face_normal * kOriginBias;
    const ScreenSpaceTraceView trace_view = { gViewProjection, dimensions, gNearPlane, gFarPlane };
    // All rays share the origin. It brackets near hits when the first marched probe is already behind a surface.
    ScreenSpaceProbe origin_probe;
    const bool origin_in_front = sampleScreenSpaceDepth(gDepth, trace_view, ray_origin, origin_probe) &&
        origin_probe.has_surface && origin_probe.depth_delta < 0.0;

    float3 tangent, bitangent;
    buildOrthonormalBasis(world_normal, tangent, bitangent);
    // Rotate the pattern each frame so the temporal filter can integrate different directions.
    const float rotation = sampleScreenSpaceNoise(pixel.xy, gNoisePattern) + frac(float(gSequenceFrame) * kGoldenAngleFraction);
    // Shift within the elevation strata too so temporal accumulation fills the gaps between rings.
    const float elevation_offset = frac(0.5 + float(gSequenceFrame) * kElevationSequenceStep);
    const float inverse_ray_count = 1.0 / float(gRayCount);
    // Use complete steps so changing the range does not change the probe spacing.
    const uint probe_count = uint(gMaxTraceDistance * (1.0 / kStepLength));

    float3 incoming_lighting = 0.0;
    float confidence_sum = 0.0;
#ifdef SSGI_RSM_SOURCE
    float3 rsm_incoming_lighting = 0.0;
#endif
    for (uint ray_index = 0; ray_index < gRayCount; ++ray_index)
    {
        const float3 ray_direction = sampleSsgiDirection(ray_index, inverse_ray_count, rotation, elevation_offset, tangent, bitangent, world_normal);
        // Нормаль материала задаёт выборку, геометрическая нормаль отсекает лучи внутрь меша.
        if (dot(ray_direction, face_normal) > 0.0)
        {
            float confidence;
            int3 hit_coordinates;
            if (traceSsgiRay(ray_origin, ray_direction, pixel.xy, trace_view, probe_count, origin_in_front, hit_coordinates, confidence))
            {
                // Read both lighting contributions at the same depth-tested hit.
                incoming_lighting += gSsgiSourceLighting.Load(hit_coordinates).rgb;
                confidence_sum += confidence;
#ifdef SSGI_RSM_SOURCE
                rsm_incoming_lighting += gRsmSourceLighting.Load(hit_coordinates).rgb;
#endif
            }
        }
    }

    // Плотность выборки cos / pi сокращается с таким же множителем в ламбертовском интеграле.
    // Усредняем по всем лучам, чтобы промахи уменьшали вклад. Цвет приёмника применим после фильтра.
    // An alpha of one marks a valid receiver even if all rays miss. The excess encodes screen coverage.
    const float coverage = 1.0 + confidence_sum * inverse_ray_count;
    TraceOutput output;
    output.lighting = float4(incoming_lighting * inverse_ray_count, coverage);
#ifdef SSGI_RSM_SOURCE
    output.rsm_lighting = float4(rsm_incoming_lighting * inverse_ray_count, coverage);
#endif
    return output;
}
