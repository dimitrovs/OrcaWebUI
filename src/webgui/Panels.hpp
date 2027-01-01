#pragma once

#include "model/SessionStore.hpp"
#include "model/ModelCamera.hpp"
#include "model/ProjectSettings.hpp"
#include "model/PrinterConnection.hpp"
#include "model/WebPreferences.hpp"
#include "model/WebShortcuts.hpp"
#include "model/SessionOutput.hpp"
#include "printer/PrinterHostJob.hpp"
#include "engine/SliceJob.hpp"
#include "engine/CalibrationJob.hpp"
#include "engine/SliceViewState.hpp"
#include "engine/ProjectFileJob.hpp"
#include "engine/ProjectFileViewState.hpp"
#include "engine/ModelPreviewJob.hpp"
#include "engine/ModelPicker.hpp"
#include "engine/ModelExportJob.hpp"
#include "engine/LayerHeightProfileJob.hpp"
#include "engine/AutoOrientJob.hpp"
#include "engine/ModelCutJob.hpp"
#include "engine/ModelSimplifyJob.hpp"
#include "engine/ModelBooleanJob.hpp"
#include "engine/ModelSplitJob.hpp"
#include "engine/ModelRepairJob.hpp"
#include "engine/ModelArrangeJob.hpp"
#include "engine/ModelPaintJob.hpp"
#include "engine/ModelReplaceJob.hpp"
#include "engine/TextEmbossJob.hpp"
#include "SessionUpdates.hpp"
#include "ModelViewport.hpp"

#include <Wt/WContainerWidget.h>
#include <Wt/Http/Client.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <utility>

namespace Wt {
class WFileUpload;
class WFileResource;
class WContainerWidget;
class WComboBox;
class WLineEdit;
class WMemoryResource;
class WPasswordEdit;
class WTimer;
class WCheckBox;
class WProgressBar;
class WPushButton;
class WText;
class WTextArea;
}

namespace orca::web {

class ToolpathViewport;

enum class NoticeKind
{
    information,
    success,
    error,
};

using NoticeCallback = std::function<void(const char*, NoticeKind)>;

struct NativeSettingsCallbacks
{
    std::function<std::vector<NativeSettingDefinition>()> definitions;
    std::function<std::string()>                         context_key;
    std::function<NativeOverrideMap()>                   overrides;
    std::function<std::optional<NativeOverrideMap>(const NativeOverrideMap&, std::string&)> validate;
    std::function<bool(const NativeOverrideMap&, std::string&)> commit;
};

// Searchable editor for a bounded native PrintConfigDef scalar catalog.
class NativeSettingsEditor final : public Wt::WContainerWidget
{
public:
    NativeSettingsEditor(NativeSettingsCallbacks callbacks, NoticeCallback notify, std::string title,
                         std::string description, std::string default_label = "Profile default",
                         bool allow_reset = true);

    void refresh();
    bool has_unsaved_changes() const;

private:
    struct RenderedSetting
    {
        std::string key;
        std::function<std::string()> value;
    };

    void rebuild_categories();
    void render_rows(const NativeOverrideMap& committed, bool preserve_drafts);
    void capture_drafts();
    void record_draft(const std::string& key, const std::string& value);
    void apply();
    void reset();

    NativeSettingsCallbacks                     m_callbacks;
    NoticeCallback                              m_notify;
    std::string                                 m_context_key;
    std::string                                 m_default_label;
    std::vector<NativeSettingDefinition>        m_definitions;
    std::vector<std::string>                    m_categories;
    std::map<std::string, std::optional<std::string>> m_drafts;
    std::vector<RenderedSetting>                m_rendered;
    Wt::WContainerWidget*                       m_rows{nullptr};
    Wt::WComboBox*                              m_category{nullptr};
    Wt::WLineEdit*                              m_search{nullptr};
    Wt::WCheckBox*                              m_changed_only{nullptr};
    Wt::WText*                                  m_count{nullptr};
    Wt::WText*                                  m_empty{nullptr};
    Wt::WPushButton*                            m_show_more{nullptr};
    Wt::WPushButton*                            m_apply{nullptr};
    Wt::WPushButton*                            m_reset{nullptr};
    std::size_t                                 m_batch_limit{32};
};

// Wt counterpart of the native first-run guide. The guide pages are served by
// one modal and reuse ProfileCatalog's native vendor/printer/process/filament
// data instead of duplicating profile JSON in the browser.
class SetupWizard final : public Wt::WContainerWidget
{
public:
    SetupWizard(ProjectSettings& settings,
                PrinterConnectionSettings& printer_connection,
                SessionUpdates& session_updates,
                std::function<void(const ProfileSelection&)> apply,
                std::function<void(const PrinterConnection&)> save_connection,
                std::function<void(bool)> complete,
                NoticeCallback notify);
    ~SetupWizard() override;

private:
    void render();
    void start_discover_flashforge();
    void start_connect_and_detect(PrinterHostType host, std::string endpoint,
                                  std::string serial, std::string api_key);
    void apply_detected_printer(const std::string& printer_name,
                                const std::vector<FlashforgeSlotInfo>& slots);

