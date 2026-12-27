// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include <metal_stdlib>
using namespace metal;

struct PSInput {
    float4 position [[position]];
    float4 v_color;
};

fragment float4 main0(PSInput in [[stage_in]])
{
    return in.v_color;
}
