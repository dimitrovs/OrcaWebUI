#include "ModelViewport.hpp"

#include <Wt/WApplication.h>
#include <Wt/WMatrix4x4.h>
#include <Wt/WText.h>

#include <algorithm>
#include <charconv>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace orca::web {
namespace {

constexpr const char* fragment_shader = R"GLSL(
#ifdef GL_ES
precision highp float;
#endif
varying vec3 v_lighting;
varying vec3 v_world_position;
uniform vec3 u_base_color;
uniform float u_alpha;
uniform float u_unlit;
uniform float u_clip_enabled;
uniform float u_clip_height;
void main() {
    if (u_clip_enabled > 0.5 && v_world_position.z > u_clip_height + 0.001) discard;
    gl_FragColor = vec4(mix(u_base_color * v_lighting, u_base_color, u_unlit), u_alpha);
}
)GLSL";

constexpr const char* vertex_shader = R"GLSL(
attribute vec3 a_vertex_position;
attribute vec3 a_vertex_normal;
uniform mat4 u_projection;
uniform mat4 u_camera;
uniform mat4 u_model;
varying vec3 v_lighting;
varying vec3 v_world_position;
void main() {
    vec4 world_position = u_model * vec4(a_vertex_position, 1.0);
    v_world_position = world_position.xyz;
    gl_Position = u_projection * u_camera * world_position;
    vec3 normal = normalize((mat3(u_camera) * mat3(u_model)) * a_vertex_normal);
    vec3 light = normalize(vec3(0.45, -0.65, 0.8));
    float direct = abs(dot(normal, light));
    v_lighting = vec3(0.28 + direct * 0.72);
}
)GLSL";

ModelCameraPose camera_pose(const ModelPreviewData& data, ModelCameraView view)
{
    const double center[3]{data.center[0], data.center[1], data.center[2]};
    const double bed_center[2]{data.bed_center[0], data.bed_center[1]};
    return model_camera_pose(view, center, data.radius, bed_center, data.bed_vertex_count > 0);
}

Wt::WMatrix4x4 camera_matrix(const ModelPreviewData& data, ModelCameraView view)
{
    const ModelCameraPose pose = camera_pose(data, view);
    Wt::WMatrix4x4 matrix;
    matrix.lookAt(pose.eye.x, pose.eye.y, pose.eye.z, pose.target.x, pose.target.y, pose.target.z, pose.up.x,
                  pose.up.y, pose.up.z);
    return matrix;
}

Wt::WMatrix4x4 projection_matrix(const ModelPreviewData& data, int width, int height)
{
    Wt::WMatrix4x4 projection;
    projection.perspective(42.0, static_cast<double>(std::max(width, 1)) / std::max(height, 1),
                           std::max(data.radius / 100.0, 0.01), std::max(data.radius * 20.0, 10.0));
    return projection;
}

ModelPickMatrix4 column_major_values(const Wt::WMatrix4x4& matrix)
{
    ModelPickMatrix4 values{};
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row)
            values[static_cast<std::size_t>(column * 4 + row)] = matrix.at(row, column);
    }
    return values;
}

Wt::WMatrix4x4 matrix_from_values(const ModelPickMatrix4& values)
{
    Wt::WMatrix4x4 matrix;
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row)
            matrix(row, column) = values[static_cast<std::size_t>(column * 4 + row)];
    }
    return matrix;
}

bool parse_camera_matrix(const std::string& encoded, ModelPickMatrix4& matrix)
{
    std::size_t start = 0;
    for (std::size_t index = 0; index < matrix.size(); ++index) {
        const std::size_t comma = encoded.find(',', start);
        if ((index + 1 == matrix.size()) != (comma == std::string::npos))
            return false;
        const std::size_t end = comma == std::string::npos ? encoded.size() : comma;
        if (end == start)
            return false;
        const std::string value = encoded.substr(start, end - start);
        char* parsed_end = nullptr;
        errno = 0;
        const double number = std::strtod(value.c_str(), &parsed_end);
        if (errno != 0 || parsed_end != value.c_str() + value.size() || !std::isfinite(number) ||
            std::abs(number) > 1.0e15)
            return false;
        matrix[index] = number;
        start = end + 1;
    }
    return true;
}

std::string number(double value)
{
    std::ostringstream output;
    output.precision(17);
    output << value;
    return output.str();
}

} // namespace

