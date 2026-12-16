// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/edit_layers.hpp"
#include "mmep/world/world_session.hpp"

#include <algorithm>
#include <set>
#include <utility>

namespace mmep::world {

void EditLayerStack::set_active_layer(std::uint64_t id) noexcept {
    if (id == 0 || find_layer(id) != nullptr) {
        active_layer_id_ = id;
    }
}

EditLayer* EditLayerStack::active_layer() noexcept {
    if (active_layer_id_ == 0) {
        return nullptr;
    }
    return find_layer(active_layer_id_);
}

const EditLayer* EditLayerStack::active_layer() const noexcept {
    if (active_layer_id_ == 0) {
        return nullptr;
    }
    return find_layer(active_layer_id_);
}

EditLayer* EditLayerStack::find_layer(std::uint64_t id) noexcept {
    for (auto& layer : layers_) {
        if (layer.id == id) {
            return &layer;
        }
    }
    return nullptr;
}

const EditLayer* EditLayerStack::find_layer(std::uint64_t id) const noexcept {
    for (const auto& layer : layers_) {
        if (layer.id == id) {
            return &layer;
        }
    }
    return nullptr;
}

std::uint64_t EditLayerStack::create_layer(std::string name) {
    EditLayer layer{};
    layer.id = next_id_++;
    layer.name = name.empty() ? ("Layer " + std::to_string(layer.id)) : std::move(name);
    layer.visible = true;
    layer.locked = false;
    layers_.push_back(std::move(layer));
    active_layer_id_ = layers_.back().id;
    return active_layer_id_;
}

bool EditLayerStack::can_edit_pos(BlockPos pos, std::string* reason) const {
    const EditLayer* active = active_layer();
    if (active == nullptr) {
        return true; // Base world has no layer restriction
    }
    if (active->locked) {
        if (reason != nullptr) {
            *reason = "Active layer '" + active->name + "' is locked";
        }
        return false;
    }
    if (!active->visible) {
        if (reason != nullptr) {
            *reason = "Active layer '" + active->name + "' is hidden";
        }
        return false;
    }
    if (!active->allows_pos(pos)) {
        if (reason != nullptr) {
            *reason = "Block is outside active layer clip mask";
        }
        return false;
    }
    return true;
}

void EditLayerStack::record_active_edit(
    BlockPos pos,
    RuntimeStateId before_state,
    RuntimeStateId after_state) {
    EditLayer* active = active_layer();
    if (active == nullptr || before_state == after_state) {
        return;
    }
    if (auto it = active->deltas.find(pos); it != active->deltas.end()) {
        it->second.layer_state = after_state;
        if (it->second.layer_state == it->second.base_state) {
            active->deltas.erase(it);
        }
    } else {
        active->deltas.emplace(pos, BlockLayerDelta{before_state, after_state});
    }
}

RuntimeStateId EditLayerStack::compute_effective_state(
    BlockPos pos,
    RuntimeStateId original_base) const noexcept {
    RuntimeStateId result = original_base;
    for (const auto& layer : layers_) {
        if (!layer.visible) {
            continue;
        }
        if (auto it = layer.deltas.find(pos); it != layer.deltas.end()) {
            result = it->second.layer_state;
        }
    }
    return result;
}

io::Result<std::vector<ChunkPos>> EditLayerStack::set_layer_visible(
    WorldSession& session,
    std::uint64_t id,
    bool visible) {
    EditLayer* target = find_layer(id);
    if (target == nullptr) {
        return io::make_error("Layer not found");
    }
    if (target->visible == visible) {
        return std::vector<ChunkPos>{};
    }
    if (session.is_read_only()) {
        return io::make_error("Cannot toggle layer visibility in read-only world");
    }

    target->visible = visible;
    std::set<ChunkPos> touched_chunks;

    if (!target->deltas.empty()) {
        const bool started_tx = !session.has_active_transaction();
        if (started_tx) {
            session.begin_transaction(
                (visible ? "Show Layer: " : "Hide Layer: ") + target->name);
        }

        for (const auto& [pos, delta] : target->deltas) {
            // Find the earliest recorded base_state for pos across the stack
            RuntimeStateId base = delta.base_state;
            for (const auto& layer : layers_) {
                if (auto it = layer.deltas.find(pos); it != layer.deltas.end()) {
                    base = it->second.base_state;
                    break;
                }
            }
            const RuntimeStateId desired = compute_effective_state(pos, base);
            auto set_res = session.set_block(pos, desired);
            if (!set_res) {
                target->visible = !visible;
                if (started_tx) {
                    session.rollback_transaction();
                }
                return set_res.error();
            }
            if (set_res.value()) {
                touched_chunks.insert(ChunkPos{block_to_chunk(pos.x), block_to_chunk(pos.z)});
            }
        }

        if (started_tx) {
            session.commit_transaction();
        }
    }

    return std::vector<ChunkPos>(touched_chunks.begin(), touched_chunks.end());
}

bool EditLayerStack::flatten_layer(std::uint64_t id) {
    auto it = std::find_if(layers_.begin(), layers_.end(), [id](const EditLayer& l) {
        return l.id == id;
    });
    if (it == layers_.end()) {
        return false;
    }

    // If this layer was visible, its layer_state becomes the new base_state for layers above it
    if (it->visible) {
        const auto next_it = std::next(it);
        for (const auto& [pos, delta] : it->deltas) {
            for (auto above = next_it; above != layers_.end(); ++above) {
                if (auto dit = above->deltas.find(pos); dit != above->deltas.end()) {
                    dit->second.base_state = delta.layer_state;
                    break;
                }
            }
        }
    }

    layers_.erase(it);
    if (active_layer_id_ == id) {
        active_layer_id_ = layers_.empty() ? 0 : layers_.back().id;
    }
    return true;
}

io::Result<std::vector<ChunkPos>> EditLayerStack::delete_layer(
    WorldSession& session,
    std::uint64_t id) {
    EditLayer* target = find_layer(id);
    if (target == nullptr) {
        return io::make_error("Layer not found");
    }

    std::vector<ChunkPos> touched;
    if (target->visible && !target->deltas.empty()) {
        auto hide_res = set_layer_visible(session, id, false);
        if (!hide_res) {
            return hide_res.error();
        }
        touched = std::move(hide_res.value());
    }

    layers_.erase(
        std::remove_if(layers_.begin(), layers_.end(), [id](const EditLayer& l) {
            return l.id == id;
        }),
        layers_.end());

    if (active_layer_id_ == id) {
        active_layer_id_ = layers_.empty() ? 0 : layers_.back().id;
    }
    return touched;
}

void EditLayerStack::clear() noexcept {
    layers_.clear();
    active_layer_id_ = 0;
    next_id_ = 1;
}

} // namespace mmep::world
