#pragma once

#include "engine/ModelPicker.hpp"
#include "engine/ModelPreviewJob.hpp"
#include "model/ModelCamera.hpp"

#include <Wt/WGLWidget.h>
#include <Wt/WJavaScript.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace orca::web {

// WebGL counterpart of the native GLVolume canvas. Wt records the shader and
// vertex-buffer calls once; camera orbit and zoom then run entirely in the
// browser through Wt's client-side look-at handler.
class ModelViewport final : public Wt::WGLWidget
{
public:
    enum class ViewportTool
    {
        none,
        move,
        rotate,
        scale,
        measure,
        lay_on_face,
        brim_ears,
        paint,
        text_emboss,
    };

    using PickCallback = std::function<void(ModelPickHit, bool additive)>;
    using BrushCallback = std::function<void(std::vector<ModelPickHit>)>;
    using MoveCallback = std::function<bool(double x_mm, double y_mm, const ModelPickMatrix4& camera)>;
    using TransformCallback = std::function<bool(double amount, const ModelPickMatrix4& camera)>;
    using FaceCallback = std::function<bool(const ModelPickHit&, const ModelPickMatrix4& camera)>;

    ModelViewport(std::shared_ptr<const ModelPreviewData> data, std::uint64_t selected_model_id = 0,
                  ModelCameraView camera_view = ModelCameraView::default_view, PickCallback pick_callback = {},
                  MoveCallback move_callback = {}, std::optional<ModelPickMatrix4> initial_camera = std::nullopt);

    void initializeGL() override;
    void updateGL() override;
    void resizeGL(int width, int height) override;
    void paintGL() override;
    void set_camera_view(ModelCameraView view);
    void set_selected_model_id(std::uint64_t model_id);
    void set_selection(std::uint64_t focused_model_id, const std::vector<std::uint64_t>& movable_model_ids);
    void set_transform_callbacks(TransformCallback rotate_callback, TransformCallback scale_callback);
    void set_face_callback(FaceCallback face_callback);
    void set_brush_callback(BrushCallback brush_callback);
    void set_paint_brush(bool enabled);
    void set_tool(ViewportTool tool);
    void set_move_selected(bool enabled);
    void set_measurement_points(const std::vector<std::array<double, 3>>& points);
    void set_brim_ear_points(const std::vector<std::array<double, 3>>& points);
    void set_section_view(bool enabled, double height);

private:
    void install_mouse_handler();
    void reset_client_transform();
    void rebuild_measurement_vertices();
    void rebuild_brim_ear_vertices();
    void rebuild_section_vertices();
    void update_selection_pivot();
    bool movable(std::uint64_t model_id) const;
    bool transform_tool() const;

    std::shared_ptr<const ModelPreviewData> m_data;
    std::uint64_t               m_selected_model_id{0};
    std::vector<std::uint64_t>  m_movable_model_ids;
    ModelCameraView             m_camera_view{ModelCameraView::default_view};
    ModelCameraPose             m_handler_pose;
    PickCallback                m_pick_callback;
    MoveCallback                m_move_callback;
    TransformCallback           m_rotate_callback;
    TransformCallback           m_scale_callback;
    FaceCallback                m_face_callback;
    BrushCallback               m_brush_callback;
    std::optional<ModelPickMatrix4> m_initial_camera;
    ViewportTool                m_tool{ViewportTool::none};
    bool                        m_paint_brush{false};
    std::array<double, 3>       m_selection_pivot{0.0, 0.0, 0.0};
    bool                        m_has_selection_pivot{false};
    std::vector<std::array<double, 3>> m_measurement_points;
    std::vector<float>          m_measurement_vertices;
    std::vector<std::array<double, 3>> m_brim_ear_points;
    std::vector<float>          m_brim_ear_vertices;
    std::vector<float>          m_section_vertices;
    bool                        m_section_enabled{false};
    double                      m_section_height{0.0};
    bool                        m_camera_dirty{false};
    bool                        m_handler_dirty{false};
    bool                        m_measurement_dirty{false};
    bool                        m_brim_ear_dirty{false};
    bool                        m_section_dirty{false};
    Wt::JSignal<std::string, int, int, int> m_pick_signal;
    Wt::JSignal<std::string, double, double> m_move_signal;
    Wt::JSignal<std::string, double> m_rotate_signal;
    Wt::JSignal<std::string, double> m_scale_signal;
    Wt::JSignal<std::string, std::string> m_brush_signal;
    ModelPickMatrix4            m_projection_matrix{};
    int                         m_viewport_width{760};
    int                         m_viewport_height{480};
    Program              m_program;
    AttribLocation       m_position_attribute;
    AttribLocation       m_normal_attribute;
    UniformLocation      m_projection;
    UniformLocation      m_camera;
    UniformLocation      m_model;
    UniformLocation      m_color;
    UniformLocation      m_alpha;
    UniformLocation      m_unlit;
    UniformLocation      m_clip_enabled;
    UniformLocation      m_clip_height;
    JavaScriptMatrix4x4  m_camera_matrix;
    JavaScriptMatrix4x4  m_projection_js;
    JavaScriptMatrix4x4  m_model_matrix;
    Buffer               m_vertex_buffer;
    Buffer               m_measurement_buffer;
    Buffer               m_brim_ear_buffer;
    Buffer               m_section_buffer;
};

} // namespace orca::web