ModelViewport::ModelViewport(std::shared_ptr<const ModelPreviewData> data, std::uint64_t selected_model_id,
                             ModelCameraView camera_view, PickCallback pick_callback, MoveCallback move_callback,
                             std::optional<ModelPickMatrix4> initial_camera)
    : m_data(std::move(data)),
      m_selected_model_id(selected_model_id),
      m_movable_model_ids(selected_model_id == 0 ? std::vector<std::uint64_t>{}
                                                 : std::vector<std::uint64_t>{selected_model_id}),
      m_camera_view(camera_view),
      m_pick_callback(std::move(pick_callback)),
      m_move_callback(std::move(move_callback)),
      m_initial_camera(std::move(initial_camera)),
      m_pick_signal(this, "pick"),
      m_move_signal(this, "move"),
      m_rotate_signal(this, "rotate"),
      m_scale_signal(this, "scale"),
      m_brush_signal(this, "brush")
{
    m_handler_pose = camera_pose(*m_data, m_camera_view);
    update_selection_pivot();
    addStyleClass("model-viewport");
    resize(760, 480);
    addJavaScriptMatrix4(m_camera_matrix);
    addJavaScriptMatrix4(m_projection_js);
    addJavaScriptMatrix4(m_model_matrix);
    setAlternativeContent(std::make_unique<Wt::WText>("WebGL is required to show the 3D model.",
                                                        Wt::TextFormat::Plain));
    m_pick_signal.connect([this](std::string camera, int x, int y, int additive) {
        if (!m_data || !m_pick_callback)
            return;
        ModelPickMatrix4 camera_values{};
        if (!parse_camera_matrix(camera, camera_values))
            return;
        const std::optional<ModelPickHit> hit =
            pick_model(*m_data, camera_values, m_projection_matrix, m_viewport_width,
                       m_viewport_height, x, y);
        if (m_tool == ViewportTool::lay_on_face && m_face_callback) {
            m_face_callback(hit ? *hit : ModelPickHit{}, camera_values);
            return;
        }
        m_pick_callback(hit ? *hit : ModelPickHit{}, additive != 0);
    });
    m_brush_signal.connect([this](std::string camera, std::string points) {
        if (!m_data || !m_brush_callback)
            return;
        ModelPickMatrix4 camera_values{};
        if (!parse_camera_matrix(camera, camera_values))
            return;
        std::vector<ModelPickHit> hits;
        std::size_t start = 0;
        while (start < points.size()) {
            const std::size_t end = points.find(';', start);
            const std::string_view item(points.data() + start,
                                        (end == std::string::npos ? points.size() : end) - start);
            const std::size_t comma = item.find(',');
            int x = 0;
            int y = 0;
            const auto x_result = comma == std::string_view::npos
                                      ? std::from_chars(item.data(), item.data() + item.size(), x)
                                      : std::from_chars(item.data(), item.data() + comma, x);
            const auto y_result = comma == std::string_view::npos
                                      ? std::from_chars(item.data(), item.data(), y)
                                      : std::from_chars(item.data() + comma + 1, item.data() + item.size(), y);
            if (comma != std::string_view::npos && x_result.ec == std::errc{} &&
                x_result.ptr == item.data() + comma && y_result.ec == std::errc{} &&
                y_result.ptr == item.data() + item.size()) {
                const std::optional<ModelPickHit> hit =
                    pick_model(*m_data, camera_values, m_projection_matrix, m_viewport_width,
                               m_viewport_height, x, y);
                if (hit && hit->modifier_kind == 0)
                    hits.push_back(*hit);
            }
            if (end == std::string::npos)
                break;
            start = end + 1;
        }
        if (!hits.empty())
            m_brush_callback(std::move(hits));
    });
    m_move_signal.connect([this](std::string camera, double x_mm, double y_mm) {
        ModelPickMatrix4 camera_values{};
        const bool accepted = parse_camera_matrix(camera, camera_values) && std::isfinite(x_mm) &&
                              std::isfinite(y_mm) && std::abs(x_mm) <= 10000.0 && std::abs(y_mm) <= 10000.0 &&
                              m_move_callback && m_move_callback(x_mm, y_mm, camera_values);
        if (!accepted)
            reset_client_transform();
    });
    m_rotate_signal.connect([this](std::string camera, double degrees) {
        ModelPickMatrix4 camera_values{};
        const bool accepted = parse_camera_matrix(camera, camera_values) && std::isfinite(degrees) &&
                              std::abs(degrees) <= 3600.0 && m_rotate_callback &&
                              m_rotate_callback(degrees, camera_values);
        if (!accepted)
            reset_client_transform();
    });
    m_scale_signal.connect([this](std::string camera, double factor) {
        ModelPickMatrix4 camera_values{};
        const bool accepted = parse_camera_matrix(camera, camera_values) && std::isfinite(factor) &&
                              factor > 0.001 && factor <= 1000.0 && m_scale_callback &&
                              m_scale_callback(factor, camera_values);
        if (!accepted)
            reset_client_transform();
    });
}

void ModelViewport::initializeGL()
{
    m_handler_pose = camera_pose(*m_data, m_camera_view);
    const Wt::WMatrix4x4 camera =
        m_initial_camera ? matrix_from_values(*m_initial_camera) : camera_matrix(*m_data, m_camera_view);
    initJavaScriptMatrix4(m_camera_matrix);
    setJavaScriptMatrix4(m_camera_matrix, camera);
    const Wt::WMatrix4x4 projection = projection_matrix(*m_data, m_viewport_width, m_viewport_height);
    m_projection_matrix = column_major_values(projection);
    initJavaScriptMatrix4(m_projection_js);
    setJavaScriptMatrix4(m_projection_js, projection);
    initJavaScriptMatrix4(m_model_matrix);
    setJavaScriptMatrix4(m_model_matrix, Wt::WMatrix4x4());
    install_mouse_handler();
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
    m_normal_attribute   = getAttribLocation(m_program, "a_vertex_normal");
    enableVertexAttribArray(m_position_attribute);
    enableVertexAttribArray(m_normal_attribute);
    m_projection     = getUniformLocation(m_program, "u_projection");
    m_camera         = getUniformLocation(m_program, "u_camera");
    m_model          = getUniformLocation(m_program, "u_model");
    m_color          = getUniformLocation(m_program, "u_base_color");
    m_alpha          = getUniformLocation(m_program, "u_alpha");
    m_unlit          = getUniformLocation(m_program, "u_unlit");
    m_clip_enabled   = getUniformLocation(m_program, "u_clip_enabled");
    m_clip_height    = getUniformLocation(m_program, "u_clip_height");

    m_vertex_buffer = createBuffer();
    bindBuffer(ARRAY_BUFFER, m_vertex_buffer);
    bufferDatafv(ARRAY_BUFFER, m_data->vertices.begin(), m_data->vertices.end(), STATIC_DRAW, true);
    m_measurement_buffer = createBuffer();
    if (!m_measurement_vertices.empty()) {
        bindBuffer(ARRAY_BUFFER, m_measurement_buffer);
        bufferDatafv(ARRAY_BUFFER, m_measurement_vertices.begin(), m_measurement_vertices.end(), DYNAMIC_DRAW, true);
    }
    m_measurement_dirty = false;
    m_brim_ear_buffer = createBuffer();
    if (!m_brim_ear_vertices.empty()) {
        bindBuffer(ARRAY_BUFFER, m_brim_ear_buffer);
        bufferDatafv(ARRAY_BUFFER, m_brim_ear_vertices.begin(), m_brim_ear_vertices.end(), DYNAMIC_DRAW, true);
    }
    m_brim_ear_dirty = false;
    m_section_buffer = createBuffer();
    if (!m_section_vertices.empty()) {
        bindBuffer(ARRAY_BUFFER, m_section_buffer);
        bufferDatafv(ARRAY_BUFFER, m_section_vertices.begin(), m_section_vertices.end(), DYNAMIC_DRAW, true);
    }
    m_section_dirty = false;

    clearColor(0.043, 0.067, 0.090, 1.0);
    clearDepth(1);
    enable(DEPTH_TEST);
    depthFunc(LEQUAL);
    disable(CULL_FACE);
}

