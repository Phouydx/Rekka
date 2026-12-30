// SPDX-License-Identifier: GPL-3.0-or-later

#include "render/rl_monitor.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <numeric>
#include <span>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSizePolicy>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include "common/fs/path_util.h"
#include "common/redline.h"
#include "common/rl_latency.h"
#include "common/rl_metrics.h"
#include "common/rl_refresh_lock.h"
#include "common/settings.h"

namespace {

constexpr int STATS_INTERVAL_MS = 250;
constexpr int PAINT_INTERVAL_MS = 33;
constexpr std::size_t MAX_HISTORY_FRAMES = 8192;
constexpr int DEFAULT_WINDOW_MS = 10000;
constexpr int CHART_WIDTH = 608;
constexpr int CHART_HEIGHT = 328;
constexpr int COMPACT_CHART_WIDTH = 300;
constexpr int COMPACT_CHART_HEIGHT = 176;

constexpr std::array<RL::MonitorMetric, 10> GRAPH_METRICS{
    RL::MonitorMetric::FrameTime,      RL::MonitorMetric::FrameRate,
    RL::MonitorMetric::VramUsed,       RL::MonitorMetric::GpuBusy,
    RL::MonitorMetric::GameCpuBusy,    RL::MonitorMetric::RenderThreadBusy,
    RL::MonitorMetric::WorkerBusy,     RL::MonitorMetric::ShaderBusy,
    RL::MonitorMetric::PipelineBuilds, RL::MonitorMetric::SkippedDraws,
};

double NowMs() {
    return std::chrono::duration<double, std::milli>(RL::Clock::now().time_since_epoch()).count();
}

double FrameClockMs(const RL::Frame& frame) {
    return frame.clock_ns != 0 ? static_cast<double>(frame.clock_ns) / 1e6 : frame.elapsed_ms;
}

double MiB(std::uint64_t bytes) {
    return static_cast<double>(bytes) / (1024 * 1024);
}

QString MetricTitle(RL::MonitorMetric metric) {
    switch (metric) {
    case RL::MonitorMetric::FrameTime:
        return QObject::tr("Frame time");
    case RL::MonitorMetric::FrameRate:
        return QObject::tr("FPS");
    case RL::MonitorMetric::VramUsed:
        return QObject::tr("VRAM");
    case RL::MonitorMetric::GpuBusy:
        return QObject::tr("GPU busy");
    case RL::MonitorMetric::GameCpuBusy:
        return QObject::tr("Game CPU");
    case RL::MonitorMetric::RenderThreadBusy:
        return QObject::tr("Render thread");
    case RL::MonitorMetric::WorkerBusy:
        return QObject::tr("Vulkan worker");
    case RL::MonitorMetric::ShaderBusy:
        return QObject::tr("Shader work");
    case RL::MonitorMetric::PipelineBuilds:
        return QObject::tr("Shader builds");
    case RL::MonitorMetric::SkippedDraws:
        return QObject::tr("Skipped draws");
    }
    return {};
}

QColor MetricColor(RL::MonitorMetric metric) {
    switch (metric) {
    case RL::MonitorMetric::FrameTime:
        return {217, 165, 95};
    case RL::MonitorMetric::FrameRate:
        return {120, 183, 165};
    case RL::MonitorMetric::VramUsed:
        return {142, 165, 196};
    case RL::MonitorMetric::GpuBusy:
        return {201, 169, 106};
    case RL::MonitorMetric::GameCpuBusy:
        return {198, 124, 107};
    case RL::MonitorMetric::RenderThreadBusy:
        return {127, 156, 199};
    case RL::MonitorMetric::WorkerBusy:
        return {111, 168, 160};
    case RL::MonitorMetric::ShaderBusy:
        return {181, 140, 168};
    case RL::MonitorMetric::PipelineBuilds:
        return {184, 165, 107};
    case RL::MonitorMetric::SkippedDraws:
        return {139, 150, 163};
    }
    return {217, 165, 95};
}

bool IsPercentMetric(RL::MonitorMetric metric) {
    switch (metric) {
    case RL::MonitorMetric::GpuBusy:
    case RL::MonitorMetric::GameCpuBusy:
    case RL::MonitorMetric::RenderThreadBusy:
    case RL::MonitorMetric::WorkerBusy:
    case RL::MonitorMetric::ShaderBusy:
        return true;
    default:
        return false;
    }
}

double BaseAxisMax(RL::MonitorMetric metric) {
    switch (metric) {
    case RL::MonitorMetric::FrameTime:
        return 100.0;
    case RL::MonitorMetric::FrameRate:
        return 120.0;
    case RL::MonitorMetric::VramUsed:
        return 16384.0;
    case RL::MonitorMetric::PipelineBuilds:
    case RL::MonitorMetric::SkippedDraws:
        return 10.0;
    default:
        return 100.0;
    }
}

bool AxisCanGrow(RL::MonitorMetric metric) {
    switch (metric) {
    case RL::MonitorMetric::FrameRate:
    case RL::MonitorMetric::VramUsed:
    case RL::MonitorMetric::PipelineBuilds:
    case RL::MonitorMetric::SkippedDraws:
        return true;
    default:
        return false;
    }
}

int AxisDivisions(RL::MonitorMetric metric) {
    return metric == RL::MonitorMetric::FrameTime ? 5 : 4;
}

QString FormatMemory(double mib) {
    if (mib >= 1024.0) {
        return QObject::tr("%1 GiB").arg(mib / 1024.0, 0, 'f', 2);
    }
    if (mib >= 100.0) {
        return QObject::tr("%1 MiB").arg(mib, 0, 'f', 0);
    }
    return QObject::tr("%1 MiB").arg(mib, 0, 'f', 1);
}

QString FormatChartValue(RL::MonitorMetric metric, double value) {
    if (!std::isfinite(value)) {
        return QStringLiteral("--");
    }
    if (metric == RL::MonitorMetric::FrameTime) {
        return QObject::tr("%1 ms").arg(value, 0, 'f', 2);
    }
    if (metric == RL::MonitorMetric::FrameRate) {
        return QObject::tr("%1 fps").arg(value, 0, 'f', 1);
    }
    if (metric == RL::MonitorMetric::VramUsed) {
        return FormatMemory(value);
    }
    if (IsPercentMetric(metric)) {
        return QObject::tr("%1%").arg(value, 0, 'f', 0);
    }
    return QString::number(value, 'f', 0);
}

QString FormatAxisValue(RL::MonitorMetric metric, double value) {
    if (metric == RL::MonitorMetric::VramUsed) {
        return value >= 1024.0 ? QObject::tr("%1G").arg(value / 1024.0, 0, 'f', 0)
                               : QObject::tr("%1M").arg(value, 0, 'f', 0);
    }
    if (IsPercentMetric(metric)) {
        return QObject::tr("%1%").arg(value, 0, 'f', 0);
    }
    return QString::number(value, 'f', 0);
}

struct ChartSample {
    double time_ms{};
    double value{};
};

class MetricChart final : public QWidget {
public:
    explicit MetricChart(QWidget* parent, bool compact) : QWidget(parent), compact_chart(compact) {
        setFixedSize(compact ? QSize(COMPACT_CHART_WIDTH, COMPACT_CHART_HEIGHT)
                             : QSize(CHART_WIDTH, CHART_HEIGHT));
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        samples.reserve(1024);
        values.reserve(1024);
        sorted_values.reserve(1024);
        spike_segments.reserve(256);
        setAccessibleDescription(
            QObject::tr("Continuously scrolling performance graph with a fixed vertical scale. "
                        "Metric cells provide text values."));
        SetMetric(RL::MonitorMetric::FrameTime);
    }

