// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include "common/fs/path_util.h"
#include "common/redline.h"
#include "common/rl_latency.h"
#include "common/rl_metrics.h"
#include "common/rl_refresh_lock.h"

class RLMonitor final : public QDialog {
    class Chart final : public QWidget {
    public:
        explicit Chart(QWidget* parent) : QWidget(parent) {
            setMinimumSize(480, 190);
        }

        void SetSeries(std::span<const RL::Frame> frames, int metric) {
            values.clear();
            unit = metric == 0 ? tr("ms") : metric == 1 ? tr("FPS") : tr("MiB");
            for (const auto& frame : frames.last(std::min<std::size_t>(240, frames.size()))) {
                if (metric == 0) {
                    values.push_back(frame.interval_ms);
                } else if (metric == 1) {
                    values.push_back(frame.interval_ms > 0 ? 1000.0 / frame.interval_ms : 0.0);
                } else {
                    values.push_back(MiB(frame.usage_bytes));
                }
            }
            update();
        }

    protected:
        void paintEvent(QPaintEvent*) override {
            QPainter painter(this);
            painter.fillRect(rect(), palette().base());
            painter.setPen(palette().text().color());
            const double peak = values.empty() ? 0 : *std::max_element(values.begin(), values.end());
            if (peak <= 0) {
                painter.drawText(rect(), Qt::AlignCenter, tr("No samples available"));
                return;
            }
            const int margin = fontMetrics().height() + 6;
            const QRectF plot(8, margin, width() - 16, height() - 2 * margin);
            painter.drawText(8, margin - 5, Number(peak) + QLatin1Char(' ') + unit);
            painter.drawText(8, height() - 6, tr("0 %1   |   Last %2 frames (oldest to newest)")
                                                  .arg(unit).arg(values.size()));
            painter.setPen(palette().mid().color());
            painter.drawRect(plot);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(QPen(palette().highlight().color(), 2));
            const double step = plot.width() / std::max<std::size_t>(1, values.size() - 1);
            QPointF previous;
            bool connected = false;
            for (std::size_t i = 0; i < values.size(); ++i) {
                if (values[i] <= 0) {
                    connected = false;
                    continue;
                }
                const QPointF point(plot.left() + step * i,
                                    plot.bottom() - plot.height() * values[i] / peak);
                if (connected) {
                    painter.drawLine(previous, point);
                } else {
                    painter.drawPoint(point);
                }
                previous = point;
                connected = true;
            }
        }

    private:
        QString unit;
        std::vector<double> values;
    };

public:
    explicit RLMonitor(QWidget* parent) : QDialog(parent) {
        setWindowTitle(tr("RL-Monitor"));
        auto* layout = new QVBoxLayout(this);
        layout->addWidget(new QLabel(tr("Game-rendered intervals (not display latency)"), this));
        selector->addItems({tr("Frame time (ms)"), tr("Frame rate (FPS)"), tr("VRAM used (MiB)")});
        limit->setWordWrap(true);
        layout->addWidget(limit);
        layout->addWidget(selector);
        layout->addWidget(chart, 1);
        layout->addWidget(stats);
        latency->setToolTip(
            tr("Frame hold: from the game finishing a frame to it being handed to the graphics "
               "driver.\nController: how often it reports. Move a stick to measure it.\nLag "
               "inside the game, the driver and the display is not included."));
        layout->addWidget(latency);
        layout->addWidget(record);
        path->setTextFormat(Qt::PlainText);
        path->setTextInteractionFlags(Qt::TextSelectableByMouse);
        path->setWordWrap(true);
        layout->addWidget(path);
        record->setAutoDefault(false);
        record->setEnabled(false);
        connect(selector, &QComboBox::currentIndexChanged, this,
                [this] { chart->SetSeries(history, selector->currentIndex()); });
        connect(&timer, &QTimer::timeout, this, &RLMonitor::Collect);
        connect(record, &QPushButton::clicked, this, [this] {
            if (csv.isOpen()) {
                Collect();
                FinishCsv();
            } else {
                StartCsv();
            }
        });
        Refresh();
    }

    ~RLMonitor() override {
        Stop();
    }

    void Start() {
        if (!isVisible() || timer.isActive()) {
            return;
        }
        dropped = 0;
        RL::Enable(true);
        RL::Latency::meter.Enable(true);
        record->setEnabled(true);
        timer.start(250);
        Refresh();
    }

    void Stop() {
        if (!timer.isActive()) {
            return;
        }
        timer.stop();
        RL::Latency::meter.Enable(false);
        Consume(RL::Drain(true));
        FinishCsv();
        record->setEnabled(false);
        history.clear();
        hitches = 0;
        Refresh();
    }

protected:
    void done(int result) override {
        Stop();
        QDialog::done(result);
    }

private:
    static double MiB(std::uint64_t bytes) {
        return static_cast<double>(bytes) / (1024 * 1024);
    }

