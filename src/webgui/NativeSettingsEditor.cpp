#include "Panels.hpp"

#include <Wt/WCheckBox.h>
#include <Wt/WComboBox.h>
#include <Wt/WLineEdit.h>
#include <Wt/WPushButton.h>
#include <Wt/WText.h>

#include <algorithm>
#include <cctype>
#include <functional>
#include <iomanip>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace orca::web {
namespace {

constexpr std::size_t batch_size = 32;

Wt::WContainerWidget* add_container(Wt::WContainerWidget& parent, const char* style_class)
{
    auto* widget = parent.addNew<Wt::WContainerWidget>();
    widget->addStyleClass(style_class);
    return widget;
}

Wt::WText* add_text(Wt::WContainerWidget& parent, const std::string& text, const char* style_class)
{
    auto* widget = parent.addNew<Wt::WText>(text, Wt::TextFormat::Plain);
    widget->addStyleClass(style_class);
    return widget;
}

std::string normalize_search(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return text;
}

std::string compact_text(std::string text, std::size_t maximum = 72)
{
    for (char& c : text) {
        if (c == '\n' || c == '\r' || c == '\t')
            c = ' ';
    }
    if (text.size() <= maximum)
        return text;
    std::size_t end = maximum;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0U) == 0x80U)
        --end;
    if (end == 0)
        end = maximum;
    text.resize(end);
    text += "...";
    return text;
}

std::string range_summary(const NativeSettingDefinition& definition)
{
    if (!definition.has_range)
        return {};
    std::ostringstream output;
    output << std::setprecision(8);
    bool have_minimum = definition.min > -std::numeric_limits<float>::max() / 2;
    bool have_maximum = definition.max < std::numeric_limits<float>::max() / 2;
    if (have_minimum)
        output << "minimum " << definition.min;
    if (have_maximum) {
        if (have_minimum)
            output << ", ";
        output << "maximum " << definition.max;
    }
    return output.str();
}

std::string choice_default(const NativeSettingDefinition& definition)
{
    for (const NativeSettingChoice& choice : definition.choices) {
        if (choice.value == definition.default_value)
            return choice.label;
    }
    return compact_text(definition.default_value);
}

std::string human_default(const NativeSettingDefinition& definition)
{
    switch (definition.kind) {
    case NativeSettingKind::boolean: return definition.default_value == "1" ? "enabled" : "disabled";
    case NativeSettingKind::choice: return choice_default(definition);
    case NativeSettingKind::integer:
    case NativeSettingKind::number:
    case NativeSettingKind::text: return compact_text(definition.default_value);
    }
    return compact_text(definition.default_value);
}

std::string setting_tooltip(const NativeSettingDefinition& definition)
{
    std::string tooltip = definition.tooltip;
    const std::string range = range_summary(definition);
    if (!range.empty()) {
        if (!tooltip.empty())
            tooltip += '\n';
        tooltip += "Supported range: " + range + ".";
    }
    return tooltip;
}

} // namespace

NativeSettingsEditor::NativeSettingsEditor(NativeSettingsCallbacks callbacks, NoticeCallback notify,
                                           std::string title, std::string description, std::string default_label,
                                           bool allow_reset) :
    m_callbacks(std::move(callbacks)),
    m_notify(std::move(notify)),
    m_default_label(std::move(default_label))
{
    addStyleClass("panel-card compact-card native-settings-card");
    add_text(*this, title, "eyebrow");
    add_text(*this, description, "muted-copy");

    m_search = addNew<Wt::WLineEdit>();
    m_search->addStyleClass("override-input override-search native-settings-search");
    m_search->setPlaceholderText("Search all additional native settings");

    auto* filters = add_container(*this, "native-settings-filters");
    m_category = filters->addNew<Wt::WComboBox>();
    m_category->addStyleClass("profile-combo");
    m_changed_only = filters->addNew<Wt::WCheckBox>("Show only additional settings changed from the profile");
    m_changed_only->addStyleClass("travel-toggle override-changed-filter");

    m_count = add_text(*this, "No additional native settings are available.", "native-settings-count");
    m_rows = add_container(*this, "native-setting-rows");
    m_empty = add_text(*this, "No additional native settings match these filters.", "muted-copy native-settings-empty");
    m_show_more = addNew<Wt::WPushButton>();
    m_show_more->addStyleClass("button button-quiet native-settings-more");

    auto* actions = add_container(*this, "native-settings-actions");
    m_apply = actions->addNew<Wt::WPushButton>("Apply additional settings");
    m_apply->addStyleClass("button button-secondary override-apply");
    m_reset = actions->addNew<Wt::WPushButton>("Reset additional settings");
    m_reset->addStyleClass("button button-quiet override-apply override-reset");
    m_reset->setHidden(!allow_reset);

    m_search->textInput().connect([this]() {
        m_batch_limit = batch_size;
        render_rows(m_callbacks.overrides(), true);
    });
    m_search->changed().connect([this]() {
        m_batch_limit = batch_size;
        render_rows(m_callbacks.overrides(), true);
    });
    m_category->changed().connect([this]() {
        m_batch_limit = batch_size;
        render_rows(m_callbacks.overrides(), true);
    });
    m_changed_only->changed().connect([this]() {
        m_batch_limit = batch_size;
        render_rows(m_callbacks.overrides(), true);
    });
    m_show_more->clicked().connect([this]() {
        m_batch_limit += batch_size;
        render_rows(m_callbacks.overrides(), true);
    });
    m_apply->clicked().connect([this]() { apply(); });
    m_reset->clicked().connect([this]() { reset(); });
    refresh();
}

