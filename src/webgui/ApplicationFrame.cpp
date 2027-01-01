#include "ApplicationFrame.hpp"
#include "mcp/WebSessionRegistry.hpp"
#include "model/ServerConfig.hpp"

#include "model/CookieCodec.hpp"
#include "model/Localization.hpp"
#include "model/ProfilePersistence.hpp"
#include "model/WebShortcuts.hpp"
#include "engine/ProfileCatalog.hpp"

#include <Wt/Http/Cookie.h>
#include <Wt/WApplication.h>
#include <Wt/WDialog.h>
#include <Wt/WMessageBox.h>
#include <Wt/WPushButton.h>
#include <Wt/WServer.h>

#include <chrono>
#include <future>
#include <Wt/WText.h>
#include <Wt/WTimer.h>

#include <algorithm>
#include <charconv>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace orca::web {
namespace {

Wt::WContainerWidget* add_container(Wt::WContainerWidget& parent, const char* style_class)
{
    auto* widget = parent.addNew<Wt::WContainerWidget>();
    widget->addStyleClass(style_class);
    return widget;
}

std::size_t workspace_index(Workspace workspace)
{
    return static_cast<std::size_t>(workspace);
}

std::string json_string_array(const std::vector<std::string>& values)
{
    std::string output{"["};
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (index != 0)
            output.push_back(',');
        output.push_back('"');
        for (const char c : values[index]) {
            if (c == '\\' || c == '"')
                output.push_back('\\');
            output.push_back(c);
        }
        output.push_back('"');
    }
    output.push_back(']');
    return output;
}

} // namespace

ApplicationFrame::ApplicationFrame()
    : m_alive(std::make_shared<std::atomic_bool>(true)),
      m_shortcut_signal(this, "orca-web-shortcut")
{
    addStyleClass("orca-app");
    load_connection_preferences();
    load_project_profiles();
    apply_color_theme(m_web_preferences.snapshot().color_theme);
    m_shortcut_signal.connect([this](std::string chord, bool editing) {
        handle_shortcut(std::move(chord), editing);
    });
    install_shortcut_handler();
    create_header();

    m_notice = addNew<Wt::WText>("", Wt::TextFormat::Plain);
    m_notice->addStyleClass("notice");
    m_notice->setHidden(true);

    m_content = add_container(*this, "workspace-host");
    create_status_bar();
    show_workspace(Workspace::prepare);
    initialize_backup();
    if (!setup_wizard_completed() && !profile_vendors().empty())
        show_setup_wizard(false);
    install_ui_translation();
    register_mcp_session();
}

ApplicationFrame::~ApplicationFrame()
{
    unregister_mcp_session();
    m_alive->store(false, std::memory_order_release);
    m_slice_job.cancel_and_wait();
    m_gcode_import_job.cancel_and_wait();
    m_calibration_job.cancel_and_wait();
    m_backup_job.cancel_and_wait();
    m_auto_orient_job.cancel_and_wait();
    m_model_cut_job.cancel_and_wait();
    m_model_simplify_job.cancel_and_wait();
    m_model_boolean_job.cancel_and_wait();
    m_model_split_job.cancel_and_wait();
    m_model_repair_job.cancel_and_wait();
    m_model_arrange_job.cancel_and_wait();
    m_model_paint_job.cancel_and_wait();
    m_model_replace_job.cancel_and_wait();
    m_text_emboss_job.cancel_and_wait();
}

void ApplicationFrame::create_header()
{
    auto* header = add_container(*this, "app-header");
    auto* bar = add_container(*header, "topbar");

    auto* brand = add_container(*bar, "brand");
    auto* brand_mark = brand->addNew<Wt::WText>("OW", Wt::TextFormat::Plain);
    brand_mark->addStyleClass("brand-mark");
    auto* brand_copy = add_container(*brand, "brand-copy");
    auto* brand_name = brand_copy->addNew<Wt::WText>("ORCAWEBUI", Wt::TextFormat::Plain);
    brand_name->addStyleClass("brand-name");
    auto* brand_subtitle = brand_copy->addNew<Wt::WText>("UNOFFICIAL FORK", Wt::TextFormat::Plain);
    brand_subtitle->addStyleClass("brand-subtitle");

    auto* actions = add_container(*bar, "header-actions");
    auto* new_project = actions->addNew<Wt::WPushButton>("New project");
    new_project->addStyleClass("button button-quiet");
    new_project->clicked().connect([this]() { request_new_project(); });

    auto* add_model = actions->addNew<Wt::WPushButton>("Add model");
    add_model->addStyleClass("button button-primary");
    add_model->clicked().connect([this]() {
        if (m_workspace != Workspace::prepare)
            show_workspace(Workspace::prepare);
        if (m_prepare_panel)
            m_prepare_panel->open_model_file_picker();
    });

    auto* navigation = add_container(*header, "workspace-navigation");
    struct Item
    {
        const char* label;
        Workspace   workspace;
    };
    static constexpr Item items[] = {
        {"Prepare", Workspace::prepare},
        {"Preview", Workspace::preview},
        {"Calibration", Workspace::calibration},
        {"Device", Workspace::device},
        {"Project", Workspace::project},
        {"Preferences", Workspace::preferences},
    };

    for (const auto& item : items) {
        auto* button = navigation->addNew<Wt::WPushButton>(item.label);
        button->addStyleClass("workspace-tab");
        const auto index = workspace_index(item.workspace);
        m_navigation[index] = button;
        button->clicked().connect([this, workspace = item.workspace]() { show_workspace(workspace); });
    }
}

void ApplicationFrame::create_status_bar()
{
    m_status_bar = add_container(*this, "app-statusbar");
    m_status_bar->setAttributeValue("role", "status");
    m_status_bar->setAttributeValue("aria-live", "polite");
    auto* inner = add_container(*m_status_bar, "statusbar-inner");
    auto* project = add_container(*inner, "statusbar-project");
    m_status_project = project->addNew<Wt::WText>("No models", Wt::TextFormat::Plain);
    m_status_project->addStyleClass("statusbar-project-text");

    auto* activity = m_status_activity_host = add_container(*inner, "statusbar-activity");
    m_status_activity = activity->addNew<Wt::WText>("Ready", Wt::TextFormat::Plain);
    m_status_activity->addStyleClass("statusbar-activity-text");
    m_status_preview_button = inner->addNew<Wt::WPushButton>("Open Preview");
    m_status_preview_button->addStyleClass("button button-quiet statusbar-preview-button");
    m_status_preview_button->clicked().connect([this]() {
        if (m_workspace != Workspace::preview)
            show_workspace(Workspace::preview);
    });
}

void ApplicationFrame::update_status_bar()
{
    if (!m_status_bar || !m_status_project || !m_status_activity)
        return;
    const ProfileSelection profiles = m_project_settings.snapshot();
    const bool result_current = !m_slice_state.result || slice_result_is_current(*m_slice_state.result);
    const FrameStatusText status = frame_status_text(m_store.models().size(), profiles.printer, profiles.process,
                                                     profiles.overrides.size(), m_slice_state, result_current);
    m_status_project->setText(status.project);
    m_status_activity->setText(status.activity);
    m_status_activity_host->removeStyleClass("statusbar-running");
    m_status_activity_host->removeStyleClass("statusbar-success");
    m_status_activity_host->removeStyleClass("statusbar-error");
    if (m_slice_state.running)
        m_status_activity_host->addStyleClass("statusbar-running");
    else if (m_slice_state.result && m_slice_state.result->success)
        m_status_activity_host->addStyleClass("statusbar-success");
    else if (m_slice_state.result && !m_slice_state.result->canceled)
        m_status_activity_host->addStyleClass("statusbar-error");

    const bool action = status.preview_action && m_workspace != Workspace::preview;
    m_status_preview_button->setHidden(!action);
}

void ApplicationFrame::install_shortcut_handler()
{
    auto* application = Wt::WApplication::instance();
    if (!application)
        return;
    const std::string emit = m_shortcut_signal.createCall({"chord", "isEditable"});
    application->doJavaScript(R"JS(
(function() {
    if (window.orcaWebShortcutInstalled)
        return;
    window.orcaWebShortcutInstalled = true;
    window.orcaWebShortcuts = {
        always: new Set(),
        contextual: new Set(),
        repeat: new Set(),
        set: function(always, contextual, repeat) {
            this.always = new Set(always);
            this.contextual = new Set(contextual);
            this.repeat = new Set(repeat);
        }
    };
    function isEditableTarget(target) {
        const element = target && target.nodeType === 1 ? target : target && target.parentElement;
        return Boolean(element && (element.isContentEditable ||
            element.closest('input, textarea, select, [contenteditable]')));
    }
    function shortcutKey(event) {
        if (event.code && event.code.indexOf('Key') === 0)
            return event.code.slice(3);
        if (event.code && /^Digit[0-9]$/.test(event.code))
            return event.code.slice(5);
        let key = event.key || '';
        if (key.length === 1)
            return key.toUpperCase();
        if (key === 'Backspace')
            return 'Delete';
        return key;
    }
    function shortcutChord(event) {
        const key = shortcutKey(event);
        if (!key)
            return '';
        const mac = /Mac|iPhone|iPad|iPod/.test(navigator.platform || navigator.userAgent);
        const command = key === 'Tab' ? event.ctrlKey : (mac ? event.metaKey : event.ctrlKey);
        const parts = [];
        if (command)
            parts.push('Ctrl');
        if (event.altKey)
            parts.push('Alt');
        if (event.shiftKey)
            parts.push('Shift');
        parts.push(key);
        return parts.join('+');
    }
    window.orcaWebShortcutHandler = function(event) {
        if (event.defaultPrevented || event.isComposing || !event.key || document.querySelector('.Wt-dialog'))
            return;
        const chord = shortcutChord(event);
        const isEditable = isEditableTarget(event.target);
        if (!window.orcaWebShortcuts.always.has(chord)) {
            if (isEditable || !window.orcaWebShortcuts.contextual.has(chord))
                return;
        }
        event.preventDefault();
        event.stopImmediatePropagation();
        if (event.repeat && !window.orcaWebShortcuts.repeat.has(chord))
            return;
        )JS" + emit + R"JS(;
    };
    document.addEventListener('keydown', window.orcaWebShortcutHandler, true);
})();
)JS");
}

