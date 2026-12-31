#include "ToolpathViewport.hpp"

#include <Wt/WMatrix4x4.h>
#include <Wt/WText.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace orca::web {
namespace {

constexpr const char* fragment_shader = R"GLSL(
#ifdef GL_ES
precision highp float;
#endif
varying vec3 v_color;
varying vec3 v_world_position;
uniform float u_clip_enabled;
uniform float u_clip_height;
void main() {
    if (u_clip_enabled > 0.5 && v_world_position.z > u_clip_height + 0.001) discard;
    gl_FragColor = vec4(v_color, 1.0);
}
)GLSL";

constexpr const char* vertex_shader = R"GLSL(
attribute vec3 a_vertex_position;
attribute vec3 a_vertex_color;
attribute float a_layer;
attribute float a_path_kind;
attribute float a_feature_kind;
attribute float a_speed;
attribute float a_flow;
attribute float a_acceleration;
attribute float a_temperature;
attribute float a_layer_time;
uniform mat4 u_projection;
uniform mat4 u_camera;
uniform mat4 u_model;
uniform float u_max_layer;
uniform float u_min_layer;
uniform float u_draw_mode;
uniform float u_show_travels;
uniform float u_show_supports;
uniform float u_show_walls;
uniform float u_show_infill;
uniform float u_show_adhesion;
uniform float u_color_mode;
uniform float u_max_speed;
uniform float u_max_flow;
uniform float u_max_acceleration;
uniform float u_max_temperature;
uniform float u_max_layer_time;
uniform float u_min_height;
uniform float u_max_height;
uniform float u_clip_enabled;
uniform float u_clip_height;
varying vec3 v_color;
varying vec3 v_world_position;
void main() {
    vec3 category_color = vec3(0.82, 0.86, 0.90);
    if (a_feature_kind < 0.5)
        category_color = vec3(1.0, 0.50, 0.16);
    else if (a_feature_kind < 1.5)
        category_color = vec3(0.30, 0.66, 1.0);
    else if (a_feature_kind < 2.5)
        category_color = vec3(0.25, 0.82, 0.76);
    else if (a_feature_kind < 3.5)
        category_color = vec3(0.55, 0.82, 0.36);
    v_color = mix(a_vertex_color, category_color, clamp(u_color_mode, 0.0, 1.0));
    if (u_color_mode > 2.5 && u_color_mode < 3.5) {
        float t = clamp(a_speed / max(u_max_speed, 0.001), 0.0, 1.0);
        v_color = mix(vec3(0.16, 0.42, 0.95), vec3(1.0, 0.18, 0.12), t);
    } else if (u_color_mode > 3.5 && u_color_mode < 4.5) {
        float t = clamp(a_flow / max(u_max_flow, 0.001), 0.0, 1.0);
        v_color = mix(vec3(0.18, 0.72, 0.62), vec3(1.0, 0.45, 0.12), t);
    } else if (u_color_mode > 4.5 && u_color_mode < 5.5) {
        float t = clamp(a_acceleration / max(u_max_acceleration, 0.001), 0.0, 1.0);
        v_color = mix(vec3(0.45, 0.28, 0.88), vec3(0.98, 0.82, 0.18), t);
    } else if (u_color_mode > 5.5 && u_color_mode < 6.5) {
        float t = clamp(a_temperature / max(u_max_temperature, 0.001), 0.0, 1.0);
        v_color = mix(vec3(0.18, 0.52, 0.95), vec3(1.0, 0.22, 0.16), t);
    } else if (u_color_mode > 6.5 && u_color_mode < 7.5) {
        float t = clamp(a_layer_time / max(u_max_layer_time, 0.001), 0.0, 1.0);
        v_color = mix(vec3(0.18, 0.76, 0.46), vec3(0.90, 0.25, 0.62), t);
    } else if (u_color_mode > 7.5) {
        float t = clamp((a_vertex_position.z - u_min_height) / max(u_max_height - u_min_height, 0.001), 0.0, 1.0);
        v_color = mix(vec3(0.24, 0.62, 0.95), vec3(0.96, 0.42, 0.18), t);
    }
    if (u_color_mode > 1.5)
        if (u_color_mode < 2.5)
            v_color = vec3(0.82, 0.86, 0.90);
    v_world_position = (u_model * vec4(a_vertex_position, 1.0)).xyz;
    if (a_layer < u_min_layer || a_layer > u_max_layer ||
        (a_feature_kind < 0.5 && u_show_walls < 0.5) ||
        (a_feature_kind > 0.5 && a_feature_kind < 1.5 && u_show_infill < 0.5) ||
        (a_feature_kind > 1.5 && a_feature_kind < 2.5 && u_show_supports < 0.5) ||
        (a_feature_kind > 2.5 && a_feature_kind < 3.5 && u_show_adhesion < 0.5) ||
        (a_path_kind > 0.5 && u_show_travels < 0.5) ||
        (u_draw_mode > 0.5 && u_draw_mode < 1.5 && a_path_kind > 0.5) ||
        (u_draw_mode > 1.5 && a_path_kind < 0.5))
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    else
        gl_Position = u_projection * u_camera * u_model * vec4(a_vertex_position, 1.0);
}
)GLSL";