    ProjectSettings&                              m_settings;
    PrinterConnectionSettings&                    m_printer_connection;
    SessionUpdates&                               m_updates;
    ProfileSelection                              m_selection;
    PrinterConnection                             m_connection;
    std::function<void(const ProfileSelection&)>  m_apply;
    std::function<void(const PrinterConnection&)> m_save_connection;
    std::function<void(bool)>                     m_complete;
    NoticeCallback                                m_notify;
    std::shared_ptr<std::atomic_bool>             m_alive;
    std::size_t                                   m_page{0};
    bool                                          m_busy{false};
    bool                                          m_connected{false};
    std::string                                   m_detect_message;
    bool                                          m_detect_ok{false};
    std::string                                   m_detected_printer_name;
    std::vector<FlashforgeDiscoveredHost>         m_discovered;
    std::string                                   m_filament_filter;
    std::string                                   m_filament_material;
};

// These panels are the Wt counterparts of the native Prepare, Preview,
// Device and Project wxPanel implementations. Each constructor owns only its
// visible widgets; project data remains in SessionStore for the lifetime of
// the browser session.
class PreparePanel final : public Wt::WContainerWidget
{
public:
    PreparePanel(SessionStore& store, ProjectSettings& settings, WebPreferenceSettings& web_preferences,
                 SessionUpdates& session_updates,
                 ProjectFileJob& project_job,
                 ModelPreviewJob& model_preview_job, LayerHeightProfileJob& layer_profile_job,
                 AutoOrientJob& auto_orient_job, ModelCutJob& model_cut_job,
                 ModelSimplifyJob& model_simplify_job, ModelBooleanJob& model_boolean_job,
                 ModelSplitJob& model_split_job, ModelRepairJob& model_repair_job,
                 ModelArrangeJob& model_arrange_job, ModelPaintJob& model_paint_job,
                 ModelReplaceJob& model_replace_job, TextEmbossJob& text_emboss_job,
                 NoticeCallback notify,
                 std::function<void(const ProfileSelection&)> persist_profile,
                 std::function<void()> project_changed);
    ~PreparePanel() override;

    void run_shortcut(ShortcutAction action);
    void focus_settings_search();
    void open_model_file_picker(bool project_only = false);
    void set_camera_view(ModelCameraView view);

private:
    struct ModelSettingsTarget
    {
        std::uint64_t model_id{0};
        std::size_t   object_index{0};
        std::optional<std::size_t> part_index;

        bool operator==(const ModelSettingsTarget& other) const
        {
            return model_id == other.model_id && object_index == other.object_index && part_index == other.part_index;
        }
    };

    struct ModelCutTarget
    {
        std::uint64_t model_id{0};
        std::size_t   object_index{0};

        bool operator==(const ModelCutTarget& other) const
        {
            return model_id == other.model_id && object_index == other.object_index;
        }
    };

    struct ModelSimplifyTarget
    {
        std::uint64_t model_id{0};
        std::size_t   object_index{0};
        std::size_t   part_index{0};

        bool operator==(const ModelSimplifyTarget& other) const
        {
            return model_id == other.model_id && object_index == other.object_index &&
                   part_index == other.part_index;
        }
    };

    struct ModelSplitTarget
    {
        std::uint64_t model_id{0};
        std::size_t   object_index{0};

        bool operator==(const ModelSplitTarget& other) const
        {
            return model_id == other.model_id && object_index == other.object_index;
        }
    };

    enum class ModelPlacement
    {
        center,
        drop,
        fit,
    };

