// SPDX-License-Identifier: GPL-3.0-or-later
#include <metal_stdlib>
using namespace metal;

kernel void update_words(device uint *words [[buffer(0)]], uint index [[thread_position_in_grid]])
{
    words[index] = (words[index] * 5u) ^ (index + 17u);
}

kernel void two_buffers(device uint *first [[buffer(0)]], device uint *second [[buffer(1)]],
                        uint index [[thread_position_in_grid]])
{
    first[index] += second[index];
}