void ApplicationFrame::update_client_shortcuts()
{
    auto* application = Wt::WApplication::instance();
    if (!application)
        return;
    std::vector<std::string> contextual = web_shortcut_chords(ShortcutContext::non_text);
    if (m_workspace == Workspace::prepare) {
        const std::vector<std::string> prepare = web_shortcut_chords(ShortcutContext::prepare);
        contextual.insert(contextual.end(), prepare.begin(), prepare.end());
    }
    application->doJavaScript(
        "window.orcaWebShortcuts && window.orcaWebShortcuts.set(" +
        json_string_array(web_shortcut_chords(ShortcutContext::global)) + "," +
        json_string_array(contextual) + "," + json_string_array(repeatable_shortcut_chords()) + ");");
}

void ApplicationFrame::handle_shortcut(std::string chord, bool editing)
{
    const auto& shortcuts = web_shortcuts();
    const auto found = std::find_if(shortcuts.begin(), shortcuts.end(), [&](const WebShortcut& shortcut) {
        return shortcut.chord == chord;
    });
    if (found == shortcuts.end())
        return;
    if (found->context == ShortcutContext::prepare &&
        (editing || m_workspace != Workspace::prepare || !m_prepare_panel))
        return;
    if (found->context == ShortcutContext::non_text && editing)
        return;
    run_shortcut(found->action);
}

void ApplicationFrame::run_shortcut(ShortcutAction action)
{
    const auto apply_camera_view = [this](ModelCameraView view) {
        if (m_workspace == Workspace::preview && m_preview_panel) {
            m_preview_panel->set_camera_view(view);
            return;
        }
        if (m_workspace == Workspace::prepare && m_prepare_panel) {
            m_prepare_panel->set_camera_view(view);
            return;
        }
        show_workspace(Workspace::prepare);
        if (m_prepare_panel)
            m_prepare_panel->set_camera_view(view);
    };

    switch (action) {
    case ShortcutAction::new_project:
        request_new_project();
        break;
    case ShortcutAction::open_project:
    case ShortcutAction::import_model:
        if (m_workspace != Workspace::prepare)
            show_workspace(Workspace::prepare);
        if (m_prepare_panel)
            m_prepare_panel->open_model_file_picker(action == ShortcutAction::open_project);
        break;
    case ShortcutAction::save_project:
    case ShortcutAction::save_project_as:
        if (m_workspace != Workspace::project)
            show_workspace(Workspace::project);
        if (start_project_save() && m_project_panel)
            m_project_panel->show_project_save_state(m_project_save_state);
        break;
    case ShortcutAction::slice_plate:
        if (m_workspace != Workspace::preview)
            show_workspace(Workspace::preview);
        if (m_preview_panel)
            m_preview_panel->start_current_slice();
        break;
    case ShortcutAction::next_workspace:
        show_workspace(static_cast<Workspace>((workspace_index(m_workspace) + 1) % m_navigation.size()));
        break;
    case ShortcutAction::previous_workspace:
        show_workspace(static_cast<Workspace>(
            (workspace_index(m_workspace) + m_navigation.size() - 1) % m_navigation.size()));
        break;
    case ShortcutAction::camera_default:
        apply_camera_view(ModelCameraView::default_view);
        break;
    case ShortcutAction::camera_top:
        apply_camera_view(ModelCameraView::top);
        break;
    case ShortcutAction::camera_bottom:
        apply_camera_view(ModelCameraView::bottom);
        break;
    case ShortcutAction::camera_front:
        apply_camera_view(ModelCameraView::front);
        break;
    case ShortcutAction::camera_rear:
        apply_camera_view(ModelCameraView::rear);
        break;
    case ShortcutAction::camera_left:
        apply_camera_view(ModelCameraView::left);
        break;
    case ShortcutAction::camera_right:
        apply_camera_view(ModelCameraView::right);
        break;
    case ShortcutAction::camera_plate:
        apply_camera_view(ModelCameraView::plate);
        break;
    case ShortcutAction::preferences:
        if (m_workspace != Workspace::preferences)
            show_workspace(Workspace::preferences);
        break;
    case ShortcutAction::search:
        if (m_workspace != Workspace::prepare)
            show_workspace(Workspace::prepare);
        if (m_prepare_panel)
            m_prepare_panel->focus_settings_search();
        break;
    case ShortcutAction::show_shortcuts:
        show_shortcut_help();
        break;
    case ShortcutAction::select_all_models:
    case ShortcutAction::undo_models:
    case ShortcutAction::redo_models:
    case ShortcutAction::duplicate_selected_models:
    case ShortcutAction::cut_selected_models:
    case ShortcutAction::copy_selected_models:
    case ShortcutAction::paste_models:
    case ShortcutAction::move_selection_left:
    case ShortcutAction::move_selection_right:
    case ShortcutAction::move_selection_up:
    case ShortcutAction::move_selection_down:
    case ShortcutAction::rotate_selection_left:
    case ShortcutAction::rotate_selection_right:
    case ShortcutAction::delete_selected_models:
    case ShortcutAction::auto_arrange:
        if (m_prepare_panel)
            m_prepare_panel->run_shortcut(action);
        break;
    }
}

void ApplicationFrame::show_shortcut_help()
{
    auto message = addChild(std::make_unique<Wt::WMessageBox>(
        "Keyboard shortcuts", shortcut_help_html(), Wt::Icon::Information, Wt::StandardButton::Ok));
    message->setModal(true);
    message->buttonClicked().connect([this, message]() {
        message->accept();
        removeChild(message);
    });
    message->show();
}

bool ApplicationFrame::setup_wizard_completed() const
{
    if (load_shared_server_config().setup_completed)
        return true;
    auto* application = Wt::WApplication::instance();
    if (!application)
        return true;
    const std::string* completed = application->environment().getCookie("orca_setup_complete");
    return completed != nullptr && *completed == "1";
}

void ApplicationFrame::mark_setup_wizard_completed()
{
    save_shared_setup_completed(true);
    auto* application = Wt::WApplication::instance();
    if (!application)
        return;
    Wt::Http::Cookie cookie("orca_setup_complete", "1", std::chrono::seconds(30 * 24 * 60 * 60));
    cookie.setHttpOnly(true);
    cookie.setSameSite(Wt::Http::Cookie::SameSite::Lax);
    application->setCookie(cookie);
}

void ApplicationFrame::show_setup_wizard(bool notify_unavailable)
{
    if (m_setup_dialog)
        return;
    if (profile_vendors().empty()) {
        if (notify_unavailable)
            show_notice("This web build does not include the OrcaSlicer profile catalog required by the setup wizard.",
                        NoticeKind::information);
        return;
    }

    m_setup_wizard_applied = false;
    Wt::WDialog* dialog = addChild(std::make_unique<Wt::WDialog>("OrcaWebUI Setup Wizard"));
    m_setup_dialog = dialog;
    dialog->setModal(true);
    dialog->setWidth(Wt::WLength(920, Wt::LengthUnit::Pixel));
    dialog->contents()->addNew<SetupWizard>(
        m_project_settings,
        m_printer_connection,
        m_session_updates,
        [this](const ProfileSelection& selection) {
            m_project_settings.commit(selection);
            store_project_profiles(selection);
            m_setup_wizard_applied = true;
        },
        [this](const PrinterConnection& connection) {
            m_printer_connection.set(connection);
            store_connection_preferences(connection, m_web_preferences.snapshot());
        },
        [dialog](bool) { dialog->accept(); },
        [this](const char* message, NoticeKind kind) { show_notice(message, kind); });
    dialog->finished().connect([this](Wt::DialogCode) {
        Wt::WDialog* finished = m_setup_dialog;
        m_setup_dialog = nullptr;
        if (finished)
            removeChild(finished);
        mark_setup_wizard_completed();
        const bool applied = m_setup_wizard_applied;
        m_setup_wizard_applied = false;
        if (applied) {
            show_workspace(Workspace::prepare);
            show_notice("Printer, process and filament setup applied.", NoticeKind::success);
        }
    });
    dialog->show();
}

