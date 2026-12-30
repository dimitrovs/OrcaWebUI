#pragma once

#include "ProjectSettings.hpp"

#include <string>

namespace orca::web {

struct OverrideSetFile
{
    std::string    name;
    std::string    vendor;
    std::string    printer;
    std::string    process;
    std::string    filament;
    PrintOverrides overrides;
};

struct ParsedOverrideSetFile
{
    bool           ok{false};
    std::string    error;
    OverrideSetFile value;
};

std::string            serialize_override_set(const std::string& name, const ProfileSelection& selection);
ParsedOverrideSetFile parse_override_set_file(const std::string& contents);

} // namespace orca::web