    void SetFrames(const std::deque<RL::Frame>* frames_) {
        frames = frames_;
    }

    void SetMetric(RL::MonitorMetric metric_) {
        metric = metric_;
        color = MetricColor(metric);
        setAccessibleName(QObject::tr("%1 graph").arg(MetricTitle(metric)));
        axis_max = 0.0;
        update();
    }

    void SetWindowMs(double window_ms_) {
        window_ms = window_ms_;
        update();
    }

    void Reset() {
        axis_max = 0.0;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        samples.clear();
        values.clear();
        sorted_values.clear();
        spike_segments.clear();

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);

        const QRectF card = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(20, 25, 31));
        painter.drawRoundedRect(card, 6, 6);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QColor(41, 49, 59));
        painter.drawRoundedRect(card, 6, 6);

        const double end_ms = NowMs();
        const double start_ms = end_ms - window_ms;
        double latest_value = std::numeric_limits<double>::quiet_NaN();
        bool has_samples = false;

        if (frames && !frames->empty()) {
            int first = static_cast<int>(frames->size()) - 1;
            while (first > 0 && FrameClockMs((*frames)[first]) >= start_ms) {
                --first;
            }
            for (std::size_t i = static_cast<std::size_t>(first); i < frames->size(); ++i) {
                const auto& frame = (*frames)[i];
                const auto metric_value = RL::ReadMonitorMetric(frame, metric);
                const double value = metric_value.known ? metric_value.value
                                                        : std::numeric_limits<double>::quiet_NaN();
                const double time_ms = FrameClockMs(frame);
                samples.push_back({time_ms, value});
                latest_value = value;
                if (metric_value.known && time_ms >= start_ms) {
                    values.push_back(metric_value.value);
                }
            }
        }
        if (values.empty() && std::isfinite(latest_value)) {
            values.push_back(latest_value);
        }
        has_samples = !values.empty();

        const int left_margin = compact_chart ? 42 : 48;
        const int top_margin = compact_chart ? 32 : 40;
        const int bottom_margin = compact_chart ? 22 : 24;
        const QRectF plot(left_margin, top_margin,
                          width() - left_margin - (compact_chart ? 12 : 14),
                          height() - top_margin - bottom_margin);
        if (plot.width() < 20 || plot.height() < 20) {
            return;
        }

        if (has_samples) {
            sorted_values = values;
            std::sort(sorted_values.begin(), sorted_values.end());
        }

        double desired_max = BaseAxisMax(metric);
        if (has_samples && AxisCanGrow(metric)) {
            const double peak = sorted_values.back();
            while (peak > desired_max * 0.95 && desired_max < 1e9) {
                desired_max *= 2.0;
            }
        }
        if (axis_max <= 0.0) {
            axis_max = desired_max;
        } else if (desired_max > axis_max) {
            axis_max = desired_max;
        }
        y_min = 0.0;
        y_max = axis_max;
        if (!(y_max > y_min) || !std::isfinite(y_min) || !std::isfinite(y_max)) {
            y_min = 0.0;
            y_max = BaseAxisMax(metric);
        }

        const int y_divisions = AxisDivisions(metric);
        const int x_divisions = compact_chart ? 2 : 4;
        painter.setPen(QColor(35, 43, 53));
        for (int i = 0; i <= y_divisions; ++i) {
            const double y = plot.bottom() - plot.height() * i / y_divisions;
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        }
        for (int i = 0; i <= x_divisions; ++i) {
            const double x = plot.left() + plot.width() * i / x_divisions;
            painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        }

        QFont axis_font = painter.font();
        axis_font.setPixelSize(compact_chart ? 9 : 10);
        painter.setFont(axis_font);
        painter.setPen(QColor(125, 136, 150));
        for (int i = 0; i <= y_divisions; ++i) {
            const double value = y_max * i / y_divisions;
            const double y = plot.bottom() - plot.height() * i / y_divisions;
            painter.drawText(QRectF(2, y - 7, left_margin - 8, 14),
                             Qt::AlignRight | Qt::AlignVCenter, FormatAxisValue(metric, value));
        }
        for (int i = 0; i <= x_divisions; ++i) {
            if (compact_chart && i != 0 && i != x_divisions) {
                continue;
            }
            const double x = plot.left() + plot.width() * i / x_divisions;
            QString label;
            if (i == x_divisions) {
                label = QObject::tr("now");
            } else {
                const double seconds = -window_ms * (x_divisions - i) / x_divisions / 1000.0;
                label = QObject::tr("%1s").arg(seconds, 0, 'f', compact_chart ? 0 : 1);
            }
            QRectF label_rect(x - 30, plot.bottom() + 4, 60, 14);
            if (i == 0) {
                label_rect.moveLeft(plot.left() - 2);
            } else if (i == x_divisions) {
                label_rect.moveRight(plot.right() + 2);
            }
            painter.drawText(label_rect, Qt::AlignCenter, label);
        }

        const auto draw_reference = [&](double value, const QColor& reference_color,
                                        const QString& label) {
            if (!has_samples || value < y_min || value > y_max) {
                return;
            }
            const double y = plot.bottom() - (value - y_min) / (y_max - y_min) * plot.height();
            painter.setPen(QPen(reference_color, 1, Qt::DashLine));
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
            painter.setPen(reference_color);
            painter.drawText(QRectF(plot.right() - 38, y - 13, 36, 12), Qt::AlignRight, label);
        };
        if (metric == RL::MonitorMetric::FrameTime) {
            draw_reference(16.666, QColor(112, 155, 134, 170), QStringLiteral("16.7"));
            draw_reference(33.333, QColor(181, 130, 96, 160), QStringLiteral("33.3"));
        } else if (metric == RL::MonitorMetric::FrameRate) {
            draw_reference(60.0, QColor(112, 155, 134, 170), QStringLiteral("60"));
            draw_reference(30.0, QColor(181, 130, 96, 160), QStringLiteral("30"));
        }

        if (has_samples) {
            painter.save();
            painter.setClipRect(plot.adjusted(0, -1, 0, 1));
            const qreal line_width = compact_chart ? 1.4 : 1.8;
            painter.setPen(QPen(color, line_width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPainterPath line_path;
            QPointF previous;
            bool connected = false;
            double previous_value = 0.0;
            for (const auto& sample : samples) {
                if (!std::isfinite(sample.value)) {
                    connected = false;
                    continue;
                }
                const double x =
                    plot.left() + (sample.time_ms - start_ms) / window_ms * plot.width();
                const double y =
                    plot.bottom() - (sample.value - y_min) / (y_max - y_min) * plot.height();
                const QPointF point(x, y);
                if (connected) {
                    line_path.lineTo(point);
                    const bool slow_frame = metric == RL::MonitorMetric::FrameTime &&
                                            (std::max)(previous_value, sample.value) > 33.333;
                    const bool low_rate = metric == RL::MonitorMetric::FrameRate &&
                                          (std::min)(previous_value, sample.value) < 30.0;
                    if (slow_frame || low_rate) {
                        spike_segments.emplace_back(previous, point);
                    }
                } else {
                    line_path.moveTo(point);
                }
                previous = point;
                previous_value = sample.value;
                connected = true;
            }
            if (connected && previous.x() < plot.right()) {
                line_path.lineTo(plot.right(), previous.y());
            }
            painter.drawPath(line_path);
            if (!spike_segments.empty()) {
                painter.setPen(QPen(QColor(201, 107, 101), line_width + 0.3, Qt::SolidLine,
                                    Qt::RoundCap, Qt::RoundJoin));
                painter.drawLines(spike_segments.data(), static_cast<int>(spike_segments.size()));
            }
            painter.restore();
        } else {
            painter.setPen(QColor(128, 143, 163));
            painter.drawText(plot, Qt::AlignCenter, QObject::tr("No data"));
        }

        QFont title_font = painter.font();
        title_font.setPixelSize(compact_chart ? 10 : 11);
        title_font.setBold(true);
        painter.setFont(title_font);
        painter.setPen(QColor(169, 179, 191));
        painter.drawText(
            QRectF(12, 8, width() * (compact_chart ? 0.54 : 0.34), compact_chart ? 20 : 24),
            Qt::AlignVCenter | Qt::AlignLeft, MetricTitle(metric));

        if (!compact_chart && has_samples) {
            QFont summary_font = painter.font();
            summary_font.setPixelSize(10);
            summary_font.setBold(false);
            painter.setFont(summary_font);
            painter.setPen(QColor(125, 136, 150));
            const double average = std::accumulate(values.begin(), values.end(), 0.0) /
                                   static_cast<double>(values.size());
            painter.drawText(QRectF(width() * 0.30, 9, width() * 0.40, 22),
                             Qt::AlignVCenter | Qt::AlignHCenter,
                             QObject::tr("avg %1   max %2")
                                 .arg(FormatChartValue(metric, average),
                                      FormatChartValue(metric, sorted_values.back())));
        }

        QFont value_font = painter.font();
        value_font.setPixelSize(compact_chart ? 14 : 18);
        value_font.setBold(true);
        painter.setFont(value_font);
        painter.setPen(color);
        painter.drawText(QRectF(width() * (compact_chart ? 0.52 : 0.68), 7,
                                width() * (compact_chart ? 0.48 : 0.32) - 14,
                                compact_chart ? 22 : 26),
                         Qt::AlignVCenter | Qt::AlignRight, FormatChartValue(metric, latest_value));
    }

private:
    const std::deque<RL::Frame>* frames{};
    RL::MonitorMetric metric{};
    QColor color;
    double window_ms{DEFAULT_WINDOW_MS};
    bool compact_chart{};
    double axis_max{};
    double y_min{};
    double y_max{1.0};
    std::vector<ChartSample> samples;
    std::vector<double> values;
    std::vector<double> sorted_values;
    std::vector<QLineF> spike_segments;
};

