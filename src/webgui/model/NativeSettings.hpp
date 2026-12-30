#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace orca::web {

enum class NativeSettingKind
{
    boolean,
    integer,
    number,
    text,
    choice,
};

enum class NativeSettingScope
{
    profile,
    object,
    part,
};

struct NativeSettingChoice
{
    std::string value;
    std::string label;
};

struct NativeSettingDefinition
{
    std::string key;
    std::string label;
    std::string category;
    std::string tooltip;
    std::string unit;
    std::string default_value;
    NativeSettingKind kind{NativeSettingKind::text};
    double min{0.0};
    double max{0.0};
    bool has_range{false};
    std::vector<NativeSettingChoice> choices;
};

using NativeOverrideMap = std::map<std::string, std::string>;

} // namespace orca::web
