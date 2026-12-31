#pragma once

#include <cstdint>

namespace orca::web {

enum class ModelPaintKind : std::uint8_t
{
    support    = 1,
    seam       = 2,
    fuzzy_skin = 3,
    filament   = 4,
};

enum class ModelPaintMode : std::uint8_t
{
    fill,
    planar_fill,
    brush,
};

inline bool valid_model_paint_kind(ModelPaintKind kind)
{
    return kind == ModelPaintKind::support || kind == ModelPaintKind::seam ||
           kind == ModelPaintKind::fuzzy_skin || kind == ModelPaintKind::filament;
}

} // namespace orca::web
