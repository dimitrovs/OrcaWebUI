#include "ModelTransform.hpp"

#include <cerrno>
#include <cmath>
#include <cstdlib>

namespace orca::web {
namespace {

bool number(const std::string& text, double& value)
{
    if (text.empty())
        return false;
    char* end = nullptr;
    errno     = 0;
    value     = std::strtod(text.c_str(), &end);
    return errno == 0 && end != text.c_str() && *end == '\0' && std::isfinite(value);
}

bool boolean(const std::string& text, bool& value)
{
    if (text == "true") {
        value = true;
        return true;
    }
    if (text == "false") {
        value = false;
        return true;
    }
    return false;
}

} // namespace

ParsedModelTransform parse_model_transform(const ModelTransformInput& input)
{
    ParsedModelTransform result;
    if (!number(input.x, result.transform.x_mm) || !number(input.y, result.transform.y_mm) ||
        !number(input.z, result.transform.z_mm) || !number(input.rotation_z, result.transform.rotation_z_degrees) ||
        !number(input.scale, result.transform.scale) || !number(input.rotation_x, result.transform.rotation_x_degrees) ||
        !number(input.rotation_y, result.transform.rotation_y_degrees)) {
        result.error = "Position, rotation and scale must be finite numbers.";
        return result;
    }
    if (result.transform.x_mm < -10000.0 || result.transform.x_mm > 10000.0 ||
        result.transform.y_mm < -10000.0 || result.transform.y_mm > 10000.0 ||
        result.transform.z_mm < -10000.0 || result.transform.z_mm > 10000.0) {
        result.error = "Model translation must be between -10000 and 10000 mm.";
        return result;
    }
    if (result.transform.rotation_z_degrees < -3600.0 || result.transform.rotation_z_degrees > 3600.0) {
        result.error = "Model rotations must be between -3600 and 3600 degrees.";
        return result;
    }
    if (result.transform.rotation_x_degrees < -3600.0 || result.transform.rotation_x_degrees > 3600.0 ||
        result.transform.rotation_y_degrees < -3600.0 || result.transform.rotation_y_degrees > 3600.0) {
        result.error = "Model rotations must be between -3600 and 3600 degrees.";
        return result;
    }
    if (result.transform.scale <= 0.0 || result.transform.scale > 1000.0) {
        result.error = "Uniform scale must be greater than 0 and no more than 1000.";
        return result;
    }
    if (!boolean(input.mirror_x, result.transform.mirror_x) ||
        !boolean(input.mirror_y, result.transform.mirror_y) ||
        !boolean(input.mirror_z, result.transform.mirror_z)) {
        result.error = "Mirror axes must be explicitly enabled or disabled.";
        return result;
    }
    result.ok = true;
    return result;
}

ParsedModelTransformDelta parse_model_transform_delta(const ModelTransformDeltaInput& input)
{
    ParsedModelTransformDelta result;
    if (!number(input.x, result.delta.x_mm) || !number(input.y, result.delta.y_mm) ||
        !number(input.z, result.delta.z_mm) || !number(input.rotation_x, result.delta.rotation_x_degrees) ||
        !number(input.rotation_y, result.delta.rotation_y_degrees) ||
        !number(input.rotation_z, result.delta.rotation_z_degrees) || !number(input.scale, result.delta.scale)) {
        result.error = "Movement, rotation and scale must be finite numbers.";
        return result;
    }
    if (result.delta.x_mm < -10000.0 || result.delta.x_mm > 10000.0 ||
        result.delta.y_mm < -10000.0 || result.delta.y_mm > 10000.0 ||
        result.delta.z_mm < -10000.0 || result.delta.z_mm > 10000.0) {
        result.error = "Movement must be between -10000 and 10000 mm.";
        return result;
    }
    if (result.delta.rotation_x_degrees < -3600.0 || result.delta.rotation_x_degrees > 3600.0 ||
        result.delta.rotation_y_degrees < -3600.0 || result.delta.rotation_y_degrees > 3600.0 ||
        result.delta.rotation_z_degrees < -3600.0 || result.delta.rotation_z_degrees > 3600.0) {
        result.error = "Rotation must be between -3600 and 3600 degrees per axis.";
        return result;
    }
    if (result.delta.scale <= 0.0 || result.delta.scale > 1000.0) {
        result.error = "The scale factor must be greater than 0 and no more than 1000.";
        return result;
    }
    if (!boolean(input.mirror_x, result.delta.mirror_x) || !boolean(input.mirror_y, result.delta.mirror_y) ||
        !boolean(input.mirror_z, result.delta.mirror_z)) {
        result.error = "Mirror axes must be explicitly enabled or disabled.";
        return result;
    }
    result.ok = true;
    return result;
}

std::optional<ModelTransform> with_model_transform_delta(const ModelTransform& transform,
                                                         const ModelTransformDelta& delta)
{
    ModelTransform updated = transform;
    updated.x_mm += delta.x_mm;
    updated.y_mm += delta.y_mm;
    updated.z_mm += delta.z_mm;
    if (updated.x_mm < -10000.0 || updated.x_mm > 10000.0 || updated.y_mm < -10000.0 ||
        updated.y_mm > 10000.0 || updated.z_mm < -10000.0 || updated.z_mm > 10000.0)
        return std::nullopt;

    const auto add_rotation = [](double current, double addition) {
        double rotation = std::fmod(current + addition, 360.0);
        if (rotation < 0.0)
            rotation += 360.0;
        return rotation;
    };
    updated.rotation_x_degrees = add_rotation(updated.rotation_x_degrees, delta.rotation_x_degrees);
    updated.rotation_y_degrees = add_rotation(updated.rotation_y_degrees, delta.rotation_y_degrees);
    updated.rotation_z_degrees = add_rotation(updated.rotation_z_degrees, delta.rotation_z_degrees);
    updated.scale *= delta.scale;
    if (updated.scale <= 0.0 || updated.scale > 1000.0)
        return std::nullopt;
    updated.mirror_x = updated.mirror_x != delta.mirror_x;
    updated.mirror_y = updated.mirror_y != delta.mirror_y;
    updated.mirror_z = updated.mirror_z != delta.mirror_z;
    return updated;
}

} // namespace orca::web