void ApplicationFrame::install_ui_translation()
{
    auto* application = Wt::WApplication::instance();
    if (!application)
        return;
    const std::string language = normalize_ui_language(m_web_preferences.snapshot().language);
    if (language == "en" || ui_language_po_path(language).empty())
        return;

    const std::string url = "/i18n/" + language + "/OrcaSlicer_" + language + ".po";
    const std::string script = R"JS((function(){
if(window.__orcaTranslationInstalled)return;
window.__orcaTranslationInstalled=true;
const map=new Map();
function unescapePo(value){
  return value.replace(/\\(["\\ntr])/g,function(_,c){return c==='n'?'\n':c==='r'?'\r':c==='t'?'\t':c;})
              .replace(/\\x([0-9a-fA-F]{2})/g,function(_,h){return String.fromCharCode(parseInt(h,16));});
}
function parsePo(text){
  let context='',id='',str='',plural='',field='',fuzzy=false;
  function flush(){
    if(id&&!context&&!fuzzy&&str&&!map.has(id))map.set(id,str);
    context='';id='';str='';plural='';field='';fuzzy=false;
  }
  for(const raw of text.split(/\r?\n/)){
    const line=raw.trim();
    if(!line){flush();continue;}
    if(line.startsWith('#,')){if(line.includes('fuzzy'))fuzzy=true;continue;}
    if(line.startsWith('#'))continue;
    let m;
    if((m=line.match(/^msgctxt\s+"(.*)"$/))){context=unescapePo(m[1]);continue;}
    if((m=line.match(/^msgid\s+"(.*)"$/))){if(field&&id)flush();id=unescapePo(m[1]);field='id';continue;}
    if((m=line.match(/^msgid_plural\s+"(.*)"$/))){plural=unescapePo(m[1]);field='plural';continue;}
    if((m=line.match(/^msgstr(?:\[(\d+)\])?\s+"(.*)"$/))){if(!m[1]||m[1]==='0'){str=unescapePo(m[2]);field='str';}else field='other';continue;}
    if((m=line.match(/^"(.*)"$/))){const part=unescapePo(m[1]);if(field==='id')id+=part;else if(field==='plural')plural+=part;else if(field==='str')str+=part;}
  }
  flush();
}
const skipped='script,style,noscript,code,pre,textarea,input,.model-name,.part-name,.object-name,.model-meta,.setup-wizard-summary-value';
function translateValue(value){
  const match=value.match(/^(\s*)([\s\S]*?)(\s*)$/);if(!match)return value;
  const translated=map.get(match[2]);return translated?match[1]+translated+match[3]:value;
}
function canTranslate(element){return element&&!element.closest(skipped);}
function visit(root){
  if(!root)return;
  if(root.nodeType===1){
    for(const attribute of ['placeholder','title','aria-label']){
      if(!canTranslate(root))continue;
      const value=root.getAttribute(attribute);if(!value)continue;
      const translated=map.get(value);if(translated)root.setAttribute(attribute,translated);
    }
  }
  const walker=document.createTreeWalker(root,NodeFilter.SHOW_TEXT,{acceptNode:function(node){
    return canTranslate(node.parentElement)?NodeFilter.FILTER_ACCEPT:NodeFilter.FILTER_REJECT;
  }});
  let node;
  while((node=walker.nextNode())){
    const value=node.nodeValue;if(!value||!value.trim())continue;
    const translated=translateValue(value);if(translated!==value)node.nodeValue=translated;
  }
  if(root.querySelectorAll){
    for(const element of root.querySelectorAll('[placeholder],[title],[aria-label]')){
      if(!canTranslate(element))continue;
      for(const attribute of ['placeholder','title','aria-label']){
        const value=element.getAttribute(attribute);if(!value)continue;
        const translated=map.get(value);if(translated)element.setAttribute(attribute,translated);
      }
    }
  }
}
let observer=null,pending=false;
function translatePage(){
  if(document.title){const translated=map.get(document.title);if(translated)document.title=translated;}
  visit(document.body);
}
function schedule(){
  if(pending)return;pending=true;
  requestAnimationFrame(function(){
    pending=false;if(observer)observer.disconnect();translatePage();
    if(observer&&document.body)observer.observe(document.body,{childList:true,subtree:true,characterData:true});
  });
}
fetch(')JS" + url + R"JS(').then(function(response){return response.text();}).then(function(text){
  parsePo(text);translatePage();
  observer=new MutationObserver(schedule);
  if(document.body)observer.observe(document.body,{childList:true,subtree:true,characterData:true});
}).catch(function(){});
})();)JS";
    application->doJavaScript(script);
}

void ApplicationFrame::show_workspace(Workspace workspace)
{
    if (m_workspace == Workspace::prepare && workspace != Workspace::prepare) {
        m_model_preview_job.cancel_and_wait();
        m_layer_height_profile_job.cancel_and_wait();
        m_auto_orient_job.cancel_and_wait();
        m_model_cut_job.cancel_and_wait();
        m_model_simplify_job.cancel_and_wait();
        m_model_boolean_job.cancel_and_wait();
        m_model_split_job.cancel_and_wait();
        m_model_repair_job.cancel_and_wait();
        m_model_arrange_job.cancel_and_wait();
        m_model_paint_job.cancel_and_wait();
        m_model_replace_job.cancel_and_wait();
        m_text_emboss_job.cancel_and_wait();
    }
    if (m_workspace != workspace && m_project_file_job.operation() == ProjectFileJob::Operation::inspect)
        m_project_file_job.cancel_and_wait();
    m_workspace = workspace;
    for (std::size_t index = 0; index < m_navigation.size(); ++index) {
        auto* button = m_navigation[index];
        if (!button)
            continue;
        if (index == workspace_index(workspace))
            button->addStyleClass("active");
        else
            button->removeStyleClass("active");
    }

    m_prepare_panel = nullptr;
    m_preview_panel = nullptr;
    m_calibration_panel = nullptr;
    m_project_panel = nullptr;
    m_content->clear();
    switch (workspace) {
    case Workspace::prepare:
        m_prepare_panel = m_content->addNew<PreparePanel>(
            m_store, m_project_settings, m_web_preferences, m_session_updates, m_project_file_job,
            m_model_preview_job, m_layer_height_profile_job, m_auto_orient_job, m_model_cut_job,
            m_model_simplify_job, m_model_boolean_job, m_model_split_job, m_model_repair_job,
            m_model_arrange_job, m_model_paint_job, m_model_replace_job, m_text_emboss_job,
            [this](const char* message, NoticeKind kind) { show_notice(message, kind); },
            [this](const ProfileSelection& profiles) { store_project_profiles(profiles); },
            [this]() {
                refresh_slice_freshness();
                schedule_backup();
            });
        break;
    case Workspace::preview:
    {
        const std::uint64_t plate_id = m_store.active_plate_id();
        const SliceViewState& state = slice_state_for(plate_id);
        m_preview_panel = m_content->addNew<PreviewPanel>(
            m_store, m_project_settings, state, plate_slice_is_current(plate_id), m_imported_gcode_state,
            [this]() { start_slice(); },
            [this]() { start_slice_all(); },
            [this]() { cancel_slice(); },
            [this](const std::filesystem::path& path, const std::string& name) {
                return open_gcode_file(path, name);
            },
            [this]() { cancel_gcode_import(); });
        break;
    }
    case Workspace::calibration:
        m_calibration_panel = m_content->addNew<CalibrationPanel>(
            m_project_settings, m_calibration_state,
            [this](CalibrationRequest request) { return start_calibration(std::move(request)); },
            [this]() { cancel_calibration(); },
            [this]() {
                if (m_calibration_state.result && m_calibration_state.result->success) {
                    if (m_gcode_import_job.running())
                        cancel_gcode_import();
                    m_imported_gcode_state = {};
                    m_imported_gcode_state.result = *m_calibration_state.result;
                }
                show_workspace(Workspace::preview);
            },
            [this]() { show_workspace(Workspace::device); },
            m_calibration_has_params ? &m_calibration_params : nullptr,
            [this](const ProfileSelection& profiles) { store_project_profiles(profiles); });
        break;
    case Workspace::device:
        m_content->addNew<DevicePanel>(m_store, m_project_settings, m_printer_connection, m_session_output,
                                       m_device_client,
                                       m_session_updates,
                                       [this]() {
                                           store_connection_preferences(
                                               m_printer_connection.snapshot(), m_web_preferences.snapshot());
                                       },
                                       [this](const ProfileSelection& profiles) {
                                           store_project_profiles(profiles);
                                       });
        break;
    case Workspace::project:
        m_project_panel = m_content->addNew<ProjectPanel>(
            m_store, m_project_settings, m_project_save_state, m_model_export_job, m_session_updates,
            [this]() { return start_project_save(); },
            [this](const char* message, NoticeKind kind) { show_notice(message, kind); },
            [this]() { request_new_project(); });
        break;
    case Workspace::preferences:
        m_content->addNew<PreferencesPanel>(
            m_printer_connection, m_web_preferences,
            [this](const char* message, NoticeKind kind) { show_notice(message, kind); },
            [this](const PrinterConnection& connection, const WebPreferencesState& preferences) {
                auto* application = Wt::WApplication::instance();
                std::string previous_language = "en";
                if (application) {
                    if (const std::string* language = application->environment().getCookie("orca_language"))
                        previous_language = normalize_ui_language(*language);
                }
                store_connection_preferences(connection, preferences);
                apply_color_theme(preferences.color_theme);
                if (application && normalize_ui_language(preferences.language) != previous_language)
                    application->doJavaScript("window.setTimeout(function(){window.location.reload();},50);");
            },
            [this]() { show_shortcut_help(); },
            [this]() { show_setup_wizard(true); });
        break;
    }
    update_client_shortcuts();
    update_status_bar();
}

void ApplicationFrame::show_notice(const char* message, NoticeKind kind)
{
    m_notice->removeStyleClass("notice-information");
    m_notice->removeStyleClass("notice-success");
    m_notice->removeStyleClass("notice-error");
    switch (kind) {
    case NoticeKind::information: m_notice->addStyleClass("notice-information"); break;
    case NoticeKind::success: m_notice->addStyleClass("notice-success"); break;
    case NoticeKind::error: m_notice->addStyleClass("notice-error"); break;
    }
    m_notice->setText(message);
    m_notice->setHidden(false);
}

void ApplicationFrame::request_new_project()
{
    if (m_store.models().empty()) {
        clear_project();
        return;
    }

    auto message = addChild(std::make_unique<Wt::WMessageBox>(
        "Start a new project",
        "The models in this browser session will be removed. Continue?",
        Wt::Icon::Warning,
        Wt::StandardButton::Yes | Wt::StandardButton::No));
    message->setModal(true);
    message->buttonClicked().connect([this, message]() {
        const bool confirmed = message->buttonResult() == Wt::StandardButton::Yes;
        message->accept();
        removeChild(message);
        if (confirmed)
            clear_project();
    });
    message->show();
}

