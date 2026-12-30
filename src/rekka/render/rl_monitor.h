// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <memory>

#include <QDialog>

class RLMonitor final : public QDialog {
public:
    explicit RLMonitor(QWidget* parent);
    ~RLMonitor() override;

    void Start();
    void Stop();

protected:
    void done(int result) override;

private:
    class Impl;
    std::unique_ptr<Impl> impl;
};
