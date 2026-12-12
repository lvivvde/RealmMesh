#include "realmmesh/mesh_host/service_modules.hpp"
#include "realmmesh/game/common/isolated_character_creator.hpp"
#include "realmmesh/observability/logger.hpp"
#include "realmmesh/scheduler/frame_scheduler.hpp"
#include "realmmesh/service_host/mesh_host.hpp"
#include "realmmesh/service_host/startup_topology.hpp"

#include <charconv>
#include <csignal>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

volatile std::sig_atomic_t stop_requested = 0;
void handle_stop_signal(int) { stop_requested = 1; }

struct Options {
    std::filesystem::path config_root{"configs/"};
    std::uint32_t tick_rate{20};
    std::string service;
    realm::service_host::CliOverrides overrides;
};

[[nodiscard]] std::optional<Options> parse_options(int argc, char* argv[]) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        const bool has_value = index + 1 < argc;
        if (argument == "--config" && has_value) {
            options.config_root = argv[++index];
        } else if (argument == "--service" && has_value) {
            options.service = argv[++index];
        } else if (argument == "--tick-rate" && has_value) {
            const std::string_view value = argv[++index];
            const char* end = value.data() + value.size();
            const auto [next, error] =
                std::from_chars(value.data(), end, options.tick_rate);
            if (error != std::errc{} || next != end ||
                options.tick_rate < 1 || options.tick_rate > 1000) {
                std::cerr << "realm_mesh: --tick-rate expects 1..1000 Hz\n";
                return std::nullopt;
            }
        } else if (argument == "--instance-id" && has_value) {
            options.overrides.instance_id = argv[++index];
        } else if (argument == "--node-id" && has_value) {
            options.overrides.node_id = argv[++index];
        } else if (argument == "--zone" && has_value) {
            options.overrides.zone = argv[++index];
        } else {
            std::cerr << "realm_mesh: invalid argument: " << argument << '\n';
            return std::nullopt;
        }
    }
    return options;
}

}

int main(int argc, char* argv[]) {
    if (argc == 2 && std::string_view(argv[1]) == "--player-data-worker")
        std::_Exit(realm::game::common::run_character_worker());
    const auto options = parse_options(argc, argv);
    if (!options.has_value()) {
        std::cerr << "usage: realm_mesh [--config <dir>] [--service <name>] "
                     "[--instance-id <id>] [--node-id <id>] [--zone <zone>] "
                     "[--tick-rate <Hz>]\n";
        return 2;
    }

    std::vector<realm::service_host::ServiceSpec> specs;
    try {
        specs = realm::service_host::load_topology(options->config_root);
        if (!options->service.empty()) {
            specs = realm::service_host::MeshHost::narrow_single_service(
                std::move(specs), options->service);
        }
    } catch (const std::exception& error) {
        std::cerr << "realm_mesh: " << error.what() << '\n';
        return 1;
    }

    std::vector<std::string> service_names;
    service_names.reserve(specs.size());
    for (const auto& spec : specs) {
        service_names.push_back(spec.name);
    }

    realm::service_host::MeshHost mesh(
        options->config_root,
        std::move(specs),
        realm::mesh_host::game_service_modules(),
        options->overrides);
    std::signal(SIGINT, handle_stop_signal);
    std::signal(SIGTERM, handle_stop_signal);
    std::signal(SIGHUP, SIG_IGN);

    if (!mesh.start_all()) {
        std::cerr << "realm_mesh: failed to start services\n";
        return 1;
    }

    realm::scheduler::SteadyFrameClock clock;
    realm::scheduler::FrameScheduler scheduler(options->tick_rate, clock);
    scheduler.set_frame_observer(
        [&mesh](const realm::scheduler::FrameTiming& frame) {
            mesh.record_frame(frame.work, frame.budget);
        });
    std::string failed_service;
    static_cast<void>(scheduler.run([&](realm::scheduler::FrameContext) {
        mesh.tick();
        if (stop_requested != 0) return false;
        for (const auto& name : service_names) {
            if (!mesh.service(name).healthy()) {
                failed_service = name;
                return false;
            }
        }
        return true;
    }));
    if (!failed_service.empty()) {
        auto& host = mesh.service(failed_service);
        static_cast<void>(host.logger().error(
            "runtime_io_failed",
            failed_service + " I/O loop terminated unexpectedly",
            {realm::observability::field(
                "error_message",
                host.terminal_error().value_or("unknown error"))}));
    }
    mesh.shutdown();
    return failed_service.empty() ? 0 : 1;
}