void ApplicationFrame::clear_project()
{
    clear_backup();
    m_slice_job.cancel_and_wait();
    m_gcode_import_job.cancel_and_wait();
    ++m_gcode_import_generation;
    m_imported_gcode_state = {};
    ++m_slice_generation;
    m_slice_state = {};
    m_plate_slice_states.clear();
    m_slice_batch.reset();
    m_current_slice_plate_id = 0;
    if (m_slice_queue_timer)
        m_slice_queue_timer->stop();
    m_project_file_job.cancel_and_wait();
    ++m_project_save_generation;
    m_project_save_state = {};
    m_model_preview_job.cancel_and_wait();
    m_layer_height_profile_job.cancel_and_wait();
    m_auto_orient_job.cancel_and_wait();
    m_model_cut_job.cancel_and_wait();
    m_model_simplify_job.cancel_and_wait();
    m_model_boolean_job.cancel_and_wait();
    m_model_split_job.cancel_and_wait();
    m_model_repair_job.cancel_and_wait();
    m_model_arrange_job.cancel_and_wait();
    m_model_paint_job.cancel_and_wait();
    m_model_replace_job.cancel_and_wait();
    m_model_export_job.cancel_and_wait();
    m_store.clear();
    m_calibration_has_params = false;
    m_calibration_params = {};
    m_project_settings.clear_history();
    m_session_output.clear();
    show_notice("A new empty project is ready.", NoticeKind::information);
    show_workspace(Workspace::prepare);
}

bool ApplicationFrame::start_project_save()
{
    if (m_project_file_job.running() || m_store.models().empty())
        return false;
    const std::uint64_t generation = ++m_project_save_generation;
    begin_project_save_view(m_project_save_state, generation);
    const auto output = m_store.root() / ("project-" + std::to_string(m_next_project_id++) + ".3mf");
    auto* application = Wt::WApplication::instance();
    const std::string session_id = application->sessionId();
    auto* updates = &m_session_updates;
    m_session_updates.acquire();
    const auto alive = m_alive;
    const bool started = m_project_file_job.start_save(
        m_store.models(), m_store.plates(), m_store.active_plate_id(), m_project_settings.snapshot(), output,
        [this, alive, session_id, generation, updates](ProjectFileResult result) {
            if (auto* server = Wt::WServer::instance()) {
                server->post(session_id, [this, alive, generation, updates,
                                         result = std::move(result)]() mutable {
                    if (!alive->load(std::memory_order_acquire) || !Wt::WApplication::instance())
                        return;
                    if (!complete_project_save_view(m_project_save_state, generation, std::move(result))) {
                        updates->release();
                        return;
                    }
                    const ProjectFileResult& completed = *m_project_save_state.result;
                    if (m_project_panel)
                        m_project_panel->show_project_save_state(m_project_save_state);
                    if (completed.success) {
                        clear_backup();
                        show_notice("Project archive is ready. Open Project to download it.", NoticeKind::success);
                    } else
                        show_notice(completed.error.empty() ? "The project could not be saved."
                                                            : completed.error.c_str(),
                                    NoticeKind::error);
                    Wt::WApplication::instance()->triggerUpdate();
                    updates->release();
                });
            }
        });
    if (!started) {
        m_session_updates.release();
        m_project_save_state = {};
    }
    return started;
}

void ApplicationFrame::initialize_backup()
{
    if (!ProjectFileJob::projects_available() || m_backup_timer)
        return;
    m_backup_timer = std::make_unique<Wt::WTimer>();
    m_backup_timer->setInterval(std::chrono::milliseconds(1500));
    m_backup_timer->setSingleShot(true);
    m_backup_timer->timeout().connect([this]() {
        m_backup_timer->stop();
        m_backup_timer_running = false;
        if (!m_backup_dirty || m_backup_restoring || m_store.models().empty()) {
            if (m_store.models().empty())
                m_backup_dirty = false;
            return;
        }
        if (!m_backup_job.running())
            start_backup_save();
    });
    m_backup_token = read_backup_token();
    if (!m_backup_token.empty() && !m_backups.exists(m_backup_token)) {
        m_backup_token.clear();
        store_backup_token({});
    }
    check_backup_restore();
}

void ApplicationFrame::schedule_backup()
{
    if (!ProjectFileJob::projects_available() || !m_backup_timer || m_backup_restoring)
        return;
    if (m_store.models().empty()) {
        m_backup_dirty = false;
        return;
    }
    ++m_backup_generation;
    m_backup_dirty = true;
    if (!m_backup_timer_running) {
        m_backup_timer_running = true;
        m_backup_timer->start();
    }
}

void ApplicationFrame::start_backup_save()
{
    if (m_backup_job.running() || m_store.models().empty())
        return;
    if (!SessionBackup::valid_token(m_backup_token))
        m_backup_token = SessionBackup::new_token();
    if (!SessionBackup::valid_token(m_backup_token)) {
        m_backup_dirty = false;
        show_notice("Automatic backup is unavailable because a recovery token could not be generated.",
                    NoticeKind::error);
        return;
    }
    std::string backup_error;
    if (!m_backups.prepare(m_backup_token, backup_error)) {
        m_backup_dirty = false;
        show_notice(backup_error.empty() ? "The automatic backup directory is unavailable."
                                         : backup_error.c_str(),
                    NoticeKind::error);
        return;
    }
    store_backup_token(m_backup_token);

    const std::string token = m_backup_token;
    const std::uint64_t generation = m_backup_generation;
    const std::filesystem::path working = m_backups.working_path(token, generation);
    const std::filesystem::path final_path = m_backups.archive_path(token);
    if (working.empty() || final_path.empty())
        return;
    m_backup_dirty = false;

    auto* application = Wt::WApplication::instance();
    const std::string session_id = application->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_session_updates;
    m_session_updates.acquire();
    const bool started = m_backup_job.start_save(
        m_store.models(), m_store.plates(), m_store.active_plate_id(), m_project_settings.snapshot(), working,
        [this, alive, session_id, updates, generation, token, working, final_path](ProjectFileResult result) {
            bool stored = result.success;
            std::string failure = result.error;
            if (stored) {
                std::error_code filesystem_error;
                std::filesystem::rename(result.project_path, final_path, filesystem_error);
                if (filesystem_error) {
                    filesystem_error.clear();
                    std::filesystem::remove(final_path, filesystem_error);
                    filesystem_error.clear();
                    std::filesystem::rename(result.project_path, final_path, filesystem_error);
                }
                if (filesystem_error) {
                    stored = false;
                    failure = "The completed automatic backup could not be installed.";
                }
            }
            if (!stored) {
                std::error_code remove_error;
                std::filesystem::remove(working, remove_error);
            }
            if (auto* server = Wt::WServer::instance()) {
                server->post(session_id, [this, alive, updates, generation, token, stored,
                                         failure = std::move(failure)]() mutable {
                    if (!alive->load(std::memory_order_acquire) || !Wt::WApplication::instance())
                        return;
                    finish_backup_save(generation, token, stored, std::move(failure));
                    Wt::WApplication::instance()->triggerUpdate();
                    updates->release();
                });
            }
        });
    if (!started) {
        m_session_updates.release();
        m_backup_dirty = true;
    }
}

void ApplicationFrame::finish_backup_save(std::uint64_t generation, std::string token, bool success,
                                          std::string error)
{
    if (token.empty() || token != m_backup_token)
        return;
    if (!success) {
        m_backup_dirty = false;
        const std::string message = error.empty() ? "The automatic project backup could not be written."
                                                  : error;
        show_notice(message.c_str(), NoticeKind::error);
        return;
    }
    if (generation != m_backup_generation || m_backup_dirty)
        schedule_backup();
}

void ApplicationFrame::check_backup_restore()
{
    if (m_backup_token.empty() || !m_backups.exists(m_backup_token))
        return;
    m_backup_restoring = true;
    auto message = addChild(std::make_unique<Wt::WMessageBox>(
        "Restore unsaved project",
        "Previously unsaved items have been detected. Do you want to restore them?",
        Wt::Icon::Question, Wt::StandardButton::Yes | Wt::StandardButton::No));
    message->setModal(true);
    message->buttonClicked().connect([this, message]() {
        const Wt::StandardButton response = message->buttonResult();
        message->accept();
        removeChild(message);
        if (response == Wt::StandardButton::Yes)
            restore_backup_archive();
        else if (response == Wt::StandardButton::No)
            clear_backup();
        else
            m_backup_restoring = false;
    });
    message->show();
}

void ApplicationFrame::restore_backup_archive()
{
    if (m_backup_job.running()) {
        show_notice("Another project archive operation is already running.", NoticeKind::information);
        return;
    }
    const std::filesystem::path path = m_backups.archive_path(m_backup_token);
    if (path.empty() || !m_backups.exists(m_backup_token)) {
        clear_backup();
        show_notice("The automatic backup archive is no longer available.", NoticeKind::error);
        return;
    }
    auto* application = Wt::WApplication::instance();
    const std::string session_id = application->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_session_updates;
    m_session_updates.acquire();
    const bool started = m_backup_job.start_inspection(
        path, [this, alive, session_id, updates](ProjectFileResult result) {
            if (auto* server = Wt::WServer::instance()) {
                server->post(session_id, [this, alive, updates, result = std::move(result)]() mutable {
                    if (!alive->load(std::memory_order_acquire) || !Wt::WApplication::instance())
                        return;
                    finish_backup_restore(std::move(result));
                    Wt::WApplication::instance()->triggerUpdate();
                    updates->release();
                });
            }
        });
    if (!started) {
        m_session_updates.release();
        m_backup_restoring = false;
        show_notice("The automatic backup could not be opened.", NoticeKind::error);
    }
}