void NativeSettingsEditor::refresh()
{
    const std::string next_context_key = m_callbacks.context_key ? m_callbacks.context_key() : std::string{};
    if (next_context_key != m_context_key) {
        m_context_key = next_context_key;
        m_definitions = m_callbacks.definitions ? m_callbacks.definitions() : std::vector<NativeSettingDefinition>{};
        rebuild_categories();
        m_batch_limit = batch_size;
    }
    const NativeOverrideMap committed = m_callbacks.overrides ? m_callbacks.overrides() : NativeOverrideMap{};
    m_drafts.clear();
    m_apply->setDisabled(m_definitions.empty());
    m_reset->setDisabled(m_definitions.empty() && committed.empty());
    render_rows(committed, false);
}

bool NativeSettingsEditor::has_unsaved_changes() const
{
    return !m_drafts.empty();
}

void NativeSettingsEditor::rebuild_categories()
{
    const std::string previous = m_category->currentText().toUTF8();
    m_category->clear();
    m_categories.clear();
    m_categories.emplace_back();
    m_category->addItem("All categories");

    std::set<std::string, std::less<>> seen;
    for (const NativeSettingDefinition& definition : m_definitions) {
        if (seen.emplace(definition.category).second) {
            m_categories.push_back(definition.category);
            m_category->addItem(definition.category);
        }
    }

    std::size_t selected = 0;
    if (!previous.empty() && previous != "All categories") {
        const auto found = std::find(m_categories.begin(), m_categories.end(), previous);
        if (found != m_categories.end())
            selected = static_cast<std::size_t>(found - m_categories.begin());
    }
    if (selected == 0) {
        const auto quality = std::find(m_categories.begin(), m_categories.end(), "Quality");
        if (quality != m_categories.end())
            selected = static_cast<std::size_t>(quality - m_categories.begin());
    }
    m_category->setCurrentIndex(static_cast<int>(selected));
}

void NativeSettingsEditor::record_draft(const std::string& key, const std::string& value)
{
    const NativeOverrideMap committed = m_callbacks.overrides ? m_callbacks.overrides() : NativeOverrideMap{};
    const auto found = committed.find(key);
    if (value.empty()) {
        if (found == committed.end())
            m_drafts.erase(key);
        else
            m_drafts[key] = std::nullopt;
    } else if (found != committed.end() && found->second == value) {
        m_drafts.erase(key);
    } else {
        m_drafts[key] = value;
    }
}

void NativeSettingsEditor::capture_drafts()
{
    for (const RenderedSetting& row : m_rendered)
        record_draft(row.key, row.value());
}

