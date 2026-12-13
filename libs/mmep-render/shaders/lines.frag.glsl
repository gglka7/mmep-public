// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors
#version 450

layout(location = 0) in vec4 v_color;
layout(location = 0) out vec4 o_color;

void main() {
    o_color = v_color;
}