void ApplicationFrame::finish_backup_restore(ProjectFileResult result)
{
    if (!result.success) {
        m_backup_restoring = false;
        show_notice(result.error.empty() ? "The automatic backup could not be read." : result.error.c_str(),
                    NoticeKind::error);
        return;
    }

    const std::filesystem::path backup_path = m_backups.archive_path(m_backup_token);
    const auto placeholder = m_store.import_file(backup_path, "automatic-backup.3mf", ImportTransfer::copy);
    if (!placeholder.ok()) {
        m_backup_restoring = false;
        show_notice(SessionStore::error_message(placeholder.error).c_str(), NoticeKind::error);
        if (!result.restored_directory.empty()) {
            std::error_code cleanup_error;
            std::filesystem::remove_all(result.restored_directory, cleanup_error);
        }
        return;
    }

    bool editable_restored = false;
    bool editable_failed = false;
    if (!result.restored_models.empty()) {
        std::vector<RestoredModelSource> sources;
        sources.reserve(result.restored_models.size());
        for (RestoredModelFile& restored : result.restored_models)
            sources.push_back({restored.path, restored.client_name, restored.media_type, restored.bytes,
                               restored.transform, restored.plate_index, restored.objects});
        const auto replacements = m_store.replace_model_with_restored(
            placeholder.model->id, sources, result.restored_plates, result.restored_active_plate_index);
        if (replacements) {
            editable_restored = true;
            std::error_code remove_error;
            std::filesystem::remove(placeholder.model->stored_path, remove_error);
        } else {
            editable_failed = true;
        }
    }
    if (!result.restored_directory.empty()) {
        std::error_code cleanup_error;
        std::filesystem::remove_all(result.restored_directory, cleanup_error);
    }

    bool profiles_restored = false;
    m_backup_restoring = false;
    if (!result.profiles.printer.empty()) {
        const ProfileCatalog& catalog =
            load_profile_catalog(result.profiles.vendor.empty() ? "Custom" : result.profiles.vendor);
        if (catalog.available() && profile_selection_valid(catalog, result.profiles)) {
            m_project_settings.commit(result.profiles);
            profiles_restored = true;
        }
    }
    show_workspace(Workspace::prepare);
    if (profiles_restored)
        store_project_profiles(result.profiles);
    schedule_backup();

    if (editable_failed)
        show_notice("The editable source models could not be restored, so the native backup geometry was loaded instead.",
                    NoticeKind::information);
    else if (editable_restored && profiles_restored)
        show_notice("Unsaved project and profiles restored from the automatic backup.", NoticeKind::success);
    else if (editable_restored || profiles_restored)
        show_notice("Unsaved project restored from the automatic backup.", NoticeKind::success);
    else
        show_notice("The automatic backup geometry was restored.", NoticeKind::success);
}

void ApplicationFrame::clear_backup()
{
    if (m_backup_timer)
        m_backup_timer->stop();
    m_backup_timer_running = false;
    ++m_backup_generation;
    m_backup_dirty = false;
    m_backup_restoring = false;
    m_backup_job.cancel_and_wait();
    if (!m_backup_token.empty())
        m_backups.discard(m_backup_token);
    m_backup_token.clear();
    store_backup_token({});
}

std::string ApplicationFrame::read_backup_token() const
{
    auto* application = Wt::WApplication::instance();
    if (!application)
        return {};
    const std::string* token = application->environment().getCookie("orca_web_backup_token");
    return token != nullptr && SessionBackup::valid_token(*token) ? *token : std::string{};
}

void ApplicationFrame::store_backup_token(const std::string& token)
{
    auto* application = Wt::WApplication::instance();
    if (!application)
        return;
    Wt::Http::Cookie cookie("orca_web_backup_token", token,
                            token.empty() ? std::chrono::seconds(0)
                                          : std::chrono::seconds(30 * 24 * 60 * 60));
    cookie.setHttpOnly(true);
    cookie.setSameSite(Wt::Http::Cookie::SameSite::Lax);
    application->setCookie(cookie);
}

void ApplicationFrame::start_slice()
{
    if (m_slice_job.running() || m_slice_batch.active) {
        show_notice("Another build plate slice is already running.", NoticeKind::information);
        return;
    }
    if (!SliceJob::slicing_available()) {
        show_notice("This web build does not include the slicing engine.", NoticeKind::error);
        return;
    }
    const auto models = m_store.models_for_plate(m_store.active_plate_id());
    if (models.empty()) {
        show_notice("The active build plate has no models to slice.", NoticeKind::error);
        return;
    }

    if (m_slice_queue_timer)
        m_slice_queue_timer->stop();
    m_slice_batch.reset();
    m_session_output.clear();
    start_plate_slice(m_store.active_plate_id());
}

void ApplicationFrame::start_slice_all()
{
    if (m_slice_job.running() || m_slice_batch.active) {
        show_notice("Another build plate slice is already running.", NoticeKind::information);
        return;
    }
    if (!SliceJob::slicing_available()) {
        show_notice("This web build does not include the slicing engine.", NoticeKind::error);
        return;
    }

    std::vector<std::uint64_t> populated;
    for (const ModelPlate& plate : m_store.plates()) {
        if (!m_store.models_for_plate(plate.id).empty())
            populated.push_back(plate.id);
    }
    if (populated.empty()) {
        show_notice("Add at least one model before slicing all build plates.", NoticeKind::error);
        return;
    }

    if (m_slice_queue_timer)
        m_slice_queue_timer->stop();
    m_slice_batch.start(std::move(populated));
    m_session_output.clear();
    start_next_plate_slice();
}

void ApplicationFrame::start_next_plate_slice()
{
    if (!m_slice_batch.active)
        return;
    if (m_slice_job.running()) {
        schedule_next_plate_slice();
        return;
    }

    while (const std::optional<SliceBatchStep> step = m_slice_batch.take_next()) {
        const std::uint64_t plate_id = step->plate_id;
        if (m_store.models_for_plate(plate_id).empty()) {
            const std::uint64_t generation = ++m_slice_generation;
            SliceViewState& state = slice_state_for(plate_id);
            begin_slice_view(state, generation);
            SliceResult result;
            result.plate_id = plate_id;
            result.project_fingerprint = m_store.slice_fingerprint(plate_id);
            result.settings_revision = m_project_settings.revision();
            result.error = "The build plate has no models to slice.";
            complete_slice_view(state, generation, std::move(result));
            m_slice_state = state;
            if (m_preview_panel && m_store.active_plate_id() == plate_id)
                m_preview_panel->show_slice_result(*state.result);
            m_slice_batch.record(false, false);
            continue;
        }
        start_plate_slice(plate_id, step->position);
        return;
    }
    finish_slice_all();
}

void ApplicationFrame::start_plate_slice(std::uint64_t plate_id, std::size_t batch_position)
{
    if (m_slice_job.running() || !SliceJob::slicing_available())
        return;
    const auto models = m_store.models_for_plate(plate_id);
    if (models.empty()) {
        show_notice("The build plate has no models to slice.", NoticeKind::error);
        return;
    }
    PlateSettings plate_settings;
    for (const ModelPlate& plate : m_store.plates()) {
        if (plate.id == plate_id) {
            plate_settings = plate.settings;
            break;
        }
    }

    SliceViewState& state = slice_state_for(plate_id);
    const std::uint64_t generation = ++m_slice_generation;
    begin_slice_view(state, generation);
    const std::size_t position = batch_position == 0 ? 1 : batch_position;
    if (m_slice_batch.active) {
        state.progress.message = "Plate " + std::to_string(position) + " of " +
                                 std::to_string(m_slice_batch.total) + " • " + state.progress.message;
    }
    m_slice_state = state;
    m_current_slice_plate_id = plate_id;
    const std::uint64_t project_fingerprint = m_store.slice_fingerprint(plate_id);
    const std::uint64_t settings_revision = m_project_settings.revision();
    update_status_bar();
    if (m_preview_panel && m_store.active_plate_id() == plate_id)
        m_preview_panel->update_slice_progress(state.progress);

    const auto output = m_store.root() / ("slice-" + std::to_string(m_next_slice_id++) + ".gcode");
    auto* application = Wt::WApplication::instance();
    const std::string session_id = application->sessionId();
    auto* updates = &m_session_updates;
    m_session_updates.acquire();
    const auto alive = m_alive;
    const bool started = m_slice_job.start(
        models, output, m_project_settings.snapshot(), plate_settings,
        [this, alive, session_id, generation, plate_id, position](const SliceProgress& progress) {
            if (auto* server = Wt::WServer::instance()) {
                server->post(session_id, [this, alive, progress, generation, plate_id, position]() {
                    if (!alive->load(std::memory_order_acquire) || !Wt::WApplication::instance())
                        return;
                    SliceViewState& state = slice_state_for(plate_id);
                    if (!update_slice_view(state, generation, progress))
                        return;
                    m_slice_state = state;
                    if (m_slice_batch.active) {
                        const int plate_percent = std::clamp(progress.percent, 0, 100);
                        const int total = static_cast<int>(std::max<std::size_t>(m_slice_batch.total, 1));
                        const int completed = static_cast<int>(m_slice_batch.completed);
                        m_slice_state.progress.percent = (completed * 100 + plate_percent) / total;
                        m_slice_state.progress.message = "Plate " + std::to_string(position) + " of " +
                                                         std::to_string(m_slice_batch.total) +
                                                         (progress.message.empty() ? std::string{} :
                                                                                         " • " + progress.message);
                    }
                    if (m_preview_panel && m_store.active_plate_id() == plate_id)
                        m_preview_panel->update_slice_progress(progress);
                    update_status_bar();
                    Wt::WApplication::instance()->triggerUpdate();
                });
            }
        },
        [this, alive, session_id, generation, updates, plate_id, project_fingerprint, settings_revision](
            SliceResult result) {
            result.plate_id = plate_id;
            result.project_fingerprint = project_fingerprint;
            result.settings_revision = settings_revision;
            if (auto* server = Wt::WServer::instance()) {
                server->post(session_id, [this, alive, generation, updates,
                                         plate_id, result = std::move(result)]() mutable {
                    if (!alive->load(std::memory_order_acquire) || !Wt::WApplication::instance())
                        return;
                    SliceViewState& state = slice_state_for(plate_id);
                    if (!complete_slice_view(state, generation, std::move(result))) {
                        updates->release();
                        return;
                    }
                    m_slice_state = state;
                    const SliceResult completed = *state.result;
                    const bool result_current = slice_result_is_current(completed);
                    if (completed.success && result_current) {
                        m_session_output.set({completed.gcode_path, completed.gcode_path.filename().string(),
                                              completed.statistics.gcode_bytes, true, completed.used_filaments});
                    }
                    if (m_preview_panel && m_store.active_plate_id() == plate_id) {
                        if (result_current)
                            m_preview_panel->show_slice_result(completed);
                        else
                            m_preview_panel->show_stale_slice_result();
                    }
                    if (m_slice_batch.active) {
                        m_slice_batch.record(completed.success && result_current, completed.canceled);
                        if (completed.canceled || m_slice_batch.canceled) {
                            m_slice_batch.finish();
                            m_current_slice_plate_id = 0;
                            if (m_slice_queue_timer)
                                m_slice_queue_timer->stop();
                            show_notice("Slice all canceled.", NoticeKind::information);
                            update_status_bar();
                            Wt::WApplication::instance()->triggerUpdate();
                        } else if (m_slice_batch.has_pending()) {
                            schedule_next_plate_slice();
                            update_status_bar();
                            Wt::WApplication::instance()->triggerUpdate();
                        } else {
                            finish_slice_all();
                        }
                        updates->release();
                        return;
                    }
                    if (completed.success && result_current)
                        show_notice("Slice complete. The G-code is ready to download.", NoticeKind::success);
                    else if (completed.success)
                        show_notice("Slice finished, but the plate or settings changed. Slice it again.",
                                    NoticeKind::information);
                    else if (completed.canceled)
                        show_notice("Slice canceled.", NoticeKind::information);
                    else
                        show_notice(completed.error.empty() ? "The plate could not be sliced."
                                                            : completed.error.c_str(),
                                    NoticeKind::error);
                    update_status_bar();
                    Wt::WApplication::instance()->triggerUpdate();
                    updates->release();
                });
            }
        });
    if (!started && state.running) {
        m_session_updates.release();
        SliceResult result;
        result.plate_id = plate_id;
        result.project_fingerprint = project_fingerprint;
        result.settings_revision = settings_revision;
        result.error = "Another slice is already running.";
        complete_slice_view(state, generation, std::move(result));
        m_slice_state = state;
        if (m_preview_panel && m_store.active_plate_id() == plate_id)
            m_preview_panel->show_slice_result(*state.result);
        if (m_slice_batch.active) {
            m_slice_batch.record(false, false);
            if (m_slice_batch.has_pending())
                schedule_next_plate_slice();
            else
                finish_slice_all();
        } else {
            show_notice("Another slice is already running.", NoticeKind::error);
            update_status_bar();
        }
    }
}