    void create_upload_area(Wt::WContainerWidget* parent);
    void submit_text_emboss();
    void start_text_emboss(TextEmbossRequest request, std::optional<ModelFile> target_model);
    void finish_text_emboss(std::uint64_t generation, TextEmbossResult result);
    void enable_model_drop(Wt::WContainerWidget* zone, Wt::WFileUpload* upload,
                           Wt::WPushButton* upload_button);
    void create_model_area(Wt::WContainerWidget* parent);
    void create_plate_bar(Wt::WContainerWidget* parent);
    void create_model_batch_controls(Wt::WContainerWidget* parent);
    void create_settings_area(Wt::WContainerWidget* parent);
    void complete_upload(Wt::WFileUpload* upload);
    void inspect_next_project();
    void start_model_preview();
    void finish_model_preview(ModelPreviewResult result);
    void render_model_preview();
    void select_model(std::uint64_t id);
    void handle_model_pick(ModelPickHit hit, bool additive);
    void handle_measure_pick(const ModelPickHit& hit);
    void clear_measurements();
    void update_measurement_view();
    void update_model_view_selection();
    void switch_plate(std::uint64_t plate_id);
    void add_project_plate();
    void rename_active_plate();
    void apply_active_plate_settings();
    void remove_active_plate();
    void move_selected_to_plate();
    void refresh_plate_bar();
    void set_model_batch_selected(std::uint64_t id, bool selected);
    void select_all_models();
    void clear_model_selection();
    void duplicate_model(std::uint64_t id);
    void duplicate_selected_models();
    void copy_selected_models();
    void cut_selected_models();
    void paste_models();
    void apply_selected_transform_delta();
    void remove_selected_models();
    void undo_models();
    void redo_models();
    void arrange_models();
    void finish_model_arrange(std::uint64_t generation, ModelArrangeResult result);
    void fill_bed();
    void finish_model_fill_bed(std::uint64_t generation, ModelFillBedResult result);
    void place_selected_models(ModelPlacement placement);
    void move_selected_models(double x_mm, double y_mm);
    bool apply_selected_move(double x_mm, double y_mm, std::size_t& count);
    bool apply_selected_rotation_z(double degrees, std::size_t& count);
    bool apply_selected_scale(double factor, std::size_t& count);
    bool selection_pivot(std::array<double, 3>& center) const;
    bool commit_viewport_move(double x_mm, double y_mm, const ModelPickMatrix4& camera);
    bool commit_viewport_rotate(double degrees, const ModelPickMatrix4& camera);
    bool commit_viewport_scale(double factor, const ModelPickMatrix4& camera);
    bool commit_viewport_lay_on_face(const ModelPickHit& hit, const ModelPickMatrix4& camera);
    void toggle_viewport_tool(ModelViewport::ViewportTool tool);
    void update_viewport_tool_buttons();
    void rotate_selected_models(double degrees);
    void reset_selected_models();
    void update_model_batch_controls(const std::vector<ModelFile>& models);
    void center_model_on_bed(std::uint64_t id);
    void drop_model_to_bed(std::uint64_t id);
    void fit_model_to_bed(std::uint64_t id);
    void rotate_model(std::uint64_t id, double degrees);
    void reset_model_transform(std::uint64_t id);
    void refresh_profile_controls();
    void refresh_models();
    void update_history_buttons();
    void update_settings_history_buttons();
    void refresh_saved_override_sets();
    void refresh_filament_controls();
    void render_filament_slot_editor(const ProfileSelection& selection);
    void create_layer_profile_controls(Wt::WContainerWidget* parent, std::uint64_t model_id,
                                       std::size_t object_index, const ModelObjectState& object);
    void create_primitive_controls(Wt::WContainerWidget* parent, std::uint64_t model_id,
                                   std::size_t object_index, bool structure_resolved);
    void render_primitive_editor(Wt::WContainerWidget* parent, std::uint64_t model_id,
                                 std::size_t object_index, std::size_t part_index,
                                 const ModelPartState& part);
    void start_layer_profile(std::uint64_t model_id, std::size_t object_index, LayerProfileOperation operation,
                             float quality, unsigned int radius, bool keep_min);
    void reset_layer_profile(std::uint64_t model_id, std::size_t object_index);
    void finish_layer_profile(std::uint64_t generation, LayerProfileResult result);
    void auto_orient_selected();
    void finish_auto_orient(std::uint64_t generation, AutoOrientResult result,
                            std::shared_ptr<const ModelPreviewData> preview,
                            std::map<std::uint64_t, ModelTransform> baseline);
    void create_model_cut_controls(Wt::WContainerWidget* parent, const ModelFile& model,
                                   std::size_t object_index, const ModelObjectState& object);
    void start_model_cut(std::uint64_t model_id, std::size_t object_index, ModelCutAxis axis,
                         double position, bool keep_upper, bool keep_lower, bool keep_as_parts);
    void finish_model_cut(std::uint64_t generation, ModelCutResult result);
    void create_model_simplify_controls(Wt::WContainerWidget* parent, const ModelFile& model,
                                        std::size_t object_index, std::size_t part_index,
                                        const ModelPartState& part);
    void start_model_simplify(std::uint64_t model_id, std::size_t object_index, std::size_t part_index,
                              double decimate_ratio_percent);
    void finish_model_simplify(std::uint64_t generation, ModelSimplifyResult result);
    void refresh_mesh_boolean_controls();
    void start_mesh_boolean();
    void finish_mesh_boolean(std::uint64_t generation, ModelBooleanResult result);
    void handle_brim_ear_pick(const ModelPickHit& hit);
    void render_brim_ear_controls();
    void update_brim_ear_view();
    void configure_paint_action_combo();
    void render_paint_controls();
    void handle_paint_pick(const ModelPickHit& hit);
    void handle_paint_brush(const std::vector<ModelPickHit>& hits);
    void start_model_paint(const std::vector<ModelPickHit>& hits);
    void finish_model_paint(std::uint64_t generation, ModelPaintResult result);
    void set_brim_type_painted(std::uint64_t model_id, std::size_t object_index);
    void create_model_split_controls(Wt::WContainerWidget* parent, const ModelFile& model,
                                     std::size_t object_index, const ModelObjectState& object);
    void start_model_split(std::uint64_t model_id, std::size_t object_index, std::size_t part_index,
                           ModelSplitMode mode);
    void finish_model_split(std::uint64_t generation, ModelSplitResult result);
    void create_model_repair_controls(Wt::WContainerWidget* parent, std::uint64_t model_id,
                                      std::size_t object_index, std::optional<std::size_t> part_index);
    void start_model_repair(std::uint64_t model_id, std::size_t object_index,
                            std::optional<std::size_t> part_index);
    void finish_model_repair(std::uint64_t generation, ModelRepairResult result);
    void create_model_replace_controls(Wt::WContainerWidget* parent, std::uint64_t model_id,
                                       std::size_t object_index, std::size_t part_index,
                                       const ModelPartState& part);
    void start_model_replace(std::uint64_t model_id, std::size_t object_index, std::size_t part_index,
                             Wt::WFileUpload* upload);
    void finish_model_replace(std::uint64_t generation, ModelReplaceResult result);