ModelCameraPose toolpath_camera_pose(const ToolpathPreviewData& data, ModelCameraView view)
{
    const double center[3]{data.center[0], data.center[1], data.center[2]};
    const double bed_center[2]{data.center[0], data.center[1]};
    return model_camera_pose(view, center, data.radius, bed_center, true);
}

Wt::WMatrix4x4 toolpath_camera_matrix(const ToolpathPreviewData& data, ModelCameraView view)
{
    const ModelCameraPose pose = toolpath_camera_pose(data, view);
    Wt::WMatrix4x4 matrix;
    matrix.lookAt(pose.eye.x, pose.eye.y, pose.eye.z, pose.target.x, pose.target.y, pose.target.z, pose.up.x,
                  pose.up.y, pose.up.z);
    return matrix;
}

} // namespace

ToolpathViewport::ToolpathViewport(std::shared_ptr<const ToolpathPreviewData> data, ModelCameraView camera_view)
    : m_data(std::move(data)), m_camera_view(camera_view), m_visible_layer(static_cast<int>(m_data->max_layer))
{
    m_handler_pose = toolpath_camera_pose(*m_data, m_camera_view);
    addStyleClass("model-viewport toolpath-viewport");
    resize(760, 480);
    addJavaScriptMatrix4(m_camera_matrix);
    setAlternativeContent(std::make_unique<Wt::WText>("WebGL is required to show toolpaths.",
                                                        Wt::TextFormat::Plain));
}