void NativeSettingsEditor::render_rows(const NativeOverrideMap& committed, bool preserve_drafts)
{
    if (preserve_drafts)
        capture_drafts();
    m_rendered.clear();
    m_rows->clear();

    if (m_definitions.empty()) {
        m_count->setText("No additional native settings are available for the selected profiles.");
        m_empty->setHidden(true);
        m_show_more->setHidden(true);
        return;
    }

    const std::string query = normalize_search(m_search->text().toUTF8());
    const bool changed_only = m_changed_only->isChecked();
    const bool global_search = !query.empty() || changed_only;
    const int category_index = m_category->currentIndex();
    const std::string category =
        category_index > 0 && static_cast<std::size_t>(category_index) < m_categories.size()
            ? m_categories[static_cast<std::size_t>(category_index)]
            : std::string{};

    std::vector<const NativeSettingDefinition*> matches;
    matches.reserve(m_definitions.size());
    for (const NativeSettingDefinition& definition : m_definitions) {
        if (!global_search && !category.empty() && definition.category != category)
            continue;

        bool changed = committed.find(definition.key) != committed.end();
        if (const auto draft = m_drafts.find(definition.key); draft != m_drafts.end())
            changed = draft->second.has_value();
        if (changed_only && !changed)
            continue;

        if (!query.empty()) {
            const std::string terms = normalize_search(definition.label + " " + definition.key + " " +
                                                       definition.category + " " + definition.tooltip);
            if (terms.find(query) == std::string::npos)
                continue;
        }
        matches.push_back(&definition);
    }

    const std::size_t shown = std::min(m_batch_limit, matches.size());
    std::ostringstream count;
    if (matches.empty()) {
        count << "No matching additional native settings";
    } else if (shown < matches.size()) {
        count << "Showing " << shown << " of " << matches.size() << " matching settings";
    } else {
        count << matches.size() << (matches.size() == 1 ? " matching setting" : " matching settings");
    }
    std::size_t override_count = 0;
    for (const NativeSettingDefinition& definition : m_definitions) {
        if (committed.find(definition.key) != committed.end())
            ++override_count;
    }
    if (override_count > 0)
        count << " / " << override_count << (override_count == 1 ? " override" : " overrides");
    m_count->setText(count.str());
    m_empty->setHidden(!matches.empty());
    m_rows->setHidden(matches.empty());
    m_show_more->setHidden(shown >= matches.size());
    if (shown < matches.size()) {
        const std::size_t remaining = std::min(batch_size, matches.size() - shown);
        m_show_more->setText("Show " + std::to_string(remaining) + " more");
    }

    for (std::size_t index = 0; index < shown; ++index) {
        const NativeSettingDefinition& definition = *matches[index];
        auto* field = m_rows->addNew<Wt::WContainerWidget>();
        field->addStyleClass("override-field native-setting-field");

        auto* heading = add_container(*field, "native-setting-heading");
        add_text(*heading, definition.label, "override-label native-setting-label");
        if (!definition.unit.empty())
            add_text(*heading, definition.unit, "native-setting-unit");
        add_text(*field, definition.key, "native-setting-key");
        add_text(*field, m_default_label + ": " + human_default(definition), "native-setting-default");

        const std::string tooltip = setting_tooltip(definition);
        if (!tooltip.empty())
            field->setToolTip(tooltip);

        std::optional<std::string> value;
        if (const auto draft = m_drafts.find(definition.key); draft != m_drafts.end())
            value = draft->second;
        else if (const auto found = committed.find(definition.key); found != committed.end())
            value = found->second;

        std::function<std::string()> read_value;
        switch (definition.kind) {
        case NativeSettingKind::boolean: {
            auto* combo = field->addNew<Wt::WComboBox>();
            combo->addStyleClass("profile-combo native-setting-input");
            combo->addItem(m_default_label + " (" + human_default(definition) + ")");
            combo->addItem("Enabled (1)");
            combo->addItem("Disabled (0)");
            std::vector<std::string> values{"", "1", "0"};
            int selected = 0;
            if (value && !value->empty()) {
                if (*value == "1" || *value == "true") {
                    selected = 1;
                } else if (*value == "0" || *value == "false") {
                    selected = 2;
                } else {
                    values.push_back(*value);
                    combo->addItem("Current: " + compact_text(*value, 40));
                    selected = static_cast<int>(values.size() - 1);
                }
            }
            combo->setCurrentIndex(selected);
            read_value = [combo, values = std::move(values)]() {
                const int current = combo->currentIndex();
                return current >= 0 && static_cast<std::size_t>(current) < values.size()
                           ? values[static_cast<std::size_t>(current)]
                           : std::string{};
            };
            const std::string key = definition.key;
            combo->changed().connect([this, key, read_value]() { record_draft(key, read_value()); });
            if (!tooltip.empty())
                combo->setToolTip(tooltip);
            break;
        }
        case NativeSettingKind::choice: {
            auto* combo = field->addNew<Wt::WComboBox>();
            combo->addStyleClass("profile-combo native-setting-input");
            combo->addItem(m_default_label + " (" + human_default(definition) + ")");
            std::vector<std::string> values{""};
            values.reserve(definition.choices.size() + 2);
            for (const NativeSettingChoice& choice : definition.choices) {
                values.push_back(choice.value);
                combo->addItem(choice.label);
            }
            int selected = 0;
            if (value && !value->empty()) {
                const auto found = std::find(values.begin() + 1, values.end(), *value);
                if (found != values.end()) {
                    selected = static_cast<int>(found - values.begin());
                } else {
                    values.push_back(*value);
                    combo->addItem("Current: " + compact_text(*value, 40));
                    selected = static_cast<int>(values.size() - 1);
                }
            }
            combo->setCurrentIndex(selected);
            read_value = [combo, values = std::move(values)]() {
                const int current = combo->currentIndex();
                return current >= 0 && static_cast<std::size_t>(current) < values.size()
                           ? values[static_cast<std::size_t>(current)]
                           : std::string{};
            };
            const std::string key = definition.key;
            combo->changed().connect([this, key, read_value]() { record_draft(key, read_value()); });
            if (!tooltip.empty())
                combo->setToolTip(tooltip);
            break;
        }
        case NativeSettingKind::integer:
        case NativeSettingKind::number:
        case NativeSettingKind::text: {
            auto* input = field->addNew<Wt::WLineEdit>();
            input->addStyleClass("override-input native-setting-input");
            input->setPlaceholderText(m_default_label + ": " + compact_text(human_default(definition), 48));
            if (value)
                input->setText(*value);
            read_value = [input]() { return input->text().toUTF8(); };
            const std::string key = definition.key;
            input->changed().connect([this, key, read_value]() { record_draft(key, read_value()); });
            if (!tooltip.empty())
                input->setToolTip(tooltip);
            break;
        }
        }

        m_rendered.push_back({definition.key, read_value});
    }
}

