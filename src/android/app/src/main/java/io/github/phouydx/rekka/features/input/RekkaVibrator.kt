// SPDX-FileCopyrightText: 2024 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

package io.github.phouydx.rekka.features.input

import android.content.Context
import android.os.Build
import android.os.CombinedVibration
import android.os.VibrationEffect
import android.os.Vibrator
import android.os.VibratorManager
import android.view.InputDevice
import androidx.annotation.Keep
import androidx.annotation.RequiresApi
import io.github.phouydx.rekka.RekkaApplication

@Keep
@Suppress("DEPRECATION")
interface RekkaVibrator {
    fun supportsVibration(): Boolean

    fun vibrate(intensity: Float)

    companion object {
        fun getControllerVibrator(device: InputDevice): RekkaVibrator =
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                RekkaVibratorManager(device.vibratorManager)
            } else {
                RekkaVibratorManagerCompat(device.vibrator)
            }

        fun getSystemVibrator(): RekkaVibrator =
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                val vibratorManager = RekkaApplication.appContext
                    .getSystemService(Context.VIBRATOR_MANAGER_SERVICE) as VibratorManager
                RekkaVibratorManager(vibratorManager)
            } else {
                val vibrator = RekkaApplication.appContext
                    .getSystemService(Context.VIBRATOR_SERVICE) as Vibrator
                RekkaVibratorManagerCompat(vibrator)
            }

        fun getVibrationEffect(intensity: Float): VibrationEffect? {
            if (intensity > 0f) {
                return VibrationEffect.createOneShot(
                    50,
                    (255.0 * intensity).toInt().coerceIn(1, 255)
                )
            }
            return null
        }
    }
}

@RequiresApi(Build.VERSION_CODES.S)
class RekkaVibratorManager(private val vibratorManager: VibratorManager) : RekkaVibrator {
    override fun supportsVibration(): Boolean {
        return vibratorManager.vibratorIds.isNotEmpty()
    }

    override fun vibrate(intensity: Float) {
        val vibration = RekkaVibrator.getVibrationEffect(intensity) ?: return
        vibratorManager.vibrate(CombinedVibration.createParallel(vibration))
    }
}

class RekkaVibratorManagerCompat(private val vibrator: Vibrator) : RekkaVibrator {
    override fun supportsVibration(): Boolean {
        return vibrator.hasVibrator()
    }

    override fun vibrate(intensity: Float) {
        val vibration = RekkaVibrator.getVibrationEffect(intensity) ?: return
        vibrator.vibrate(vibration)
    }
}
