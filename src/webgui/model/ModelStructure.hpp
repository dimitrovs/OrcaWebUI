#pragma once

#include "NativeSettings.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace orca::web {

struct ModelPartState
{
    std::string name;
    std::string kind{"normal_part"};
    bool        visible{true};
    std::string primitive_shape;
    std::vector<double> primitive_size;
    std::array<double, 3> primitive_offset{0.0, 0.0, 0.0};
    std::array<double, 3> primitive_rotation{0.0, 0.0, 0.0};
    bool        config_resolved{false};
    NativeOverrideMap config;
};

inline std::size_t model_primitive_dimensions(std::string_view shape)
{
    if (shape == "cube")
        return 3;
    if (shape == "cylinder" || shape == "cone" || shape == "torus")
        return 2;
    if (shape == "sphere")
        return 1;
    return 0;
}

inline bool valid_model_primitive(std::string_view shape, const std::vector<double>& size,
                                  const std::array<double, 3>& offset,
                                  const std::array<double, 3>& rotation)
{
    if (shape.empty()) {
        return size.empty() &&
               std::all_of(offset.begin(), offset.end(), [](double value) { return value == 0.0; }) &&
               std::all_of(rotation.begin(), rotation.end(), [](double value) { return value == 0.0; });
    }
    const std::size_t dimensions = model_primitive_dimensions(shape);
    if (dimensions == 0 || size.size() != dimensions)
        return false;
    if (!std::all_of(size.begin(), size.end(), [](double value) {
            return std::isfinite(value) && value > 0.0 && value <= 10000.0;
        }))
        return false;
    if (!std::all_of(offset.begin(), offset.end(), [](double value) {
            return std::isfinite(value) && value >= -10000.0 && value <= 10000.0;
        }))
        return false;
    return std::all_of(rotation.begin(), rotation.end(), [](double value) {
        return std::isfinite(value) && value >= -3600.0 && value <= 3600.0;
    });
}

struct ModelInstanceState
{
    bool visible{true};
    bool printable{true};
    double arrange_offset_x_mm{0.0};
    double arrange_offset_y_mm{0.0};
    double arrange_rotation_z_degrees{0.0};
};

inline bool valid_model_instance_arrangement(const ModelInstanceState& instance)
{
    return std::isfinite(instance.arrange_offset_x_mm) && std::isfinite(instance.arrange_offset_y_mm) &&
           std::isfinite(instance.arrange_rotation_z_degrees) &&
           instance.arrange_offset_x_mm >= -10000.0 && instance.arrange_offset_x_mm <= 10000.0 &&
           instance.arrange_offset_y_mm >= -10000.0 && instance.arrange_offset_y_mm <= 10000.0 &&
           instance.arrange_rotation_z_degrees >= -3600.0 && instance.arrange_rotation_z_degrees <= 3600.0;
}

struct ModelBrimEarState
{
    std::array<double, 3> position{0.0, 0.0, 0.0};
    double                radius{4.0};

    bool operator==(const ModelBrimEarState& other) const
    {
        return position == other.position && radius == other.radius;
    }
};

inline constexpr std::size_t max_model_brim_ears = 1024;

inline bool valid_model_brim_ear(const ModelBrimEarState& ear)
{
    return std::all_of(ear.position.begin(), ear.position.end(), [](double value) {
               return std::isfinite(value) && value >= -1.0e6 && value <= 1.0e6;
           }) &&
           std::isfinite(ear.radius) && ear.radius >= 0.1 && ear.radius <= 100.0;
}

struct ModelObjectState
{
    std::string                name;
    std::uint32_t              instance_count{1};
    bool                       visible{true};
    bool                       printable{true};
    std::vector<ModelPartState> parts;
    std::vector<ModelInstanceState> instances;
    bool                       config_resolved{false};
    NativeOverrideMap          config;
    bool                       layer_profile_resolved{false};
    std::vector<double>        layer_height_profile;
    bool                       brim_ears_resolved{false};
    std::vector<ModelBrimEarState> brim_ears;
};

} // namespace orca::web