    SessionStore&               m_store;
    ProjectSettings&            m_settings;
    WebPreferenceSettings&      m_web_preferences;
    SessionUpdates&             m_updates;
    ProjectFileJob&             m_project_job;
    ModelPreviewJob&            m_model_preview_job;
    LayerHeightProfileJob&      m_layer_profile_job;
    AutoOrientJob&              m_auto_orient_job;
    ModelCutJob&                m_model_cut_job;
    ModelSimplifyJob&           m_model_simplify_job;
    ModelBooleanJob&            m_model_boolean_job;
    ModelSplitJob&              m_model_split_job;
    ModelRepairJob&             m_model_repair_job;
    ModelArrangeJob&            m_model_arrange_job;
    ModelPaintJob&              m_model_paint_job;
    ModelReplaceJob&            m_model_replace_job;
    TextEmbossJob&              m_text_emboss_job;
    NoticeCallback              m_notify;
    std::function<void(const ProfileSelection&)> m_persist_profile;
    std::function<void()>       m_project_changed;
    std::shared_ptr<std::atomic_bool> m_alive;
    std::shared_ptr<ModelPreviewData> m_model_preview_data;
    std::uint64_t               m_layer_profile_generation{0};
    std::uint64_t               m_auto_orient_generation{0};
    bool                        m_auto_orient_running{false};
    std::uint64_t               m_model_cut_generation{0};
    std::uint64_t               m_model_cut_plate_id{0};
    std::uint64_t               m_model_cut_input_fingerprint{0};
    std::uint64_t               m_model_cut_model_id{0};
    bool                        m_model_cut_running{false};
    std::string                 m_model_cut_status;
    NoticeKind                  m_model_cut_status_kind{NoticeKind::information};
    std::uint64_t               m_model_simplify_generation{0};
    std::uint64_t               m_model_simplify_plate_id{0};
    std::uint64_t               m_model_simplify_input_fingerprint{0};
    std::uint64_t               m_model_simplify_model_id{0};
    std::size_t                 m_model_simplify_object_index{0};
    std::size_t                 m_model_simplify_part_index{0};
    bool                        m_model_simplify_running{false};
    std::string                 m_model_simplify_status;
    NoticeKind                  m_model_simplify_status_kind{NoticeKind::information};
    std::uint64_t               m_model_boolean_generation{0};
    std::uint64_t               m_model_boolean_plate_id{0};
    std::uint64_t               m_model_boolean_input_fingerprint{0};
    std::uint64_t               m_model_boolean_source_id{0};
    std::uint64_t               m_model_boolean_tool_id{0};
    bool                        m_model_boolean_running{false};
    bool                        m_mesh_boolean_open{false};
    int                         m_mesh_boolean_operation{0};
    std::string                 m_model_boolean_status;
    NoticeKind                  m_model_boolean_status_kind{NoticeKind::information};
    std::uint64_t               m_model_split_generation{0};
    std::uint64_t               m_model_split_plate_id{0};
    std::uint64_t               m_model_split_input_fingerprint{0};
    std::uint64_t               m_model_split_model_id{0};
    bool                        m_model_split_running{false};
    std::string                 m_model_split_status;
    NoticeKind                  m_model_split_status_kind{NoticeKind::information};
    std::uint64_t               m_model_repair_generation{0};
    std::uint64_t               m_model_repair_plate_id{0};
    std::uint64_t               m_model_repair_input_fingerprint{0};
    std::uint64_t               m_model_repair_model_id{0};
    std::size_t                 m_model_repair_object_index{0};
    std::optional<std::size_t>  m_model_repair_part_index;
    bool                        m_model_repair_running{false};
    std::string                 m_model_repair_status;
    NoticeKind                  m_model_repair_status_kind{NoticeKind::information};
    std::uint64_t               m_model_arrange_generation{0};
    std::uint64_t               m_model_arrange_plate_id{0};
    std::uint64_t               m_model_arrange_input_fingerprint{0};
    bool                        m_model_arrange_running{false};
    std::string                 m_model_arrange_status;
    NoticeKind                  m_model_arrange_status_kind{NoticeKind::information};
    std::uint64_t               m_model_paint_generation{0};
    std::uint64_t               m_model_paint_plate_id{0};
    std::uint64_t               m_model_paint_input_fingerprint{0};
    std::uint64_t               m_model_paint_model_id{0};
    bool                        m_model_paint_running{false};
    std::string                 m_model_paint_status;
    NoticeKind                  m_model_paint_status_kind{NoticeKind::information};
    std::uint64_t               m_model_replace_generation{0};
    std::uint64_t               m_model_replace_plate_id{0};
    std::uint64_t               m_model_replace_input_fingerprint{0};
    std::uint64_t               m_model_replace_model_id{0};
    std::size_t                 m_model_replace_object_index{0};
    std::size_t                 m_model_replace_part_index{0};
    bool                        m_model_replace_running{false};
    std::string                 m_model_replace_status;
    NoticeKind                  m_model_replace_status_kind{NoticeKind::information};
    std::uint64_t               m_layer_profile_plate_id{0};
    std::uint64_t               m_layer_profile_input_fingerprint{0};
    std::uint64_t               m_layer_profile_settings_revision{0};
    std::uint64_t               m_layer_profile_model_id{0};
    std::size_t                 m_layer_profile_object_index{0};
    bool                        m_layer_profile_running{false};
    std::string                 m_layer_profile_status;
    NoticeKind                  m_layer_profile_status_kind{NoticeKind::information};
    ModelViewport*               m_model_viewport{nullptr};
    Wt::WText*                   m_model_selection_stats{nullptr};
    Wt::WText*                   m_measurement_text{nullptr};
    Wt::WText*                   m_viewport_help{nullptr};
    Wt::WPushButton*             m_move_tool_button{nullptr};
    Wt::WPushButton*             m_rotate_tool_button{nullptr};
    Wt::WPushButton*             m_scale_tool_button{nullptr};
    Wt::WPushButton*             m_measure_tool_button{nullptr};
    Wt::WPushButton*             m_lay_on_face_tool_button{nullptr};
    Wt::WPushButton*             m_brim_ears_tool_button{nullptr};
    Wt::WPushButton*             m_paint_tool_button{nullptr};
    Wt::WContainerWidget*        m_brim_ear_controls{nullptr};
    Wt::WContainerWidget*        m_paint_controls{nullptr};
    Wt::WComboBox*               m_paint_kind_combo{nullptr};
    Wt::WComboBox*               m_paint_action_combo{nullptr};
    Wt::WComboBox*               m_paint_tool_combo{nullptr};
    Wt::WLineEdit*               m_paint_filament_slot{nullptr};
    Wt::WLineEdit*               m_paint_radius{nullptr};
    Wt::WLineEdit*               m_paint_fill_angle{nullptr};
    Wt::WLineEdit*               m_paint_planar_offset{nullptr};
    Wt::WCheckBox*               m_paint_planar_connected_check{nullptr};
    Wt::WCheckBox*               m_paint_overhang_check{nullptr};
    Wt::WLineEdit*               m_paint_overhang_angle{nullptr};
    ModelPaintKind               m_paint_kind{ModelPaintKind::support};
    int                          m_paint_action{0};
    int                          m_paint_filament_slot_value{1};
    int                          m_paint_tool_mode{0};
    double                       m_paint_brush_radius{2.0};
    double                       m_paint_fill_angle_degrees{30.0};
    double                       m_paint_planar_offset_mm{0.0};
    bool                         m_paint_planar_connected{false};
    bool                         m_paint_overhang_only{false};
    double                       m_paint_overhang_angle_degrees{45.0};
    double                       m_brim_ear_radius{4.0};
    std::optional<ModelPickMatrix4> m_preview_camera_override;
    std::vector<ModelPickHit>    m_measurement_points;
    ModelViewport::ViewportTool  m_viewport_tool{ModelViewport::ViewportTool::none};
    bool                         m_section_enabled{false};
    double                       m_section_fraction{0.5};
    ModelCameraView               m_camera_view{ModelCameraView::default_view};
    std::vector<Wt::WPushButton*> m_camera_view_buttons;
    std::uint64_t                m_selected_model_id{0};
    std::vector<std::uint64_t>   m_selected_model_ids;
    std::uint64_t                m_preview_generation{0};
    std::vector<ModelFile>       m_pending_project_inspections;
    std::uint64_t                m_text_emboss_generation{0};
    bool                         m_text_emboss_running{false};
    Wt::WTextArea*               m_text_emboss_text{nullptr};
    Wt::WComboBox*               m_text_emboss_font{nullptr};
    Wt::WComboBox*               m_text_emboss_placement{nullptr};
    Wt::WLineEdit*               m_text_emboss_height{nullptr};
    Wt::WLineEdit*               m_text_emboss_depth{nullptr};
    Wt::WLineEdit*               m_text_emboss_rotation{nullptr};
    Wt::WPushButton*             m_text_emboss_button{nullptr};
    Wt::WText*                   m_text_emboss_status{nullptr};
    std::optional<TextEmbossRequest> m_pending_text_emboss;
    std::optional<ModelFile>     m_pending_text_emboss_model;
    Wt::WFileUpload*            m_model_upload{nullptr};
    Wt::WPushButton*            m_model_upload_button{nullptr};
    Wt::WContainerWidget*       m_model_list{nullptr};
    Wt::WContainerWidget*       m_plate_tabs{nullptr};
    Wt::WLineEdit*              m_plate_name_input{nullptr};
    Wt::WComboBox*              m_move_plate_combo{nullptr};
    Wt::WComboBox*              m_plate_bed_combo{nullptr};
    Wt::WComboBox*              m_plate_sequence_combo{nullptr};
    Wt::WComboBox*              m_plate_spiral_combo{nullptr};
    Wt::WCheckBox*              m_plate_locked_checkbox{nullptr};
    Wt::WLineEdit*              m_plate_skirt_angle_input{nullptr};
    Wt::WLineEdit*              m_plate_first_sequence_input{nullptr};
    Wt::WTextArea*              m_plate_other_sequence_input{nullptr};
    Wt::WPushButton*            m_move_plate_button{nullptr};
    Wt::WPushButton*            m_remove_plate_button{nullptr};
    Wt::WPushButton*            m_undo_button{nullptr};
    Wt::WPushButton*            m_redo_button{nullptr};
    Wt::WText*                  m_batch_selection_status{nullptr};
    Wt::WPushButton*            m_select_all_button{nullptr};
    Wt::WPushButton*            m_clear_selection_button{nullptr};
    Wt::WPushButton*            m_copy_button{nullptr};
    Wt::WPushButton*            m_cut_button{nullptr};
    Wt::WPushButton*            m_paste_button{nullptr};
    Wt::WPushButton*            m_auto_orient_button{nullptr};
    Wt::WPushButton*            m_mesh_boolean_button{nullptr};
    Wt::WContainerWidget*       m_mesh_boolean_host{nullptr};
    std::vector<Wt::WPushButton*> m_batch_action_buttons;
    std::uint64_t                 m_clipboard_paste_count{0};
    Wt::WContainerWidget*         m_batch_transform_panel{nullptr};
    Wt::WLineEdit*                m_batch_x{nullptr};
    Wt::WLineEdit*                m_batch_y{nullptr};
    Wt::WLineEdit*                m_batch_z{nullptr};
    Wt::WLineEdit*                m_batch_rotation_x{nullptr};
    Wt::WLineEdit*                m_batch_rotation_y{nullptr};
    Wt::WLineEdit*                m_batch_rotation_z{nullptr};
    Wt::WLineEdit*                m_batch_scale{nullptr};
    Wt::WCheckBox*                m_batch_mirror_x{nullptr};
    Wt::WCheckBox*                m_batch_mirror_y{nullptr};
    Wt::WCheckBox*                m_batch_mirror_z{nullptr};
    Wt::WPushButton*            m_settings_undo_button{nullptr};
    Wt::WPushButton*            m_settings_redo_button{nullptr};
    Wt::WContainerWidget*       m_plate_host{nullptr};
    Wt::WComboBox*              m_vendor_combo{nullptr};
    Wt::WComboBox*              m_printer_combo{nullptr};
    Wt::WComboBox*              m_process_combo{nullptr};
    Wt::WComboBox*              m_filament_combo{nullptr};
    Wt::WComboBox*              m_filament_extruder_combo{nullptr};
    Wt::WContainerWidget*       m_filament_primary_color_badge{nullptr};
    Wt::WContainerWidget*       m_filament_slots_host{nullptr};
    Wt::WContainerWidget*       m_filament_slot_editor_host{nullptr};
    Wt::WPushButton*            m_filament_primary_settings_button{nullptr};
    Wt::WPushButton*            m_add_filament_button{nullptr};
    std::optional<std::size_t>  m_filament_slot_editor;
    Wt::WLineEdit*              m_layer_height_input{nullptr};
    Wt::WLineEdit*              m_initial_layer_height_input{nullptr};
    Wt::WLineEdit*              m_wall_loops_input{nullptr};
    Wt::WLineEdit*              m_infill_density_input{nullptr};
    Wt::WComboBox*              m_support_combo{nullptr};
    Wt::WComboBox*              m_saved_override_combo{nullptr};
    Wt::WLineEdit*              m_override_search{nullptr};
    std::shared_ptr<Wt::WMemoryResource> m_override_download;
    Wt::WContainerWidget*       m_override_download_area{nullptr};
    std::vector<std::function<void(const PrintOverrides&)>> m_override_refreshers;
    std::function<void()> m_filter_overrides;
    Wt::WCheckBox* m_changed_only_override_filter{nullptr};
    NativeSettingsEditor* m_native_settings_editor{nullptr};
    std::optional<ModelSettingsTarget> m_model_settings_target;
    std::optional<ModelSettingsTarget> m_primitive_editor_target;
    std::optional<ModelCutTarget>      m_model_cut_target;
    std::optional<ModelSimplifyTarget> m_model_simplify_target;
    std::optional<ModelSplitTarget>    m_model_split_target;
    NativeSettingsEditor* m_model_settings_editor{nullptr};
};

class PreviewPanel final : public Wt::WContainerWidget
{
public:
    PreviewPanel(SessionStore& store, ProjectSettings& settings, const SliceViewState& state, bool result_current,
                 const SliceViewState& imported_gcode_state,
                 std::function<void()> start_slice, std::function<void()> start_all_slices,
                 std::function<void()> cancel_slice,
                 std::function<bool(const std::filesystem::path&, const std::string&)> open_gcode,
                 std::function<void()> cancel_gcode_import);

