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

} // namespace orca::web
