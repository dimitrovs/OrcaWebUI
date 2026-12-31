#include "TextEmbossInternal.hpp"

namespace orca::web {

bool TextEmbossJob::available()
{
    return false;
}

std::vector<TextEmbossFont> TextEmbossJob::fonts()
{
    return {};
}

namespace detail {

TextEmbossResult generate_text_model(const TextEmbossRequest&,
                                     const std::optional<ModelFile>&,
                                     const std::filesystem::path&,
                                     const std::string&,
                                     const std::atomic_bool&)
{
    TextEmbossResult result;
    result.error = "This web build does not include OrcaSlicer text emboss support.";
    return result;
}

} // namespace detail

} // namespace orca::web
