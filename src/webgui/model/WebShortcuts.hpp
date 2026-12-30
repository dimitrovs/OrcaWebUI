#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace orca::web {

enum class ShortcutContext
{
    global,
    prepare,
    non_text,
};

enum class ShortcutAction
{
    new_project,
    open_project,
    import_model,
    save_project,
    save_project_as,
    slice_plate,
    select_all_models,
    undo_models,
    redo_models,
    duplicate_selected_models,
    cut_selected_models,
    copy_selected_models,
    paste_models,
    move_selection_left,
    move_selection_right,
    move_selection_up,
    move_selection_down,
    rotate_selection_left,
    rotate_selection_right,
    delete_selected_models,
    auto_arrange,
    next_workspace,
    previous_workspace,
    camera_default,
    camera_top,
    camera_bottom,
    camera_front,
    camera_rear,
    camera_left,
    camera_right,
    camera_plate,
    preferences,
    search,
    show_shortcuts,
};

struct WebShortcut
{
    ShortcutAction    action;
    ShortcutContext   context;
    std::string       chord;
    std::string       label;
    bool              repeatable{false};
};

const std::vector<WebShortcut>& web_shortcuts();
std::optional<ShortcutAction> match_web_shortcut(std::string_view chord);
std::vector<std::string> web_shortcut_chords(ShortcutContext context);
std::vector<std::string> repeatable_shortcut_chords();
std::string shortcut_help_html();

} // namespace orca::web
