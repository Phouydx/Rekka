// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>

namespace QtCommon::Mod {

/// Sets name when there is one mod, to what it should be called.
QStringList GetModFolders(const QString& root, const QString& fallbackName, QString& name);

const QString ExtractMod(const QString& path);

} // namespace QtCommon::Mod
