#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "model/SessionStore.hpp"

namespace orca::web {

struct TextEmbossFont
{
    std::string id;
    std::string label;
};

enum class TextEmbossPlacement : std::uint8_t
{
    bed,
    raised_surface,
    engraved_surface,
};

struct TextEmbossRequest
{
    std::string text;
    std::string font_id;
    double      height_mm{10.0};
    double      depth_mm{2.0};
    double      rotation_z_degrees{0.0};
    double      place_x_mm{0.0};
    double      place_y_mm{0.0};
    TextEmbossPlacement placement{TextEmbossPlacement::bed};
    std::uint64_t model_id{0};
    std::size_t object_index{0};
    std::size_t instance_index{0};
    std::array<double, 3> surface_position{0.0, 0.0, 0.0};
    std::array<double, 3> surface_normal{0.0, 0.0, 1.0};
};

struct TextEmbossResult
{
    bool                  success{false};
    std::string           error;
    std::filesystem::path path;
    std::string           client_name;
    std::uint64_t         bytes{0};
    bool                  derived_model{false};
    std::uint64_t         model_id{0};
};

using TextEmbossCallback = std::function<void(TextEmbossResult)>;

class TextEmbossJob
{
public:
    TextEmbossJob();
    ~TextEmbossJob();

    TextEmbossJob(const TextEmbossJob&)            = delete;
    TextEmbossJob& operator=(const TextEmbossJob&) = delete;

    static bool available();
    static std::vector<TextEmbossFont> fonts();

    bool start(const TextEmbossRequest& request,
               std::filesystem::path output_directory,
               std::string output_prefix,
               TextEmbossCallback complete);
    bool start(const TextEmbossRequest& request,
               std::optional<ModelFile> target_model,
               std::filesystem::path output_directory,
               std::string output_prefix,
               TextEmbossCallback complete);
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_canceled{false};
};

} // namespace orca::web
