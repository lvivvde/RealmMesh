#pragma once

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace realm::observability {

using MetricLabel = std::pair<std::string_view, std::string_view>;
using MetricValue = std::pair<std::string_view, double>;

/// 极小 Prometheus 指标注册表(#47):线程安全的 counter/gauge/histogram
/// 记账与文本格式渲染。只做计数与渲染,不做推送、不建连接——上报通道
/// 仍是既有 MetricsServer。指标名不加服务前缀:/metrics 端点按服务隔离。
class MetricsRegistry final {
public:
    MetricsRegistry();
    ~MetricsRegistry();

    MetricsRegistry(const MetricsRegistry&) = delete;
    MetricsRegistry& operator=(const MetricsRegistry&) = delete;

    void counter_add(
        std::string_view name,
        double value = 1.0,
        std::initializer_list<MetricLabel> labels = {});
    void counter_set(
        std::string_view name,
        double value,
        std::initializer_list<MetricLabel> labels = {});
    void gauge_set(
        std::string_view name,
        double value,
        std::initializer_list<MetricLabel> labels = {});
    void update_scalars(
        std::initializer_list<MetricValue> counters,
        std::initializer_list<MetricValue> gauges,
        std::initializer_list<MetricValue> counter_increments = {});
    void histogram_buckets(
        std::string_view name, std::initializer_list<double> upper_bounds);
    void histogram_observe(
        std::string_view name,
        double value,
        std::initializer_list<MetricLabel> labels = {});

    [[nodiscard]] std::string render() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}