void ModelViewport::updateGL()
{
    if (m_camera_dirty) {
        m_handler_pose = camera_pose(*m_data, m_camera_view);
        setJavaScriptMatrix4(m_camera_matrix, camera_matrix(*m_data, m_camera_view));
        m_camera_dirty = false;
        m_handler_dirty = true;
    }
    if (m_handler_dirty) {
        install_mouse_handler();
        m_handler_dirty = false;
    }
    if (m_measurement_dirty) {
        if (!m_measurement_vertices.empty()) {
            bindBuffer(ARRAY_BUFFER, m_measurement_buffer);
            bufferDatafv(ARRAY_BUFFER, m_measurement_vertices.begin(), m_measurement_vertices.end(), DYNAMIC_DRAW,
                         true);
        }
        m_measurement_dirty = false;
    }
    if (m_brim_ear_dirty) {
        if (!m_brim_ear_vertices.empty()) {
            bindBuffer(ARRAY_BUFFER, m_brim_ear_buffer);
            bufferDatafv(ARRAY_BUFFER, m_brim_ear_vertices.begin(), m_brim_ear_vertices.end(), DYNAMIC_DRAW, true);
        }
        m_brim_ear_dirty = false;
    }
    if (m_section_dirty) {
        if (!m_section_vertices.empty()) {
            bindBuffer(ARRAY_BUFFER, m_section_buffer);
            bufferDatafv(ARRAY_BUFFER, m_section_vertices.begin(), m_section_vertices.end(), DYNAMIC_DRAW, true);
        }
        m_section_dirty = false;
    }
}

void ModelViewport::set_camera_view(ModelCameraView view)
{
    m_camera_view = view;
    m_camera_dirty = true;
    m_handler_dirty = true;
    if (m_camera_matrix.initialized())
        repaintGL(Wt::GLClientSideRenderer::UPDATE_GL | Wt::GLClientSideRenderer::PAINT_GL);
}

void ModelViewport::set_selected_model_id(std::uint64_t model_id)
{
    if (m_selected_model_id == model_id && (model_id == 0 || m_movable_model_ids == std::vector<std::uint64_t>{model_id}))
        return;
    m_selected_model_id = model_id;
    if (m_movable_model_ids.size() <= 1)
        m_movable_model_ids = model_id == 0 ? std::vector<std::uint64_t>{} : std::vector<std::uint64_t>{model_id};
    update_selection_pivot();
    m_handler_dirty = transform_tool();
    if (m_camera_matrix.initialized()) {
        const auto flags = Wt::GLClientSideRenderer::PAINT_GL |
                           (m_handler_dirty ? Wt::GLClientSideRenderer::UPDATE_GL
                                            : Wt::GLClientSideRenderer::PAINT_GL);
        repaintGL(flags);
    }
}

void ModelViewport::set_selection(std::uint64_t focused_model_id, const std::vector<std::uint64_t>& movable_model_ids)
{
    if (m_selected_model_id == focused_model_id && m_movable_model_ids == movable_model_ids)
        return;
    m_selected_model_id = focused_model_id;
    m_movable_model_ids = movable_model_ids;
    update_selection_pivot();
    m_handler_dirty = transform_tool();
    if (m_camera_matrix.initialized()) {
        const auto flags = Wt::GLClientSideRenderer::PAINT_GL |
                           (m_handler_dirty ? Wt::GLClientSideRenderer::UPDATE_GL
                                            : Wt::GLClientSideRenderer::PAINT_GL);
        repaintGL(flags);
    }
}

void ModelViewport::set_transform_callbacks(TransformCallback rotate_callback, TransformCallback scale_callback)
{
    m_rotate_callback = std::move(rotate_callback);
    m_scale_callback = std::move(scale_callback);
}

void ModelViewport::set_face_callback(FaceCallback face_callback)
{
    m_face_callback = std::move(face_callback);
}

void ModelViewport::set_brush_callback(BrushCallback brush_callback)
{
    m_brush_callback = std::move(brush_callback);
}

void ModelViewport::set_paint_brush(bool enabled)
{
    if (m_paint_brush == enabled)
        return;
    m_paint_brush = enabled;
    m_handler_dirty = true;
    if (m_camera_matrix.initialized())
        repaintGL(Wt::GLClientSideRenderer::UPDATE_GL | Wt::GLClientSideRenderer::PAINT_GL);
}

void ModelViewport::set_tool(ViewportTool tool)
{
    if (m_tool == tool)
        return;
    m_tool = tool;
    removeStyleClass("move-tool");
    removeStyleClass("rotate-tool");
    removeStyleClass("scale-tool");
    removeStyleClass("measure-tool");
    removeStyleClass("lay-on-face-tool");
    removeStyleClass("brim-ears-tool");
    removeStyleClass("paint-tool");
    removeStyleClass("text-emboss-tool");
    if (tool == ViewportTool::move)
        addStyleClass("move-tool");
    else if (tool == ViewportTool::rotate)
        addStyleClass("rotate-tool");
    else if (tool == ViewportTool::scale)
        addStyleClass("scale-tool");
    else if (tool == ViewportTool::measure)
        addStyleClass("measure-tool");
    else if (tool == ViewportTool::lay_on_face)
        addStyleClass("lay-on-face-tool");
    else if (tool == ViewportTool::brim_ears)
        addStyleClass("brim-ears-tool");
    else if (tool == ViewportTool::paint)
        addStyleClass("paint-tool");
    else if (tool == ViewportTool::text_emboss)
        addStyleClass("text-emboss-tool");
    m_handler_dirty = true;
    if (m_camera_matrix.initialized())
        repaintGL(Wt::GLClientSideRenderer::UPDATE_GL | Wt::GLClientSideRenderer::PAINT_GL);
}

void ModelViewport::set_move_selected(bool enabled)
{
    set_tool(enabled ? ViewportTool::move : ViewportTool::none);
}

void ModelViewport::set_measurement_points(const std::vector<std::array<double, 3>>& points)
{
    if (m_measurement_points == points)
        return;
    m_measurement_points = points;
    rebuild_measurement_vertices();
    m_measurement_dirty = true;
    if (m_camera_matrix.initialized())
        repaintGL(Wt::GLClientSideRenderer::UPDATE_GL | Wt::GLClientSideRenderer::PAINT_GL);
}

