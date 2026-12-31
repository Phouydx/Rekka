// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <memory>
#include <string>

#include <QObject>
#include <QTimer>

#include "rekka/shell/music_loop.h"

struct SDL_AudioStream;

namespace RekkaUI {

/// Menu theme player. It goes quiet while a game runs, while another program is in front, and
/// when either Rekka's sound or the music switch is off.
class MenuTune : public QObject {
public:
    explicit MenuTune(QObject* parent);
    ~MenuTune() override;

    /// Starts a fade out straight away; safe to call even while the window is busy.
    void SetGameActive(bool active);

private:
    void Tick();
    bool Start();
    void Stop();
    /// Runs on the audio thread.
    static void WriteAudio(void* self, SDL_AudioStream* stream, int needed, int total);

    QTimer poll;
    std::unique_ptr<LoopPlayer> player;
    SDL_AudioStream* dev = nullptr;
    std::string device_name; ///< output device in the settings when `dev` was opened
    std::atomic<float> target = 0.0f; ///< wanted gain, 0-1
    std::atomic<bool> quiet = true;
    bool in_game = false;
    bool running = false;
    bool open_failed = false; ///< device could not be opened; retried when Rekka is in front again
};

} // namespace RekkaUI
