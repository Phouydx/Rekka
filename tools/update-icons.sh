#!/bin/sh -ex

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# Updates main icons for Rekka

which magick || exit
which optipng || exit

VARIATION=${VARIATION:-base}

REKKA_BASE_SVG="dist/icon_variations/${VARIATION}.svg"
REKKA_BG_COLOR="dist/icon_variations/${VARIATION}_bgcolor"
# TODO: REKKA_MONOCHROME_SVG Variation

[ -f "$REKKA_BASE_SVG" ] && [ -f "$REKKA_BG_COLOR" ] || { echo "Error: missing ${VARIATION}.svg/${VARIATION}_bgcolor" >&2; exit; }

# Desktop / Windows / Qt icons

REKKA_DESKTOP_SVG="dist/dev.rekka_emu.rekka.svg"

cp "$REKKA_BASE_SVG" "$REKKA_DESKTOP_SVG"

magick -density 256x256 -background transparent "$REKKA_BASE_SVG" -define icon:auto-resize -colors 256 dist/rekka.ico || exit
magick -density 256x256 -background transparent "$REKKA_BASE_SVG" -resize 256x256 dist/rekka.bmp || exit

magick -size 256x256 -background transparent "$REKKA_BASE_SVG" -resize 256x256 dist/qt_themes/default/icons/256x256/rekka.png || exit

optipng -o7 dist/qt_themes/default/icons/256x256/rekka.png

# Android adaptive icon (API 26+)

REKKA_ANDROID_RES="src/android/app/src/main/res"
REKKA_ANDROID_FG="$REKKA_ANDROID_RES/drawable/ic_launcher_foreground.png"
REKKA_ANDROID_BG_COLOR=$(cat $REKKA_BG_COLOR)

# Update Icon Background Color
echo "<?xml version='1.0' encoding='utf-8'?><resources><color name='ic_launcher_background'>${REKKA_ANDROID_BG_COLOR}</color></resources>" > "$REKKA_ANDROID_RES/values/colors.xml"

magick -size 1080x1080 -background transparent "$REKKA_BASE_SVG" -gravity center -resize 660x660 -extent 1080x1080 "$REKKA_ANDROID_FG" || exit
magick -background transparent "$REKKA_BASE_SVG" -gravity center -resize 512x512 "$REKKA_ANDROID_RES/drawable/ic_rekka.png" || exit
magick -size 512x512 -background transparent "$REKKA_BASE_SVG" -gravity center -resize 338x338 -extent 512x512 "$REKKA_ANDROID_RES/drawable/ic_rekka_splash.png" || exit

optipng -o7 "$REKKA_ANDROID_FG"
optipng -o7 "$REKKA_ANDROID_RES/drawable/ic_rekka.png"
optipng -o7 "$REKKA_ANDROID_RES/drawable/ic_rekka_splash.png"

# Android legacy launcher icon (API <= 24)

BASE_LEGACY="$REKKA_ANDROID_RES/mipmap-xxxhdpi/ic_launcher.png"

magick -size 512x512 xc:${REKKA_ANDROID_BG_COLOR} "$REKKA_ANDROID_FG" -gravity center -resize 384x384 -composite "$BASE_LEGACY" || exit

magick "$BASE_LEGACY" -resize 192x192 "$REKKA_ANDROID_RES/mipmap-xxhdpi/ic_launcher.png"
magick "$BASE_LEGACY" -resize 144x144 "$REKKA_ANDROID_RES/mipmap-xhdpi/ic_launcher.png"
magick "$BASE_LEGACY" -resize 96x96 "$REKKA_ANDROID_RES/mipmap-hdpi/ic_launcher.png"
magick "$BASE_LEGACY" -resize 72x72 "$REKKA_ANDROID_RES/mipmap-mdpi/ic_launcher.png"

optipng -o7 "$REKKA_ANDROID_RES"/mipmap-*/ic_launcher.png

# macOS
# TODO: Update Assets.car too

TMP_PNG="dist/rekka-tmp.png"

magick -size 1024x1024 -background none "$REKKA_BASE_SVG" "$TMP_PNG" || exit

png2icns dist/rekka.icns "$TMP_PNG" || echo 'non fatal'

rm "$TMP_PNG"
