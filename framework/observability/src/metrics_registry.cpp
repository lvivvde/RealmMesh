#include "realmmesh/observability/metrics_registry.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace realm::observability {
namespace {

const std::vector<double> default_histogram_buckets = {
    0.005, 0.01, 0.025, 0.05,  0.075, 0.1,  0.25, 0.5,
    0.75,  1.0,  2.5,   5.0,   7.5,   10.0};

[[nodiscard]] std::string escape_label(std::string_view value) {
    std::string escaped;
    escaped.reserve(value.size());
    for (const char character : value) {
        switch (character) {
        case '\\':
            escaped += "\\\\";
            break;
        case '"':
            escaped += "\\\"";
            break;
        case '\n':
            escaped += "\\n";
            break;
        default:
            escaped.push_back(character);
            break;
        }
    }
    return escaped;
}

[[nodiscard]] std::string canonical_labels(
    std::initializer_list<MetricLabel> labels) {
    std::vector<MetricLabel> ordered(labels);
    std::sort(
        ordered.begin(),
        ordered.end(),
        [](const MetricLabel& left, const MetricLabel& right) {
            return left.first < right.first;
        });
    std::string canonical;
    for (const auto& [key, value] : ordered) {
        if (!canonical.empty()) canonical += ',';
        canonical += escape_label(key);
        canonical += "=\"";
        canonical += escape_label(value);
        canonical += '"';
    }
    return canonical;
}

[[nodiscard]] std::pair<std::string, std::string> series_key(
    std::string_view name,
    std::initializer_list<MetricLabel> labels) {
    return {std::string(name), canonical_labels(labels)};
}

[[nodiscard]] std::string format_value(double value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    return std::string(buffer, result.ptr);
}

[[nodiscard]] std::string format_bound(double value) {
    char buffer[512];
    const auto result = std::to_chars(
        buffer, buffer + sizeof(buffer), value, std::chars_format::fixed);
    if (result.ec != std::errc{}) throw std::system_error(std::make_error_code(result.ec));
    return std::string(buffer, result.ptr);
}

void append_sample(
    std::string& output,
    std::string_view name,
    const std::string& labels,
    std::string_view value) {
    output += name;
    if (!labels.empty()) {
        output += '{';
        output += labels;
        output += '}';
    }
    output += ' ';
    output += value;
    output += '\n';
}

struct Histogram final {
    std::vector<double> upper_bounds;
    std::vector<std::uint64_t> buckets;
    double sum{0.0};
    std::uint64_t count{0};
};

}

class MetricsRegistry::Impl final {
public:
    std::map<std::pair<std::string, std::string>, double> counters;
    std::map<std::pair<std::string, std::string>, double> gauges;
    std::map<std::pair<std::string, std::string>, Histogram> histograms;
    std::map<std::string, std::vector<double>, std::less<>> bucket_layouts;
    mutable std::shared_mutex mutex;
};

MetricsRegistry::MetricsRegistry() : impl_(std::make_unique<Impl>()) {}

MetricsRegistry::~MetricsRegistry() = default;

void MetricsRegistry::counter_add(
    std::string_view name,
    double value,
    std::initializer_list<MetricLabel> labels) {
    const auto key = series_key(name, labels);
    std::unique_lock lock(impl_->mutex);
    impl_->counters[key] += value;
}

void MetricsRegistry::counter_set(
    std::string_view name,
    double value,
    std::initializer_list<MetricLabel> labels) {
    const auto key = series_key(name, labels);
    std::unique_lock lock(impl_->mutex);
    impl_->counters[key] = value;
}

void MetricsRegistry::gauge_set(
    std::string_view name,
    double value,
    std::initializer_list<MetricLabel> labels) {
    const auto key = series_key(name, labels);
    std::unique_lock lock(impl_->mutex);
    impl_->gauges[key] = value;
}

void MetricsRegistry::update_scalars(
    std::initializer_list<MetricValue> counters,
    std::initializer_list<MetricValue> gauges,
    std::initializer_list<MetricValue> counter_increments) {
    std::unique_lock lock(impl_->mutex);
    for (const auto& [name, value] : counters) {
        impl_->counters[series_key(name, {})] = value;
    }
    for (const auto& [name, value] : gauges) {
        impl_->gauges[series_key(name, {})] = value;
    }
    for (const auto& [name, increment] : counter_increments) {
        if (increment != 0) impl_->counters[series_key(name, {})] += increment;
    }
}