    static QString Number(double value) {
        return value > 0 ? QString::number(value, 'f', 2) : tr("N/A");
    }

    void Refresh() {
        chart->SetSeries(history, selector->currentIndex());
        const auto latest = history.empty() ? RL::Frame{} : history.back();
        const auto summary = history.empty() ? RL::Summary{} : RL::Summarize(history);
        stats->setText(tr("Frame: %1 ms   |   VRAM: %2 MiB used / %3 MiB soft limit\n"
                          "Rolling FPS (%4/10000): %5   |   1% low: %6   |   0.1% low: %7\n"
                          "Dropped: %8")
                           .arg(Number(latest.interval_ms))
                           .arg(Number(MiB(latest.usage_bytes)))
                           .arg(Number(MiB(latest.soft_bytes)))
                           .arg(history.size())
                           .arg(Number(summary.fps))
                           .arg(Number(history.size() >= 100 ? summary.low1 : 0))
                           .arg(Number(history.size() >= 1000 ? summary.low01 : 0))
                           .arg(dropped));
        RefreshLimit();
        RefreshLatency();
    }

    static QString LimitName(RL::XRay::Limit limit) {
        switch (limit) {
        case RL::XRay::Limit::GameCpu:
            return tr("the game's CPU work");
        case RL::XRay::Limit::RenderThread:
            return tr("Rekka's graphics thread (CPU)");
        case RL::XRay::Limit::Worker:
            return tr("Rekka's Vulkan worker (CPU)");
        case RL::XRay::Limit::GraphicsCard:
            return tr("the graphics card");
        case RL::XRay::Limit::Shaders:
            return tr("new shaders being built");
        case RL::XRay::Limit::None:
            return tr("nothing is maxed out (frame rate cap or waiting between parts)");
        case RL::XRay::Limit::Unknown:
            break;
        }
        return tr("no data yet");
    }

    /// Remembers the newest frame that took much longer than the ones before it.
    void FindHitches(std::size_t first_new) {
        constexpr std::size_t USUAL = 60;
        for (std::size_t i = (std::max)(first_new, USUAL); i < history.size(); ++i) {
            const auto usual = std::span<const RL::Frame>{history}.subspan(i - USUAL, USUAL);
            std::array<double, USUAL> times;
            std::transform(usual.begin(), usual.end(), times.begin(),
                           [](const RL::Frame& frame) { return frame.interval_ms; });
            std::nth_element(times.begin(), times.begin() + USUAL / 2, times.end());
            const auto& frame = history[i];
            if (frame.interval_ms < times[USUAL / 2] * 1.5 + 8.0) {
                continue;
            }
            ++hitches;
            hitch_ms = frame.interval_ms;
            hitch_at_ms = frame.elapsed_ms;
            hitch_cause = RL::XRay::HitchCause(frame, usual);
        }
    }

    QString HitchText() const {
        if (hitches == 0) {
            return tr("Last hitch: none yet");
        }
        return tr("Last hitch: %1 ms, %2 s ago, cause: %3 (%4 so far)")
            .arg(QString::number(hitch_ms, 'f', 0),
                 QString::number((history.back().elapsed_ms - hitch_at_ms) / 1000.0, 'f', 0),
                 hitch_cause == RL::XRay::Limit::None ? tr("not clear")
                                                      : LimitName(hitch_cause),
                 QString::number(hitches));
    }

    void RefreshLimit() {
        // About one second, so the verdict is steady but still follows the game.
        std::size_t count = 0;
        for (double ms = 0; count < history.size() && ms < 1000.0; ++count) {
            ms += history[history.size() - 1 - count].interval_ms;
        }
        const auto load = RL::XRay::Analyze(std::span<const RL::Frame>{history}.last(count));
        const auto verdict = LimitName(load.limit);
        const auto percent = [](double value, bool known) {
            return known ? QString::number(value, 'f', 0) + QLatin1Char('%') : tr("N/A");
        };
        const bool any = load.limit != RL::XRay::Limit::Unknown;
        limit->setText(tr("Limited by: %1\n"
                          "Busy: game CPU core %2   |   graphics thread %3   |   "
                          "Vulkan worker %4   |   graphics card %5\n"
                          "New shaders in the last second: %6 (%7 ms on the graphics thread, "
                          "%8 draws skipped, Vulkan worker waited %9 ms)\n%10")
                           .arg(verdict)
                           .arg(percent(load.cpu, any && load.cpu_known))
                           .arg(percent(load.render, any))
                           .arg(percent(load.worker, any && load.worker_known))
                           .arg(percent(load.gpu, any && load.gpu_known))
                           .arg(load.pipelines)
                           .arg(QString::number(load.shader_ms, 'f', 1))
                           .arg(load.skipped_draws)
                           .arg(QString::number(load.build_ms, 'f', 1))
                           .arg(history.empty() ? QString{} : HitchText()));
    }

