#include "realmmesh/cluster/service_resolver.hpp"

#include <algorithm>
#include <mutex>

namespace realm::cluster {

struct ServiceResolver::Snapshot {
    std::mutex mutex;
    std::map<std::string, ServiceInstance> instances;

    void apply(const ServiceEvent& event) {
        const std::scoped_lock lock(mutex);
        if (event.kind == ServiceEventKind::Added)
            instances.insert_or_assign(
                event.instance.instance_id, event.instance);
        else
            instances.erase(event.instance.instance_id);
    }
};

ServiceResolver::ServiceResolver(
    IServiceRegistry& registry,
    ServiceType service_type,
    network::TransportProtocol protocol)
    : registry_(registry),
      protocol_(protocol),
      snapshot_(std::make_shared<Snapshot>()) {
    watch_id_ = registry_.watch(
        service_type, [snapshot = snapshot_](const ServiceEvent& event) {
            snapshot->apply(event);
        });
}

ServiceResolver::~ServiceResolver() {
    if (watch_id_ != invalid_watch_id) {
        static_cast<void>(registry_.cancel_watch(watch_id_));
    }
}

std::optional<network::TransportEndpoint> ServiceResolver::endpoint() const {
    const std::scoped_lock lock(snapshot_->mutex);
    const network::TransportEndpoint* selected = nullptr;
    std::uint32_t selected_weight = 0;
    for (const auto& [instance_id, instance] : snapshot_->instances) {
        static_cast<void>(instance_id);
        const auto endpoint = std::ranges::find_if(
            instance.endpoints,
            [this](const network::TransportEndpoint& candidate) {
                return candidate.protocol == protocol_;
            });
        if (endpoint != instance.endpoints.end() &&
            (selected == nullptr || instance.weight > selected_weight)) {
            selected = &*endpoint;
            selected_weight = instance.weight;
        }
    }
    if (selected == nullptr) return std::nullopt;
    return *selected;
}

std::optional<network::TransportEndpoint> ServiceResolver::endpoint(
    std::string_view instance_id) const {
    const std::scoped_lock lock(snapshot_->mutex);
    const auto found = snapshot_->instances.find(std::string(instance_id));
    if (found == snapshot_->instances.end()) return std::nullopt;
    for (const auto& endpoint : found->second.endpoints)
        if (endpoint.protocol == protocol_) return endpoint;
    return std::nullopt;
}

std::optional<std::map<std::string, network::TransportEndpoint>>
ServiceResolver::endpoints() const {
    const std::scoped_lock lock(snapshot_->mutex);
    if (!registry_.watch_ready(watch_id_)) return std::nullopt;
    std::map<std::string, network::TransportEndpoint> values;
    for (const auto& [id, instance] : snapshot_->instances)
        for (const auto& endpoint : instance.endpoints)
            if (endpoint.protocol == protocol_) {
                values.emplace(id, endpoint);
                break;
            }
    return values;
}

}
