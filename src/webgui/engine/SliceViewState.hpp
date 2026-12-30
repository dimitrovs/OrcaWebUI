#pragma once

#include "SliceJob.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace orca::web {

struct SliceViewState
{
    std::uint64_t               generation{0};
    bool                        running{false};
    SliceProgress               progress;
    std::optional<SliceResult> result;
};

inline void begin_slice_view(SliceViewState& state, std::uint64_t generation)
{
    state = {};
    state.generation = generation;
    state.running = true;
    state.progress = {0, "Preparing the plate."};
}

inline bool update_slice_view(SliceViewState& state, std::uint64_t generation, const SliceProgress& progress)
{
    if (!state.running || state.generation != generation)
        return false;
    state.progress = progress;
    return true;
}

inline bool complete_slice_view(SliceViewState& state, std::uint64_t generation, SliceResult result)
{
    if (!state.running || state.generation != generation)
        return false;
    state.running = false;
    state.result = std::move(result);
    return true;
}

struct FrameStatusText
{
    std::string project;
    std::string activity;
    bool        preview_action{false};
};

inline FrameStatusText frame_status_text(std::size_t model_count, const std::string& printer,
                                         const std::string& process, std::size_t override_count,
                                         const SliceViewState& state, bool result_current = true)
{
    FrameStatusText text;
    if (model_count == 0)
        text.project = "No models";
    else
        text.project = std::to_string(model_count) + (model_count == 1 ? " model" : " models");
    if (!printer.empty()) {
        text.project += " • " + printer;
        if (!process.empty())
            text.project += " / " + process;
    }
    if (override_count > 0)
        text.project += " • " + std::to_string(override_count) +
                        (override_count == 1 ? " override" : " overrides");

    if (state.running) {
        const int percent = std::max(0, std::min(state.progress.percent, 100));
        text.activity = "Slicing " + std::to_string(percent) + "%";
        if (!state.progress.message.empty())
            text.activity += " • " + state.progress.message;
        text.preview_action = true;
    } else if (state.result) {
        text.preview_action = true;
        if (!result_current)
            text.activity = "Slice out of date • Slice plate again";
        else if (state.result->success)
            text.activity = "Slice complete • G-code ready";
        else if (state.result->canceled)
            text.activity = "Slice canceled";
        else
            text.activity = "Slice failed" +
                            (state.result->error.empty() ? std::string{} : " • " + state.result->error);
    } else {
        text.activity = "Ready";
    }
    return text;
}

} // namespace orca::web
