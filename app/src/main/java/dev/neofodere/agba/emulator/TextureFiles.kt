package dev.neofodere.agba.emulator

import android.Manifest
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.Settings
import androidx.annotation.RequiresApi
import dev.neofodere.agba.core.NativeCore
import java.io.File

/**
 * Lokasi dan pemuat texture di penyimpanan internal:
 *   /sdcard/GBA/textures/<judul game>/dump/     hasil dump (PNG)
 *   /sdcard/GBA/textures/<judul game>/replace/  PNG pengganti (nama file sama dengan hasil dump)
 *   /sdcard/GBA/audio/                          rekaman audio (WAV)
 */
object TextureFiles {
    private val NAME = Regex("^([48])bpp_([0-9a-fA-F]{8})\\.png$")
    private val ILLEGAL = Regex("[\\\\/:*?\"<>|\\p{Cntrl}]")

    @Suppress("DEPRECATION")
    fun root(): File = File(Environment.getExternalStorageDirectory(), "GBA")

    fun gameDir(title: String): File = File(root(), "textures/${safeName(title)}")

    fun audioDir(): File = File(root(), "audio")

    fun safeName(title: String): String = title.replace(ILLEGAL, "_").trim().trim('.').ifEmpty { "game" }

    fun hasAccess(context: Context): Boolean =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            Environment.isExternalStorageManager()
        } else {
            context.checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED
        }

    /** Layar izin "Akses semua file" (Android 11+), dicoba berurutan. */
    @RequiresApi(Build.VERSION_CODES.R)
    fun accessIntents(context: Context): List<Intent> = listOf(
        Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:${context.packageName}")),
        Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION),
    )

    /**
     * Membaca semua PNG di replace/ lalu mengirimnya ke native. Ukuran PNG harus persegi, kelipatan 8
     * (8, 16, 24, ...), maksimal 256. Mengembalikan jumlah PNG yang diterima.
     */
    fun loadReplacements(dir: File, keepGoing: () -> Boolean = { true }): Int {
        val files = File(dir, "replace").listFiles() ?: return 0
        val options = BitmapFactory.Options().apply {
            inScaled = false
            inPremultiplied = false
            inPreferredConfig = Bitmap.Config.ARGB_8888
        }
        var count = 0
        for (file in files) {
            if (!keepGoing()) break
            val match = NAME.matchEntire(file.name) ?: continue
            val depth = match.groupValues[1].toInt()
            val hash = match.groupValues[2].toLong(16).toInt()
            val bitmap = BitmapFactory.decodeFile(file.path, options) ?: continue
            val size = bitmap.width
            if (bitmap.height == size && size % 8 == 0 && size in 8..256) {
                val pixels = IntArray(size * size)
                bitmap.getPixels(pixels, 0, size, 0, 0, size, size)
                if (NativeCore.addTextureReplacement(depth, hash, size, pixels)) count++
            }
            bitmap.recycle()
        }
        return count
    }
}