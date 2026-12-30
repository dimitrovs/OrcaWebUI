#pragma once

namespace orca::web {

enum class ModelCameraView
{
    default_view,
    top,
    bottom,
    front,
    rear,
    left,
    right,
    plate,
};

struct ModelCameraPoint
{
    double x{0.0};
    double y{0.0};
    double z{0.0};
};

struct ModelCameraPose
{
    ModelCameraPoint eye;
    ModelCameraPoint target;
    ModelCameraPoint up;
};

ModelCameraPose model_camera_pose(ModelCameraView view, const double center[3], double radius,
                                  const double bed_center[2], bool has_bed);

} // namespace orca::web
