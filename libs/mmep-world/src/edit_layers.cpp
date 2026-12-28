// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/edit_layers.hpp"
#include "mmep/world/world_session.hpp"

#include <algorithm>
#include <set>
#include <tuple>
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

bool EditLayerStack::rename_layer(std::uint64_t id, std::string new_name) {
    EditLayer* target = find_layer(id);
    if (target == nullptr || new_name.empty()) {
        return false;
    }
    target->name = std::move(new_name);
    return true;
}

std::optional<std::pair<BlockPos, BlockPos>> EditLayerStack::layer_bounds(std::uint64_t id) const noexcept {
    const EditLayer* target = find_layer(id);
    if (target == nullptr || target->empty()) {
        return std::nullopt;
    }
    bool has_any = false;
    BlockPos lo{0, 0, 0};
    BlockPos hi{0, 0, 0};
    for (const auto& [cp, cmap] : target->chunk_deltas) {
        for (const auto& [packed, delta] : cmap) {
            (void)delta;
            const BlockPos p = unpack_layer_local_pos(cp, packed);
            if (!has_any) {
                lo = p;
                hi = p;
                has_any = true;
            } else {
                lo.x = std::min(lo.x, p.x);
                lo.y = std::min(lo.y, p.y);
                lo.z = std::min(lo.z, p.z);
                hi.x = std::max(hi.x, p.x);
                hi.y = std::max(hi.y, p.y);
                hi.z = std::max(hi.z, p.z);
            }
        }
    }
    if (!has_any) {
        return std::nullopt;
    }
    return std::make_pair(lo, hi);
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

    const ChunkPos cp{block_to_chunk(pos.x), block_to_chunk(pos.z)};
    const std::uint32_t key = pack_layer_local_pos(
        block_local_in_section(pos.x), pos.y, block_local_in_section(pos.z));

    auto cit = active->chunk_deltas.find(cp);
    if (cit != active->chunk_deltas.end()) {
        if (auto dit = cit->second.find(key); dit != cit->second.end()) {
            dit->second.layer_state = after_state;
            if (dit->second.layer_state == dit->second.base_state) {
                const RuntimeStateId restored_base = dit->second.base_state;
                cit->second.erase(dit);
                if (active->total_delta_count > 0) {
                    --active->total_delta_count;
                }
                if (cit->second.empty()) {
                    active->chunk_deltas.erase(cit);
                }
                // Propagate base_state to the next layer above if no lower layer holds pos
                std::size_t active_idx = layers_.size();
                for (std::size_t i = 0; i < layers_.size(); ++i) {
                    if (&layers_[i] == active) {
                        active_idx = i;
                        break;
                    }
                }
                if (active_idx < layers_.size()) {
                    bool has_lower = false;
                    for (std::size_t li = 0; li < active_idx; ++li) {
                        if (layers_[li].find_delta(pos) != nullptr) {
                            has_lower = true;
                            break;
                        }
                    }
                    if (!has_lower) {
                        for (std::size_t li = active_idx + 1; li < layers_.size(); ++li) {
                            if (auto* d_up = layers_[li].find_delta_mut(pos); d_up != nullptr) {
                                d_up->base_state = restored_base;
                                break;
                            }
                        }
                    }
                }
            }
            return;
        }
    }

    if (active->total_delta_count >= EditLayer::kDefaultMaxDeltas) {
        active->hit_delta_limit = true;
        return;
    }

    active->chunk_deltas[cp].emplace(key, BlockLayerDelta{before_state, after_state});
    ++active->total_delta_count;
}

