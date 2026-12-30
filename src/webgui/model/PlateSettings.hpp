#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace orca::web {

enum class PlateBedType : std::uint8_t
{
    inherit,
    cool,
    engineering,
    high_temp,
    textured_pei,
    textured_cool,
    supertack,
};

enum class PlatePrintSequence : std::uint8_t
{
    inherit,
    by_layer,
    by_object,
};

enum class PlateSpiralMode : std::uint8_t
{
    inherit,
    off,
    on,
};

struct PlateLayerSequence
{
    std::uint32_t              from_layer{2};
    std::optional<std::uint32_t> to_layer;
    std::vector<std::uint32_t> order;

    bool operator==(const PlateLayerSequence& other) const
    {
        return from_layer == other.from_layer && to_layer == other.to_layer && order == other.order;
    }
};

struct PlateSettings
{
    PlateBedType       bed_type{PlateBedType::inherit};
    PlatePrintSequence print_sequence{PlatePrintSequence::inherit};
    PlateSpiralMode     spiral_mode{PlateSpiralMode::inherit};
    bool                locked{false};
    std::optional<double> skirt_start_angle;
    std::vector<std::uint32_t> first_layer_print_sequence;
    std::vector<PlateLayerSequence> other_layer_print_sequences;

    bool operator==(const PlateSettings& other) const
    {
        return bed_type == other.bed_type && print_sequence == other.print_sequence &&
               spiral_mode == other.spiral_mode && locked == other.locked &&
               skirt_start_angle == other.skirt_start_angle &&
               first_layer_print_sequence == other.first_layer_print_sequence &&
               other_layer_print_sequences == other.other_layer_print_sequences;
    }

    bool operator!=(const PlateSettings& other) const { return !(*this == other); }
};

} // namespace orca::web
