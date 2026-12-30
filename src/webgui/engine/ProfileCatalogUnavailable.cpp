#include "ProfileCatalog.hpp"

namespace orca::web {

std::vector<std::string> profile_vendors()
{
    return {};
}

const ProfileCatalog& load_profile_catalog(const std::string&)
{
    static const ProfileCatalog catalog{{}, {}, "This web build does not include the OrcaSlicer preset catalog."};
    return catalog;
}

ProfileSelection default_profile_selection(const ProfileCatalog&)
{
    return {};
}

bool profile_selection_valid(const ProfileCatalog&, const ProfileSelection&)
{
    return false;
}

std::vector<NativeSettingDefinition> native_setting_definitions(const ProfileSelection&)
{
    return {};
}

std::vector<NativeSettingDefinition> model_setting_definitions(const ProfileSelection&, NativeSettingScope)
{
    return {};
}

std::optional<std::string> validate_native_override(const ProfileSelection&, const std::string&,
                                                    const std::string&, std::string& error)
{
    error = "This web build does not include the native setting definitions.";
    return std::nullopt;
}

std::optional<NativeOverrideMap> validate_native_overrides(const ProfileSelection&, const NativeOverrideMap&,
                                                           std::string& error)
{
    error = "This web build does not include the native setting definitions.";
    return std::nullopt;
}

std::optional<NativeOverrideMap> validate_model_overrides(const ProfileSelection&, NativeSettingScope,
                                                          const NativeOverrideMap&, std::string& error)
{
    error = "This web build does not include the native setting definitions.";
    return std::nullopt;
}

} // namespace orca::web