    void start_current_slice();
    void update_slice_progress(const SliceProgress& progress);
    void show_slice_result(const SliceResult& result);
    void show_stale_slice_result();
    void show_imported_gcode_progress(const SliceProgress& progress);
    void show_imported_gcode_result(const SliceResult& result);
    void set_camera_view(ModelCameraView view);

private:
    void create_slice_controls(const std::vector<ModelFile>& models, const SliceViewState& state,
                               std::size_t populated_plate_count);
    void create_gcode_import_area(const SliceViewState& state);
    void render_slice_result(const SliceResult& result);
    void render_result_card(const SliceResult& result, Wt::WContainerWidget* target,
                            std::shared_ptr<Wt::WFileResource>& download_target,
                            ToolpathViewport*& viewport_target,
                            std::vector<Wt::WPushButton*>& camera_buttons_target,
                            ModelCameraView& camera_view);

    ProjectSettings&                    m_settings;
    std::uint64_t                       m_plate_id{0};
    std::function<void()>               m_start_slice;
    std::function<void()>               m_start_all_slices;
    std::function<void()>               m_cancel_slice;
    std::function<bool(const std::filesystem::path&, const std::string&)> m_open_gcode;
    std::function<void()>               m_cancel_gcode_import;
    bool                                m_gcode_import_available{false};
    std::shared_ptr<Wt::WFileResource> m_download;
    Wt::WText*                         m_slice_status{nullptr};
    Wt::WProgressBar*                  m_progress{nullptr};
    Wt::WPushButton*                   m_start_button{nullptr};
    Wt::WPushButton*                   m_cancel_button{nullptr};
    Wt::WContainerWidget*              m_slice_result{nullptr};
    ToolpathViewport*                  m_toolpath_viewport{nullptr};
    ModelCameraView                    m_camera_view{ModelCameraView::default_view};
    std::vector<Wt::WPushButton*>      m_camera_view_buttons;
    Wt::WFileUpload*                   m_gcode_upload{nullptr};
    Wt::WPushButton*                   m_open_gcode_button{nullptr};
    Wt::WPushButton*                   m_cancel_gcode_button{nullptr};
    Wt::WText*                         m_imported_gcode_status{nullptr};
    Wt::WProgressBar*                  m_imported_gcode_progress{nullptr};
    Wt::WContainerWidget*              m_imported_gcode_result{nullptr};
    std::shared_ptr<Wt::WFileResource> m_imported_download;
    ToolpathViewport*                  m_imported_toolpath_viewport{nullptr};
    ModelCameraView                    m_imported_camera_view{ModelCameraView::default_view};
    std::vector<Wt::WPushButton*>      m_imported_camera_view_buttons;
    bool                               m_section_enabled{false};
    double                             m_section_fraction{0.5};
};

class CalibrationPanel final : public Wt::WContainerWidget
{
public:
    CalibrationPanel(ProjectSettings& settings, const SliceViewState& state,
                     std::function<bool(CalibrationRequest)> start,
                     std::function<void()> cancel,
                     std::function<void()> open_preview,
                     std::function<void()> open_device,
                     const CalibrationParameters* last_params = nullptr,
                     std::function<void(const ProfileSelection&)> store_profiles = {});