enum class StatMetric {
    Fps,
    FrameTime,
    Low1,
    GpuBusy,
    GameCpu,
    RenderThread,
    Worker,
    Vram,
    Limiter,
    Hitch,
    Dropped,
    ShaderBuilds,
    Count,
};
constexpr std::size_t STAT_COUNT = static_cast<std::size_t>(StatMetric::Count);

QString StatTitle(StatMetric metric) {
    switch (metric) {
    case StatMetric::Fps:
        return QObject::tr("FPS");
    case StatMetric::FrameTime:
        return QObject::tr("ms");
    case StatMetric::Low1:
        return QObject::tr("1% low");
    case StatMetric::GpuBusy:
        return QObject::tr("GPU");
    case StatMetric::GameCpu:
        return QObject::tr("CPU");
    case StatMetric::RenderThread:
        return QObject::tr("Render");
    case StatMetric::Worker:
        return QObject::tr("Worker");
    case StatMetric::Vram:
        return QObject::tr("VRAM");
    case StatMetric::Limiter:
        return QObject::tr("Limit");
    case StatMetric::Hitch:
        return QObject::tr("Hitch");
    case StatMetric::Dropped:
        return QObject::tr("Drops");
    case StatMetric::ShaderBuilds:
        return QObject::tr("Shaders");
    case StatMetric::Count:
        break;
    }
    return {};
}

bool IsDefaultStat(StatMetric metric) {
    switch (metric) {
    case StatMetric::Fps:
    case StatMetric::FrameTime:
    case StatMetric::Low1:
    case StatMetric::GpuBusy:
    case StatMetric::GameCpu:
    case StatMetric::Vram:
    case StatMetric::Limiter:
    case StatMetric::Hitch:
        return true;
    default:
        return false;
    }
}

QString ChipHtml(const QString& title, const QString& value) {
    const bool empty = value.isEmpty() || value == QStringLiteral("--");
    return QStringLiteral("<span style='color:#8E99A6;font-size:8pt;'>%1</span><br/>"
                          "<span style='color:%3;font-size:11pt;font-weight:600;'>%2</span>")
        .arg(title.toHtmlEscaped(), value.toHtmlEscaped(),
             empty ? QStringLiteral("#6F7B89") : QStringLiteral("#E7EAEE"));
}

QString SettingsFile() {
    const QDir dir(
        QString::fromStdString(Common::FS::GetRekkaPathString(Common::FS::RekkaPath::ConfigDir)));
    return dir.filePath(QStringLiteral("rl_monitor.ini"));
}

bool ValidGraphMetric(int value) {
    return value >= 0 && value < static_cast<int>(GRAPH_METRICS.size());
}

RL::MonitorMetric MetricFromInt(int value, RL::MonitorMetric fallback) {
    return ValidGraphMetric(value) ? static_cast<RL::MonitorMetric>(value) : fallback;
}

QString LimiterName(RL::XRay::Limit limit) {
    switch (limit) {
    case RL::XRay::Limit::GameCpu:
        return QObject::tr("Game CPU");
    case RL::XRay::Limit::RenderThread:
        return QObject::tr("Render");
    case RL::XRay::Limit::Worker:
        return QObject::tr("Worker");
    case RL::XRay::Limit::GraphicsCard:
        return QObject::tr("GPU");
    case RL::XRay::Limit::Shaders:
        return QObject::tr("Shaders");
    case RL::XRay::Limit::None:
        return QObject::tr("Cap/idle");
    case RL::XRay::Limit::Unknown:
        break;
    }
    return QStringLiteral("--");
}

