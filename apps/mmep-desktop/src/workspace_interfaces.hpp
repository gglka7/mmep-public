// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct SDL_Window;

namespace mmep::render {
class VoxelRenderer;
}

namespace mmep::desktop {

class AppState;

// Architectural seam for future modular Workspaces (World Editor, Schematic Studio,
// Render Studio, NBT/Entity Inspector, and plugin-provided work zones).
// Kept intentionally lightweight with zero runtime overhead until plugin loading is introduced.
class IEditorToolModule {
public:
    virtual ~IEditorToolModule() = default;

    [[nodiscard]] virtual std::string_view id() const noexcept = 0;
    [[nodiscard]] virtual std::string_view display_name() const noexcept = 0;
    virtual void on_activate(AppState& state) { (void)state; }
    virtual void on_draw_inspector(AppState& state) = 0;
};

class IWorkspaceModule {
public:
    virtual ~IWorkspaceModule() = default;

    [[nodiscard]] virtual std::string_view id() const noexcept = 0;
    [[nodiscard]] virtual std::string_view display_name() const noexcept = 0;
    virtual void on_enter(AppState& state) { (void)state; }
    virtual void on_leave(AppState& state) { (void)state; }
    virtual void draw_workspace(
        SDL_Window* window,
        AppState& state,
        const mmep::render::VoxelRenderer& renderer,
        float dt_seconds) = 0;
};

class WorkspaceRegistry {
public:
    void register_workspace(std::unique_ptr<IWorkspaceModule> mod) {
        if (mod) {
            workspaces_.push_back(std::move(mod));
        }
    }

    void register_tool(std::unique_ptr<IEditorToolModule> tool) {
        if (tool) {
            tools_.push_back(std::move(tool));
        }
    }

    [[nodiscard]] IWorkspaceModule* find_workspace(std::string_view id) const noexcept {
        for (const auto& w : workspaces_) {
            if (w && w->id() == id) {
                return w.get();
            }
        }
        return nullptr;
    }

    [[nodiscard]] const std::vector<std::unique_ptr<IWorkspaceModule>>& workspaces() const noexcept {
        return workspaces_;
    }

    [[nodiscard]] const std::vector<std::unique_ptr<IEditorToolModule>>& tools() const noexcept {
        return tools_;
    }

private:
    std::vector<std::unique_ptr<IWorkspaceModule>> workspaces_;
    std::vector<std::unique_ptr<IEditorToolModule>> tools_;
};

} // namespace mmep::desktop