void ApplicationFrame::schedule_next_plate_slice()
{
    if (!m_slice_batch.active || !m_slice_batch.has_pending())
        return;
    if (!m_slice_queue_timer) {
        m_slice_queue_timer = std::make_unique<Wt::WTimer>();
        m_slice_queue_timer->setInterval(std::chrono::milliseconds(25));
        m_slice_queue_timer->setSingleShot(true);
        m_slice_queue_timer->timeout().connect([this]() {
            if (!m_alive->load(std::memory_order_acquire) || !m_slice_batch.active)
                return;
            start_next_plate_slice();
        });
    }
    m_slice_queue_timer->start();
}

void ApplicationFrame::finish_slice_all()
{
    const std::size_t total = m_slice_batch.total;
    const std::size_t succeeded = m_slice_batch.succeeded;
    const std::size_t failed = m_slice_batch.failed;
    m_slice_batch.finish();
    m_current_slice_plate_id = 0;
    if (m_slice_queue_timer)
        m_slice_queue_timer->stop();
    if (failed == 0) {
        const std::string message = "All " + std::to_string(total) +
                                    (total == 1 ? " build plate was sliced." : " build plates were sliced.");
        show_notice(message.c_str(), NoticeKind::success);
    } else {
        const std::string message = std::to_string(succeeded) + " of " + std::to_string(total) +
                                    " build plates were sliced; " + std::to_string(failed) +
                                    " failed.";
        show_notice(message.c_str(), NoticeKind::error);
    }
    update_status_bar();
    if (Wt::WApplication::instance())
        Wt::WApplication::instance()->triggerUpdate();
}

SliceViewState& ApplicationFrame::slice_state_for(std::uint64_t plate_id)
{
    return m_plate_slice_states[plate_id];
}

bool ApplicationFrame::slice_result_is_current(const SliceResult& result) const
{
    return result.settings_revision == m_project_settings.revision() &&
           result.project_fingerprint == m_store.slice_fingerprint(result.plate_id);
}

bool ApplicationFrame::plate_slice_is_current(std::uint64_t plate_id) const
{
    const auto found = m_plate_slice_states.find(plate_id);
    if (found == m_plate_slice_states.end() || !found->second.result)
        return true;
    return slice_result_is_current(*found->second.result);
}

void ApplicationFrame::refresh_slice_freshness()
{
    if (m_slice_state.result && !slice_result_is_current(*m_slice_state.result) &&
        m_session_output.snapshot().from_slice) {
        m_session_output.clear();
    }
    update_status_bar();
    if (m_workspace == Workspace::preview && m_preview_panel) {
        const std::uint64_t plate_id = m_store.active_plate_id();
        const auto found = m_plate_slice_states.find(plate_id);
        if (found != m_plate_slice_states.end() && found->second.result &&
            !slice_result_is_current(*found->second.result)) {
            m_preview_panel->show_stale_slice_result();
        }
    }
}

void ApplicationFrame::cancel_slice()
{
    if (!m_slice_job.running() && !m_slice_batch.active)
        return;
    if (m_slice_batch.active) {
        m_slice_batch.cancel();
        if (m_slice_queue_timer)
            m_slice_queue_timer->stop();
    }
    if (!m_slice_job.running()) {
        if (m_slice_batch.active) {
            m_slice_batch.finish();
            m_current_slice_plate_id = 0;
            show_notice("Slice all canceled.", NoticeKind::information);
            update_status_bar();
            if (Wt::WApplication::instance())
                Wt::WApplication::instance()->triggerUpdate();
        }
        return;
    }
    m_slice_job.cancel();
    SliceViewState& state = slice_state_for(m_current_slice_plate_id);
    if (state.running)
        state.progress.message = "Canceling the slice.";
    m_slice_state = state;
    if (m_preview_panel && m_store.active_plate_id() == m_current_slice_plate_id)
        m_preview_panel->update_slice_progress(state.progress);
    update_status_bar();
}

bool ApplicationFrame::open_gcode_file(const std::filesystem::path& spool_path, const std::string& client_name)
{
    if (!GCodeImportJob::available()) {
        show_notice("This web build does not include the native G-code processor.", NoticeKind::error);
        return false;
    }
    if (m_gcode_import_job.running()) {
        show_notice("Another G-code file is already being opened.", NoticeKind::information);
        return false;
    }

    std::string display_name = client_name.substr(client_name.find_last_of("/\\") == std::string::npos
                                                       ? 0
                                                       : client_name.find_last_of("/\\") + 1);
    display_name.erase(std::remove_if(display_name.begin(), display_name.end(), [](unsigned char c) {
                           return c < 0x20 || c == 0x7f;
                       }),
                       display_name.end());
    if (display_name.size() > 120)
        display_name.resize(120);
    if (display_name.empty())
        display_name = "opened.gcode";
    std::string extension = std::filesystem::path(display_name).extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (extension != ".gcode") {
        show_notice("Open a .gcode file for the standalone toolpath viewer.", NoticeKind::error);
        return false;
    }

    std::error_code error;
    const auto bytes = std::filesystem::file_size(spool_path, error);
    if (error || bytes == 0 || bytes > GCodeImportJob::max_file_size) {
        show_notice("The G-code file is empty, unreadable or larger than 256 MiB.", NoticeKind::error);
        return false;
    }
    std::filesystem::create_directories(m_store.root(), error);
    if (error) {
        show_notice("The server could not store the G-code file.", NoticeKind::error);
        return false;
    }
    const auto stored_path = m_store.root() / ("opened-" + std::to_string(m_next_gcode_id++) + ".gcode");
    std::filesystem::rename(spool_path, stored_path, error);
    if (error) {
        error.clear();
        std::filesystem::copy_file(spool_path, stored_path, std::filesystem::copy_options::overwrite_existing, error);
        if (!error) {
            std::error_code remove_error;
            std::filesystem::remove(spool_path, remove_error);
        }
    }
    if (error) {
        std::filesystem::remove(stored_path, error);
        show_notice("The server could not store the G-code file.", NoticeKind::error);
        return false;
    }

    const std::uint64_t generation = ++m_gcode_import_generation;
    begin_slice_view(m_imported_gcode_state, generation);
    m_imported_gcode_state.progress.message = "Parsing " + display_name;
    if (m_preview_panel)
        m_preview_panel->show_imported_gcode_progress(m_imported_gcode_state.progress);

    auto* application = Wt::WApplication::instance();
    const std::string session_id = application->sessionId();
    auto* updates = &m_session_updates;
    updates->acquire();
    const auto alive = m_alive;
    const bool started = m_gcode_import_job.start(
        stored_path,
        [this, alive, session_id, generation, updates, stored_path, display_name, bytes](SliceResult result) {
            result.plate_id = 0;
            result.display_name = display_name;
            if (auto* server = Wt::WServer::instance()) {
                server->post(session_id, [this, alive, generation, updates, stored_path, display_name, bytes,
                                         result = std::move(result)]() mutable {
                    if (!alive->load(std::memory_order_acquire) || !Wt::WApplication::instance())
                        return;
                    if (!complete_slice_view(m_imported_gcode_state, generation, std::move(result))) {
                        updates->release();
                        return;
                    }
                    const SliceResult& completed = *m_imported_gcode_state.result;
                    if (completed.success) {
                        m_session_output.set({stored_path, display_name, bytes, false, completed.used_filaments});
                        show_notice("G-code opened. Toolpaths are ready in Preview.", NoticeKind::success);
                    } else {
                        std::error_code remove_error;
                        std::filesystem::remove(stored_path, remove_error);
                        if (!completed.canceled)
                            show_notice(completed.error.empty() ? "The G-code file could not be opened."
                                                                : completed.error.c_str(),
                                        NoticeKind::error);
                    }
                    if (m_preview_panel)
                        m_preview_panel->show_imported_gcode_result(completed);
                    Wt::WApplication::instance()->triggerUpdate();
                    updates->release();
                });
            }
        });
    if (!started) {
        updates->release();
        m_imported_gcode_state = {};
        std::error_code remove_error;
        std::filesystem::remove(stored_path, remove_error);
        show_notice("Another G-code file is already being opened.", NoticeKind::error);
    }
    return true;
}