struct RateSummary {
    double fps{};
    double frame_ms{};
    double low1{};
    double low01{};
    std::size_t frames{};
};

} // namespace

class RLMonitor::Impl {
public:
    explicit Impl(RLMonitor* owner_) : owner(owner_) {
        owner->setWindowTitle(QObject::tr("Performance Monitor"));
        owner->setObjectName(QStringLiteral("RLMonitor"));
        owner->setMinimumSize(680, 700);
        owner->resize(740, 760);
        BuildUi();
        LoadSettings();
        ApplyCustomization();

        frame_timer.setTimerType(Qt::PreciseTimer);
        frame_timer.setInterval(PAINT_INTERVAL_MS);
        stats_timer.setInterval(STATS_INTERVAL_MS);
        QObject::connect(&frame_timer, &QTimer::timeout, owner, [this] {
            Collect();
            RepaintCharts();
        });
        QObject::connect(&stats_timer, &QTimer::timeout, owner, [this] { RefreshData(); });
        RefreshData();
    }

    ~Impl() {
        Stop();
    }

    void Start() {
        if (!owner->isVisible() || frame_timer.isActive()) {
            return;
        }
        dropped = 0;
        RL::Enable(true);
        RL::Latency::meter.Enable(true);
        record_button->setEnabled(true);
        frame_timer.start();
        stats_timer.start();
        RefreshData();
        RepaintCharts();
    }

