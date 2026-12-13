// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

struct PSInput {
    float4 sv_pos : SV_Position;
    float4 color  : TEXCOORD0;
};

float4 main(PSInput input) : SV_Target0 {
    return input.color;
}