void ApplicationFrame::cancel_gcode_import()
{
    if (!m_gcode_import_job.running())
        return;
    m_gcode_import_job.cancel();
    m_imported_gcode_state.progress.message = "Canceling G-code import.";
    if (m_preview_panel)
        m_preview_panel->show_imported_gcode_progress(m_imported_gcode_state.progress);
}

bool ApplicationFrame::start_calibration(CalibrationRequest request)
{
    if (!CalibrationJob::available() || m_calibration_job.running())
        return false;
    std::error_code directory_error;
    std::filesystem::create_directories(m_store.root(), directory_error);
    if (directory_error) {
        show_notice("The session storage directory is unavailable for calibration output.", NoticeKind::error);
        return false;
    }

    const std::uint64_t generation = ++m_calibration_generation;
    begin_slice_view(m_calibration_state, generation);
    request.gcode_path = m_store.root() /
                         ("calibration-" + std::to_string(m_next_calibration_id++) + ".gcode");
    if (request.display_name.empty())
        request.display_name = request.gcode_path.filename().string();
    else
        request.display_name = std::filesystem::path(request.display_name).filename().string();

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const CalibrationParameters requested_params = request.params;
    const auto alive = m_alive;
    auto* updates = &m_session_updates;
    m_session_updates.acquire();
    const bool started = m_calibration_job.start(
        std::move(request),
        [this, alive, session_id, generation](SliceProgress progress) {
            if (auto* server = Wt::WServer::instance())
                server->post(session_id, [this, alive, generation, progress = std::move(progress)]() {
                    if (!alive->load(std::memory_order_acquire) || !Wt::WApplication::instance())
                        return;
                    if (!update_slice_view(m_calibration_state, generation, progress))
                        return;
                    if (m_calibration_panel)
                        m_calibration_panel->show_progress(progress);
                    Wt::WApplication::instance()->triggerUpdate();
                });
        },
        [this, alive, session_id, generation, updates](SliceResult result) {
            if (auto* server = Wt::WServer::instance())
                server->post(session_id, [this, alive, generation, updates,
                                           result = std::move(result)]() mutable {
                    if (!alive->load(std::memory_order_acquire) || !Wt::WApplication::instance())
                        return;
                    if (!complete_slice_view(m_calibration_state, generation, std::move(result))) {
                        updates->release();
                        return;
                    }
                    const SliceResult completed = *m_calibration_state.result;
                    if (completed.success) {
                        m_session_output.set({completed.gcode_path, completed.display_name,
                                              completed.statistics.gcode_bytes, false, completed.used_filaments});
                    }
                    if (m_calibration_panel)
                        m_calibration_panel->show_result(completed);
                    if (completed.canceled)
                        show_notice("Calibration canceled.", NoticeKind::information);
                    else if (completed.success)
                        show_notice("Calibration G-code is ready to download, inspect or print.", NoticeKind::success);
                    else
                        show_notice(completed.error.empty() ? "The calibration test could not be generated."
                                                            : completed.error.c_str(),
                                    NoticeKind::error);
                    Wt::WApplication::instance()->triggerUpdate();
                    updates->release();
                });
        });
    if (!started) {
        m_session_updates.release();
        m_calibration_state = {};
        show_notice("Another calibration test is already running.", NoticeKind::error);
        return false;
    }
    m_calibration_params = requested_params;
    m_calibration_has_params = true;
    if (m_calibration_panel)
        m_calibration_panel->show_progress(m_calibration_state.progress);
    return true;
}

void ApplicationFrame::cancel_calibration()
{
    if (!m_calibration_job.running())
        return;
    m_calibration_job.cancel();
    m_calibration_state.progress.message = "Canceling the calibration test.";
    if (m_calibration_panel)
        m_calibration_panel->show_progress(m_calibration_state.progress);
}

void ApplicationFrame::load_connection_preferences()
{
    const SharedServerConfig shared = load_shared_server_config();
    PrinterConnection connection = shared.has_printer_connection ? shared.printer_connection
                                                                 : m_printer_connection.snapshot();
    auto* application = Wt::WApplication::instance();
    if (!application) {
        m_printer_connection.set(std::move(connection));
        return;
    }
    const auto load_bool = [&](const char* name, bool& target) {
        if (const std::string* value = application->environment().getCookie(name); value && *value == "1")
            target = true;
        else if (value && *value == "0")
            target = false;
    };
    const auto load_interval = [&](const char* name, int& target) {
        const std::string* value = application->environment().getCookie(name);
        if (!value)
            return;
        int parsed = 0;
        const auto result = std::from_chars(value->data(), value->data() + value->size(), parsed);
        if (result.ec == std::errc{} && result.ptr == value->data() + value->size() && parsed >= 1 && parsed <= 60)
            target = parsed;
    };
    load_bool("orca_status_refresh", connection.status_auto_refresh);
    load_interval("orca_status_interval", connection.status_refresh_seconds);
    load_bool("orca_webcam_refresh", connection.webcam_auto_refresh);
    load_interval("orca_webcam_interval", connection.webcam_refresh_seconds);
    load_bool("orca_flashforge_leveling", connection.flashforge_leveling_before_print);
    load_bool("orca_flashforge_timelapse", connection.flashforge_time_lapse_video);
    load_bool("orca_flashforge_ifs", connection.flashforge_use_material_station);
    load_bool("orca_flashforge_flow", connection.flashforge_flow_calibration);
    if (!shared.has_printer_connection) {
        if (const std::string* host = application->environment().getCookie("orca_printer_host")) {
            PrinterHostType saved_host = PrinterHostType::moonraker;
            if (parse_printer_host_cookie(*host, saved_host))
                connection.host = saved_host;
        }
    }
    m_printer_connection.set(std::move(connection));
    WebPreferencesState preferences = m_web_preferences.snapshot();
    if (const std::string* theme = application->environment().getCookie("orca_color_theme")) {
        if (*theme == "dark")
            preferences.color_theme = ColorTheme::dark;
        else if (*theme == "light")
            preferences.color_theme = ColorTheme::light;
        else if (*theme == "system")
            preferences.color_theme = ColorTheme::system;
    }
    load_bool("orca_reduce_motion", preferences.reduce_motion);
    load_bool("orca_viewport_help", preferences.show_viewport_help);
    preferences.language = "en";
    if (const std::string* language = application->environment().getCookie("orca_language"))
        preferences.language = normalize_ui_language(*language);
    m_web_preferences.set(preferences);
}

void ApplicationFrame::load_project_profiles()
{
    const SharedServerConfig shared = load_shared_server_config();
    if (shared.has_profile)
        m_project_settings.set(shared.default_profile);

    auto* application = Wt::WApplication::instance();
    if (!application)
        return;
    ProfileSelection profiles;
    const auto load = [&](const char* name, std::string& target) {
        const std::string* encoded = application->environment().getCookie(name);
        return encoded && decode_cookie_component(*encoded, target) && !target.empty();
    };
    if (load("orca_profile_vendor", profiles.vendor) && load("orca_profile_printer", profiles.printer) &&
        load("orca_profile_process", profiles.process) && load("orca_profile_filament", profiles.filament)) {
        if (const std::string* count_text = application->environment().getCookie("orca_profile_filament_count")) {
            int count = 0;
            const auto parsed_count =
                std::from_chars(count_text->data(), count_text->data() + count_text->size(), count);
            if (parsed_count.ec == std::errc{} && parsed_count.ptr == count_text->data() + count_text->size() &&
                count >= 1 && count <= 64) {
                std::vector<std::string> additional;
                bool complete = true;
                for (int index = 1; index < count; ++index) {
                    const std::string* encoded = application->environment().getCookie(
                        "orca_profile_filament_" + std::to_string(index));
                    std::string filament;
                    if (!encoded || !decode_cookie_component(*encoded, filament) || filament.empty()) {
                        complete = false;
                        break;
                    }
                    additional.push_back(std::move(filament));
                }
                if (complete)
                    profiles.additional_filaments = std::move(additional);
            }
        }
        if (const std::string* encoded_map = application->environment().getCookie("orca_profile_filament_map")) {
            std::string map_text;
            std::vector<std::uint32_t> filament_map;
            bool valid = decode_cookie_component(*encoded_map, map_text) && !map_text.empty();
            for (std::size_t offset = 0; valid && offset <= map_text.size();) {
                const std::size_t end = map_text.find(',', offset);
                const std::string_view value(map_text.data() + offset,
                                             (end == std::string::npos ? map_text.size() : end) - offset);
                std::uint32_t extruder = 0;
                const auto parsed =
                    std::from_chars(value.data(), value.data() + value.size(), extruder);
                if (value.empty() || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
                    extruder == 0 || extruder > 64) {
                    valid = false;
                    break;
                }
                filament_map.push_back(extruder);
                if (end == std::string::npos)
                    break;
                offset = end + 1;
            }
            if (valid && filament_map.size() == 1 + profiles.additional_filaments.size())
                profiles.filament_map = std::move(filament_map);
        }
        if (const std::string* count_text = application->environment().getCookie("orca_profile_state_count")) {
            int count = 0;
            const auto parsed_count =
                std::from_chars(count_text->data(), count_text->data() + count_text->size(), count);
            if (parsed_count.ec == std::errc{} && parsed_count.ptr == count_text->data() + count_text->size() &&
                count >= 1 && count <= 64) {
                std::vector<std::string> chunks;
                bool complete = true;
                for (int index = 0; index < count; ++index) {
                    const std::string* chunk = application->environment().getCookie(
                        "orca_profile_state_" + std::to_string(index));
                    if (!chunk) {
                        complete = false;
                        break;
                    }
                    chunks.push_back(*chunk);
                }
                std::vector<SavedOverrideSet> saved_sets;
                std::string ignored_error;
                if (complete && parse_profile_state_cookies(chunks, profiles, saved_sets, ignored_error))
                    m_project_settings.restore_saved_sets(std::move(saved_sets));
            }
        }
        m_project_settings.set(std::move(profiles));
    }
}

