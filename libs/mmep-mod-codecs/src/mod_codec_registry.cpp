// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/mod_codecs/mod_codec.hpp"

#include <algorithm>

namespace mmep::mod_codecs {

void ModCodecRegistry::clear() {
    codecs_.clear();
}

void ModCodecRegistry::register_codec(std::unique_ptr<IModBlockCodec> codec) {
    if (!codec) {
        return;
    }
    codecs_.push_back(std::move(codec));
    std::stable_sort(
        codecs_.begin(),
        codecs_.end(),
        [](const std::unique_ptr<IModBlockCodec>& a, const std::unique_ptr<IModBlockCodec>& b) {
            return a->priority() > b->priority();
        });
}

void ModCodecRegistry::register_builtin_codecs() {
    clear();
    register_codec(create_little_tiles_codec());
    register_codec(create_chisels_and_bits_codec());
    register_codec(create_yuushya_modelling_codec());
    register_codec(create_create_codec());
    register_codec(create_framed_blocks_codec());
    register_codec(create_domum_ornamentum_codec());
    register_codec(create_parametric_adapter_codec());
    register_codec(create_athena_ctm_codec());
    register_codec(create_connected_textures_codec());
}

const IModBlockCodec* ModCodecRegistry::find_codec(
    std::string_view block_id,
    const world::RawBlockEntity* block_entity,
    const assets::ResolvedBlockAppearance* appearance,
    const assets::ModAdapterRegistry* adapters) const noexcept {
    for (const auto& codec : codecs_) {
        if (codec->handles_block(block_id, block_entity, appearance, adapters)) {
            return codec.get();
        }
    }
    return nullptr;
}

bool ModCodecRegistry::try_emit_block(
    const ModCodecContext& ctx,
    ModQuadEmitter& out) const {
    if (ctx.state == nullptr) {
        return false;
    }
    for (const auto& codec : codecs_) {
        if (codec->handles_block(ctx.state->id, ctx.block_entity, ctx.appearance, ctx.adapters)) {
            if (codec->emit_block(ctx, out)) {
                return true;
            }
        }
    }
    return false;
}

std::optional<bool> ModCodecRegistry::occluder_override(
    std::string_view block_id,
    const assets::ModAdapterRegistry* adapters) const noexcept {
    for (const auto& codec : codecs_) {
        if (auto ov = codec->occluder_override(block_id, adapters)) {
            return ov;
        }
    }
    return std::nullopt;
}

std::vector<std::string_view> ModCodecRegistry::codec_names() const {
    std::vector<std::string_view> out;
    out.reserve(codecs_.size());
    for (const auto& codec : codecs_) {
        out.push_back(codec->name());
    }
    return out;
}

const ModCodecRegistry& default_mod_codec_registry() {
    static const ModCodecRegistry instance = []() {
        ModCodecRegistry reg;
        reg.register_builtin_codecs();
        return reg;
    }();
    return instance;
}

} // namespace mmep::mod_codecs
