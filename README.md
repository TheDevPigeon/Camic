# Camic

Use your Android phone as a microphone and/or webcam on a Windows 11 PC, over the same Wi-Fi or a USB cable.

- **Mic**: the phone's audio plays into the free VB-CABLE driver. Pick **CABLE Output** as the microphone in Discord, Zoom, OBS and similar apps.
- **Camera**: the phone's video appears as a webcam named **Camic Camera** (Windows 11 virtual camera).

The phone runs the server on port 5555. The PC app connects to it. Audio is raw 48 kHz PCM and video is hardware H.264, 1080p30 at 8 Mbps, sent over a single TCP connection.

## One-time setup (PC)

1. Install VB-CABLE: https://vb-audio.com/Cable/ (reboot after installing).
2. Build the Windows part. You need Visual Studio 2022 with "Desktop development with C++", which includes CMake and the Windows 11 SDK:
   ```bat
   cd windows
   cmake -B build -A x64
   cmake --build build --config Release
   ctest --test-dir build -C Release
   ```
3. Copy `build\Release\camic.exe` and `build\Release\camic_vcam.dll` to `C:\Program Files\Camic\`.
   The camera DLL is loaded by the Windows Frame Server service, which cannot read files inside your user folder.
4. Register the camera DLL from an **administrator** command prompt:
   ```bat
   regsvr32 "C:\Program Files\Camic\camic_vcam.dll"
   ```

## Phone

Build and install from Android Studio (open the `android` folder), or from a terminal:
```bash
cd android && ./gradlew installDebug
```
Open Camic, allow the mic and camera permissions, then turn on **Mic**, **Camera** or both. The screen shows the address to type on the PC.
Hold the phone in landscape so the picture comes out upright.

## Connect

- **Wi-Fi**: run `camic.exe`, type the phone's IP shown in the app (e.g. `192.168.1.23`), click **Connect**.
- **USB** (lowest latency): enable USB debugging on the phone, then run
  ```bash
  adb forward tcp:5555 tcp:5555
  ```
  and connect `camic.exe` to `127.0.0.1`.

Keep `camic.exe` open while you use the camera. "Camic Camera" disappears when it closes.

## Check it works

- Windows **Camera** app → switch camera → **Camic Camera** shows the phone's video.
- **Sound Recorder** with **CABLE Output** as the input records the phone's mic.
- Latency check: clap in front of the phone and compare with the PC. Expect under about 100 ms for audio and 150 ms for video on 5 GHz Wi-Fi.

## Uninstall

```bat
regsvr32 /u "C:\Program Files\Camic\camic_vcam.dll"
```