void ToolpathViewport::initializeGL()
{
    m_handler_pose = toolpath_camera_pose(*m_data, m_camera_view);
    const Wt::WMatrix4x4 camera = toolpath_camera_matrix(*m_data, m_camera_view);
    initJavaScriptMatrix4(m_camera_matrix);
    setJavaScriptMatrix4(m_camera_matrix, camera);
    setClientSideLookAtHandler(m_camera_matrix, m_handler_pose.target.x, m_handler_pose.target.y,
                               m_handler_pose.target.z, m_handler_pose.up.x, m_handler_pose.up.y,
                               m_handler_pose.up.z, 0.005, 0.005);
    m_camera_dirty = false;
    m_handler_dirty = false;

    const Shader fragment = createShader(FRAGMENT_SHADER);
    shaderSource(fragment, fragment_shader);
    compileShader(fragment);
    const Shader vertex = createShader(VERTEX_SHADER);
    shaderSource(vertex, vertex_shader);
    compileShader(vertex);
    m_program = createProgram();
    attachShader(m_program, vertex);
    attachShader(m_program, fragment);
    linkProgram(m_program);
    useProgram(m_program);

    m_position_attribute = getAttribLocation(m_program, "a_vertex_position");
    m_color_attribute    = getAttribLocation(m_program, "a_vertex_color");
    m_layer_attribute    = getAttribLocation(m_program, "a_layer");
    m_path_kind_attribute = getAttribLocation(m_program, "a_path_kind");
    m_feature_attribute = getAttribLocation(m_program, "a_feature_kind");
    m_speed_attribute = getAttribLocation(m_program, "a_speed");
    m_flow_attribute = getAttribLocation(m_program, "a_flow");
    m_acceleration_attribute = getAttribLocation(m_program, "a_acceleration");
    m_temperature_attribute = getAttribLocation(m_program, "a_temperature");
    m_layer_time_attribute = getAttribLocation(m_program, "a_layer_time");
    enableVertexAttribArray(m_position_attribute);
    enableVertexAttribArray(m_color_attribute);
    enableVertexAttribArray(m_layer_attribute);
    enableVertexAttribArray(m_path_kind_attribute);
    enableVertexAttribArray(m_feature_attribute);
    enableVertexAttribArray(m_speed_attribute);
    enableVertexAttribArray(m_flow_attribute);
    enableVertexAttribArray(m_acceleration_attribute);
    enableVertexAttribArray(m_temperature_attribute);
    enableVertexAttribArray(m_layer_time_attribute);
    m_projection  = getUniformLocation(m_program, "u_projection");
    m_camera      = getUniformLocation(m_program, "u_camera");
    m_model       = getUniformLocation(m_program, "u_model");
    m_max_layer   = getUniformLocation(m_program, "u_max_layer");
    m_min_layer_location = getUniformLocation(m_program, "u_min_layer");
    m_draw_mode   = getUniformLocation(m_program, "u_draw_mode");
    m_show_travels_location = getUniformLocation(m_program, "u_show_travels");
    m_show_supports_location = getUniformLocation(m_program, "u_show_supports");
    m_show_walls_location = getUniformLocation(m_program, "u_show_walls");
    m_show_infill_location = getUniformLocation(m_program, "u_show_infill");
    m_show_adhesion_location = getUniformLocation(m_program, "u_show_adhesion");
    m_color_mode_location = getUniformLocation(m_program, "u_color_mode");
    m_max_speed_location = getUniformLocation(m_program, "u_max_speed");
    m_max_flow_location = getUniformLocation(m_program, "u_max_flow");
    m_max_acceleration_location = getUniformLocation(m_program, "u_max_acceleration");
    m_max_temperature_location = getUniformLocation(m_program, "u_max_temperature");
    m_max_layer_time_location = getUniformLocation(m_program, "u_max_layer_time");
    m_min_height_location = getUniformLocation(m_program, "u_min_height");
    m_max_height_location = getUniformLocation(m_program, "u_max_height");
    m_clip_enabled_location = getUniformLocation(m_program, "u_clip_enabled");
    m_clip_height_location = getUniformLocation(m_program, "u_clip_height");

    m_segment_buffer = createBuffer();
    disable(DEPTH_TEST);
    bindBuffer(ARRAY_BUFFER, m_segment_buffer);
    bufferDatafv(ARRAY_BUFFER, m_data->segments.begin(), m_data->segments.end(), STATIC_DRAW, true);
    m_extrusion_buffer = createBuffer();
    bindBuffer(ARRAY_BUFFER, m_extrusion_buffer);
    bufferDatafv(ARRAY_BUFFER, m_data->extrusion_triangles.begin(), m_data->extrusion_triangles.end(), STATIC_DRAW, true);
    clearColor(0.043, 0.067, 0.090, 1.0);
    clearDepth(1);
    enable(DEPTH_TEST);
    depthFunc(LEQUAL);
    disable(CULL_FACE);
}

void ToolpathViewport::set_camera_view(ModelCameraView view)
{
    m_camera_view = view;
    m_camera_dirty = true;
    m_handler_dirty = true;
    if (m_camera_matrix.initialized())
        repaintGL(Wt::GLClientSideRenderer::UPDATE_GL | Wt::GLClientSideRenderer::PAINT_GL);
}

void ToolpathViewport::resizeGL(int width, int height)
{
    viewport(0, 0, width, height);
    Wt::WMatrix4x4 projection;
    projection.perspective(42.0, static_cast<double>(std::max(width, 1)) / std::max(height, 1),
                           std::max(m_data->radius / 100.0, 0.01), std::max(m_data->radius * 20.0, 10.0));
    uniformMatrix4(m_projection, projection);
}