    void show_progress(const SliceProgress& progress);
    void show_result(const SliceResult& result);
    void show_start_failure(const char* message);

private:
    CalibrationKind selected_mode() const;
    void refresh_mode_controls();
    void generate();

    ProjectSettings& m_settings;
    std::function<bool(CalibrationRequest)> m_start;
    std::function<void()>                   m_cancel;
    std::function<void()>                   m_open_preview;
    std::function<void()>                   m_open_device;
    std::function<void(const ProfileSelection&)> m_store_profiles;
    CalibrationParameters                  m_last_params;
    bool                                   m_has_last_params{false};
    Wt::WComboBox*                          m_mode{nullptr};
    Wt::WComboBox*                          m_filament{nullptr};
    Wt::WContainerWidget*                   m_fields{nullptr};
    Wt::WText*                              m_description{nullptr};
    Wt::WText*                              m_start_label{nullptr};
    Wt::WText*                              m_end_label{nullptr};
    Wt::WText*                              m_step_label{nullptr};
    Wt::WText*                              m_acceleration_label{nullptr};
    Wt::WText*                              m_speed_label{nullptr};
    Wt::WText*                              m_secondary_start_label{nullptr};
    Wt::WText*                              m_secondary_end_label{nullptr};
    Wt::WText*                              m_shaping_value_label{nullptr};
    Wt::WText*                              m_shaper_type_label{nullptr};
    Wt::WText*                              m_flow_method_label{nullptr};
    Wt::WText*                              m_flow_pattern_label{nullptr};
    Wt::WLineEdit*                          m_start_value{nullptr};
    Wt::WLineEdit*                          m_end_value{nullptr};
    Wt::WLineEdit*                          m_step_value{nullptr};
    Wt::WLineEdit*                          m_acceleration_value{nullptr};
    Wt::WLineEdit*                          m_speed_value{nullptr};
    Wt::WLineEdit*                          m_secondary_start_value{nullptr};
    Wt::WLineEdit*                          m_secondary_end_value{nullptr};
    Wt::WLineEdit*                          m_shaping_value{nullptr};
    Wt::WComboBox*                          m_flow_method{nullptr};
    Wt::WComboBox*                          m_flow_pattern{nullptr};
    Wt::WComboBox*                          m_shaper_type{nullptr};
    Wt::WCheckBox*                          m_print_numbers{nullptr};
    Wt::WCheckBox*                          m_vfa_auto_adjust{nullptr};
    Wt::WCheckBox*                          m_resize{nullptr};
    Wt::WPushButton*                        m_generate{nullptr};
    Wt::WPushButton*                        m_cancel_button{nullptr};
    Wt::WText*                              m_status{nullptr};
    Wt::WProgressBar*                       m_progress{nullptr};
    Wt::WContainerWidget*                   m_result_host{nullptr};
    std::shared_ptr<Wt::WFileResource>      m_download;
};

class DevicePanel final : public Wt::WContainerWidget
{
public:
    DevicePanel(SessionStore& store, ProjectSettings& project_settings, PrinterConnectionSettings& settings,
                SessionOutputSettings& output,
                Wt::Http::Client& client, SessionUpdates& session_updates,
                std::function<void()> persist_connection = {},
                std::function<void(const ProfileSelection&)> persist_profile = {});
    ~DevicePanel() override;

private:
    enum class Request
    {
        none,
        test_connection,
        refresh_status,
        upload_gcode,
        pause_print,
        cancel_print,
        queue_status,
        start_queue,
        remove_queue,
        resume_print,
        set_temperatures,
        set_fan,
        home_axes,
        disable_motors,
        run_gcode,
        emergency_stop,
        history_status,
        webcam_discovery,
        webcam_snapshot,
        flashforge_prepare,
        flashforge_discovery,
    };

