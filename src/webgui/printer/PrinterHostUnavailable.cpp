#include "PrinterHostJob.hpp"

namespace orca::web {

PrinterHostResult test_printer_host(const PrinterHostRequest&)
{
    return {false, "The printer backend is unavailable in this standalone web build."};
}

PrinterHostResult upload_printer_file(const PrinterHostRequest&,
                                      const std::filesystem::path&,
                                      const std::string&,
                                      PrinterHostProgressCallback,
                                      std::atomic_bool*)
{
    return {false, "The printer backend is unavailable in this standalone web build."};
}

FlashforgePrepareResult prepare_flashforge_host(const PrinterHostRequest&,
                                                const ProfileSelection&,
                                                const std::vector<std::uint32_t>&)
{
    return {false, "The Flashforge backend is unavailable in this standalone web build."};
}

FlashforgeDiscoveryResult discover_flashforge_hosts(int, int, int)
{
    return {false, "The Flashforge backend is unavailable in this standalone web build.", {}};
}

bool parse_flashforge_discovery_response(const std::vector<unsigned char>&, const std::string&,
                                         FlashforgeDiscoveredHost&)
{
    return false;
}

FlashforgeOperationResult fetch_flashforge_status(const PrinterHostRequest&)
{
    return {false, "The Flashforge backend is unavailable in this standalone web build.", std::nullopt};
}

FlashforgeOperationResult control_flashforge_job(const PrinterHostRequest&, const std::string&)
{
    return {false, "The Flashforge backend is unavailable in this standalone web build.", std::nullopt};
}

FlashforgeOperationResult set_flashforge_temperatures(const PrinterHostRequest&, int, int)
{
    return {false, "The Flashforge backend is unavailable in this standalone web build.", std::nullopt};
}

FlashforgeOperationResult set_flashforge_fan(const PrinterHostRequest&, int)
{
    return {false, "The Flashforge backend is unavailable in this standalone web build.", std::nullopt};
}

bool flashforge_slot_matches_filament(const FlashforgeSlotInfo&, const FlashforgeFilamentInfo&)
{
    return false;
}

std::vector<int> auto_assign_flashforge_slots(const std::vector<FlashforgeFilamentInfo>& filaments,
                                              const std::vector<FlashforgeSlotInfo>&)
{
    return std::vector<int>(filaments.size(), 0);
}

std::optional<std::string> validate_flashforge_upload(const FlashforgeUploadOptions&,
                                                      const FlashforgePrepareResult&)
{
    return "The Flashforge backend is unavailable in this standalone web build.";
}

std::map<std::string, std::string> make_flashforge_extended_info(
    const FlashforgeUploadOptions&,
    const FlashforgePrepareResult&)
{
    return {};
}

PrinterHostJob::PrinterHostJob() = default;

PrinterHostJob::~PrinterHostJob() = default;

bool PrinterHostJob::available()
{
    return false;
}

bool PrinterHostJob::start_test(const PrinterHostRequest&, CompleteCallback complete)
{
    (void)complete;
    return false;
}

bool PrinterHostJob::start_upload(const PrinterHostRequest&,
                                  const std::filesystem::path&,
                                  const std::string&,
                                  PrinterHostProgressCallback,
                                  CompleteCallback complete)
{
    (void)complete;
    return false;
}

void PrinterHostJob::cancel()
{
}

void PrinterHostJob::cancel_and_wait()
{
}

bool PrinterHostJob::running() const
{
    return false;
}

FlashforgePrepareJob::FlashforgePrepareJob() = default;

FlashforgePrepareJob::~FlashforgePrepareJob() = default;

bool FlashforgePrepareJob::start(const PrinterHostRequest&, ProfileSelection,
                                 std::vector<std::uint32_t>, CompleteCallback complete)
{
    (void)complete;
    return false;
}

void FlashforgePrepareJob::cancel()
{
}

void FlashforgePrepareJob::cancel_and_wait()
{
}

bool FlashforgePrepareJob::running() const
{
    return false;
}

FlashforgeDiscoveryJob::FlashforgeDiscoveryJob() = default;

FlashforgeDiscoveryJob::~FlashforgeDiscoveryJob() = default;

bool FlashforgeDiscoveryJob::start(CompleteCallback complete)
{
    (void)complete;
    return false;
}

void FlashforgeDiscoveryJob::cancel()
{
}

void FlashforgeDiscoveryJob::cancel_and_wait()
{
}

bool FlashforgeDiscoveryJob::running() const
{
    return false;
}

FlashforgeControlJob::FlashforgeControlJob() = default;

FlashforgeControlJob::~FlashforgeControlJob() = default;

bool FlashforgeControlJob::start_status(const PrinterHostRequest&, CompleteCallback complete)
{
    (void)complete;
    return false;
}

bool FlashforgeControlJob::start_job_action(const PrinterHostRequest&, std::string,
                                            CompleteCallback complete)
{
    (void)complete;
    return false;
}

bool FlashforgeControlJob::start_temperatures(const PrinterHostRequest&, int, int,
                                              CompleteCallback complete)
{
    (void)complete;
    return false;
}

bool FlashforgeControlJob::start_fan(const PrinterHostRequest&, int, CompleteCallback complete)
{
    (void)complete;
    return false;
}

void FlashforgeControlJob::cancel()
{
}

void FlashforgeControlJob::cancel_and_wait()
{
}

bool FlashforgeControlJob::running() const
{
    return false;
}

} // namespace orca::web
