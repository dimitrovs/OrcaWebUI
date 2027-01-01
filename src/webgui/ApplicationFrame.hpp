#pragma once

#include "Panels.hpp"
#include "SessionUpdates.hpp"
#include "engine/SliceViewState.hpp"
#include "engine/CalibrationJob.hpp"
#include "engine/ProjectFileViewState.hpp"
#include "engine/GCodeImportJob.hpp"
#include "engine/ModelArrangeJob.hpp"
#include "engine/ModelPaintJob.hpp"
#include "engine/ModelReplaceJob.hpp"
#include "engine/TextEmbossJob.hpp"
#include "model/SliceBatchPlan.hpp"
#include "model/SessionBackup.hpp"

#include <Wt/WContainerWidget.h>
#include <Wt/WJavaScript.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>

namespace Wt {
class WPushButton;
class WText;
class WTimer;
class WDialog;
}

namespace orca::web {

enum class Workspace
{
    prepare,
    preview,
    calibration,
    device,
    project,
    preferences,
};

// Web counterpart of the native MainFrame. It owns the navigation and the
// active workspace panel; SessionStore bounds all project data to one Wt
// session, so separate browsers never share an active project.
class ApplicationFrame final : public Wt::WContainerWidget
{
public:
    ApplicationFrame();
    ~ApplicationFrame() override;

private:
    void create_header();
    void create_status_bar();
    void update_status_bar();
    void show_workspace(Workspace workspace);
    void install_shortcut_handler();
    void update_client_shortcuts();
    void handle_shortcut(std::string chord, bool editing);
    void run_shortcut(ShortcutAction action);
    void show_shortcut_help();
    void show_setup_wizard(bool notify_unavailable = false);
    bool setup_wizard_completed() const;
    void mark_setup_wizard_completed();
    void install_ui_translation();
    void show_notice(const char* message, NoticeKind kind);
    void request_new_project();
    void clear_project();
    bool start_project_save();
    void initialize_backup();
    void schedule_backup();
    void start_backup_save();
    void finish_backup_save(std::uint64_t generation, std::string token, bool success, std::string error);
    void check_backup_restore();
    void restore_backup_archive();
    void finish_backup_restore(ProjectFileResult result);
    void clear_backup();
    std::string read_backup_token() const;
    void store_backup_token(const std::string& token);
    void start_slice();
    void start_slice_all();
    void start_plate_slice(std::uint64_t plate_id, std::size_t batch_position = 0);
    void start_next_plate_slice();
    void schedule_next_plate_slice();
    void finish_slice_all();
    void cancel_slice();
    bool open_gcode_file(const std::filesystem::path& spool_path, const std::string& client_name);
    void cancel_gcode_import();
    bool start_calibration(CalibrationRequest request);
    void cancel_calibration();
    SliceViewState& slice_state_for(std::uint64_t plate_id);
    bool slice_result_is_current(const SliceResult& result) const;
    bool plate_slice_is_current(std::uint64_t plate_id) const;
    void refresh_slice_freshness();
    void load_connection_preferences();
    void load_project_profiles();
    void store_connection_preferences(const PrinterConnection& connection, const WebPreferencesState& preferences);
    void store_project_profiles(const ProfileSelection& profiles);
    void apply_color_theme(ColorTheme theme);
    void register_mcp_session();
    void unregister_mcp_session();

    std::string       m_session_id;
    SessionStore      m_store;
    ProjectSettings   m_project_settings;
    SessionOutputSettings m_session_output;
    PrinterConnectionSettings m_printer_connection;
    WebPreferenceSettings     m_web_preferences;
    SessionUpdates            m_session_updates;
    Wt::Http::Client          m_device_client;
    SliceJob          m_slice_job;
    std::shared_ptr<std::atomic_bool> m_alive;
    SliceViewState    m_slice_state;
    std::map<std::uint64_t, SliceViewState> m_plate_slice_states;
    SliceBatchPlan   m_slice_batch;
    std::unique_ptr<Wt::WTimer> m_slice_queue_timer;
    std::uint64_t m_current_slice_plate_id{0};
    GCodeImportJob m_gcode_import_job;
    CalibrationJob m_calibration_job;
    SliceViewState m_calibration_state;
    CalibrationParameters m_calibration_params;
    bool                   m_calibration_has_params{false};
    std::uint64_t  m_calibration_generation{0};
    std::uint64_t  m_next_calibration_id{1};
    SliceViewState m_imported_gcode_state;
    std::uint64_t  m_gcode_import_generation{0};
    std::uint64_t  m_next_gcode_id{1};
    std::uint64_t     m_next_slice_id{1};
    std::uint64_t     m_slice_generation{0};
    ProjectFileJob    m_project_file_job;
    ProjectFileJob    m_backup_job;
    SessionBackup     m_backups;
    ProjectFileViewState m_project_save_state;
    std::unique_ptr<Wt::WTimer> m_backup_timer;
    std::string       m_backup_token;
    std::uint64_t     m_backup_generation{0};
    bool              m_backup_dirty{false};
    bool              m_backup_timer_running{false};
    bool              m_backup_restoring{false};
    std::uint64_t     m_next_project_id{1};
    std::uint64_t     m_project_save_generation{0};
    ModelExportJob    m_model_export_job;
    ModelPreviewJob   m_model_preview_job;
    LayerHeightProfileJob m_layer_height_profile_job;
    AutoOrientJob     m_auto_orient_job;
    ModelCutJob       m_model_cut_job;
    ModelSimplifyJob  m_model_simplify_job;
    ModelBooleanJob   m_model_boolean_job;
    ModelSplitJob     m_model_split_job;
    ModelRepairJob    m_model_repair_job;
    ModelArrangeJob   m_model_arrange_job;
    ModelPaintJob     m_model_paint_job;
    ModelReplaceJob   m_model_replace_job;
    TextEmbossJob     m_text_emboss_job;
    Wt::JSignal<std::string, bool> m_shortcut_signal;
    Workspace         m_workspace{Workspace::prepare};
    Wt::WContainerWidget* m_content{nullptr};
    Wt::WText*             m_notice{nullptr};
    Wt::WContainerWidget*  m_status_bar{nullptr};
    Wt::WText*             m_status_project{nullptr};
    Wt::WContainerWidget*  m_status_activity_host{nullptr};
    Wt::WText*             m_status_activity{nullptr};
    Wt::WPushButton*       m_status_preview_button{nullptr};
    PreparePanel*          m_prepare_panel{nullptr};
    PreviewPanel*          m_preview_panel{nullptr};
    CalibrationPanel*      m_calibration_panel{nullptr};
    ProjectPanel*          m_project_panel{nullptr};
    std::array<Wt::WPushButton*, 6> m_navigation{};
    Wt::WDialog* m_setup_dialog{nullptr};
    bool m_setup_wizard_applied{false};
};

} // namespace orca::web