void ToolpathViewport::updateGL()
{
    if (m_camera_dirty) {
        m_handler_pose = toolpath_camera_pose(*m_data, m_camera_view);
        setJavaScriptMatrix4(m_camera_matrix, toolpath_camera_matrix(*m_data, m_camera_view));
        m_camera_dirty = false;
        m_handler_dirty = true;
    }
    if (m_handler_dirty) {
        setClientSideLookAtHandler(m_camera_matrix, m_handler_pose.target.x, m_handler_pose.target.y,
                                   m_handler_pose.target.z, m_handler_pose.up.x, m_handler_pose.up.y,
                                   m_handler_pose.up.z, 0.005, 0.005);
        m_handler_dirty = false;
    }
    uniform1f(m_max_layer, static_cast<double>(m_visible_layer));
    uniform1f(m_min_layer_location, static_cast<double>(m_min_layer));
    uniform1f(m_show_travels_location, m_show_travels ? 1.0 : 0.0);
    uniform1f(m_show_supports_location, m_show_supports ? 1.0 : 0.0);
    uniform1f(m_show_walls_location, m_show_walls ? 1.0 : 0.0);
    uniform1f(m_show_infill_location, m_show_infill ? 1.0 : 0.0);
    uniform1f(m_show_adhesion_location, m_show_adhesion ? 1.0 : 0.0);
    uniform1f(m_color_mode_location, static_cast<double>(m_color_mode));
    uniform1f(m_max_speed_location, static_cast<double>(m_data->max_speed));
    uniform1f(m_max_flow_location, static_cast<double>(m_data->max_flow));
    uniform1f(m_max_acceleration_location, static_cast<double>(m_data->max_acceleration));
    uniform1f(m_max_temperature_location, static_cast<double>(m_data->max_temperature));
    uniform1f(m_max_layer_time_location, static_cast<double>(m_data->max_layer_time));
    uniform1f(m_min_height_location, static_cast<double>(m_data->min_height));
    uniform1f(m_max_height_location, static_cast<double>(m_data->max_height));
    uniform1f(m_clip_enabled_location, m_section_enabled ? 1.0 : 0.0);
    uniform1f(m_clip_height_location, m_section_height);
}

void ToolpathViewport::paintGL()
{
    clear(COLOR_BUFFER_BIT | DEPTH_BUFFER_BIT);
    useProgram(m_program);
    uniformMatrix4(m_camera, m_camera_matrix);
    const Wt::WMatrix4x4 model;
    uniformMatrix4(m_model, model);
    uniform1f(m_max_layer, static_cast<double>(m_visible_layer));
    uniform1f(m_min_layer_location, static_cast<double>(m_min_layer));
    uniform1f(m_show_travels_location, m_show_travels ? 1.0 : 0.0);
    uniform1f(m_show_supports_location, m_show_supports ? 1.0 : 0.0);
    uniform1f(m_show_walls_location, m_show_walls ? 1.0 : 0.0);
    uniform1f(m_show_infill_location, m_show_infill ? 1.0 : 0.0);
    uniform1f(m_show_adhesion_location, m_show_adhesion ? 1.0 : 0.0);
    uniform1f(m_color_mode_location, static_cast<double>(m_color_mode));
    uniform1f(m_max_speed_location, static_cast<double>(m_data->max_speed));
    uniform1f(m_max_flow_location, static_cast<double>(m_data->max_flow));
    uniform1f(m_max_acceleration_location, static_cast<double>(m_data->max_acceleration));
    uniform1f(m_max_temperature_location, static_cast<double>(m_data->max_temperature));
    uniform1f(m_max_layer_time_location, static_cast<double>(m_data->max_layer_time));
    uniform1f(m_min_height_location, static_cast<double>(m_data->min_height));
    uniform1f(m_max_height_location, static_cast<double>(m_data->max_height));
    uniform1f(m_clip_enabled_location, m_section_enabled ? 1.0 : 0.0);
    uniform1f(m_clip_height_location, m_section_height);

    if (!m_data->extrusion_triangles.empty()) {
        bindBuffer(ARRAY_BUFFER, m_extrusion_buffer);
        vertexAttribPointer(m_position_attribute, 3, FLOAT, false, 14 * sizeof(float), 0);
        vertexAttribPointer(m_color_attribute, 3, FLOAT, false, 14 * sizeof(float), 3 * sizeof(float));
        vertexAttribPointer(m_layer_attribute, 1, FLOAT, false, 14 * sizeof(float), 6 * sizeof(float));
        vertexAttribPointer(m_path_kind_attribute, 1, FLOAT, false, 14 * sizeof(float), 7 * sizeof(float));
        vertexAttribPointer(m_feature_attribute, 1, FLOAT, false, 14 * sizeof(float), 8 * sizeof(float));
        vertexAttribPointer(m_speed_attribute, 1, FLOAT, false, 14 * sizeof(float), 9 * sizeof(float));
        vertexAttribPointer(m_flow_attribute, 1, FLOAT, false, 14 * sizeof(float), 10 * sizeof(float));
        vertexAttribPointer(m_acceleration_attribute, 1, FLOAT, false, 14 * sizeof(float), 11 * sizeof(float));
        vertexAttribPointer(m_temperature_attribute, 1, FLOAT, false, 14 * sizeof(float), 12 * sizeof(float));
        vertexAttribPointer(m_layer_time_attribute, 1, FLOAT, false, 14 * sizeof(float), 13 * sizeof(float));
        uniform1f(m_draw_mode, 1.0);
        drawArrays(TRIANGLES, 0, static_cast<int>(m_data->extrusion_triangles.size() / 14));
    }

    bindBuffer(ARRAY_BUFFER, m_segment_buffer);
    vertexAttribPointer(m_position_attribute, 3, FLOAT, false, 14 * sizeof(float), 0);
    vertexAttribPointer(m_color_attribute, 3, FLOAT, false, 14 * sizeof(float), 3 * sizeof(float));
    vertexAttribPointer(m_layer_attribute, 1, FLOAT, false, 14 * sizeof(float), 6 * sizeof(float));
    vertexAttribPointer(m_path_kind_attribute, 1, FLOAT, false, 14 * sizeof(float), 7 * sizeof(float));
    vertexAttribPointer(m_feature_attribute, 1, FLOAT, false, 14 * sizeof(float), 8 * sizeof(float));
    vertexAttribPointer(m_speed_attribute, 1, FLOAT, false, 14 * sizeof(float), 9 * sizeof(float));
    vertexAttribPointer(m_flow_attribute, 1, FLOAT, false, 14 * sizeof(float), 10 * sizeof(float));
    vertexAttribPointer(m_acceleration_attribute, 1, FLOAT, false, 14 * sizeof(float), 11 * sizeof(float));
    vertexAttribPointer(m_temperature_attribute, 1, FLOAT, false, 14 * sizeof(float), 12 * sizeof(float));
    vertexAttribPointer(m_layer_time_attribute, 1, FLOAT, false, 14 * sizeof(float), 13 * sizeof(float));
    uniform1f(m_draw_mode, m_data->extrusion_triangles.empty() ? 0.0 : 2.0);
    drawArrays(LINES, 0, static_cast<int>(m_data->segment_count * 2));
    enable(DEPTH_TEST);
}

