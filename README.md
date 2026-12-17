# Camic

Use your Android phone as a microphone and/or webcam on a Windows 11 PC, over the same Wi-Fi or a USB cable.

- **Mic**: Camic's own virtual microphone driver (`windows/driver`, adapted from Microsoft's Simple Audio Sample). It shows up as **Microphone Array (Camic Phone Microphone)**.
- **Camera**: the phone's video appears as a webcam named **Camic Camera** (Windows 11 virtual camera).

The phone runs the server on port 5555. The PC app connects to it. Audio is raw 48 kHz PCM and video is hardware H.264, 1080p30 at 8 Mbps, sent over a single TCP connection.

## Get the Windows files

GitHub Actions builds everything on each push (repo → **Actions** → latest run → **Artifacts**):
- `camic-windows`: `camic.exe`, `camic_vcam.dll`, `camic_mic_setup.exe`
- `camic-mic-driver`: `SimpleAudioSample.sys`, `.inf`, `.cat` and the test certificate (`.cer`)

To build locally instead: Visual Studio 2022 with "Desktop development with C++" for `windows/` (`cmake -B build -A x64 && cmake --build build --config Release`), plus the WDK for `windows/driver/SimpleAudioSample.sln`.

## One-time setup (PC)

**Camera only:** do steps 5 and 6 and skip the rest. Secure Boot can stay on, and `camic.exe` reports that the mic is off.

The microphone driver is test-signed, not signed by Microsoft. Windows only loads it in **test mode**:
- Secure Boot must be off, and Windows shows a "Test Mode" watermark.
- Games with kernel anti-cheat (Valorant, FACEIT and others) refuse to run in test mode.
- It has not been run on real hardware yet. If Windows crashes with a blue screen after installing it, boot into Safe Mode and uninstall it (see **Uninstall**).

1. If BitLocker is on, suspend it first, or Windows will ask for the recovery key. Then turn off **Secure Boot** in your PC's UEFI/BIOS settings.
2. From an **administrator** command prompt, then restart:
   ```bat
   bcdedit /set testsigning on
   ```
3. Trust the driver's test certificate (administrator prompt, in the driver folder):
   ```bat
   certutil -addstore Root package.cer
   certutil -addstore TrustedPublisher package.cer
   ```
4. Put `camic_mic_setup.exe` in the same folder as `SimpleAudioSample.sys`, `.inf` and `.cat`, and double-click it (it asks for administrator rights).
5. Copy `camic.exe` and `camic_vcam.dll` to `C:\Program Files\Camic\`.
   The camera DLL is loaded by the Windows Frame Server service, which cannot read files inside your user folder.
6. Register the camera DLL from an **administrator** command prompt:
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
- **Sound Recorder** with **Microphone Array (Camic Phone Microphone)** as the input records the phone's mic.
- Latency check: clap in front of the phone and compare with the PC. Expect under about 100 ms for audio and 150 ms for video on 5 GHz Wi-Fi.

## Uninstall

```bat
regsvr32 /u "C:\Program Files\Camic\camic_vcam.dll"
```

Microphone: **Device Manager** → **Sound, video and game controllers** → **Camic Phone Microphone** → **Uninstall device**, tick **Attempt to remove the driver**, then restart. The driver stays loaded until that restart, and the same goes for installing a newer version.
To leave test mode, run `bcdedit /set testsigning off` as administrator, restart, and turn Secure Boot back on.