RuntimeStateId EditLayerStack::compute_effective_state(
    BlockPos pos,
    RuntimeStateId original_base) const noexcept {
    RuntimeStateId result = original_base;
    for (const auto& layer : layers_) {
        if (!layer.visible) {
            continue;
        }
        if (const auto* d = layer.find_delta(pos); d != nullptr) {
            result = d->layer_state;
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

    if (!target->empty()) {
        const bool started_tx = !session.has_active_transaction();
        if (started_tx) {
            session.begin_transaction(
                (visible ? "Show Layer: " : "Hide Layer: ") + target->name);
        }

        // Chunk-ordered iteration maximizes CPU/LRU locality in WorldSession
        for (const auto& [cp, cmap] : target->chunk_deltas) {
            for (const auto& [packed, delta] : cmap) {
                const BlockPos pos = unpack_layer_local_pos(cp, packed);
                RuntimeStateId base = delta.base_state;
                for (const auto& layer : layers_) {
                    if (const auto* d = layer.find_delta(pos); d != nullptr) {
                        base = d->base_state;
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
                    touched_chunks.insert(cp);
                }
            }
        }

        if (started_tx) {
            session.commit_transaction();
        }
    }

    return std::vector<ChunkPos>(touched_chunks.begin(), touched_chunks.end());
}

io::Result<std::vector<ChunkPos>> EditLayerStack::move_layer(
    WorldSession& session,
    std::uint64_t id,
    int delta) {
    if (delta == 0) {
        return std::vector<ChunkPos>{};
    }
    std::size_t idx = layers_.size();
    for (std::size_t i = 0; i < layers_.size(); ++i) {
        if (layers_[i].id == id) {
            idx = i;
            break;
        }
    }
    if (idx >= layers_.size()) {
        return io::make_error("Layer not found");
    }
    const std::int64_t target_i = static_cast<std::int64_t>(idx) + delta;
    if (target_i < 0 || target_i >= static_cast<std::int64_t>(layers_.size())) {
        return std::vector<ChunkPos>{};
    }
    const auto dst_idx = static_cast<std::size_t>(target_i);

    // Preserve the true world base_state (lowest layer containing pos BEFORE the reorder)
    // for every coordinate touched by either swapped layer.
    const std::size_t lo_idx = std::min(idx, dst_idx);
    std::map<BlockPos, RuntimeStateId> true_bases;
    auto collect_true_base = [&](const EditLayer& layer) {
        for (const auto& [cp, cmap] : layer.chunk_deltas) {
            for (const auto& [packed, d] : cmap) {
                const BlockPos pos = unpack_layer_local_pos(cp, packed);
                if (true_bases.contains(pos)) {
                    continue;
                }
                RuntimeStateId base = d.base_state;
                for (const auto& l : layers_) {
                    if (const auto* ld = l.find_delta(pos); ld != nullptr) {
                        base = ld->base_state;
                        break;
                    }
                }
                true_bases.emplace(pos, base);
            }
        }
    };
    collect_true_base(layers_[idx]);
    collect_true_base(layers_[dst_idx]);

    std::swap(layers_[idx], layers_[dst_idx]);

    // Propagate true_base onto the new lowest layer containing each pos so hiding/deleting later
    // ALWAYS restores the real base world block rather than an intermediate layer's block.
    std::vector<std::tuple<std::size_t, BlockPos, RuntimeStateId>> prev_base_states;
    for (const auto& [pos, base] : true_bases) {
        for (std::size_t li = lo_idx; li < layers_.size(); ++li) {
            if (auto* d = layers_[li].find_delta_mut(pos); d != nullptr) {
                if (d->base_state != base) {
                    prev_base_states.emplace_back(li, pos, d->base_state);
                    d->base_state = base;
                }
                break;
            }
        }
    }

    std::set<ChunkPos> touched_chunks;
    const std::size_t hi_idx = std::max(idx, dst_idx);
    if (!session.is_read_only() && !true_bases.empty()) {
        const bool started_tx = !session.has_active_transaction();
        bool tx_open = false;
        for (const auto& [pos, base] : true_bases) {
            // Only recompute positions that appear in at least two layers within [lo_idx..hi_idx]
            // (covers both swapped layers AND any intermediate layers when |delta| > 1).
            int hits = 0;
            for (std::size_t li = lo_idx; li <= hi_idx; ++li) {
                if (layers_[li].find_delta(pos) != nullptr) {
                    ++hits;
                    if (hits >= 2) break;
                }
            }
            if (hits < 2) {
                continue;
            }
            const RuntimeStateId desired = compute_effective_state(pos, base);
            if (started_tx && !tx_open) {
                session.begin_transaction("Reorder Layer");
                tx_open = true;
            }
            auto set_res = session.set_block(pos, desired);
            if (!set_res) {
                for (const auto& [li, rpos, rbase] : prev_base_states) {
                    if (auto* rd = layers_[li].find_delta_mut(rpos); rd != nullptr) {
                        rd->base_state = rbase;
                    }
                }
                std::swap(layers_[idx], layers_[dst_idx]);
                if (tx_open) {
                    session.rollback_transaction();
                }
                return set_res.error();
            }
            if (set_res.value()) {
                touched_chunks.insert(ChunkPos{block_to_chunk(pos.x), block_to_chunk(pos.z)});
            }
        }
        if (tx_open) {
            session.commit_transaction();
        }
    }

    return std::vector<ChunkPos>(touched_chunks.begin(), touched_chunks.end());
}

io::Result<std::vector<ChunkPos>> EditLayerStack::clear_layer(
    WorldSession& session,
    std::uint64_t id) {
    EditLayer* target = find_layer(id);
    if (target == nullptr) {
        return io::make_error("Layer not found");
    }
    if (target->empty()) {
        return std::vector<ChunkPos>{};
    }
    const bool was_visible = target->visible;
    std::vector<ChunkPos> touched;
    if (was_visible) {
        auto hide_res = set_layer_visible(session, id, false);
        if (!hide_res) {
            return hide_res.error();
        }
        touched = std::move(hide_res.value());
    }
    // Propagate true world base_state to upper layers before clearing deltas (prevents ghost blocks!)
    std::size_t idx = layers_.size();
    for (std::size_t i = 0; i < layers_.size(); ++i) {
        if (&layers_[i] == target) {
            idx = i;
            break;
        }
    }
    if (idx < layers_.size()) {
        for (const auto& [cp, cmap] : target->chunk_deltas) {
            for (const auto& [packed, delta] : cmap) {
                const BlockPos pos = unpack_layer_local_pos(cp, packed);
                bool has_lower = false;
                for (std::size_t li = 0; li < idx; ++li) {
                    if (layers_[li].find_delta(pos) != nullptr) {
                        has_lower = true;
                        break;
                    }
                }
                if (!has_lower) {
                    for (std::size_t li = idx + 1; li < layers_.size(); ++li) {
                        if (auto* d_up = layers_[li].find_delta_mut(pos); d_up != nullptr) {
                            d_up->base_state = delta.base_state;
                            break;
                        }
                    }
                }
            }
        }
    }
    target->chunk_deltas.clear();
    target->total_delta_count = 0;
    target->hit_delta_limit = false;
    target->visible = was_visible;
    return touched;
}

bool EditLayerStack::merge_down(std::uint64_t id) {
    std::size_t idx = layers_.size();
    for (std::size_t i = 0; i < layers_.size(); ++i) {
        if (layers_[i].id == id) {
            idx = i;
            break;
        }
    }
    if (idx >= layers_.size()) {
        return false;
    }
    if (idx == 0) {
        return flatten_layer(id);
    }

    EditLayer& lower = layers_[idx - 1];
    const EditLayer& upper = layers_[idx];

    // Refuse merging a visible non-empty layer into a hidden layer without a WorldSession
    // because that would desynchronize visible blocks in the world from the hidden layer state.
    if (upper.visible && !lower.visible && !upper.empty()) {
        return false;
    }

    auto propagate_base_up = [&](BlockPos pos, RuntimeStateId base) {
        for (std::size_t li = 0; li < idx - 1; ++li) {
            if (layers_[li].find_delta(pos) != nullptr) {
                return; // A lower layer already carries the true world base_state
            }
        }
        for (std::size_t li = idx + 1; li < layers_.size(); ++li) {
            if (auto* d = layers_[li].find_delta_mut(pos); d != nullptr) {
                d->base_state = base;
                break;
            }
        }
    };

    if (upper.visible) {
        for (const auto& [cp, cmap] : upper.chunk_deltas) {
            auto& lmap = lower.chunk_deltas[cp];
            for (const auto& [packed, udelta] : cmap) {
                const BlockPos pos = unpack_layer_local_pos(cp, packed);
                if (auto lit = lmap.find(packed); lit != lmap.end()) {
                    lit->second.layer_state = udelta.layer_state;
                    if (lit->second.layer_state == lit->second.base_state) {
                        const RuntimeStateId orig_base = lit->second.base_state;
                        lmap.erase(lit);
                        if (lower.total_delta_count > 0) {
                            --lower.total_delta_count;
                        }
                        propagate_base_up(pos, orig_base);
                    }
                } else {
                    lmap.emplace(packed, udelta);
                    ++lower.total_delta_count;
                    if (lower.total_delta_count >= EditLayer::kDefaultMaxDeltas) {
                        lower.hit_delta_limit = true;
                    }
                }
            }
            if (lmap.empty()) {
                lower.chunk_deltas.erase(cp);
            }
        }
    } else {
        // Hidden upper layer is discarded; preserve any true base_state it carried for layers above.
        for (const auto& [cp, cmap] : upper.chunk_deltas) {
            for (const auto& [packed, udelta] : cmap) {
                const BlockPos pos = unpack_layer_local_pos(cp, packed);
                if (lower.find_delta(pos) == nullptr) {
                    propagate_base_up(pos, udelta.base_state);
                }
            }
        }
    }

    const std::uint64_t lower_id = lower.id;
    layers_.erase(layers_.begin() + static_cast<std::ptrdiff_t>(idx));
    if (active_layer_id_ == id) {
        active_layer_id_ = lower_id;
    }
    return true;
}

io::Result<std::vector<ChunkPos>> EditLayerStack::merge_down(
    WorldSession& session,
    std::uint64_t id) {
    std::size_t idx = layers_.size();
    for (std::size_t i = 0; i < layers_.size(); ++i) {
        if (layers_[i].id == id) {
            idx = i;
            break;
        }
    }
    if (idx >= layers_.size()) {
        return io::make_error("Layer not found");
    }
    if (idx == 0) {
        if (!flatten_layer(id)) {
            return io::make_error("Layer not found");
        }
        return std::vector<ChunkPos>{};
    }

    std::vector<ChunkPos> touched;
    // If merging a visible upper layer into a hidden lower layer, first hide upper in WorldSession
    // so world blocks stay 100% consistent with the hidden merged layer, then merge upper's deltas in.
    if (layers_[idx].visible && !layers_[idx - 1].visible && !layers_[idx].empty()) {
        auto hide_res = set_layer_visible(session, id, false);
        if (!hide_res) {
            return hide_res.error();
        }
        touched = std::move(hide_res.value());
        // Merge the now-hidden upper deltas into the hidden lower layer so unhiding lower restores them
        EditLayer& lower = layers_[idx - 1];
        const EditLayer& upper = layers_[idx];
        for (const auto& [cp, cmap] : upper.chunk_deltas) {
            auto& lmap = lower.chunk_deltas[cp];
            for (const auto& [packed, udelta] : cmap) {
                if (auto lit = lmap.find(packed); lit != lmap.end()) {
                    lit->second.layer_state = udelta.layer_state;
                    if (lit->second.layer_state == lit->second.base_state) {
                        const BlockPos pos = unpack_layer_local_pos(cp, packed);
                        const RuntimeStateId orig_base = lit->second.base_state;
                        lmap.erase(lit);
                        if (lower.total_delta_count > 0) --lower.total_delta_count;
                        bool has_lower = false;
                        for (std::size_t li = 0; li < idx - 1; ++li) {
                            if (layers_[li].find_delta(pos) != nullptr) { has_lower = true; break; }
                        }
                        if (!has_lower) {
                            for (std::size_t li = idx + 1; li < layers_.size(); ++li) {
                                if (auto* d = layers_[li].find_delta_mut(pos); d != nullptr) {
                                    d->base_state = orig_base;
                                    break;
                                }
                            }
                        }
                    }
                } else {
                    lmap.emplace(packed, udelta);
                    ++lower.total_delta_count;
                }
            }
            if (lmap.empty()) {
                lower.chunk_deltas.erase(cp);
            }
        }
        const std::uint64_t lower_id = lower.id;
        layers_.erase(layers_.begin() + static_cast<std::ptrdiff_t>(idx));
        if (active_layer_id_ == id) {
            active_layer_id_ = lower_id;
        }
        return touched;
    }

    if (!merge_down(id)) {
        return io::make_error("Failed to merge layer down");
    }
    return touched;
}

bool EditLayerStack::flatten_layer(std::uint64_t id) {
    auto it = std::find_if(layers_.begin(), layers_.end(), [id](const EditLayer& l) {
        return l.id == id;
    });
    if (it == layers_.end()) {
        return false;
    }

    // If this layer was visible, its layer_state becomes the baked world base at every touched pos:
    // remove shadowed deltas in lower layers (so toggling lower layers won't clobber the flattened result)
    // and update base_state on the first layer above. If hidden, transfer base_state upwards.
    const std::size_t idx = static_cast<std::size_t>(std::distance(layers_.begin(), it));
    if (it->visible) {
        for (const auto& [cp, cmap] : it->chunk_deltas) {
            for (const auto& [packed, delta] : cmap) {
                const BlockPos pos = unpack_layer_local_pos(cp, packed);
                for (std::size_t li = 0; li < idx; ++li) {
                    auto lcit = layers_[li].chunk_deltas.find(cp);
                    if (lcit != layers_[li].chunk_deltas.end()) {
                        if (lcit->second.erase(packed) > 0) {
                            if (layers_[li].total_delta_count > 0) {
                                --layers_[li].total_delta_count;
                            }
                            if (lcit->second.empty()) {
                                layers_[li].chunk_deltas.erase(lcit);
                            }
                        }
                    }
                }
                for (std::size_t li = idx + 1; li < layers_.size(); ++li) {
                    if (auto* d = layers_[li].find_delta_mut(pos); d != nullptr) {
                        d->base_state = delta.layer_state;
                        break;
                    }
                }
            }
        }
    } else {
        for (const auto& [cp, cmap] : it->chunk_deltas) {
            for (const auto& [packed, delta] : cmap) {
                const BlockPos pos = unpack_layer_local_pos(cp, packed);
                bool has_lower = false;
                for (std::size_t li = 0; li < idx; ++li) {
                    if (layers_[li].find_delta(pos) != nullptr) {
                        has_lower = true;
                        break;
                    }
                }
                if (!has_lower) {
                    for (std::size_t li = idx + 1; li < layers_.size(); ++li) {
                        if (auto* d = layers_[li].find_delta_mut(pos); d != nullptr) {
                            d->base_state = delta.base_state;
                            break;
                        }
                    }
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

void EditLayerStack::flatten_all() noexcept {
    layers_.clear();
    active_layer_id_ = 0;
}

void EditLayerStack::restore_layer(EditLayer layer, bool make_active) {
    if (layer.id == 0) {
        layer.id = next_id_++;
    } else if (layer.id >= next_id_) {
        next_id_ = layer.id + 1;
    }
    layers_.push_back(std::move(layer));
    if (make_active) {
        active_layer_id_ = layers_.back().id;
    }
}

io::Result<std::vector<ChunkPos>> EditLayerStack::delete_layer(
    WorldSession& session,
    std::uint64_t id) {
    std::size_t idx = layers_.size();
    for (std::size_t i = 0; i < layers_.size(); ++i) {
        if (layers_[i].id == id) {
            idx = i;
            break;
        }
    }
    if (idx >= layers_.size()) {
        return io::make_error("Layer not found");
    }

    std::vector<ChunkPos> touched;
    if (layers_[idx].visible && !layers_[idx].empty()) {
        auto hide_res = set_layer_visible(session, id, false);
        if (!hide_res) {
            return hide_res.error();
        }
        touched = std::move(hide_res.value());
    }

    // Before erasing this layer, transfer its true world base_state to the next layer above
    // for any coordinate not present in any lower layer.
    const EditLayer& doomed = layers_[idx];
    for (const auto& [cp, cmap] : doomed.chunk_deltas) {
        for (const auto& [packed, delta] : cmap) {
            const BlockPos pos = unpack_layer_local_pos(cp, packed);
            bool has_lower = false;
            for (std::size_t li = 0; li < idx; ++li) {
                if (layers_[li].find_delta(pos) != nullptr) {
                    has_lower = true;
                    break;
                }
            }
            if (has_lower) {
                continue;
            }
            for (std::size_t li = idx + 1; li < layers_.size(); ++li) {
                if (auto* d = layers_[li].find_delta_mut(pos); d != nullptr) {
                    d->base_state = delta.base_state;
                    break;
                }
            }
        }
    }

    layers_.erase(layers_.begin() + static_cast<std::ptrdiff_t>(idx));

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