void MetricsRegistry::histogram_buckets(
    std::string_view name, std::initializer_list<double> upper_bounds) {
    std::vector<double> bounds(upper_bounds);
    if (bounds.empty()) {
        throw std::invalid_argument("histogram buckets must not be empty");
    }
    for (std::size_t i = 0; i < bounds.size(); ++i) {
        if (!std::isfinite(bounds[i]) ||
            (i > 0 && !(bounds[i - 1] < bounds[i]))) {
            throw std::invalid_argument(
                "histogram buckets must be finite and strictly increasing");
        }
    }
    std::unique_lock lock(impl_->mutex);
    const auto observed = impl_->histograms.lower_bound({std::string(name), {}});
    if (observed != impl_->histograms.end() &&
        observed->first.first == name) {
        throw std::logic_error(
            "histogram already observed before bucket registration: " +
            std::string(name));
    }
    if (const auto existing = impl_->bucket_layouts.find(name);
        existing != impl_->bucket_layouts.end()) {
        if (existing->second == bounds) return;
        throw std::logic_error(
            "histogram buckets already registered: " + std::string(name));
    }
    impl_->bucket_layouts.emplace(std::string(name), std::move(bounds));
}

void MetricsRegistry::histogram_observe(
    std::string_view name,
    double value,
    std::initializer_list<MetricLabel> labels) {
    const auto key = series_key(name, labels);
    std::unique_lock lock(impl_->mutex);
    auto series = impl_->histograms.lower_bound(key);
    if (series == impl_->histograms.end() || series->first != key) {
        const auto layout = impl_->bucket_layouts.find(name);
        const auto& bounds = layout == impl_->bucket_layouts.end()
                                 ? default_histogram_buckets
                                 : layout->second;
        series = impl_->histograms.emplace_hint(
            series, key, Histogram{bounds, std::vector<std::uint64_t>(bounds.size())});
    }
    auto& histogram = series->second;
    for (std::size_t i = 0; i < histogram.upper_bounds.size(); ++i) {
        if (value <= histogram.upper_bounds[i]) {
            ++histogram.buckets[i];
        }
    }
    histogram.sum += value;
    ++histogram.count;
}

std::string MetricsRegistry::render() const {
    std::shared_lock lock(impl_->mutex);
    const auto counters = impl_->counters;
    const auto gauges = impl_->gauges;
    const auto histograms = impl_->histograms;
    lock.unlock();

    struct Family {
        std::string name;
        std::string type;
        std::string samples;
    };
    std::vector<Family> families;
    auto collect_scalar =
        [&](const auto& series, std::string_view type) {
            for (auto it = series.begin(); it != series.end();) {
                const auto& name = it->first.first;
                Family family{std::string(name), std::string(type), {}};
                for (; it != series.end() && it->first.first == name; ++it) {
                    append_sample(
                        family.samples,
                        it->first.first,
                        it->first.second,
                        format_value(it->second));
                }
                families.push_back(std::move(family));
            }
        };
    collect_scalar(counters, "counter");
    collect_scalar(gauges, "gauge");
    for (const auto& [key, histogram] : histograms) {
        Family family{key.first, "histogram", {}};
        const auto& name = key.first;
        const auto& labels = key.second;
        for (std::size_t i = 0; i < histogram.upper_bounds.size(); ++i) {
            const auto bound = format_bound(histogram.upper_bounds[i]);
            append_sample(
                family.samples,
                name + "_bucket",
                labels.empty() ? "le=\"" + bound + "\""
                               : labels + ",le=\"" + bound + "\"",
                format_value(static_cast<double>(histogram.buckets[i])));
        }
        append_sample(
            family.samples,
            name + "_bucket",
            labels.empty() ? "le=\"+Inf\"" : labels + ",le=\"+Inf\"",
            format_value(static_cast<double>(histogram.count)));
        append_sample(
            family.samples, name + "_sum", labels, format_value(histogram.sum));
        append_sample(
            family.samples,
            name + "_count",
            labels,
            format_value(static_cast<double>(histogram.count)));
        families.push_back(std::move(family));
    }

    std::sort(
        families.begin(),
        families.end(),
        [](const Family& left, const Family& right) {
            return left.name < right.name;
        });
    std::string output;
    for (const auto& family : families) {
        output += "# TYPE ";
        output += family.name;
        output += ' ';
        output += family.type;
        output += '\n';
        output += family.samples;
    }
    return output;
}

}
