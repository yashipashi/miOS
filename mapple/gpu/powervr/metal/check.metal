#include <metal_stdlib>
using namespace metal;

vertex float4 vmain(uint v [[vertex_id]]) {
    const float2 vertices[] = {float2(-1, -1), float2(3, -1), float2(-1, 3)};
    return float4(vertices[v], 0, 1);
}

fragment float4 fmain(float4 p [[position]]) {
    uint x = uint(p.x), y = uint(p.y);
    return float4((x & 8u) != 0, (y & 4u) != 0, ((x ^ y) & 1u) != 0, 1);
}

kernel void words(device uint *values [[buffer(0)]], uint index [[thread_position_in_grid]]) {
    values[index] = values[index] * 3u + 7u;
}

kernel void fill_bgra(texture2d<float, access::write> output [[texture(0)]], uint2 p [[thread_position_in_grid]]) {
    output.write(float4((p.x & 8u) != 0, (p.y & 4u) != 0, ((p.x ^ p.y) & 1u) != 0, 1), p);
}

// A read-only mapped input and a separate writable result.
kernel void read_words(const device uint *input [[buffer(0)]], device uint *output [[buffer(1)]],
                       uint index [[thread_position_in_grid]]) {
    output[index] = input[index] * 5u + 11u;
}

struct ResourceIDs {
    texture2d<float> source [[id(0)]];
    sampler filtering [[id(1)]];
};
kernel void resource_ids(constant ResourceIDs &resources [[buffer(0)]],
                         device uint4 *output [[buffer(1)]], uint2 p [[thread_position_in_grid]]) {
    output[p.y * 64 + p.x] = uint4(round(resources.source.sample(resources.filtering,
        (float2(p) + 0.5f) / float2(64, 32)) * 255.0f));
}