    void test_connection();
    void finish_test_connection(PrinterHostResult result);
    void refresh_status();
    void upload_gcode();
    void finish_upload_gcode(PrinterHostResult result);
    void prepare_flashforge_upload(bool for_upload);
    void discover_flashforge();
    void finish_flashforge_discovery(FlashforgeDiscoveryResult result);
    void select_flashforge_discovery(int index);
    void refresh_flashforge_status();
    void start_flashforge_job_action(Request operation, const std::string& action,
                                     const char* status_title);
    void finish_flashforge_operation(FlashforgeOperationResult result);
    void finish_flashforge_preparation(FlashforgePrepareResult result, bool for_upload,
                                       std::uint64_t profile_revision);
    void rebuild_flashforge_loaded_slots();
    void rebuild_flashforge_mappings();
    void sync_flashforge_filaments_to_project();
    FlashforgeUploadOptions flashforge_upload_options() const;
    void pause_print();
    void cancel_print();
    void resume_print();
    void set_temperatures();
    void set_fan();
    void run_console_command();
    void confirm_emergency_stop();
    void emergency_stop();
    void send_gcode_script(const std::string& script, Request operation, const char* status_title);
    void refresh_queue();
    void start_queue();
    void remove_queue();
    void refresh_history();
    void discover_webcam();
    void refresh_webcam(bool manual = true);
    void use_uploaded_gcode();
    void request(const std::string& path,
                 const PrinterConnection& connection,
                 Request operation);
    void response(const Wt::AsioWrapper::error_code& error, const Wt::Http::Message& message);
    void show_status(bool connected, const std::string& title, const std::string& detail);
    void reset_monitor();
    void set_busy(bool busy);
    void update_print_actions();
    void update_host_controls();