void ModelViewport::set_brim_ear_points(const std::vector<std::array<double, 3>>& points)
{
    if (m_brim_ear_points == points)
        return;
    m_brim_ear_points = points;
    rebuild_brim_ear_vertices();
    m_brim_ear_dirty = true;
    if (m_camera_matrix.initialized())
        repaintGL(Wt::GLClientSideRenderer::UPDATE_GL | Wt::GLClientSideRenderer::PAINT_GL);
}

void ModelViewport::set_section_view(bool enabled, double height)
{
    if (!std::isfinite(height))
        return;
    if (m_section_enabled == enabled && m_section_height == height)
        return;
    m_section_enabled = enabled;
    m_section_height = height;
    rebuild_section_vertices();
    m_section_dirty = true;
    if (m_camera_matrix.initialized())
        repaintGL(Wt::GLClientSideRenderer::UPDATE_GL | Wt::GLClientSideRenderer::PAINT_GL);
}

void ModelViewport::rebuild_measurement_vertices()
{
    m_measurement_vertices.clear();
    auto add_vertex = [&](const std::array<double, 3>& point) {
        m_measurement_vertices.insert(m_measurement_vertices.end(), {static_cast<float>(point[0]),
                                                                     static_cast<float>(point[1]),
                                                                     static_cast<float>(point[2]), 0.0f, 0.0f, 1.0f});
    };
    auto add_line = [&](const std::array<double, 3>& first, const std::array<double, 3>& second) {
        add_vertex(first);
        add_vertex(second);
    };
    constexpr double marker = 4.0;
    for (const std::array<double, 3>& point : m_measurement_points) {
        add_line({point[0] - marker, point[1], point[2]}, {point[0] + marker, point[1], point[2]});
        add_line({point[0], point[1] - marker, point[2]}, {point[0], point[1] + marker, point[2]});
        add_line({point[0], point[1], point[2] - marker}, {point[0], point[1], point[2] + marker});
    }
    if (m_measurement_points.size() >= 2)
        add_line(m_measurement_points[0], m_measurement_points[1]);
}

void ModelViewport::rebuild_brim_ear_vertices()
{
    m_brim_ear_vertices.clear();
    const std::size_t max_points = 4096;
    if (m_brim_ear_points.size() > max_points)
        return;
    auto add_vertex = [&](const std::array<double, 3>& point) {
        m_brim_ear_vertices.insert(m_brim_ear_vertices.end(), {static_cast<float>(point[0]),
                                                               static_cast<float>(point[1]),
                                                               static_cast<float>(point[2]), 0.0f, 0.0f, 1.0f});
    };
    auto add_line = [&](const std::array<double, 3>& first, const std::array<double, 3>& second) {
        add_vertex(first);
        add_vertex(second);
    };
    for (const std::array<double, 3>& point : m_brim_ear_points) {
        const double z = std::max(point[2], 0.0) + 0.25;
        const double height = z + 5.0;
        add_line({point[0], point[1], z}, {point[0], point[1], height});
        add_line({point[0] - 1.5, point[1], height}, {point[0] + 1.5, point[1], height});
        add_line({point[0], point[1] - 1.5, height}, {point[0], point[1] + 1.5, height});
        add_line({point[0] - 1.0, point[1] - 1.0, z}, {point[0] + 1.0, point[1] + 1.0, z});
        add_line({point[0] - 1.0, point[1] + 1.0, z}, {point[0] + 1.0, point[1] - 1.0, z});
    }
}

void ModelViewport::rebuild_section_vertices()
{
    m_section_vertices.clear();
    if (!m_section_enabled || !m_data)
        return;
    constexpr std::size_t max_vertices = 400000;
    const double height = m_section_height;
    auto add_vertex = [&](const std::array<double, 3>& point) {
        if (m_section_vertices.size() / 6 >= max_vertices)
            return;
        m_section_vertices.insert(m_section_vertices.end(), {static_cast<float>(point[0]),
                                                              static_cast<float>(point[1]),
                                                              static_cast<float>(point[2]), 0.0f, 0.0f, 1.0f});
    };
    auto add_line = [&](const std::array<double, 3>& first, const std::array<double, 3>& second) {
        add_vertex(first);
        add_vertex(second);
    };
    auto add_range = [&](std::size_t first_vertex, std::size_t vertex_count) {
        const std::size_t total_vertices = m_data->vertices.size() / 6;
        if (first_vertex > total_vertices || vertex_count > total_vertices - first_vertex)
            return;
        auto vertex = [&](std::size_t index) {
            const std::size_t offset = index * 6;
            return std::array<double, 3>{m_data->vertices[offset], m_data->vertices[offset + 1],
                                         m_data->vertices[offset + 2]};
        };
        const std::size_t end = first_vertex + vertex_count;
        for (std::size_t index = first_vertex; index + 2 < end; index += 3) {
            const std::array<double, 3> triangle[3]{vertex(index), vertex(index + 1), vertex(index + 2)};
            std::array<std::array<double, 3>, 3> crossings{};
            std::size_t crossing_count = 0;
            const auto append_crossing = [&](const std::array<double, 3>& point) {
                for (std::size_t existing = 0; existing < crossing_count; ++existing) {
                    const double dx = crossings[existing][0] - point[0];
                    const double dy = crossings[existing][1] - point[1];
                    const double dz = crossings[existing][2] - point[2];
                    if (dx * dx + dy * dy + dz * dz < 1.0e-10)
                        return;
                }
                if (crossing_count < crossings.size())
                    crossings[crossing_count++] = point;
            };
            for (std::size_t edge = 0; edge < 3; ++edge) {
                const std::array<double, 3>& first = triangle[edge];
                const std::array<double, 3>& second = triangle[(edge + 1) % 3];
                const double first_delta = first[2] - height;
                const double second_delta = second[2] - height;
                if (std::abs(first_delta) <= 1.0e-5)
                    append_crossing(first);
                if (first_delta * second_delta < -1.0e-10) {
                    const double factor = first_delta / (first_delta - second_delta);
                    append_crossing({first[0] + (second[0] - first[0]) * factor,
                                     first[1] + (second[1] - first[1]) * factor, height});
                }
            }
            if (crossing_count == 3) {
                add_line(crossings[0], crossings[1]);
                add_line(crossings[1], crossings[2]);
                add_line(crossings[2], crossings[0]);
            } else if (crossing_count >= 2) {
                add_line(crossings[0], crossings[1]);
            }
        }
    };
    for (const ModelPreviewRange& range : m_data->model_ranges)
        add_range(range.first_vertex, range.vertex_count);
    for (const ModelPreviewModifierRange& range : m_data->modifier_ranges)
        add_range(range.first_vertex, range.vertex_count);
}