void ToolpathViewport::setVisibleLayer(int layer)
{
    setVisibleRange(0, layer);
}

void ToolpathViewport::setVisibleRange(int first_layer, int last_layer)
{
    const int maximum = static_cast<int>(m_data->max_layer);
    m_min_layer = std::clamp(first_layer, 0, maximum);
    m_visible_layer = std::clamp(last_layer, m_min_layer, maximum);
    repaintGL(Wt::GLClientSideRenderer::PAINT_GL | Wt::GLClientSideRenderer::UPDATE_GL);
}

void ToolpathViewport::setShowTravels(bool show)
{
    m_show_travels = show;
    repaintGL(Wt::GLClientSideRenderer::PAINT_GL | Wt::GLClientSideRenderer::UPDATE_GL);
}

void ToolpathViewport::setShowSupports(bool show)
{
    m_show_supports = show;
    repaintGL(Wt::GLClientSideRenderer::PAINT_GL | Wt::GLClientSideRenderer::UPDATE_GL);
}

void ToolpathViewport::setShowWalls(bool show)
{
    m_show_walls = show;
    repaintGL(Wt::GLClientSideRenderer::PAINT_GL | Wt::GLClientSideRenderer::UPDATE_GL);
}

void ToolpathViewport::setShowInfill(bool show)
{
    m_show_infill = show;
    repaintGL(Wt::GLClientSideRenderer::PAINT_GL | Wt::GLClientSideRenderer::UPDATE_GL);
}

void ToolpathViewport::setShowAdhesion(bool show)
{
    m_show_adhesion = show;
    repaintGL(Wt::GLClientSideRenderer::PAINT_GL | Wt::GLClientSideRenderer::UPDATE_GL);
}

void ToolpathViewport::setColorMode(int mode)
{
    m_color_mode = std::clamp(mode, 0, 8);
    repaintGL(Wt::GLClientSideRenderer::PAINT_GL | Wt::GLClientSideRenderer::UPDATE_GL);
}

void ToolpathViewport::set_section_view(bool enabled, double height)
{
    if (!std::isfinite(height))
        return;
    m_section_enabled = enabled;
    m_section_height = height;
    repaintGL(Wt::GLClientSideRenderer::PAINT_GL | Wt::GLClientSideRenderer::UPDATE_GL);
}

} // namespace orca::web