    PrinterConnectionSettings& m_settings;
    ProjectSettings&           m_project_settings;
    SessionOutputSettings&    m_output;
    SessionStore&             m_store;
    Wt::Http::Client&         m_client;
    SessionUpdates&           m_updates;
    std::function<void()>     m_persist_connection;
    std::function<void(const ProfileSelection&)> m_persist_profile;
    std::shared_ptr<std::atomic_bool> m_alive;
    PrinterHostJob            m_printer_job;
    FlashforgePrepareJob      m_flashforge_job;
    FlashforgeDiscoveryJob    m_flashforge_discovery_job;
    FlashforgeControlJob      m_flashforge_control_job;
    Wt::Signals::connection   m_client_connection;
    Wt::WLineEdit*            m_endpoint{nullptr};
    Wt::WText*                m_serial_label{nullptr};
    Wt::WLineEdit*            m_serial_number{nullptr};
    Wt::WPasswordEdit*        m_api_key{nullptr};
    Wt::WComboBox*            m_host_combo{nullptr};
    Wt::WText*                m_form_title{nullptr};
    Wt::WText*                m_form_description{nullptr};
    Wt::WFileUpload*          m_gcode_file{nullptr};
    Wt::WPushButton*          m_test_button{nullptr};
    Wt::WPushButton*          m_refresh_button{nullptr};
    Wt::WPushButton*          m_use_gcode_button{nullptr};
    Wt::WPushButton*          m_upload_print_button{nullptr};
    Wt::WPushButton*          m_pause_button{nullptr};
    Wt::WPushButton*          m_resume_button{nullptr};
    Wt::WPushButton*          m_cancel_button{nullptr};
    Wt::WPushButton*          m_refresh_queue_button{nullptr};
    Wt::WPushButton*          m_start_queue_button{nullptr};
    Wt::WPushButton*          m_remove_queue_button{nullptr};
    Wt::WPushButton*          m_refresh_history_button{nullptr};
    Wt::WPushButton*          m_discover_webcam_button{nullptr};
    Wt::WPushButton*          m_refresh_webcam_button{nullptr};
    Wt::WCheckBox*            m_webcam_auto_refresh{nullptr};
    Wt::WComboBox*            m_queue_combo{nullptr};
    Wt::WContainerWidget*     m_status_dot{nullptr};
    Wt::WContainerWidget*     m_monitor_controls{nullptr};
    Wt::WContainerWidget*     m_motion_actions{nullptr};
    Wt::WContainerWidget*     m_console_host{nullptr};
    Wt::WContainerWidget*     m_queue_card{nullptr};
    Wt::WContainerWidget*     m_history_card{nullptr};
    Wt::WContainerWidget*     m_webcam_card{nullptr};
    Wt::WContainerWidget*     m_flashforge_options{nullptr};
    Wt::WContainerWidget*     m_flashforge_slots_host{nullptr};
    Wt::WContainerWidget*     m_flashforge_mapping_host{nullptr};
    Wt::WText*                m_flashforge_status{nullptr};
    Wt::WCheckBox*            m_flashforge_leveling{nullptr};
    Wt::WCheckBox*            m_flashforge_timelapse{nullptr};
    Wt::WCheckBox*            m_flashforge_ifs{nullptr};
    Wt::WCheckBox*            m_flashforge_flow{nullptr};
    Wt::WPushButton*          m_flashforge_refresh_button{nullptr};
    Wt::WPushButton*          m_flashforge_sync_button{nullptr};
    Wt::WPushButton*          m_flashforge_discover_button{nullptr};
    Wt::WComboBox*            m_flashforge_discovered_combo{nullptr};
    Wt::WText*                m_flashforge_discovery_status{nullptr};
    std::vector<Wt::WComboBox*> m_flashforge_mapping_combos;
    std::vector<std::vector<int>> m_flashforge_combo_slots;
    Wt::WText*                m_status_title{nullptr};
    Wt::WText*                m_status_detail{nullptr};
    Wt::WText*                m_nozzle_temperature{nullptr};
    Wt::WText*                m_bed_temperature{nullptr};
    Wt::WText*                m_fan_speed{nullptr};
    Wt::WText*                m_job_time{nullptr};
    Wt::WText*                m_job_progress{nullptr};
    Wt::WText*                m_last_updated{nullptr};
    Wt::WLineEdit*            m_nozzle_target{nullptr};
    Wt::WLineEdit*            m_bed_target{nullptr};
    Wt::WLineEdit*            m_fan_target{nullptr};
    Wt::WPushButton*          m_set_temperatures_button{nullptr};
    Wt::WPushButton*          m_set_fan_button{nullptr};
    Wt::WLineEdit*            m_console_command{nullptr};
    Wt::WPushButton*          m_console_run_button{nullptr};
    Wt::WText*                m_console_status{nullptr};
    std::vector<Wt::WPushButton*> m_monitor_command_buttons;
    std::string               m_pending_console_command;
    Wt::WCheckBox*            m_status_auto_refresh{nullptr};
    std::unique_ptr<Wt::WTimer> m_status_timer;
    Wt::WText*                m_output_label{nullptr};
    Wt::WText*                m_queue_label{nullptr};
    Wt::WContainerWidget*     m_history_list{nullptr};
    Wt::WContainerWidget*     m_webcam_host{nullptr};
    Wt::WComboBox*            m_webcam_combo{nullptr};
    std::shared_ptr<Wt::WMemoryResource> m_webcam_resource;
    std::string               m_webcam_snapshot_url;
    std::vector<std::pair<std::string, std::string>> m_webcam_options;
    std::unique_ptr<Wt::WTimer> m_webcam_timer;
    bool                       m_webcam_silent{false};
    Request                   m_request{Request::none};
    bool                      m_ready{false};
    std::string               m_print_state;
    PrinterHostType           m_request_host{PrinterHostType::moonraker};
    std::uint64_t             m_upload_sequence{1};
    std::vector<int>          m_queue_ids;
    std::vector<FlashforgeSlotInfo> m_flashforge_slots;
    std::vector<FlashforgeFilamentInfo> m_flashforge_filaments;
    std::vector<int>          m_flashforge_assignments;
    std::uint64_t             m_flashforge_profile_revision{0};
    bool                      m_flashforge_prepared{false};
    bool                      m_flashforge_supports_material_station{false};
    std::vector<FlashforgeDiscoveredHost> m_flashforge_discovered;
    bool                      m_flashforge_manual_filament_change{false};
    bool                      m_flashforge_flow_calibration_supported{false};
};

class ProjectPanel final : public Wt::WContainerWidget
{
public:
    ProjectPanel(SessionStore& store, ProjectSettings& settings, const ProjectFileViewState& save_state,
                 ModelExportJob& export_job, SessionUpdates& session_updates,
                 std::function<bool()> start_save, NoticeCallback notify,
                 std::function<void()> clear_project);
    ~ProjectPanel() override;

    void show_project_save_state(const ProjectFileViewState& save_state);

private:
    void export_stl_model(std::uint64_t id, Wt::WContainerWidget* output_host);
    void finish_stl_export(ModelExportResult result, std::string download_name, Wt::WContainerWidget* output_host);

    SessionStore&    m_store;
    ProjectSettings& m_settings;
    ModelExportJob&  m_export_job;
    SessionUpdates&  m_updates;
    std::function<bool()> m_start_save;
    std::shared_ptr<std::atomic_bool> m_alive;
    std::shared_ptr<Wt::WFileResource> m_download;
    Wt::WPushButton* m_save_button{nullptr};
    Wt::WText*       m_save_status{nullptr};
    Wt::WContainerWidget* m_download_area{nullptr};
    std::vector<std::shared_ptr<Wt::WFileResource>> m_original_downloads;
    std::vector<std::shared_ptr<Wt::WFileResource>> m_export_downloads;
    std::vector<Wt::WPushButton*> m_export_buttons;
    std::uint64_t m_export_sequence{1};
    NoticeCallback   m_notify;
    std::function<void()> m_clear_project;
};

class PreferencesPanel final : public Wt::WContainerWidget
{
public:
    PreferencesPanel(PrinterConnectionSettings& settings, WebPreferenceSettings& preferences,
                     NoticeCallback notify,
                     std::function<void(const PrinterConnection&, const WebPreferencesState&)> persist,
                     std::function<void()> show_shortcuts,
                     std::function<void()> show_wizard);

private:
    PrinterConnectionSettings& m_settings;
    WebPreferenceSettings&     m_preferences;
    NoticeCallback             m_notify;
    std::function<void(const PrinterConnection&, const WebPreferencesState&)> m_persist;
    std::function<void()>      m_show_shortcuts;
    std::function<void()>      m_show_wizard;
    Wt::WCheckBox*             m_status_auto_refresh{nullptr};
    Wt::WLineEdit*             m_status_interval{nullptr};
    Wt::WCheckBox*             m_webcam_auto_refresh{nullptr};
    Wt::WLineEdit*             m_webcam_interval{nullptr};
    Wt::WText*                 m_save_status{nullptr};
    Wt::WComboBox*             m_color_theme{nullptr};
    Wt::WComboBox*             m_language{nullptr};
    Wt::WCheckBox*             m_reduce_motion{nullptr};
    Wt::WCheckBox*             m_show_viewport_help{nullptr};
};

} // namespace orca::web