void ModelViewport::update_selection_pivot()
{
    const auto center = m_data ? model_selection_center(*m_data, m_movable_model_ids) : std::nullopt;
    m_has_selection_pivot = center.has_value();
    m_selection_pivot = center.value_or(std::array<double, 3>{0.0, 0.0, 0.0});
}

bool ModelViewport::movable(std::uint64_t model_id) const
{
    return std::find(m_movable_model_ids.begin(), m_movable_model_ids.end(), model_id) != m_movable_model_ids.end();
}

bool ModelViewport::transform_tool() const
{
    return m_tool == ViewportTool::move || m_tool == ViewportTool::rotate || m_tool == ViewportTool::scale;
}

void ModelViewport::reset_client_transform()
{
    if (!m_model_matrix.initialized())
        return;
    auto* application = Wt::WApplication::instance();
    if (!application)
        return;
    application->doJavaScript("(function(){var m=" + m_model_matrix.jsRef() +
                              ";for(var i=0;i<16;i++)m[i]=(i%5===0?1:0);var r=" + jsRef() +
                              ";var o=r&&r.wtObj?r.wtObj:null;if(o&&o.ctx&&o.paintGL)o.paintGL();})();");
}

void ModelViewport::install_mouse_handler()
{
    const std::string emit_pick = m_pick_signal.createCall({"matrix.join(',')", "x", "y", "additive"});
    const std::string emit_brush = m_brush_signal.createCall({"matrix.join(',')", "points"});
    const std::string emit_move = m_move_signal.createCall({"matrix.join(',')", "value[0]", "value[1]"});
    const std::string emit_rotate = m_rotate_signal.createCall({"matrix.join(',')", "value"});
    const std::string emit_scale = m_scale_signal.createCall({"matrix.join(',')", "value"});
    const char* tool = "none";
    if (m_tool == ViewportTool::move)
        tool = "move";
    else if (m_tool == ViewportTool::rotate)
        tool = "rotate";
    else if (m_tool == ViewportTool::scale)
        tool = "scale";
    else if (m_tool == ViewportTool::measure)
        tool = "measure";
    else if (m_tool == ViewportTool::lay_on_face)
        tool = "lay_on_face";
    else if (m_tool == ViewportTool::paint && m_paint_brush)
        tool = "paint_brush";
    std::ostringstream handler;
    handler << R"JS((function(){
const matrix=)JS" << m_camera_matrix.jsRef()
            << R"JS(;
const projection=)JS" << m_projection_js.jsRef()
            << R"JS(;
const modelMatrix=)JS" << m_model_matrix.jsRef()
            << R"JS(;
const center=[)JS" << number(m_handler_pose.target.x) << "," << number(m_handler_pose.target.y) << ","
            << number(m_handler_pose.target.z)
            << R"JS(];
const up=[)JS" << number(m_handler_pose.up.x) << "," << number(m_handler_pose.up.y) << ","
            << number(m_handler_pose.up.z)
            << R"JS(];
const tool=')JS" << tool
            << R"JS(';
const pivot=[)JS" << number(m_selection_pivot[0]) << "," << number(m_selection_pivot[1]) << ","
            << number(m_selection_pivot[2])
            << R"JS(];
