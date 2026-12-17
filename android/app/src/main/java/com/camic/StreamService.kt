package com.camic

import android.annotation.SuppressLint
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Intent
import android.content.pm.ServiceInfo
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CaptureRequest
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.media.MediaRecorder
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.util.Range
import java.io.IOException
import java.net.ServerSocket
import java.net.Socket
import kotlin.concurrent.thread

/** Serves one PC at a time on PORT and streams whichever of mic / camera is switched on. */
class StreamService : Service() {
    companion object {
        const val PORT = 5555
        @Volatile var mic = false
        @Volatile var cam = false
    }

    private var server: ServerSocket? = null
    @Volatile private var client: Socket? = null
    private var audio: Thread? = null
    private val camThread = HandlerThread("camera").apply { start() }
    private val camHandler = Handler(camThread.looper)
    @Volatile private var camOn = false
    private var camera: CameraDevice? = null
    @Volatile private var encoder: MediaCodec? = null
    @Volatile private var config: ByteArray? = null
    private lateinit var wifiLock: WifiManager.WifiLock

    override fun onBind(intent: Intent?) = null

    override fun onCreate() {
        super.onCreate()
        // Wi-Fi power saving adds 100+ ms spikes; this keeps the radio awake while streaming.
        val mode = if (Build.VERSION.SDK_INT >= 29) WifiManager.WIFI_MODE_FULL_LOW_LATENCY else @Suppress("DEPRECATION") WifiManager.WIFI_MODE_FULL_HIGH_PERF
        wifiLock = getSystemService(WifiManager::class.java).createWifiLock(mode, "camic").apply { acquire() }
        getSystemService(NotificationManager::class.java)
            .createNotificationChannel(NotificationChannel("camic", "Streaming", NotificationManager.IMPORTANCE_LOW))
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        mic = intent?.getBooleanExtra("mic", false) ?: false
        cam = intent?.getBooleanExtra("cam", false) ?: false
        if (!mic && !cam) {
            stopSelf()
            return START_NOT_STICKY
        }
        val n = Notification.Builder(this, "camic").setContentTitle("Camic is streaming")
            .setSmallIcon(android.R.drawable.presence_video_online).build()
        if (Build.VERSION.SDK_INT >= 30) {
            startForeground(1, n, (if (mic) ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE else 0) or
                (if (cam) ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA else 0))
        } else startForeground(1, n)
        if (server == null) server = ServerSocket(PORT).also { s -> thread { serve(s) } }
        if (mic) startMic() else stopMic()
        if (cam) startCam() else stopCam()
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        mic = false
        cam = false
        stopMic()
        stopCam()
        camThread.quitSafely()
        server?.close()
        client?.close()
        wifiLock.release()
        super.onDestroy()
    }

