#ifndef BOREAL_INDEXED_GEOMETRY_DRAW_HLSLI
#define BOREAL_INDEXED_GEOMETRY_DRAW_HLSLI

struct IndexedGeometryDraw
{
    uint4 vertex_buffer;
    uint4 index_buffer;
    uint draw_index;
    uint index_count;
    uint instance_count;
    uint first_index;
    int base_vertex;
    uint first_instance;
};

#endif