    void Stop() {
        if (!frame_timer.isActive()) {
            return;
        }
        frame_timer.stop();
        stats_timer.stop();
        RL::Latency::meter.Enable(false);
        RL::Drain(drain_batch, true);
        Consume(drain_batch);
        FinishCsv();
        record_button->setEnabled(false);
        history.clear();
        for (auto* chart : {large_chart, small_chart_a, small_chart_b}) {
            chart->Reset();
        }
        hitches = 0;
        hitch_ms = hitch_at_ms = 0;
        RefreshData();
        RepaintCharts();
    }

private:
    void BuildUi() {
        owner->setStyleSheet(QString::fromUtf8(R"CSS(
QDialog#RLMonitor { background: #101318; }
QLabel { color: #D7DCE2; background: transparent; }
QFrame#MetricStrip {
    background: #14191F;
    border: 1px solid #29313B;
    border-radius: 4px;
}
QLabel#MetricChip {
    background: transparent;
    border: none;
    border-bottom: 1px solid #222A33;
    padding: 4px 8px;
}
QLabel#BottleneckValue { color: #F0F2F5; font-size: 18px; font-weight: 600; }
QLabel#LatencyValue { color: #F0F2F5; font-size: 13px; font-weight: 600; }
QFrame#CustomizePanel {
    background: #14191F;
    border: 1px solid #29313B;
    border-radius: 4px;
}
QTabWidget::pane {
    border: none;
    border-top: 1px solid #2A323C;
    top: -1px;
}
QTabBar::tab {
    background: transparent;
    color: #8792A0;
    padding: 8px 14px;
    margin-right: 0;
    border: none;
    border-bottom: 2px solid transparent;
}
QTabBar::tab:selected { color: #EDEFF2; border-bottom-color: #D9A55F; }
QTabBar::tab:hover { color: #D7DCE2; }
QPushButton, QComboBox {
    background: #1A2028;
    border: 1px solid #343D48;
    border-radius: 4px;
    color: #E2E6EB;
    padding: 5px 10px;
    min-height: 20px;
}
QPushButton:hover, QComboBox:hover { border-color: #4A5666; }
QPushButton:focus, QComboBox:focus { border-color: #D9A55F; }
QPushButton:pressed { background: #222A35; }
QPushButton:disabled { color: #677382; background: #151A20; }
QPushButton:checked { border-color: #D9A55F; }
QCheckBox { color: #D7DCE2; spacing: 6px; min-height: 24px; }
QProgressBar {
    background: #161B22;
    border: 1px solid #2C343E;
    border-radius: 3px;
    color: #D7DCE2;
    text-align: center;
}
QProgressBar::chunk { background: #7C95B0; border-radius: 2px; }
)CSS"));

        auto* layout = new QVBoxLayout(owner);
        layout->setContentsMargins(10, 10, 10, 10);
        layout->setSpacing(8);

        tabs = new QTabWidget(owner);
        layout->addWidget(tabs);
        BuildMainTab();
        BuildPerformanceTab();
        BuildLatencyTab();
        BuildCsvTab();
        QObject::connect(tabs, &QTabWidget::currentChanged, owner, [this] { RepaintCharts(); });
    }

    void BuildMainTab() {
        main_tab = new QWidget(tabs);
        tabs->addTab(main_tab, QObject::tr("Main"));
        auto* layout = new QVBoxLayout(main_tab);
        layout->setContentsMargins(10, 10, 10, 10);
        layout->setSpacing(8);

        auto* top_bar = new QHBoxLayout;
        top_bar->setSpacing(8);
        auto* window_label = new QLabel(QObject::tr("Range"), main_tab);
        window_label->setStyleSheet(QStringLiteral("color: #8792A0;"));
        window_combo = new QComboBox(main_tab);
        window_combo->addItem(QObject::tr("1 s"), 1000);
        window_combo->addItem(QObject::tr("2 s"), 2000);
        window_combo->addItem(QObject::tr("5 s"), 5000);
        window_combo->addItem(QObject::tr("10 s"), 10000);
        window_combo->setCurrentIndex(window_combo->findData(DEFAULT_WINDOW_MS));
        customize_button = new QPushButton(QObject::tr("Customize"), main_tab);
        customize_button->setCheckable(true);
        customize_button->setAutoDefault(false);
        top_bar->addWidget(window_label);
        top_bar->addWidget(window_combo);
        top_bar->addStretch(1);
        top_bar->addWidget(customize_button);
        layout->addLayout(top_bar);

        metric_strip = new QFrame(main_tab);
        metric_strip->setObjectName(QStringLiteral("MetricStrip"));
        metric_grid = new QGridLayout(metric_strip);
        metric_grid->setContentsMargins(0, 0, 0, 0);
        metric_grid->setSpacing(0);
        for (std::size_t i = 0; i < STAT_COUNT; ++i) {
            const auto metric = static_cast<StatMetric>(i);
            auto* chip = new QLabel(metric_strip);
            chip->setObjectName(QStringLiteral("MetricChip"));
            chip->setTextFormat(Qt::RichText);
            chip->setMinimumHeight(44);
            chip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            chip->setText(ChipHtml(StatTitle(metric), QStringLiteral("--")));
            stat_labels[i] = chip;
        }
        layout->addWidget(metric_strip);

        large_chart = new MetricChart(main_tab, false);
        small_chart_a = new MetricChart(main_tab, true);
        small_chart_b = new MetricChart(main_tab, true);
        for (auto* chart : {large_chart, small_chart_a, small_chart_b}) {
            chart->SetFrames(&history);
        }
        layout->addWidget(large_chart, 0, Qt::AlignHCenter);

        auto* small_row = new QHBoxLayout;
        small_row->setSpacing(8);
        small_row->addStretch(1);
        small_row->addWidget(small_chart_a);
        small_row->addWidget(small_chart_b);
        small_row->addStretch(1);
        layout->addLayout(small_row);

        BuildCustomizePanel(main_tab);
        layout->addWidget(customize_panel);
        layout->addStretch(1);

        QObject::connect(customize_button, &QPushButton::toggled, owner,
                         [this](bool checked) { customize_panel->setVisible(checked); });
        QObject::connect(window_combo, &QComboBox::currentIndexChanged, owner, [this] {
            ApplyCustomization();
            SaveSettings();
        });
    }

    void BuildCustomizePanel(QWidget* parent) {
        customize_panel = new QFrame(parent);
        customize_panel->setObjectName(QStringLiteral("CustomizePanel"));
        customize_panel->setVisible(false);
        auto* layout = new QVBoxLayout(customize_panel);
        layout->setContentsMargins(10, 10, 10, 10);
        layout->setSpacing(8);

        auto* graph_row = new QHBoxLayout;
        graph_row->setSpacing(8);
        const auto fill_combo = [](QComboBox* combo) {
            for (const auto metric : GRAPH_METRICS) {
                combo->addItem(MetricTitle(metric), static_cast<int>(metric));
            }
        };
        large_combo = new QComboBox(customize_panel);
        small_combo_a = new QComboBox(customize_panel);
        small_combo_b = new QComboBox(customize_panel);
        for (auto* combo : {large_combo, small_combo_a, small_combo_b}) {
            fill_combo(combo);
        }
        graph_row->addWidget(new QLabel(QObject::tr("Large"), customize_panel));
        graph_row->addWidget(large_combo, 2);
        graph_row->addWidget(new QLabel(QObject::tr("Small 1"), customize_panel));
        graph_row->addWidget(small_combo_a, 1);
        graph_row->addWidget(new QLabel(QObject::tr("Small 2"), customize_panel));
        graph_row->addWidget(small_combo_b, 1);
        auto* reset = new QPushButton(QObject::tr("Reset defaults"), customize_panel);
        reset->setAutoDefault(false);
        graph_row->addWidget(reset);
        layout->addLayout(graph_row);

        auto* checkbox_grid = new QGridLayout;
        checkbox_grid->setSpacing(4);
        for (std::size_t i = 0; i < STAT_COUNT; ++i) {
            const auto metric = static_cast<StatMetric>(i);
            auto* checkbox = new QCheckBox(StatTitle(metric), customize_panel);
            stat_checkboxes[i] = checkbox;
            checkbox_grid->addWidget(checkbox, static_cast<int>(i / 6), static_cast<int>(i % 6));
            QObject::connect(checkbox, &QCheckBox::toggled, owner, [this] {
                ApplyCustomization();
                SaveSettings();
            });
        }
        layout->addLayout(checkbox_grid);

        for (auto* combo : {large_combo, small_combo_a, small_combo_b}) {
            QObject::connect(combo, &QComboBox::currentIndexChanged, owner, [this] {
                ApplyCustomization();
                SaveSettings();
            });
        }
        QObject::connect(reset, &QPushButton::clicked, owner, [this] { ResetDefaults(); });
    }

    void BuildPerformanceTab() {
        auto* tab = new QWidget(tabs);
        tabs->addTab(tab, QObject::tr("Performance"));
        auto* layout = new QVBoxLayout(tab);
        layout->setContentsMargins(14, 14, 14, 14);
        layout->setSpacing(10);

        auto* heading = new QLabel(QObject::tr("Bottleneck"), tab);
        bottleneck_label = new QLabel(QStringLiteral("--"), tab);
        bottleneck_label->setObjectName(QStringLiteral("BottleneckValue"));
        layout->addWidget(heading);
        layout->addWidget(bottleneck_label);

        const auto add_bar = [this, tab, layout](const QString& name, std::size_t index) {
            auto* row = new QHBoxLayout;
            row->setSpacing(8);
            auto* label = new QLabel(name, tab);
            label->setFixedWidth(110);
            auto* bar = new QProgressBar(tab);
            bar->setRange(0, 100);
            bar->setValue(0);
            bar->setFormat(QStringLiteral("%v%"));
            bar->setFixedHeight(18);
            row->addWidget(label);
            row->addWidget(bar, 1);
            layout->addLayout(row);
            load_bars[index] = bar;
        };
        add_bar(QObject::tr("Game CPU"), 0);
        add_bar(QObject::tr("Render thread"), 1);
        add_bar(QObject::tr("Vulkan worker"), 2);
        add_bar(QObject::tr("Graphics card"), 3);
        add_bar(QObject::tr("Shader work"), 4);

        shader_detail_label = new QLabel(QStringLiteral("--"), tab);
        hitch_detail_label = new QLabel(QStringLiteral("--"), tab);
        dropped_detail_label = new QLabel(QStringLiteral("--"), tab);
        layout->addSpacing(6);
        layout->addWidget(shader_detail_label);
        layout->addWidget(hitch_detail_label);
        layout->addWidget(dropped_detail_label);
        layout->addStretch(1);
    }

    void BuildLatencyTab() {
        auto* tab = new QWidget(tabs);
        tabs->addTab(tab, QObject::tr("Latency"));
        auto* layout = new QVBoxLayout(tab);
        layout->setContentsMargins(14, 14, 14, 14);
        layout->setSpacing(10);
        auto* grid = new QGridLayout;
        grid->setHorizontalSpacing(24);
        grid->setVerticalSpacing(10);
        const auto add_row = [grid, tab](int row, const QString& name, const QString& tooltip) {
            auto* title = new QLabel(name, tab);
            auto* value = new QLabel(QStringLiteral("--"), tab);
            value->setObjectName(QStringLiteral("LatencyValue"));
            title->setToolTip(tooltip);
            value->setToolTip(tooltip);
            grid->addWidget(title, row, 0);
            grid->addWidget(value, row, 1);
            return value;
        };
        latency_status = add_row(0, QObject::tr("Ultra low latency"),
                                 QObject::tr("Whether driver latency reduction is active."));
        latency_hold =
            add_row(1, QObject::tr("Frame hold"),
                    QObject::tr("Time from finishing a frame to handing it to the driver."));
        latency_worst = add_row(2, QObject::tr("Slowest 1%"),
                                QObject::tr("Slowest one percent of frame holds."));
        latency_drawn = add_row(3, QObject::tr("Drawn after"),
                                QObject::tr("Time until the frame is drawn after being queued."));
        latency_wait = add_row(4, QObject::tr("Screen wait"),
                               QObject::tr("Time spent waiting for display timing."));
        latency_controller =
            add_row(5, QObject::tr("Controller"),
                    QObject::tr("Controller report rate. Move a stick to measure it."));
        layout->addLayout(grid);
        layout->addStretch(1);
    }

    void BuildCsvTab() {
        auto* tab = new QWidget(tabs);
        tabs->addTab(tab, QObject::tr("CSV"));
        auto* layout = new QVBoxLayout(tab);
        layout->setContentsMargins(14, 14, 14, 14);
        layout->setSpacing(10);
        record_button = new QPushButton(QObject::tr("Start CSV"), tab);
        record_button->setAutoDefault(false);
        record_button->setEnabled(false);
        csv_path = new QLabel(QObject::tr("Not recording"), tab);
        csv_path->setTextFormat(Qt::PlainText);
        csv_path->setTextInteractionFlags(Qt::TextSelectableByMouse);
        csv_path->setWordWrap(true);
        layout->addWidget(record_button);
        layout->addWidget(csv_path);
        layout->addStretch(1);
        QObject::connect(record_button, &QPushButton::clicked, owner, [this] {
            if (csv.isOpen()) {
                Collect();
                FinishCsv();
            } else {
                StartCsv();
            }
        });
    }

    void LoadSettings() {
        loading_settings = true;
        QSettings settings(SettingsFile(), QSettings::IniFormat);
        SetComboMetric(large_combo,
                       MetricFromInt(settings.value(QStringLiteral("main/large"), 0).toInt(),
                                     RL::MonitorMetric::FrameTime));
        SetComboMetric(small_combo_a,
                       MetricFromInt(settings.value(QStringLiteral("main/small_a"), 1).toInt(),
                                     RL::MonitorMetric::FrameRate));
        SetComboMetric(small_combo_b,
                       MetricFromInt(settings.value(QStringLiteral("main/small_b"), 2).toInt(),
                                     RL::MonitorMetric::VramUsed));
        const int window = settings.value(QStringLiteral("main/window"), DEFAULT_WINDOW_MS).toInt();
        const int window_index = window_combo->findData(window);
        window_combo->setCurrentIndex(
            window_index >= 0 ? window_index : window_combo->findData(DEFAULT_WINDOW_MS));

        std::array<bool, STAT_COUNT> enabled{};
        if (!settings.contains(QStringLiteral("main/stats"))) {
            for (std::size_t i = 0; i < STAT_COUNT; ++i) {
                enabled[i] = IsDefaultStat(static_cast<StatMetric>(i));
            }
        } else {
            const auto parts = settings.value(QStringLiteral("main/stats"))
                                   .toString()
                                   .split(QLatin1Char(','), Qt::SkipEmptyParts);
            for (const auto& part : parts) {
                bool ok = false;
                const int index = part.toInt(&ok);
                if (ok && index >= 0 && index < static_cast<int>(STAT_COUNT)) {
                    enabled[static_cast<std::size_t>(index)] = true;
                }
            }
        }
        for (std::size_t i = 0; i < STAT_COUNT; ++i) {
            stat_checkboxes[i]->setChecked(enabled[i]);
        }
        loading_settings = false;
    }

    void SaveSettings() {
        if (loading_settings) {
            return;
        }
        QSettings settings(SettingsFile(), QSettings::IniFormat);
        settings.setValue(QStringLiteral("main/large"), large_combo->currentData().toInt());
        settings.setValue(QStringLiteral("main/small_a"), small_combo_a->currentData().toInt());
        settings.setValue(QStringLiteral("main/small_b"), small_combo_b->currentData().toInt());
        settings.setValue(QStringLiteral("main/window"), window_combo->currentData().toInt());
        QStringList stats;
        for (std::size_t i = 0; i < STAT_COUNT; ++i) {
            if (stat_checkboxes[i]->isChecked()) {
                stats.push_back(QString::number(i));
            }
        }
        settings.setValue(QStringLiteral("main/stats"), stats.join(QLatin1Char(',')));
    }

    void ResetDefaults() {
        loading_settings = true;
        SetComboMetric(large_combo, RL::MonitorMetric::FrameTime);
        SetComboMetric(small_combo_a, RL::MonitorMetric::FrameRate);
        SetComboMetric(small_combo_b, RL::MonitorMetric::VramUsed);
        window_combo->setCurrentIndex(window_combo->findData(DEFAULT_WINDOW_MS));
        for (std::size_t i = 0; i < STAT_COUNT; ++i) {
            stat_checkboxes[i]->setChecked(IsDefaultStat(static_cast<StatMetric>(i)));
        }
        loading_settings = false;
        ApplyCustomization();
        SaveSettings();
    }

    void SetComboMetric(QComboBox* combo, RL::MonitorMetric metric) {
        const int index = combo->findData(static_cast<int>(metric));
        if (index >= 0) {
            combo->setCurrentIndex(index);
        }
    }

    void ApplyCustomization() {
        large_chart->SetMetric(static_cast<RL::MonitorMetric>(large_combo->currentData().toInt()));
        small_chart_a->SetMetric(
            static_cast<RL::MonitorMetric>(small_combo_a->currentData().toInt()));
        small_chart_b->SetMetric(
            static_cast<RL::MonitorMetric>(small_combo_b->currentData().toInt()));
        const double window = static_cast<double>(window_combo->currentData().toInt());
        large_chart->SetWindowMs(window);
        small_chart_a->SetWindowMs(window);
        small_chart_b->SetWindowMs(window);
        RebuildMetricStrip();
    }

    void RebuildMetricStrip() {
        while (auto* item = metric_grid->takeAt(0)) {
            delete item;
        }
        int row = 0;
        int column = 0;
        for (std::size_t i = 0; i < STAT_COUNT; ++i) {
            auto* chip = stat_labels[i];
            const bool visible = stat_checkboxes[i]->isChecked();
            chip->setVisible(visible);
            if (!visible) {
                continue;
            }
            metric_grid->addWidget(chip, row, column);
            if (++column == 4) {
                column = 0;
                ++row;
            }
        }
    }

    void RepaintCharts() {
        if (!owner->isVisible() || tabs->currentWidget() != main_tab) {
            return;
        }
        large_chart->update();
        small_chart_a->update();
        small_chart_b->update();
    }

    static double MiBValue(std::uint64_t bytes) {
        return MiB(bytes);
    }

    RateSummary SummarizeRecent() {
        summary_values.clear();
        const double cutoff = NowMs() - 5000.0;
        for (auto it = history.rbegin(); it != history.rend(); ++it) {
            if (FrameClockMs(*it) < cutoff) {
                break;
            }
            if (it->interval_ms > 0) {
                summary_values.push_back(it->interval_ms);
            }
        }
        RateSummary result;
        result.frames = summary_values.size();
        if (summary_values.empty()) {
            return result;
        }
        std::sort(summary_values.rbegin(), summary_values.rend());
        const double total = std::accumulate(summary_values.begin(), summary_values.end(), 0.0);
        result.frame_ms = total / static_cast<double>(summary_values.size());
        result.fps = 1000.0 * static_cast<double>(summary_values.size()) / total;
        const auto low = [this](std::size_t divisor, std::size_t minimum) {
            if (summary_values.size() < minimum) {
                return 0.0;
            }
            const auto count = (summary_values.size() + divisor - 1) / divisor;
            const double slow_total =
                std::accumulate(summary_values.begin(), summary_values.begin() + count, 0.0);
            return 1000.0 * static_cast<double>(count) / slow_total;
        };
        result.low1 = low(100, 100);
        result.low01 = low(1000, 1000);
        return result;
    }

    RL::XRay::Load AnalyzeRecent() {
        analysis_frames.clear();
        const double cutoff = NowMs() - 1000.0;
        for (auto it = history.rbegin(); it != history.rend(); ++it) {
            if (FrameClockMs(*it) < cutoff) {
                break;
            }
            analysis_frames.push_back(*it);
        }
        if (analysis_frames.empty()) {
            return {};
        }
        return RL::XRay::Analyze(std::span<const RL::Frame>{analysis_frames});
    }

    void SetChip(StatMetric metric, const QString& value) {
        const auto index = static_cast<std::size_t>(metric);
        stat_labels[index]->setText(ChipHtml(StatTitle(metric), value));
    }

    QString HitchShortText() const {
        if (hitches == 0 || history.empty()) {
            return QObject::tr("none");
        }
        const double ago = (history.back().elapsed_ms - hitch_at_ms) / 1000.0;
        return QObject::tr("%1 ms · %2 s · %3")
            .arg(QString::number(hitch_ms, 'f', 0), QString::number(ago, 'f', 0),
                 hitch_cause == RL::XRay::Limit::None ? QObject::tr("unclear")
                                                      : LimiterName(hitch_cause));
    }

    void RefreshMetricStrip(const RateSummary& summary, const RL::XRay::Load& load,
                            bool load_valid) {
        const bool have_frames = !history.empty();
        const auto& latest = have_frames ? history.back() : empty_frame;
        SetChip(StatMetric::Fps, summary.frames != 0
                                     ? QObject::tr("%1 fps").arg(summary.fps, 0, 'f', 1)
                                     : QStringLiteral("--"));
        SetChip(StatMetric::FrameTime, have_frames && latest.interval_ms > 0
                                           ? QObject::tr("%1 ms").arg(latest.interval_ms, 0, 'f', 2)
                                           : QStringLiteral("--"));
        SetChip(StatMetric::Low1, summary.low1 > 0
                                      ? QObject::tr("%1 fps").arg(summary.low1, 0, 'f', 1)
                                      : QStringLiteral("--"));
        SetChip(StatMetric::GpuBusy, load.gpu_known ? QStringLiteral("%1%").arg(load.gpu, 0, 'f', 0)
                                                    : QStringLiteral("--"));
        SetChip(StatMetric::GameCpu, load.cpu_known ? QStringLiteral("%1%").arg(load.cpu, 0, 'f', 0)
                                                    : QStringLiteral("--"));
        SetChip(StatMetric::RenderThread, load_valid
                                              ? QStringLiteral("%1%").arg(load.render, 0, 'f', 0)
                                              : QStringLiteral("--"));
        SetChip(StatMetric::Worker, load.worker_known
                                        ? QStringLiteral("%1%").arg(load.worker, 0, 'f', 0)
                                        : QStringLiteral("--"));
        SetChip(StatMetric::Vram,
                have_frames ? FormatMemory(MiBValue(latest.usage_bytes)) : QStringLiteral("--"));
        SetChip(StatMetric::Limiter, LimiterName(load.limit));
        SetChip(StatMetric::Hitch, HitchShortText());
        SetChip(StatMetric::Dropped, QString::number(dropped));
        SetChip(StatMetric::ShaderBuilds,
                load_valid ? QString::number(load.pipelines) : QStringLiteral("--"));
    }

    void SetLoadBar(std::size_t index, double value, bool known = true) {
        auto* bar = load_bars[index];
        bar->setEnabled(known);
        bar->setFormat(known ? QStringLiteral("%v%") : QStringLiteral("N/A"));
        bar->setValue(known ? static_cast<int>(std::lround(std::clamp(value, 0.0, 100.0))) : 0);
    }

    void RefreshPerformanceTab(const RL::XRay::Load& load, bool load_valid) {
        bottleneck_label->setText(LimiterName(load.limit));
        SetLoadBar(0, load.cpu, load.cpu_known);
        SetLoadBar(1, load.render, load_valid);
        SetLoadBar(2, load.worker, load.worker_known);
        SetLoadBar(3, load.gpu, load.gpu_known);
        SetLoadBar(4, load.shaders, load_valid);
        shader_detail_label->setText(
            load_valid ? QObject::tr("Shaders: %1 new · %2 ms render · %3 ms wait · %4 skipped")
                             .arg(load.pipelines)
                             .arg(QString::number(load.shader_ms, 'f', 1),
                                  QString::number(load.build_ms, 'f', 1))
                             .arg(load.skipped_draws)
                       : QObject::tr("Shaders: --"));
        hitch_detail_label->setText(QObject::tr("Hitch: %1").arg(HitchShortText()));
        dropped_detail_label->setText(QObject::tr("Dropped samples: %1").arg(dropped));
    }

    void RefreshLatency() {
        const auto lag = RL::Latency::meter.Summarize();
        latency_status->setText(Settings::LowLatencyActive() ? QObject::tr("On")
                                                             : QObject::tr("Off"));
        latency_hold->setText(lag.hold_mean_ms > 0
                                  ? QObject::tr("%1 ms").arg(lag.hold_mean_ms, 0, 'f', 2)
                                  : QStringLiteral("--"));
        latency_worst->setText(lag.hold_worst_ms > 0
                                   ? QObject::tr("%1 ms").arg(lag.hold_worst_ms, 0, 'f', 2)
                                   : QStringLiteral("--"));
        latency_drawn->setText(lag.drawn_mean_ms > 0
                                   ? QObject::tr("%1 ms").arg(lag.drawn_mean_ms, 0, 'f', 2)
                                   : QStringLiteral("--"));
        const double wait_ms = RL::refresh_lock.WaitMs();
        if (wait_ms <= 0) {
            latency_wait->setText(QStringLiteral("--"));
        } else {
            latency_wait->setText(RL::refresh_lock.IsLocked()
                                      ? QObject::tr("%1 ms · lined up").arg(wait_ms, 0, 'f', 2)
                                      : QObject::tr("%1 ms").arg(wait_ms, 0, 'f', 2));
        }
        latency_controller->setText(
            lag.reports >= 20 && lag.report_ms > 0
                ? QObject::tr("%1 Hz").arg(1000.0 / lag.report_ms, 0, 'f', 0)
                : QObject::tr("move a stick"));
    }

    void RefreshData() {
        const auto summary = SummarizeRecent();
        const auto load = AnalyzeRecent();
        const bool load_valid = !analysis_frames.empty();
        RefreshMetricStrip(summary, load, load_valid);
        RefreshPerformanceTab(load, load_valid);
        RefreshLatency();
    }

    void FindHitches(std::size_t first_new) {
        constexpr std::size_t USUAL = 60;
        hitch_usual.reserve(USUAL);
        for (std::size_t i = (std::max)(first_new, USUAL); i < history.size(); ++i) {
            hitch_usual.clear();
            for (std::size_t j = i - USUAL; j < i; ++j) {
                hitch_usual.push_back(history[j]);
            }
            std::array<double, USUAL> times;
            std::transform(hitch_usual.begin(), hitch_usual.end(), times.begin(),
                           [](const RL::Frame& frame) { return frame.interval_ms; });
            std::nth_element(times.begin(), times.begin() + USUAL / 2, times.end());
            const auto& frame = history[i];
            if (frame.interval_ms < times[USUAL / 2] * 1.5 + 8.0) {
                continue;
            }
            ++hitches;
            hitch_ms = frame.interval_ms;
            hitch_at_ms = frame.elapsed_ms;
            hitch_cause = RL::XRay::HitchCause(frame, std::span<const RL::Frame>{hitch_usual});
        }
    }

    void Collect() {
        RL::Drain(drain_batch);
        Consume(drain_batch);
    }

    void Consume(const RL::Batch& batch) {
        if (batch.frames.empty() && !batch.dropped) {
            return;
        }
        dropped += batch.dropped;
        if (csv.isOpen()) {
            QByteArray rows;
            for (const auto& frame : batch.frames) {
                rows += QByteArray::number(frame.elapsed_ms, 'g', 17) + ',' +
                        QByteArray::number(frame.interval_ms, 'g', 17) + ',' +
                        QByteArray::number(frame.usage_bytes) + ',' +
                        QByteArray::number(frame.soft_bytes) + ',' + QByteArray::number(dropped);
                const auto add = [&rows](double value, bool known) {
                    rows += ',';
                    if (known) {
                        rows += QByteArray::number(value, 'f', 4);
                    }
                };
                const auto& xray = frame.xray;
                for (std::size_t i = 0; i < xray.parts_ms.size(); ++i) {
                    add(xray.parts_ms[i],
                        i < RL::XRay::NUM_CORES ? xray.cpu_known
                        : i >= static_cast<std::size_t>(RL::XRay::Part::WorkerIdle)
                            ? xray.worker_known
                            : true);
                }
                add(xray.gpu_busy_ms, xray.gpu_known);
                rows += ',' + QByteArray::number(frame.xray.pipelines) + ',' +
                        QByteArray::number(frame.xray.skipped_draws) + '\n';
            }
            WriteCsv(rows);
        }
        const auto first_new = history.size();
        history.insert(history.end(), batch.frames.begin(), batch.frames.end());
        FindHitches(first_new);
        while (history.size() > MAX_HISTORY_FRAMES) {
            history.pop_front();
        }
    }

    void StartCsv() {
        const QDir dir(
            QString::fromStdString(Common::FS::GetRekkaPathString(Common::FS::RekkaPath::LogDir)));
        csv.setFileName(dir.filePath(QStringLiteral("Rekka-%1.csv")
                                         .arg(QDateTime::currentDateTime().toString(
                                             QStringLiteral("yyyyMMdd-HHmmss-zzz")))));
        if (!csv.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            ReportCsvError();
            return;
        }
        if (!WriteCsv("elapsed_ms,interval_ms,usage_bytes,soft_bytes,dropped_total,"
                      "core0_idle_ms,core1_idle_ms,core2_idle_ms,core3_idle_ms,"
                      "render_idle_ms,render_blocked_ms,render_shader_ms,worker_idle_ms,"
                      "worker_build_ms,gpu_busy_ms,new_pipelines,skipped_draws\n")) {
            return;
        }
        RL::Enable(true);
        history.clear();
        for (auto* chart : {large_chart, small_chart_a, small_chart_b}) {
            chart->Reset();
        }
        hitches = 0;
        dropped = 0;
        csv_path->setText(QObject::tr("Recording: %1").arg(csv.fileName()));
        record_button->setText(QObject::tr("Stop CSV"));
    }

    void ReportCsvError() {
        csv_path->setText(QObject::tr("CSV error: %1\n%2").arg(csv.errorString(), csv.fileName()));
        csv.close();
        record_button->setText(QObject::tr("Start CSV"));
    }

    bool WriteCsv(const QByteArray& data) {
        if (csv.write(data) != data.size() || !csv.flush()) {
            ReportCsvError();
            return false;
        }
        return true;
    }

    void FinishCsv() {
        if (!csv.isOpen()) {
            return;
        }
        csv.close();
        csv_path->setText(QObject::tr("Saved: %1").arg(csv.fileName()));
        record_button->setText(QObject::tr("Start CSV"));
    }

    RLMonitor* owner{};
    QTabWidget* tabs{};
    QWidget* main_tab{};
    QComboBox* window_combo{};
    QPushButton* customize_button{};
    QFrame* metric_strip{};
    QGridLayout* metric_grid{};
    MetricChart* large_chart{};
    MetricChart* small_chart_a{};
    MetricChart* small_chart_b{};
    QFrame* customize_panel{};
    QComboBox* large_combo{};
    QComboBox* small_combo_a{};
    QComboBox* small_combo_b{};
    std::array<QCheckBox*, STAT_COUNT> stat_checkboxes{};
    std::array<QLabel*, STAT_COUNT> stat_labels{};
    QLabel* bottleneck_label{};
    std::array<QProgressBar*, 5> load_bars{};
    QLabel* shader_detail_label{};
    QLabel* hitch_detail_label{};
    QLabel* dropped_detail_label{};
    QLabel* latency_status{};
    QLabel* latency_hold{};
    QLabel* latency_worst{};
    QLabel* latency_drawn{};
    QLabel* latency_wait{};
    QLabel* latency_controller{};
    QPushButton* record_button{};
    QLabel* csv_path{};
    QTimer frame_timer;
    QTimer stats_timer;
    QFile csv;
    RL::Batch drain_batch;
    std::deque<RL::Frame> history;
    RL::Frame empty_frame{};
    std::uint64_t dropped{};
    std::uint64_t hitches{};
    double hitch_ms{};
    double hitch_at_ms{};
    RL::XRay::Limit hitch_cause{};
    std::vector<double> summary_values;
    std::vector<RL::Frame> analysis_frames;
    std::vector<RL::Frame> hitch_usual;
    bool loading_settings{};
};

RLMonitor::RLMonitor(QWidget* parent) : QDialog(parent), impl(std::make_unique<Impl>(this)) {}

RLMonitor::~RLMonitor() = default;

void RLMonitor::Start() {
    impl->Start();
}

void RLMonitor::Stop() {
    impl->Stop();
}

void RLMonitor::done(int result) {
    Stop();
    QDialog::done(result);
}
