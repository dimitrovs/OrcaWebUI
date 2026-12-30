#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

namespace orca::web {

struct SliceBatchStep
{
    std::uint64_t plate_id{0};
    std::size_t   position{0};
};

// Owns the deterministic ordering and counters for a sequential
// "Slice all plates" operation. Worker scheduling and Wt delivery stay in the
// application frame; this object is independently testable.
class SliceBatchPlan
{
public:
    void start(std::vector<std::uint64_t> plate_ids)
    {
        reset();
        const std::size_t count = plate_ids.size();
        for (const std::uint64_t plate_id : plate_ids)
            pending.push_back(plate_id);
        total = count;
        active = count > 0;
    }

    void reset()
    {
        pending.clear();
        active = false;
        canceled = false;
        total = 0;
        started = 0;
        completed = 0;
        succeeded = 0;
        failed = 0;
    }

    std::optional<SliceBatchStep> take_next()
    {
        if (!active || pending.empty())
            return std::nullopt;
        const std::uint64_t plate_id = pending.front();
        pending.pop_front();
        return SliceBatchStep{plate_id, ++started};
    }

    void record(bool success, bool was_canceled)
    {
        if (!active || completed >= total)
            return;
        ++completed;
        if (success)
            ++succeeded;
        else if (!was_canceled)
            ++failed;
    }

    void cancel()
    {
        pending.clear();
        canceled = true;
    }

    void finish()
    {
        active = false;
        canceled = false;
    }

    bool has_pending() const { return !pending.empty(); }

    bool active{false};
    bool canceled{false};
    std::size_t total{0};
    std::size_t started{0};
    std::size_t completed{0};
    std::size_t succeeded{0};
    std::size_t failed{0};

private:
    std::deque<std::uint64_t> pending;
};

} // namespace orca::web
