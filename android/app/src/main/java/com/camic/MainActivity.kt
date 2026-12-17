package com.camic

import android.Manifest.permission.CAMERA
import android.Manifest.permission.RECORD_AUDIO
import android.app.Activity
import android.content.Intent
import android.content.pm.PackageManager.PERMISSION_GRANTED
import android.os.Bundle
import android.widget.LinearLayout
import android.widget.Switch
import android.widget.TextView
import java.net.Inet4Address
import java.net.NetworkInterface

class MainActivity : Activity() {
    private lateinit var mic: Switch
    private lateinit var cam: Switch

    override fun onCreate(state: Bundle?) {
        super.onCreate(state)
        val addresses = NetworkInterface.getNetworkInterfaces().asSequence()
            .flatMap { it.inetAddresses.asSequence() }
            .filter { it is Inet4Address && !it.isLoopbackAddress }
            .joinToString("\n") { "${it.hostAddress}:${StreamService.PORT}" }
        val info = TextView(this).apply {
            textSize = 20f
            text = "Enter this address in Camic on the PC:\n${addresses.ifEmpty { "(no network)" }}\n\n" +
                "USB: run  adb forward tcp:${StreamService.PORT} tcp:${StreamService.PORT}  and use 127.0.0.1"
        }
        mic = Switch(this).apply { text = "Mic"; textSize = 22f; isChecked = StreamService.mic }
        cam = Switch(this).apply { text = "Camera"; textSize = 22f; isChecked = StreamService.cam }
        mic.setOnCheckedChangeListener { _, _ -> update() }
        cam.setOnCheckedChangeListener { _, _ -> update() }
        setContentView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(48, 96, 48, 48)
            // Android 15 draws apps under the status bar; without this the address is hidden behind it.
            setOnApplyWindowInsetsListener { v, i ->
                @Suppress("DEPRECATION")
                v.setPadding(48 + i.systemWindowInsetLeft, 96 + i.systemWindowInsetTop, 48 + i.systemWindowInsetRight, 48)
                i
            }
            addView(info)
            addView(mic)
            addView(cam)
        })
        enableAllowed()
        requestPermissions(arrayOf(RECORD_AUDIO, CAMERA), 0)
    }

    override fun onRequestPermissionsResult(code: Int, perms: Array<String>, results: IntArray) = enableAllowed()

    // A switch can only be turned on once its permission is granted.
    private fun enableAllowed() {
        mic.isEnabled = checkSelfPermission(RECORD_AUDIO) == PERMISSION_GRANTED
        cam.isEnabled = checkSelfPermission(CAMERA) == PERMISSION_GRANTED
    }

    private fun update() {
        val i = Intent(this, StreamService::class.java).putExtra("mic", mic.isChecked).putExtra("cam", cam.isChecked)
        if (mic.isChecked || cam.isChecked) startForegroundService(i) else stopService(i)
    }
}
