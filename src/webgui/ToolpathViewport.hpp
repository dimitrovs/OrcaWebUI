#pragma once

#include "engine/SliceJob.hpp"
#include "model/ModelCamera.hpp"

#include <Wt/WGLWidget.h>

#include <memory>

namespace orca::web {

class ToolpathViewport final : public Wt::WGLWidget
{
public:
    explicit ToolpathViewport(std::shared_ptr<const ToolpathPreviewData> data,
                              ModelCameraView camera_view = ModelCameraView::default_view);

    void initializeGL() override;
    void resizeGL(int width, int height) override;
    void updateGL() override;
    void paintGL() override;

    void setVisibleLayer(int layer);
    void setVisibleRange(int first_layer, int last_layer);
    void setShowTravels(bool show);
    void setShowSupports(bool show);
    void setShowWalls(bool show);
    void setShowInfill(bool show);
    void setShowAdhesion(bool show);
    void setColorMode(int mode);
    void set_camera_view(ModelCameraView view);
    void set_section_view(bool enabled, double height);

private:
    std::shared_ptr<const ToolpathPreviewData> m_data;
    ModelCameraView     m_camera_view{ModelCameraView::default_view};
    ModelCameraPose     m_handler_pose;
    bool                m_camera_dirty{false};
    bool                m_handler_dirty{false};
    bool                m_section_enabled{false};
    double              m_section_height{0.0};
    Program             m_program;
    AttribLocation      m_position_attribute;
    AttribLocation      m_color_attribute;
    AttribLocation      m_layer_attribute;
    AttribLocation      m_path_kind_attribute;
    AttribLocation      m_feature_attribute;
    AttribLocation      m_speed_attribute;
    AttribLocation      m_flow_attribute;
    AttribLocation      m_acceleration_attribute;
    AttribLocation      m_temperature_attribute;
    AttribLocation      m_layer_time_attribute;
    UniformLocation     m_projection;
    UniformLocation     m_camera;
    UniformLocation     m_model;
    UniformLocation     m_max_layer;
    UniformLocation     m_min_layer_location;
    UniformLocation     m_draw_mode;
    UniformLocation     m_show_travels_location;
    UniformLocation     m_show_supports_location;
    UniformLocation     m_show_walls_location;
    UniformLocation     m_show_infill_location;
    UniformLocation     m_show_adhesion_location;
    UniformLocation     m_color_mode_location;
    UniformLocation     m_max_speed_location;
    UniformLocation     m_max_flow_location;
    UniformLocation     m_max_acceleration_location;
    UniformLocation     m_max_temperature_location;
    UniformLocation     m_max_layer_time_location;
    UniformLocation     m_min_height_location;
    UniformLocation     m_max_height_location;
    UniformLocation     m_clip_enabled_location;
    UniformLocation     m_clip_height_location;
    JavaScriptMatrix4x4 m_camera_matrix;
    Buffer              m_segment_buffer;
    Buffer              m_extrusion_buffer;
    int                 m_visible_layer{0};
    int                 m_min_layer{0};
    bool                m_show_travels{false};
    bool                m_show_supports{true};
    bool                m_show_walls{true};
    bool                m_show_infill{true};
    bool                m_show_adhesion{true};
    int                 m_color_mode{0};
};

} // namespace orca::web
