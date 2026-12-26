#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>

// Test double for platform::linux::MountedStore. The real class insists on an ext4 filesystem on an exact
// mounted block device, which needs privileges and lives in the QEMU/HIL fixtures. This file replaces only that
// gate at link time; TelemetryOutbox and OutboxRetryDispatcher are the production sources. The knobs model the
// events the gate reports: media removed, a different media mounted (new mount ID, possibly another directory).
namespace nb02_fake_volume {

void reset();
void set_available(bool);
void set_mount_id(std::uint64_t);
void redirect(std::optional<std::filesystem::path>);

}  // namespace nb02_fake_volume
