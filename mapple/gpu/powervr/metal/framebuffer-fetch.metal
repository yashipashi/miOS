#include <metal_stdlib>
using namespace metal;
vertex float4 fetch_vertex(uint v [[vertex_id]]) {
    const float2 p[] = {float2(-1,-1),float2(3,-1),float2(-1,3)};
    return float4(p[v],0,1);
}
fragment float4 fetch_increment(float4 previous [[color(0)]]) {
    return previous + float4(1.0f/255.0f,2.0f/255.0f,3.0f/255.0f,0);
}
fragment float4 fetch_reset() { return float4(0,0,0,1); }
fragment int4 fetch_signed(int4 previous [[color(0)]]) { return previous + int4(1,2,3,0); }
