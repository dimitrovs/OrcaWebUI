#include "ModelCamera.hpp"

#include <algorithm>

namespace orca::web {

ModelCameraPose model_camera_pose(ModelCameraView view, const double center[3], double radius,
                                  const double bed_center[2], bool has_bed)
{
    const double r = std::max(radius, 1.0);
    ModelCameraPoint target{center[0], center[1], center[2]};
    ModelCameraPose pose;
    pose.target = target;
    pose.up = {0.0, 0.0, 1.0};

    switch (view) {
    case ModelCameraView::top:
        pose.eye = {target.x, target.y, target.z + r * 3.0};
        pose.up = {0.0, 1.0, 0.0};
        break;
    case ModelCameraView::bottom:
        pose.eye = {target.x, target.y, target.z - r * 3.0};
        pose.up = {0.0, 1.0, 0.0};
        break;
    case ModelCameraView::front:
        pose.eye = {target.x, target.y - r * 3.0, target.z};
        break;
    case ModelCameraView::rear:
        pose.eye = {target.x, target.y + r * 3.0, target.z};
        break;
    case ModelCameraView::left:
        pose.eye = {target.x - r * 3.0, target.y, target.z};
        break;
    case ModelCameraView::right:
        pose.eye = {target.x + r * 3.0, target.y, target.z};
        break;
    case ModelCameraView::plate:
        if (has_bed) {
            target = {bed_center[0], bed_center[1], 0.0};
            pose.target = target;
        }
        pose.eye = {target.x + r * 2.0, target.y - r * 2.6, target.z + r * 1.75};
        break;
    case ModelCameraView::default_view:
        pose.eye = {target.x + r * 2.0, target.y - r * 2.6, target.z + r * 1.75};
        break;
    }
    return pose;
}

} // namespace orca::web