    private fun serve(s: ServerSocket) {
        while (true) {
            val c = try { s.accept() } catch (e: IOException) { return }
            c.tcpNoDelay = true
            client?.close()  // newest PC wins
            client = c
            // New viewer needs a keyframe now; posted so it cannot race closeCamera().
            camHandler.post { encoder?.setParameters(Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0) }) }
        }
    }

    @Synchronized private fun send(type: Int, data: ByteArray, len: Int = data.size) {
        val c = client ?: return
        try {
            c.getOutputStream().write(Frame.encode(type, data, len))
        } catch (e: IOException) {
            c.close()
            if (client === c) client = null
        }
    }

    @SuppressLint("MissingPermission")  // MainActivity only enables the switch once RECORD_AUDIO is granted
    private fun startMic() {
        if (audio != null) return
        audio = thread {
            val fmt = AudioFormat.ENCODING_PCM_16BIT
            val rec = AudioRecord(MediaRecorder.AudioSource.MIC, 48000, AudioFormat.CHANNEL_IN_MONO, fmt,
                maxOf(AudioRecord.getMinBufferSize(48000, AudioFormat.CHANNEL_IN_MONO, fmt), 960 * 4))
            if (rec.state != AudioRecord.STATE_INITIALIZED) return@thread rec.release()
            val buf = ByteArray(960)  // 10 ms of 48 kHz mono PCM16
            rec.startRecording()
            try {
                while (!Thread.interrupted()) {
                    val n = rec.read(buf, 0, buf.size)
                    if (n > 0) send(Frame.AUDIO, buf, n)
                }
            } finally {
                rec.stop()
                rec.release()
            }
        }
    }

    private fun stopMic() {
        audio?.interrupt()
        audio = null
    }

    private fun startCam() {
        if (camOn) return
        camOn = true
        camHandler.post { openCamera() }
    }

    private fun stopCam() {
        if (!camOn) return
        camOn = false
        camHandler.post { closeCamera() }
    }

    // Runs on camThread, like every camera and encoder callback below.
    @SuppressLint("MissingPermission")  // MainActivity only enables the switch once CAMERA is granted
    private fun openCamera() {
        val cm = getSystemService(CameraManager::class.java)
        val id = cm.cameraIdList.firstOrNull {
            cm.getCameraCharacteristics(it).get(CameraCharacteristics.LENS_FACING) == CameraCharacteristics.LENS_FACING_BACK
        } ?: cm.cameraIdList.firstOrNull() ?: return
        val chars = cm.getCameraCharacteristics(id)
        val sizes = chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)!!.getOutputSizes(MediaCodec::class.java)
        val fps30 = Range(30, 30).takeIf { it in chars.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES).orEmpty() }
        // The PC side expects 1920x1080 and scales anything else to it.
        val size = sizes.filter { it.width * 9 == it.height * 16 && it.width <= 1920 }.maxByOrNull { it.width } ?: sizes[0]

        val enc = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
        val cbr = MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR
        val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, size.width, size.height).apply {
            setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
            setInteger(MediaFormat.KEY_BIT_RATE, 8_000_000)
            // configure() throws on encoders without CBR; they keep their default mode.
            if (enc.codecInfo.getCapabilitiesForType(MediaFormat.MIMETYPE_VIDEO_AVC).encoderCapabilities.isBitrateModeSupported(cbr))
                setInteger(MediaFormat.KEY_BITRATE_MODE, cbr)
            setInteger(MediaFormat.KEY_FRAME_RATE, 30)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
            if (Build.VERSION.SDK_INT >= 29) setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0)
            if (Build.VERSION.SDK_INT >= 30) setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
        }
        enc.setCallback(object : MediaCodec.Callback() {
            override fun onInputBufferAvailable(c: MediaCodec, i: Int) {}
            override fun onOutputFormatChanged(c: MediaCodec, f: MediaFormat) {}
            override fun onError(c: MediaCodec, e: MediaCodec.CodecException) {}
            override fun onOutputBufferAvailable(c: MediaCodec, i: Int, info: MediaCodec.BufferInfo) {
                val data = ByteArray(info.size)
                c.getOutputBuffer(i)?.apply { position(info.offset); get(data) }
                c.releaseOutputBuffer(i, false)
                if (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG != 0) {
                    config = data
                    return
                }
                if (info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME != 0) config?.let { send(Frame.CONFIG, it) }
                send(Frame.VIDEO, data)
            }
        }, camHandler)
        enc.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        val surface = enc.createInputSurface()
        enc.start()
        encoder = enc

        cm.openCamera(id, object : CameraDevice.StateCallback() {
            override fun onOpened(d: CameraDevice) {
                if (!camOn || encoder !== enc) return d.close()  // switched off (or on again) while opening
                camera = d
                @Suppress("DEPRECATION")
                d.createCaptureSession(listOf(surface), object : CameraCaptureSession.StateCallback() {
                    override fun onConfigured(s: CameraCaptureSession) {
                        if (camera !== d) return
                        s.setRepeatingRequest(d.createCaptureRequest(CameraDevice.TEMPLATE_RECORD).apply {
                            addTarget(surface)
                            fps30?.let { set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, it) }
                        }.build(), null, camHandler)
                    }
                    override fun onConfigureFailed(s: CameraCaptureSession) {}
                }, camHandler)
            }
            override fun onDisconnected(d: CameraDevice) = d.close()
            override fun onError(d: CameraDevice, error: Int) = d.close()
        }, camHandler)
    }

    private fun closeCamera() {
        camera?.close()
        camera = null
        encoder?.run { stop(); release() }
        encoder = null
        config = null
    }
}