let delegate=null,target=null,pointer=null,moved=false,drag=null,paintStroke=null;
function begin(x,y){pointer={x:x,y:y};moved=false;}
function movedTooFar(x,y){if(pointer&&Math.hypot(x-pointer.x,y-pointer.y)>6)moved=true;}
function canvasPoint(o,clientX,clientY){
 const r=o.getBoundingClientRect();if(!r.width||!r.height)return null;
 const x=Math.round((clientX-r.left)*o.width/r.width);
 const y=Math.round((clientY-r.top)*o.height/r.height);
 if(x<0||y<0||x>=o.width||y>=o.height)return null;
 return [x,y];
}
function pick(o,clientX,clientY,additive){
 const p=canvasPoint(o,clientX,clientY);if(!p)return;
 const x=p[0],y=p[1];
 )JS" << emit_pick << R"JS(
}
function emitBrush(points){
 )JS" << emit_brush << R"JS(
}
function addPaintPoint(o,clientX,clientY){
 if(!paintStroke)return;
 const p=canvasPoint(o,clientX,clientY);if(!p)return;
 const last=paintStroke[paintStroke.length-1];
 if(!last||Math.hypot(p[0]-last[0],p[1]-last[1])>=2)paintStroke.push(p);
}
function finishPaint(){
 if(!paintStroke)return false;
 const points=paintStroke.map(p=>p[0]+','+p[1]).join(';');
 paintStroke=null;
 if(points.length)emitBrush(points);
 return true;
}
function multiply(a,b){
 const out=new Array(16).fill(0);
 for(let c=0;c<4;c++)for(let r=0;r<4;r++)for(let k=0;k<4;k++)out[c*4+r]+=a[k*4+r]*b[c*4+k];
 return out;
}
function invert(m){
 const rows=[];
 for(let r=0;r<4;r++)rows.push([m[r],m[4+r],m[8+r],m[12+r],r===0?1:0,r===1?1:0,r===2?1:0,r===3?1:0]);
 for(let c=0;c<4;c++){
  let p=c;for(let r=c+1;r<4;r++)if(Math.abs(rows[r][c])>Math.abs(rows[p][c]))p=r;
  if(Math.abs(rows[p][c])<1e-12)return null;
  if(p!==c){const row=rows[p];rows[p]=rows[c];rows[c]=row;}
  const d=rows[c][c];for(let i=0;i<8;i++)rows[c][i]/=d;
  for(let r=0;r<4;r++)if(r!==c){const f=rows[r][c];if(!f)continue;for(let i=0;i<8;i++)rows[r][i]-=f*rows[c][i];}
 }
 const out=new Array(16);for(let c=0;c<4;c++)for(let r=0;r<4;r++)out[c*4+r]=rows[r][c+4];
 return out;
}
function transform(m,p){
 return [m[0]*p[0]+m[4]*p[1]+m[8]*p[2]+m[12]*p[3],m[1]*p[0]+m[5]*p[1]+m[9]*p[2]+m[13]*p[3],
         m[2]*p[0]+m[6]*p[1]+m[10]*p[2]+m[14]*p[3],m[3]*p[0]+m[7]*p[1]+m[11]*p[2]+m[15]*p[3]];
}
function worldPoint(o,clientX,clientY,z){
 const p=canvasPoint(o,clientX,clientY);if(!p)return null;
 const nx=2*(p[0]+0.5)/o.width-1,ny=1-2*(p[1]+0.5)/o.height;
 const inv=invert(multiply(projection,matrix));if(!inv)return null;
 const near=transform(inv,[nx,ny,-1,1]),far=transform(inv,[nx,ny,1,1]);
 if(Math.abs(near[3])<1e-12||Math.abs(far[3])<1e-12)return null;
 const origin=[near[0]/near[3],near[1]/near[3],near[2]/near[3]];
 const farPoint=[far[0]/far[3],far[1]/far[3],far[2]/far[3]];
 const direction=[farPoint[0]-origin[0],farPoint[1]-origin[1],farPoint[2]-origin[2]];
 if(Math.abs(direction[2])<1e-8)return null;
 const t=(z-origin[2])/direction[2];if(!Number.isFinite(t)||t<=0)return null;
 const x=origin[0]+direction[0]*t,y=origin[1]+direction[1]*t;
 if(!Number.isFinite(x)||!Number.isFinite(y)||Math.abs(x)>1e6||Math.abs(y)>1e6)return null;
 return [x,y,z];
}
function resetModel(){for(let i=0;i<16;i++)modelMatrix[i]=(i%5===0?1:0);}
function setMove(dx,dy){resetModel();modelMatrix[12]=dx;modelMatrix[13]=dy;}
function setRotation(degrees){
 const a=degrees*Math.PI/180,c=Math.cos(a),s=Math.sin(a),px=pivot[0],py=pivot[1];
 resetModel();modelMatrix[0]=c;modelMatrix[1]=s;modelMatrix[4]=-s;modelMatrix[5]=c;
 modelMatrix[12]=px-c*px+s*py;modelMatrix[13]=py-s*px-c*py;
}
function setScale(factor){
 resetModel();modelMatrix[0]=factor;modelMatrix[5]=factor;modelMatrix[10]=factor;
 modelMatrix[12]=pivot[0]*(1-factor);modelMatrix[13]=pivot[1]*(1-factor);modelMatrix[14]=pivot[2]*(1-factor);
}
function beginTool(o,clientX,clientY){
 if(tool!=='move'&&tool!=='rotate'&&tool!=='scale')return false;
 drag={kind:tool,start:worldPoint(o,clientX,clientY,pivot[2]),value:null};resetModel();return true;
}
function updateTool(o,clientX,clientY,shiftKey){
 if(!drag||!drag.start)return;
 const p=worldPoint(o,clientX,clientY,pivot[2]);if(!p)return;
 if(drag.kind==='move'){
  let dx=p[0]-drag.start[0],dy=p[1]-drag.start[1];
  if(shiftKey){if(Math.abs(dx)>=Math.abs(dy))dy=0;else dx=0;}
  dx=Math.max(-10000,Math.min(10000,dx));dy=Math.max(-10000,Math.min(10000,dy));
  setMove(dx,dy);drag.value=[dx,dy];
 }else if(drag.kind==='rotate'){
  const sx=drag.start[0]-pivot[0],sy=drag.start[1]-pivot[1],cx=p[0]-pivot[0],cy=p[1]-pivot[1];
  if(Math.hypot(sx,sy)<1e-4||Math.hypot(cx,cy)<1e-4)return;
  let degrees=Math.atan2(sx*cy-sy*cx,sx*cx+sy*cy)*180/Math.PI;
  if(shiftKey)degrees=Math.round(degrees/15)*15;
  degrees=Math.max(-3600,Math.min(3600,degrees));
  setRotation(degrees);drag.value=degrees;
 }else if(drag.kind==='scale'){
  const sd=Math.hypot(drag.start[0]-pivot[0],drag.start[1]-pivot[1]);
  const cd=Math.hypot(p[0]-pivot[0],p[1]-pivot[1]);
  if(sd<1e-4)return;
  let factor=Math.max(0.05,Math.min(20,cd/sd));
  if(shiftKey)factor=Math.round(factor*20)/20;
  factor=Math.max(0.05,Math.min(20,factor));
  setScale(factor);drag.value=factor;
 }
 if(target&&target.paintGL)target.paintGL();
}
function finishTool(emit){
 if(!drag)return false;
 const item=drag;drag=null;const value=item.value;let changed=false;
 if(value!==null){
  if(item.kind==='move')changed=Math.abs(value[0])>0.02||Math.abs(value[1])>0.02;
  else if(item.kind==='rotate')changed=Math.abs(value)>0.05;
  else if(item.kind==='scale')changed=Math.abs(value-1)>0.001;
 }
 if(changed&&emit){
  if(item.kind==='move'){)JS" << emit_move << R"JS(}
  else if(item.kind==='rotate'){)JS" << emit_rotate << R"JS(}
  else if(item.kind==='scale'){)JS" << emit_scale << R"JS(}
  return true;
 }
 resetModel();if(target&&target.paintGL)target.paintGL();return false;
}
this.setTarget=function(newTarget){
 target=newTarget;delegate=new target.LookAtMouseHandler(matrix,center,up,0.005,0.005);
 if(delegate&&delegate.setTarget)delegate.setTarget(target);
};
this.mouseDown=function(o,e){
 if(tool==='paint_brush'&&e&&e.button===0&&!e.altKey){pointer=null;moved=false;drag=null;paintStroke=[];addPaintPoint(o,e.clientX,e.clientY);return;}
 if(e&&e.button===0&&(tool==='move'||tool==='rotate'||tool==='scale')&&!e.altKey){pointer=null;moved=false;beginTool(o,e.clientX,e.clientY);return;}
 if(e&&e.button===0)begin(e.clientX,e.clientY);
 if(delegate&&delegate.mouseDown)delegate.mouseDown(o,e);
};
this.mouseDrag=function(o,e){
 if(paintStroke){if(e)addPaintPoint(o,e.clientX,e.clientY);return;}
 if(drag){if(e)updateTool(o,e.clientX,e.clientY,e.shiftKey);return;}
 if(e)movedTooFar(e.clientX,e.clientY);
 if(delegate&&delegate.mouseDrag)delegate.mouseDrag(o,e);
};
this.mouseMove=function(o,e){if(delegate&&delegate.mouseMove)delegate.mouseMove(o,e);};
this.mouseUp=function(o,e){
 if(paintStroke){if(e&&e.button===0)addPaintPoint(o,e.clientX,e.clientY);finishPaint();pointer=null;moved=false;return;}
 if(drag){const didTransform=finishTool(true);if(!didTransform&&e&&e.button===0)pick(o,e.clientX,e.clientY,(e.ctrlKey||e.metaKey)?1:0);return;}
 if(e&&e.button===0&&pointer&&!moved)pick(o,e.clientX,e.clientY,(e.ctrlKey||e.metaKey)?1:0);
 pointer=null;moved=false;
 if(delegate&&delegate.mouseUp)delegate.mouseUp(o,e);
};
this.mouseWheel=function(o,e){if(delegate&&delegate.mouseWheel)delegate.mouseWheel(o,e);};
this.touchStart=function(o,e){
 if(tool==='paint_brush'&&e&&e.touches){
  if(e.touches.length===1&&!paintStroke){const t=e.touches[0];if(drag)finishTool(false);pointer=null;moved=false;paintStroke=[];addPaintPoint(o,t.clientX,t.clientY);return;}
  if(paintStroke&&e.touches.length!==1){finishPaint();pointer=null;moved=false;}
 }
 if((tool==='move'||tool==='rotate'||tool==='scale')&&e&&e.touches&&e.touches.length===1&&!e.altKey){
  const t=e.touches[0];pointer=null;moved=false;beginTool(o,t.clientX,t.clientY);return;
 }
 if(drag)finishTool(false);
 if(delegate&&delegate.touchStart)delegate.touchStart(o,e);
 if(e&&e.touches&&e.touches.length===1)begin(e.touches[0].clientX,e.touches[0].clientY);
 else{pointer=null;moved=true;}
};
this.touchMoved=function(o,e){
 if(paintStroke&&e&&e.touches&&e.touches.length===1){addPaintPoint(o,e.touches[0].clientX,e.touches[0].clientY);return;}
 if(drag&&e){
  if(e.touches&&e.touches.length===1){updateTool(o,e.touches[0].clientX,e.touches[0].clientY,false);return;}
  finishTool(false);if(delegate&&delegate.touchStart)delegate.touchStart(o,e);return;
 }
 if(delegate&&delegate.touchMoved)delegate.touchMoved(o,e);
 if(e&&e.touches){if(e.touches.length!==1)moved=true;else if(pointer)movedTooFar(e.touches[0].clientX,e.touches[0].clientY);}
};
this.touchEnd=function(o,e){
 if(paintStroke){const t=e&&e.changedTouches&&e.changedTouches.length?e.changedTouches[0]:null;if(t)addPaintPoint(o,t.clientX,t.clientY);finishPaint();pointer=null;moved=false;return;}
 if(drag){
  const finalTouch=e&&e.changedTouches&&e.changedTouches.length?e.changedTouches[0]:null;
  const noTouches=!e||!e.touches||e.touches.length===0;
  const didTransform=finishTool(noTouches);
  if(!didTransform&&noTouches&&finalTouch)pick(o,finalTouch.clientX,finalTouch.clientY,0);
  return;
 }
 if(pointer&&!moved&&e&&(!e.touches||e.touches.length===0)){
  const t=e.changedTouches&&e.changedTouches.length?e.changedTouches[0]:pointer;
  pick(o,t.clientX,t.clientY,0);
 }
 pointer=null;moved=false;
 if(delegate&&delegate.touchEnd)delegate.touchEnd(o,e);
};
return this;
})()
)JS";
    setClientSideMouseHandler(handler.str());
}

