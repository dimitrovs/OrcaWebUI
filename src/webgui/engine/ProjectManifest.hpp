#pragma once

#include "model/ModelStructure.hpp"
#include "model/ModelTransform.hpp"
#include "model/PlateSettings.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace orca::web {

inline constexpr const char* web_project_manifest_entry = "Metadata/orca_web_models.bin";
inline constexpr const char* web_project_source_prefix = "Metadata/orca_web_sources/";
inline constexpr std::size_t max_web_project_source_bytes = 128ULL * 1024ULL * 1024ULL;

struct WebProjectModelRecord
{
    std::string        client_name;
    std::string        media_type;
    std::string        source_entry;
    std::uint64_t      bytes{0};
    ModelTransform     transform;
    std::uint32_t      plate_index{0};
    std::vector<ModelObjectState> objects;
};

struct WebProjectPlateRecord
{
    std::string   name;
    PlateSettings settings;

    bool operator==(const WebProjectPlateRecord& other) const
    {
        return name == other.name && settings == other.settings;
    }
};

struct WebProjectManifest
{
    std::vector<WebProjectModelRecord> models;
    std::vector<WebProjectPlateRecord> plates;
    std::uint32_t                      active_plate_index{0};
};

std::string serialize_web_project_manifest(const WebProjectManifest& manifest);
bool parse_web_project_manifest(std::string_view bytes, WebProjectManifest& manifest, std::string& error);

} // namespace orca::web
