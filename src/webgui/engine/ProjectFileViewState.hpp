#pragma once

#include "ProjectFileJob.hpp"

#include <cstdint>
#include <optional>
#include <utility>

namespace orca::web {

struct ProjectFileViewState
{
    std::uint64_t                     generation{0};
    bool                              running{false};
    std::optional<ProjectFileResult>  result;
};

inline void begin_project_save_view(ProjectFileViewState& state, std::uint64_t generation)
{
    state = {};
    state.generation = generation;
    state.running = true;
}

inline bool complete_project_save_view(ProjectFileViewState& state, std::uint64_t generation,
                                       ProjectFileResult result)
{
    if (!state.running || state.generation != generation)
        return false;
    state.running = false;
    state.result = std::move(result);
    return true;
}

} // namespace orca::web