void ModelViewport::resizeGL(int width, int height)
{
    m_viewport_width = std::max(width, 1);
    m_viewport_height = std::max(height, 1);
    viewport(0, 0, width, height);
    const Wt::WMatrix4x4 projection = projection_matrix(*m_data, m_viewport_width, m_viewport_height);
    m_projection_matrix = column_major_values(projection);
    if (!m_projection_js.initialized())
        initJavaScriptMatrix4(m_projection_js);
    setJavaScriptMatrix4(m_projection_js, projection);
}

void ModelViewport::paintGL()
{
    clear(COLOR_BUFFER_BIT | DEPTH_BUFFER_BIT);
    useProgram(m_program);
    uniformMatrix4(m_projection, m_projection_js);
    uniformMatrix4(m_camera, m_camera_matrix);
    const Wt::WMatrix4x4 identity;
    uniformMatrix4(m_model, identity);
    uniform1f(m_alpha, 1.0);
    uniform1f(m_unlit, 0.0);
    uniform1f(m_clip_enabled, m_section_enabled ? 1.0 : 0.0);
    uniform1f(m_clip_height, m_section_height);

    bindBuffer(ARRAY_BUFFER, m_vertex_buffer);
    vertexAttribPointer(m_position_attribute, 3, FLOAT, false, 6 * sizeof(float), 0);
    vertexAttribPointer(m_normal_attribute, 3, FLOAT, false, 6 * sizeof(float), 3 * sizeof(float));
    static constexpr double colors[][3]{
        {0.43, 0.58, 0.75},
        {0.34, 0.68, 0.63},
        {0.62, 0.49, 0.75},
        {0.88, 0.68, 0.32},
    };
    for (std::size_t index = 0; index < m_data->model_ranges.size(); ++index) {
        const ModelPreviewRange& range = m_data->model_ranges[index];
        if (range.model_id == m_selected_model_id)
            uniform3f(m_color, 1.0, 0.48, 0.21);
        else
            uniform3f(m_color, colors[index % 4][0], colors[index % 4][1], colors[index % 4][2]);
        if (movable(range.model_id))
            uniformMatrix4(m_model, m_model_matrix);
        else
            uniformMatrix4(m_model, identity);
        drawArrays(TRIANGLES, static_cast<int>(range.first_vertex), static_cast<unsigned>(range.vertex_count));
    }
    if (m_data->bed_vertex_count > 0) {
        uniformMatrix4(m_model, identity);
        uniform3f(m_color, 0.24, 0.31, 0.38);
        drawArrays(TRIANGLES, static_cast<int>(m_data->bed_first_vertex),
                   static_cast<unsigned>(m_data->bed_vertex_count));
    }
    if (!m_data->paint_ranges.empty()) {
        enable(BLEND);
        blendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA);
        disable(DEPTH_TEST);
        static constexpr double filament_colors[][3]{
            {0.28, 0.58, 0.96},
            {0.97, 0.52, 0.20},
            {0.27, 0.78, 0.50},
            {0.85, 0.36, 0.80},
            {0.18, 0.76, 0.88},
            {0.98, 0.79, 0.22},
            {0.91, 0.30, 0.33},
            {0.55, 0.44, 0.91},
        };
        uniform1f(m_alpha, 0.58);
        for (const ModelPreviewPaintRange& range : m_data->paint_ranges) {
            switch (range.kind) {
            case ModelPaintKind::support:
                if (range.paint_state == 2)
                    uniform3f(m_color, 0.92, 0.25, 0.23);
                else
                    uniform3f(m_color, 0.25, 0.82, 0.48);
                break;
            case ModelPaintKind::seam:
                if (range.paint_state == 2)
                    uniform3f(m_color, 0.95, 0.40, 0.20);
                else
                    uniform3f(m_color, 0.25, 0.62, 0.98);
                break;
            case ModelPaintKind::fuzzy_skin:
                uniform3f(m_color, 0.98, 0.82, 0.22);
                break;
            case ModelPaintKind::filament: {
                const std::size_t slot = range.filament_slot == 0 ? 0 : range.filament_slot - 1;
                const double* color = filament_colors[slot % std::size(filament_colors)];
                uniform3f(m_color, color[0], color[1], color[2]);
                break;
            }
            }
            if (movable(range.model_id))
                uniformMatrix4(m_model, m_model_matrix);
            else
                uniformMatrix4(m_model, identity);
            drawArrays(TRIANGLES, static_cast<int>(range.first_vertex),
                       static_cast<unsigned>(range.vertex_count));
        }
        enable(DEPTH_TEST);
        disable(BLEND);
        uniform1f(m_alpha, 1.0);
    }
    if (!m_data->modifier_ranges.empty()) {
        enable(BLEND);
        blendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA);
        disable(DEPTH_TEST);
        static constexpr double modifier_colors[][3]{
            {0.92, 0.25, 0.23},
            {0.75, 0.36, 0.92},
            {0.95, 0.72, 0.20},
            {0.25, 0.82, 0.48},
        };
        uniform1f(m_alpha, 0.42);
        for (const ModelPreviewModifierRange& range : m_data->modifier_ranges) {
            if (range.kind == 0 || range.kind > std::size(modifier_colors))
                continue;
            const double* color = modifier_colors[range.kind - 1];
            uniform3f(m_color, color[0], color[1], color[2]);
            if (movable(range.model_id))
                uniformMatrix4(m_model, m_model_matrix);
            else
                uniformMatrix4(m_model, identity);
            drawArrays(TRIANGLES, static_cast<int>(range.first_vertex),
                       static_cast<unsigned>(range.vertex_count));
        }
        enable(DEPTH_TEST);
        disable(BLEND);
        uniform1f(m_alpha, 1.0);
    }
    if (!m_measurement_vertices.empty()) {
        uniformMatrix4(m_model, identity);
        uniform3f(m_color, 1.0, 0.48, 0.21);
        uniform1f(m_unlit, 1.0);
        disable(DEPTH_TEST);
        bindBuffer(ARRAY_BUFFER, m_measurement_buffer);
        vertexAttribPointer(m_position_attribute, 3, FLOAT, false, 6 * sizeof(float), 0);
        vertexAttribPointer(m_normal_attribute, 3, FLOAT, false, 6 * sizeof(float), 3 * sizeof(float));
        drawArrays(LINES, 0, static_cast<unsigned>(m_measurement_vertices.size() / 6));
        enable(DEPTH_TEST);
        uniform1f(m_unlit, 0.0);
    }
    if (!m_brim_ear_vertices.empty()) {
        uniformMatrix4(m_model, identity);
        uniform3f(m_color, 0.25, 0.9, 0.72);
        uniform1f(m_unlit, 1.0);
        disable(DEPTH_TEST);
        bindBuffer(ARRAY_BUFFER, m_brim_ear_buffer);
        vertexAttribPointer(m_position_attribute, 3, FLOAT, false, 6 * sizeof(float), 0);
        vertexAttribPointer(m_normal_attribute, 3, FLOAT, false, 6 * sizeof(float), 3 * sizeof(float));
        drawArrays(LINES, 0, static_cast<unsigned>(m_brim_ear_vertices.size() / 6));
        enable(DEPTH_TEST);
        uniform1f(m_unlit, 0.0);
    }
    if (!m_section_vertices.empty()) {
        uniformMatrix4(m_model, identity);
        uniform3f(m_color, 0.95, 0.82, 0.22);
        uniform1f(m_unlit, 1.0);
        disable(DEPTH_TEST);
        bindBuffer(ARRAY_BUFFER, m_section_buffer);
        vertexAttribPointer(m_position_attribute, 3, FLOAT, false, 6 * sizeof(float), 0);
        vertexAttribPointer(m_normal_attribute, 3, FLOAT, false, 6 * sizeof(float), 3 * sizeof(float));
        drawArrays(LINES, 0, static_cast<unsigned>(m_section_vertices.size() / 6));
        enable(DEPTH_TEST);
        uniform1f(m_unlit, 0.0);
    }
}

} // namespace orca::web