void ApplicationFrame::store_connection_preferences(const PrinterConnection& connection,
                                                    const WebPreferencesState& preferences)
{
    save_shared_printer_connection(connection);
    auto* application = Wt::WApplication::instance();
    if (!application)
        return;
    const auto store = [&](const char* name, const std::string& value) {
        Wt::Http::Cookie cookie(name, value, std::chrono::seconds(30 * 24 * 60 * 60));
        cookie.setHttpOnly(true);
        cookie.setSameSite(Wt::Http::Cookie::SameSite::Lax);
        application->setCookie(cookie);
    };
    store("orca_status_refresh", connection.status_auto_refresh ? "1" : "0");
    store("orca_status_interval", std::to_string(connection.status_refresh_seconds));
    store("orca_printer_host", printer_host_cookie_value(connection.host));
    store("orca_webcam_refresh", connection.webcam_auto_refresh ? "1" : "0");
    store("orca_webcam_interval", std::to_string(connection.webcam_refresh_seconds));
    store("orca_flashforge_leveling", connection.flashforge_leveling_before_print ? "1" : "0");
    store("orca_flashforge_timelapse", connection.flashforge_time_lapse_video ? "1" : "0");
    store("orca_flashforge_ifs", connection.flashforge_use_material_station ? "1" : "0");
    store("orca_flashforge_flow", connection.flashforge_flow_calibration ? "1" : "0");
    store("orca_color_theme", preferences.color_theme == ColorTheme::dark ? "dark"
                                 : preferences.color_theme == ColorTheme::light ? "light"
                                                                                   : "system");
    store("orca_reduce_motion", preferences.reduce_motion ? "1" : "0");
    store("orca_viewport_help", preferences.show_viewport_help ? "1" : "0");
    store("orca_language", normalize_ui_language(preferences.language));
}

void ApplicationFrame::store_project_profiles(const ProfileSelection& profiles)
{
    save_shared_default_profile(profiles, false);
    auto* application = Wt::WApplication::instance();
    if (!application)
        return;
    refresh_slice_freshness();
    const auto store = [&](const char* name, const std::string& value) {
        Wt::Http::Cookie cookie(name, encode_cookie_component(value), std::chrono::seconds(30 * 24 * 60 * 60));
        cookie.setHttpOnly(true);
        cookie.setSameSite(Wt::Http::Cookie::SameSite::Lax);
        application->setCookie(cookie);
    };
    store("orca_profile_vendor", profiles.vendor);
    store("orca_profile_printer", profiles.printer);
    store("orca_profile_process", profiles.process);
    store("orca_profile_filament", profiles.filament);

    const std::vector<std::string> filaments = selected_filaments(profiles);
    for (std::size_t index = 1; index < filaments.size(); ++index) {
        const std::string name = "orca_profile_filament_" + std::to_string(index);
        store(name.c_str(), filaments[index]);
    }
    const std::string filament_count = std::to_string(filaments.size());
    std::string filament_map;
    if (profiles.filament_map.size() == filaments.size()) {
        for (std::size_t index = 0; index < profiles.filament_map.size(); ++index) {
            if (index != 0)
                filament_map.push_back(',');
            filament_map += std::to_string(profiles.filament_map[index]);
        }
    }

    const auto store_raw = [&](const std::string& name, const std::string& value) {
        Wt::Http::Cookie cookie(name, value, std::chrono::seconds(30 * 24 * 60 * 60));
        cookie.setHttpOnly(true);
        cookie.setSameSite(Wt::Http::Cookie::SameSite::Lax);
        application->setCookie(cookie);
    };
    store_raw("orca_profile_filament_count", filament_count);
    store("orca_profile_filament_map", filament_map);
    const std::vector<std::string> chunks = serialize_profile_state_cookies(m_project_settings.snapshot(),
                                                                            m_project_settings.saved_sets());
    if (chunks.empty()) {
        store_raw("orca_profile_state_count", "0");
        show_notice("Profile settings exceed the browser persistence limit; they remain active in this session.",
                    NoticeKind::information);
        refresh_slice_freshness();
        schedule_backup();
        return;
    }
    for (std::size_t index = 0; index < chunks.size(); ++index)
        store_raw("orca_profile_state_" + std::to_string(index), chunks[index]);
    store_raw("orca_profile_state_count", std::to_string(chunks.size()));
    update_status_bar();
    schedule_backup();
}

void ApplicationFrame::apply_color_theme(ColorTheme theme)
{
    removeStyleClass("theme-system");
    removeStyleClass("theme-dark");
    removeStyleClass("theme-light");
    addStyleClass(theme == ColorTheme::dark ? "theme-dark"
                  : theme == ColorTheme::light ? "theme-light"
                                               : "theme-system");
    if (m_web_preferences.snapshot().reduce_motion)
        addStyleClass("reduce-motion");
    else
        removeStyleClass("reduce-motion");

    auto* application = Wt::WApplication::instance();
    if (!application)
        return;
    const std::string theme_class = theme == ColorTheme::dark ? "theme-dark"
                                    : theme == ColorTheme::light ? "theme-light"
                                                                 : "theme-system";
    application->doJavaScript(
        "(function(){const classes=['theme-system','theme-dark','theme-light','reduce-motion'];"
        "for(const node of [document.body,document.querySelector('.Wt-domRoot')]){if(!node)continue;"
        "for(const name of classes)node.classList.remove(name);node.classList.add('" + theme_class + "');" +
        std::string(m_web_preferences.snapshot().reduce_motion ? "node.classList.add('reduce-motion');" : "") +
        "}})();");
}

void ApplicationFrame::register_mcp_session()
{
    auto* application = Wt::WApplication::instance();
    if (!application)
        return;
    m_session_id = application->sessionId();
    const std::string session_id = m_session_id;
    const auto alive = m_alive;

    auto workspace_name = [](Workspace ws) -> std::string {
        switch (ws) {
        case Workspace::prepare: return "prepare";
        case Workspace::preview: return "preview";
        case Workspace::calibration: return "calibration";
        case Workspace::device: return "device";
        case Workspace::project: return "project";
        case Workspace::preferences: return "preferences";
        }
        return "prepare";
    };

    WebSessionCallbacks callbacks;
    callbacks.get_summary = [this, alive, session_id, workspace_name]() -> WebSessionSummary {
        WebSessionSummary summary;
        summary.session_id = session_id;
        if (!alive->load(std::memory_order_acquire))
            return summary;
        const ProfileSelection profiles = m_project_settings.snapshot();
        summary.workspace       = workspace_name(m_workspace);
        summary.active_plate_id = m_store.active_plate_id();
        summary.plate_count     = m_store.plates().size();
        summary.model_count     = m_store.models().size();
        summary.vendor          = profiles.vendor;
        summary.printer         = profiles.printer;
        summary.process         = profiles.process;
        summary.filament        = profiles.filament;
        summary.slicing         = m_slice_job.running();
        return summary;
    };
    callbacks.pull_snapshot = [this, alive, get_summary = callbacks.get_summary]() -> WebSessionSnapshot {
        WebSessionSnapshot snap;
        if (!alive->load(std::memory_order_acquire))
            return snap;
        snap.summary  = get_summary();
        snap.profiles = m_project_settings.snapshot();
        snap.plates   = m_store.plates();
        snap.models   = m_store.models();
        return snap;
    };
    callbacks.push_profiles = [this, alive, session_id](const ProfileSelection& profiles, std::string& error) -> bool {
        auto* server = Wt::WServer::instance();
        if (!server || !alive->load(std::memory_order_acquire)) {
            error = "Browser session is no longer active.";
            return false;
        }
        auto done = std::make_shared<std::promise<bool>>();
        auto fut  = done->get_future();
        server->post(session_id, [this, alive, profiles, done]() {
            if (!alive->load(std::memory_order_acquire) || !Wt::WApplication::instance()) {
                done->set_value(false);
                return;
            }
            m_project_settings.commit(profiles);
            store_project_profiles(profiles);
            refresh_slice_freshness();
            show_notice("Profiles updated from MCP client.", NoticeKind::information);
            Wt::WApplication::instance()->triggerUpdate();
            done->set_value(true);
        });
        if (fut.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
            error = "Timed out waiting for browser session.";
            return false;
        }
        if (!fut.get()) {
            error = "Browser session closed before applying profiles.";
            return false;
        }
        return true;
    };

    WebSessionRegistry::instance().register_session(session_id, std::move(callbacks));
}

void ApplicationFrame::unregister_mcp_session()
{
    if (!m_session_id.empty()) {
        WebSessionRegistry::instance().unregister_session(m_session_id);
        m_session_id.clear();
    }
}

} // namespace orca::web