void NativeSettingsEditor::apply()
{
    const NativeOverrideMap committed = m_callbacks.overrides ? m_callbacks.overrides() : NativeOverrideMap{};
    capture_drafts();
    NativeOverrideMap pending = committed;
    for (const auto& [key, draft] : m_drafts) {
        if (draft)
            pending[key] = *draft;
        else
            pending.erase(key);
    }

    NativeOverrideMap validation_input;
    for (const NativeSettingDefinition& definition : m_definitions) {
        if (const auto found = pending.find(definition.key); found != pending.end())
            validation_input.emplace(found->first, found->second);
    }

    std::string error;
    const std::optional<NativeOverrideMap> canonical =
        m_callbacks.validate ? m_callbacks.validate(validation_input, error)
                             : std::optional<NativeOverrideMap>(validation_input);
    if (!canonical) {
        m_notify(error.empty() ? "The additional native settings could not be validated." : error.c_str(),
                 NoticeKind::error);
        return;
    }
    NativeOverrideMap final_overrides = committed;
    for (const NativeSettingDefinition& definition : m_definitions) {
        if (const auto found = canonical->find(definition.key); found != canonical->end())
            final_overrides[found->first] = found->second;
        else
            final_overrides.erase(definition.key);
    }
    if (final_overrides == committed) {
        m_drafts.clear();
        refresh();
        m_notify("The additional native settings already match the selected profiles.", NoticeKind::information);
        return;
    }

    if (!m_callbacks.commit || !m_callbacks.commit(final_overrides, error)) {
        m_notify(error.empty() ? "The additional native settings could not be saved." : error.c_str(),
                 NoticeKind::error);
        return;
    }
    m_drafts.clear();
    refresh();
    m_notify("Additional native settings applied to this project.", NoticeKind::success);
}

void NativeSettingsEditor::reset()
{
    const NativeOverrideMap committed = m_callbacks.overrides ? m_callbacks.overrides() : NativeOverrideMap{};
    if (committed.empty() && m_drafts.empty()) {
        m_notify("This project already follows the profiles for additional native settings.",
                 NoticeKind::information);
        return;
    }
    NativeOverrideMap cleared = committed;
    for (const NativeSettingDefinition& definition : m_definitions)
        cleared.erase(definition.key);
    std::string error;
    if (cleared != committed && (!m_callbacks.commit || !m_callbacks.commit(cleared, error))) {
        m_notify(error.empty() ? "The additional native settings could not be saved." : error.c_str(),
                 NoticeKind::error);
        return;
    }
    m_drafts.clear();
    refresh();
    m_notify("Additional native settings cleared for this project.", NoticeKind::success);
}

} // namespace orca::web