    void RefreshLatency() {
        const auto lag = RL::Latency::meter.Summarize();
        const auto rate = lag.reports >= 20 && lag.report_ms > 0
                              ? tr("%1 Hz (every %2 ms)")
                                    .arg(1000.0 / lag.report_ms, 0, 'f', 0)
                                    .arg(Number(lag.report_ms))
                              : tr("move a stick");
        const auto drawn =
            lag.drawn_mean_ms > 0 ? tr("%1 ms").arg(Number(lag.drawn_mean_ms)) : tr("N/A");
        const double wait_ms = RL::refresh_lock.WaitMs();
        const auto wait =
            wait_ms <= 0 ? tr("N/A")
            : RL::refresh_lock.IsLocked()
                ? tr("%1 ms (lined up)").arg(Number(wait_ms))
                : tr("%1 ms").arg(Number(wait_ms));
        latency->setText(tr("Ultra low latency: %1\n"
                            "Frame hold: %2 ms   |   Slowest 1%: %3 ms\n"
                            "Drawn after: %4   |   Then waits for the screen: %5\n"
                            "Controller: %6")
                             .arg(Settings::LowLatencyActive() ? tr("On") : tr("Off"),
                                  Number(lag.hold_mean_ms), Number(lag.hold_worst_ms), drawn, wait,
                                  rate));
    }

    void StartCsv() {
        const QDir dir(QString::fromStdString(
            Common::FS::GetEdenPathString(Common::FS::EdenPath::LogDir)));
        csv.setFileName(dir.filePath(QStringLiteral("Rekka-%1.csv").arg(
            QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")))));
        if (!csv.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            ReportError();
            return;
        }
        if (!Write("elapsed_ms,interval_ms,usage_bytes,soft_bytes,dropped_total,"
                   "core0_idle_ms,core1_idle_ms,core2_idle_ms,core3_idle_ms,"
                   "render_idle_ms,render_blocked_ms,render_shader_ms,worker_idle_ms,"
                   "worker_build_ms,gpu_busy_ms,new_pipelines,skipped_draws\n")) {
            return;
        }
        // Reset the producer's clock and queue; never log a partial first interval.
        RL::Enable(true);
        history.clear();
        hitches = 0;
        dropped = 0;
        Refresh();
        path->setText(tr("Recording: %1").arg(csv.fileName()));
        record->setText(tr("Stop CSV"));
    }

    void ReportError() {
        path->setText(tr("CSV error: %1\n%2").arg(csv.errorString(), csv.fileName()));
        csv.close();
        record->setText(tr("Start CSV"));
    }

    bool Write(const QByteArray& data) {
        if (csv.write(data) != data.size() || !csv.flush()) {
            ReportError();
            return false;
        }
        return true;
    }

    void FinishCsv() {
        if (csv.isOpen()) {
            csv.close();
            path->setText(tr("Saved: %1").arg(csv.fileName()));
            record->setText(tr("Start CSV"));
        }
    }

    void Collect() {
        Consume(RL::Drain());
        RefreshLatency();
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
                        QByteArray::number(frame.soft_bytes) + ',' +
                        QByteArray::number(dropped);
                // Leave unknown values empty, because zero would look like a measurement.
                const auto add = [&rows](double value, bool known) {
                    rows += ',';
                    if (known) {
                        rows += QByteArray::number(value, 'f', 4);
                    }
                };
                const auto& xray = frame.xray;
                for (std::size_t i = 0; i < xray.parts_ms.size(); ++i) {
                    add(xray.parts_ms[i],
                        i < RL::XRay::NUM_CORES                                  ? xray.cpu_known
                        : i >= static_cast<std::size_t>(RL::XRay::Part::WorkerIdle) ? xray.worker_known
                                                                                 : true);
                }
                add(xray.gpu_busy_ms, xray.gpu_known);
                rows += ',' +
                        QByteArray::number(frame.xray.pipelines) + ',' +
                        QByteArray::number(frame.xray.skipped_draws) + '\n';
            }
            Write(rows);
        }
        const auto first_new = history.size();
        history.insert(history.end(), batch.frames.begin(), batch.frames.end());
        FindHitches(first_new);
        if (history.size() > 10000) {
            history.erase(history.begin(), history.end() - 10000);
        }
        Refresh();
    }

    QLabel* limit = new QLabel(this);
    QComboBox* selector = new QComboBox(this);
    Chart* chart = new Chart(this);
    QLabel* stats = new QLabel(this);
    QLabel* latency = new QLabel(this);
    QPushButton* record = new QPushButton(tr("Start CSV"), this);
    QLabel* path = new QLabel(this);
    QTimer timer;
    QFile csv;
    std::vector<RL::Frame> history;
    std::uint64_t dropped{}, hitches{};
    double hitch_ms{}, hitch_at_ms{};
    RL::XRay::Limit hitch_cause{};
};
