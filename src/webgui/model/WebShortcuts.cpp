#include "WebShortcuts.hpp"

#include <algorithm>
#include <sstream>

namespace orca::web {
namespace {

std::string preferences_chord()
{
#ifdef __APPLE__
    return "Ctrl+,";
#else
    return "Ctrl+P";
#endif
}

} // namespace

const std::vector<WebShortcut>& web_shortcuts()
{
    static const std::vector<WebShortcut> shortcuts{
        {ShortcutAction::new_project, ShortcutContext::global, "Ctrl+N", "New project"},
        {ShortcutAction::open_project, ShortcutContext::global, "Ctrl+O", "Open project"},
        {ShortcutAction::import_model, ShortcutContext::global, "Ctrl+I", "Import models"},
        {ShortcutAction::save_project, ShortcutContext::global, "Ctrl+S", "Save project"},
        {ShortcutAction::save_project_as, ShortcutContext::global, "Ctrl+Shift+S", "Save project as"},
        {ShortcutAction::slice_plate, ShortcutContext::global, "Ctrl+R", "Slice plate"},
        {ShortcutAction::next_workspace, ShortcutContext::global, "Ctrl+Tab", "Next workspace"},
        {ShortcutAction::previous_workspace, ShortcutContext::global, "Ctrl+Shift+Tab", "Previous workspace"},
        {ShortcutAction::camera_default, ShortcutContext::global, "Ctrl+0", "Camera view - Default"},
        {ShortcutAction::camera_top, ShortcutContext::global, "Ctrl+1", "Camera view - Top"},
        {ShortcutAction::camera_bottom, ShortcutContext::global, "Ctrl+2", "Camera view - Bottom"},
        {ShortcutAction::camera_front, ShortcutContext::global, "Ctrl+3", "Camera view - Front"},
        {ShortcutAction::camera_rear, ShortcutContext::global, "Ctrl+4", "Camera view - Rear"},
        {ShortcutAction::camera_left, ShortcutContext::global, "Ctrl+5", "Camera view - Left"},
        {ShortcutAction::camera_right, ShortcutContext::global, "Ctrl+6", "Camera view - Right"},
        {ShortcutAction::camera_plate, ShortcutContext::global, "Ctrl+7", "Camera view - Current plate"},
        {ShortcutAction::preferences, ShortcutContext::global, preferences_chord(), "Preferences"},
        {ShortcutAction::search, ShortcutContext::global, "Ctrl+F", "Find a print setting"},
        {ShortcutAction::select_all_models, ShortcutContext::prepare, "Ctrl+A", "Select all models"},
        {ShortcutAction::undo_models, ShortcutContext::prepare, "Ctrl+Z", "Undo model change", true},
        {ShortcutAction::redo_models, ShortcutContext::prepare, "Ctrl+Y", "Redo model change", true},
        {ShortcutAction::duplicate_selected_models, ShortcutContext::prepare, "Ctrl+K", "Duplicate selected models"},
        {ShortcutAction::cut_selected_models, ShortcutContext::prepare, "Ctrl+X", "Cut selected models"},
        {ShortcutAction::copy_selected_models, ShortcutContext::prepare, "Ctrl+C", "Copy selected models"},
        {ShortcutAction::paste_models, ShortcutContext::prepare, "Ctrl+V", "Paste copied models"},
        {ShortcutAction::move_selection_left, ShortcutContext::prepare, "ArrowLeft", "Move selection left 10 mm", true},
        {ShortcutAction::move_selection_right, ShortcutContext::prepare, "ArrowRight", "Move selection right 10 mm", true},
        {ShortcutAction::move_selection_up, ShortcutContext::prepare, "ArrowUp", "Move selection up 10 mm", true},
        {ShortcutAction::move_selection_down, ShortcutContext::prepare, "ArrowDown", "Move selection down 10 mm", true},
        {ShortcutAction::rotate_selection_left, ShortcutContext::prepare, "PageUp", "Rotate selection left 45 degrees", true},
        {ShortcutAction::rotate_selection_right, ShortcutContext::prepare, "PageDown", "Rotate selection right 45 degrees", true},
        {ShortcutAction::delete_selected_models, ShortcutContext::prepare, "Delete", "Delete selected models"},
        {ShortcutAction::auto_arrange, ShortcutContext::prepare, "A", "Arrange models automatically"},
        {ShortcutAction::show_shortcuts, ShortcutContext::non_text, "Shift+?", "Show keyboard shortcuts"},
    };
    return shortcuts;
}

std::optional<ShortcutAction> match_web_shortcut(std::string_view chord)
{
    const auto& shortcuts = web_shortcuts();
    const auto found = std::find_if(shortcuts.begin(), shortcuts.end(), [&](const WebShortcut& shortcut) {
        return shortcut.chord == chord;
    });
    if (found == shortcuts.end())
        return std::nullopt;
    return found->action;
}

std::vector<std::string> web_shortcut_chords(ShortcutContext context)
{
    std::vector<std::string> chords;
    for (const WebShortcut& shortcut : web_shortcuts()) {
        if (shortcut.context == context)
            chords.push_back(shortcut.chord);
    }
    return chords;
}

std::vector<std::string> repeatable_shortcut_chords()
{
    std::vector<std::string> chords;
    for (const WebShortcut& shortcut : web_shortcuts()) {
        if (shortcut.repeatable)
            chords.push_back(shortcut.chord);
    }
    return chords;
}

std::string shortcut_help_html()
{
    std::ostringstream output;
    output << "<p>Use these commands from the application frame. Model commands apply in Prepare "
              "and are ignored while a form field has focus.</p><table class=\"shortcut-help-table\">";
    for (const WebShortcut& shortcut : web_shortcuts()) {
        output << "<tr><td><kbd>" << shortcut.chord << "</kbd></td><td>" << shortcut.label << "</td></tr>";
    }
    output << "</table>";
    return output.str();
}

} // namespace orca::web
