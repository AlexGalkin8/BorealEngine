#ifndef BOREAL_GPU_MESH_CULLING_HLSLI
#define BOREAL_GPU_MESH_CULLING_HLSLI

struct BatchWork
{
    uint first_instance;
    uint instance_count;
    uint batch_instance_offset;
    uint batch_index;
    uint index_count;
};

static const uint kArgumentWords = 5;
static const uint kGroupSize = 64;

#endif
