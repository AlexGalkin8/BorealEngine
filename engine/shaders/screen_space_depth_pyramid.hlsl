#ifdef DEPTH_PYRAMID_COPY
Texture2D<float> gDepth : register(t0);
RWTexture2D<float> gDestination : register(u0);
#else
RWTexture2D<float> gSource : register(u0);
RWTexture2D<float> gDestination : register(u1);
#endif

[numthreads(8, 8, 1)]
void computeShader(uint2 pixel : SV_DispatchThreadID)
{
    uint2 dimensions;
    gDestination.GetDimensions(dimensions.x, dimensions.y);
    if (any(pixel >= dimensions))
    {
        return;
    }
#ifdef DEPTH_PYRAMID_COPY
    gDestination[pixel] = gDepth.Load(int3(pixel, 0));
#else
    uint2 source_size;
    gSource.GetDimensions(source_size.x, source_size.y);
    // Cover the entire normalized footprint, including partial texels for odd mip dimensions.
    const uint2 first = pixel * source_size / dimensions;
    const uint2 end = ((pixel + 1) * source_size + dimensions - 1) / dimensions;
#ifdef DEPTH_PYRAMID_MAX
    float depth = 0.0;
#else
    float depth = 1.0;
#endif
    for (uint y = first.y; y < end.y; ++y)
    {
        for (uint x = first.x; x < end.x; ++x)
        {
#ifdef DEPTH_PYRAMID_MAX
            depth = max(depth, gSource[uint2(x, y)]);
#else
            depth = min(depth, gSource[uint2(x, y)]);
#endif
        }
    }
    gDestination[pixel] = depth;
#endif
}
