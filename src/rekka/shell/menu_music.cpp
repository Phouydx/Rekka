// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>

#include <QGuiApplication>
#include <QResource>
#include <SDL3/SDL.h>

#include "common/logging.h"
#include "common/settings.h"
#include "qt_common/config/uisettings.h"
#include "rekka/shell/menu_music.h"

namespace RekkaUI {

namespace {
constexpr int kPollIntervalMs = 200;

/// The output device that is chosen in the audio settings, or the default one of the system.
SDL_AudioDeviceID FindDevice(const std::string& name) {
    SDL_AudioDeviceID found = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    int count = 0;
    SDL_AudioDeviceID* const devices = SDL_GetAudioPlaybackDevices(&count);
    for (int i = 0; devices != nullptr && i < count; ++i) {
        const char* const current = SDL_GetAudioDeviceName(devices[i]);
        if (current != nullptr && name == current) {
            found = devices[i];
            break;
        }
    }
    SDL_free(devices);
    return found;
}
} // namespace

MenuTune::MenuTune(QObject* parent) : QObject(parent) {
    // Volume and the switches live elsewhere, so poll them instead of hooking every setter.
    poll.setInterval(kPollIntervalMs);
    connect(&poll, &QTimer::timeout, this, &MenuTune::Tick);
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this] {
        open_failed = false;
        Tick();
    });
    poll.start();
}

MenuTune::~MenuTune() {
    Stop();
}

void MenuTune::SetGameActive(bool active) {
    in_game = active;
    if (active) {
        target = 0.0f;
    }
}

void MenuTune::Tick() {
    const bool want = UISettings::values.menu_music.GetValue() && !in_game &&
                      !Settings::values.audio_muted &&
                      QGuiApplication::applicationState() == Qt::ApplicationActive;
    target = want ? (std::min)(static_cast<float>(Settings::values.volume.GetValue()) / 100.0f, 1.0f)
                  : 0.0f;
    if (!in_game && device_name != Settings::values.audio_output_device_id.GetValue()) {
        // Another device was chosen: go there.
        Stop();
        open_failed = false;
    }
    if (target > 0.0f) {
        if (dev == nullptr && !open_failed) {
            open_failed = !Start();
        }
        if (dev != nullptr && !running) {
            quiet = false;
            running = SDL_ResumeAudioStreamDevice(dev);
        }
    } else if (dev != nullptr && quiet) {
        // The game gets the device for itself.
        if (in_game) {
            Stop();
        } else if (running) {
            SDL_PauseAudioStreamDevice(dev);
            running = false;
        }
    }
}

bool MenuTune::Start() {
    device_name = Settings::values.audio_output_device_id.GetValue();
    if (player == nullptr) {
        const QResource res(QStringLiteral(":/sounds/redline-menu.wav"));
        const auto pcm = LocatePcm({res.data(), static_cast<std::size_t>(res.size())});
        if (!pcm) {
            LOG_ERROR(Frontend, "Menu music: cannot read the tune");
            return false;
        }
        player = std::make_unique<LoopPlayer>(*pcm);
    }
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        LOG_WARNING(Frontend, "Menu music: no audio device ({})", SDL_GetError());
        return false;
    }
    const SDL_AudioSpec spec{.format = SDL_AUDIO_S16, .channels = 2, .freq = kSampleRate};
    dev = SDL_OpenAudioDeviceStream(FindDevice(device_name), &spec, &WriteAudio, this);
    if (dev == nullptr) {
        LOG_WARNING(Frontend, "Menu music: no audio device ({})", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return false;
    }
    return true;
}

void MenuTune::Stop() {
    if (dev == nullptr) {
        return;
    }
    SDL_DestroyAudioStream(dev); // Waits for WriteAudio() and closes the device too
    dev = nullptr;
    running = false;
    quiet = true;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void MenuTune::WriteAudio(void* self, SDL_AudioStream* stream, int needed, int) {
    auto* const tune = static_cast<MenuTune*>(self);
    std::array<s16, 1024> chunk;
    while (needed > 0) {
        const float level = tune->target;
        tune->player->MixInto(chunk, level);
        tune->quiet = level <= 0.0f && tune->player->Silent();
        SDL_PutAudioStreamData(stream, chunk.data(), static_cast<int>(sizeof(chunk)));
        needed -= static_cast<int>(sizeof(chunk));
    }
}

} // namespace RekkaUI
