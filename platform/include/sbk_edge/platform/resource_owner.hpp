#pragma once

#include <sbk_edge/platform/resource_resolver.hpp>

#include <memory>
#include <optional>

namespace sbk::edge::platform {

class ResourceOwner {
public:
    virtual ~ResourceOwner() = default;
    // Metadata reference is valid for the lifetime of this owner only.
    [[nodiscard]] virtual const domain::ResourceBinding& binding() const noexcept = 0;
    [[nodiscard]] virtual bool active() const noexcept = 0;
    virtual void release() noexcept = 0;  // Idempotent; does not invalidate metadata.
};

struct ResourceOwnerResult {
    std::unique_ptr<ResourceOwner> owner;
    std::optional<domain::ResourceDiagnostic> error;
    [[nodiscard]] bool successful() const noexcept { return owner && !error; }
};

class ResourceFactory {
public:
    virtual ~ResourceFactory() = default;
    [[nodiscard]] virtual ResourceOwnerResult create(
        const domain::ResourceBinding& binding, const ResourceOperation& operation) const = 0;
};

}  // namespace sbk::edge::platform
