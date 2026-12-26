# CineHDMI

Standalone **Meta Quest 3 / 3S** Mixed Reality cinema app that displays a live **PlayStation / HDMI feed** (via a USB 3.0 UVC/UAC capture card) on a frameless **2 cm optical glass screen**, featuring:

- **Zero-Extra-Copy 1080p60 HDMI Video + 48 kHz Audio:** Custom native Android UVC/UAC bridge (`cinehdmi-uvc-bridge.aar`, built on [`facebookexperimental/usb-video`](https://github.com/facebookexperimental/usb-video)) using Vulkan triple-buffered staging and low-latency AAudio playback.
- **Frameless 2.0 cm Optical Glass Display:** Procedurally generated flat and curved 16:9 glass slabs with rounded corners (`1.8%` radius), polished micro-bevels, Fresnel rim reflections, and Catmull-Rom bicubic + luminance-aware CAS sharpening.
- **Fluid Glass 2.0 cm UI Panel:** Matches the screen's crystal-clear 2 cm optical glass profile with subtle prismatic edges, translucent lavender/mint liquid-glass pills, and 4 clean tabs (`Screen`, `Occlusion`, `Ambilight`, `Display`).
- **6 Hand-Tracked Control Bubbles:** Tiny Fluid Glass droplets anchored beneath the screen so you can resize, rotate, push/pull depth, move (auto-facing you), snap to any wall, or open the menu with **just your hands** (no controllers required).
- **Toggleable Real-World Occlusion:** Runtime `Off` / `Hard` / `Soft` Environment Depth occlusion so hands, controllers, and people naturally appear in front of the screen — plus `Remove Hands`, `_EnvironmentDepthBias`, and MRUK wall-masking to prevent z-fighting.
- **Philips Ambilight-Style Room Relighting (10 Zones):** Throttled 25 Hz `AsyncGPUReadback` 10-zone edge color sampler (`TL1`, `TL2`, `TR1`, `TR2`, `L`, `R`, `BL1`, `BL2`, `BR1`, `BR2`) driving a custom pure-additive optical shader across your scanned walls, ceiling, and floor — with optional **Per-Side throw distance** sliders (`Left`, `Right`, `Top`, `Bottom`, `0.0–8.0 m`) and furniture bounding boxes excluded so nothing obstructs your room.
- **Locked 90 FPS Performance:** Unity 6 OpenXR SRP Foveation keeps the screen center ultra-sharp (`1.75x Ultra`, `1.55x Crisp`, `1.25x Perf`) while locking `90/90` FPS with zero dropped frames.

## Quick Install (Quest 3 / 3S)

1. Download **`CineHDMI-v1.0.3.apk`** from the [Releases](../../releases) page (directly in Quest Browser or on your PC).
2. Sideload it onto your headset via SideQuest, a sideloaded file manager, or `adb install -r CineHDMI-v1.0.3.apk`.
3. **PlayStation setup:** Go to **Settings → System → HDMI** and turn **Enable HDCP** **Off**.
4. Connect your **USB 3.0 UVC/UAC HDMI capture card** to the Quest 3 USB-C port.
5. On first launch, allow:
   - **Connected cameras** (`horizonos.permission.USB_CAMERA`)
   - **Spatial / Scene data** (for wall snapping, occlusion, and Ambilight)
   - The **USB device access** prompt for your capture card
   - *(Tip: If you ever miss the camera prompt, toggle it in Quest **Settings → Privacy & Safety → App permissions → Connected cameras**.)*

## Hand Bubbles & Controls

Point your hand at the 6 small Liquid Glass bubbles beneath the screen — each smoothly expands and displays a glass tooltip:

| Bubble | Gesture | Action |
| :--- | :--- | :--- |
| **Resize** | Pinch + move hand **Up / Down** | Make screen larger or smaller (`0.8 m – 5.0 m`) |
| **Rotate** | Pinch + slide hand **Left / Right** | Change viewing angle (yaw) |
| **Depth** | Pinch + move hand **Left / Right** | Bring screen closer or further (`0.65 m – 7.5 m`) |
| **Move** | Pinch + move hand **freely** | Reposition screen in 3D space (automatically faces you) |
| **Snap to Wall** | Pinch to arm, then aim at a wall & **Pinch** | Snap flush to any scanned wall |
| **Menu** | Pinch | Open / close the Fluid Glass Settings panel |

**Hand & Controller Shortcuts**
- **Left Middle-Finger Pinch (brief hold `0.22–0.85 s`, release)**: Open / close Controls Menu *(hand tracking)*
- **Middle-Finger Long Hold (`0.85 s` left / `0.55 s` right)**: Activate / deactivate Hand Pointer *(hand tracking)*
- **`B`** *(right controller)* or **`Y`** *(left controller)*: Toggle Controls Menu
- **`A`**: Confirm wall snap *(only while aiming at a wall)*
- **`B`**: Cancel wall snap *(only while aiming at a wall)*
- **Index Trigger / Hand Pinch**: Interact with the menu, bubbles, and confirm wall snap

## Repository Layout

```text
.
├── CineHDMI/                  # Unity 6 (URP + Vulkan + OpenXR) project
│   └── Assets/
│       ├── Editor/            # Automated scene & APK builder (CineHdmiSceneBuilder.cs)
│       ├── Fonts/             # Inter & Roboto fonts
│       ├── Plugins/Android/   # Precompiled cinehdmi-uvc-bridge.aar + AndroidManifest.xml
│       ├── Scripts/           # Modular C# systems (Ambilight, Core, Occlusion, Screen, UI, Video)
│       └── Shaders/           # Custom URP optical glass, occlusion, sharpening & Ambilight shaders
└── native/
    ├── usb-video/             # Git submodule: facebookexperimental/usb-video (Apache 2.0)
    └── uvc-bridge/            # Android library (.aar) wrapper, Vulkan zero-copy & AAudio bridge
```

## Build from Source

### Prerequisites
- Unity Hub + **Unity 6 LTS (`6000.0.*`)** with Android Build Support (SDK, NDK r27+, OpenJDK)
- **Eclipse Temurin JDK 17** & **CMake 3.22.1+** *(only needed if rebuilding `cinehdmi-uvc-bridge.aar`)*
- Meta Quest 3 / 3S (Developer Mode enabled)

### 1. Clone (with `usb-video` submodule)
```bash
git clone --recursive https://github.com/imansaraei/CineHDMI.git
cd CineHDMI
```

### 2. Optional: Rebuild the Native UVC/UAC Bridge (`.aar`)
*(The precompiled `CineHDMI/Assets/Plugins/Android/cinehdmi-uvc-bridge.aar` is already included.)*
```bash
cd native/uvc-bridge
./gradlew :uvcbridge:assembleRelease
cp uvcbridge/build/outputs/aar/uvcbridge-release.aar ../../CineHDMI/Assets/Plugins/Android/cinehdmi-uvc-bridge.aar
```

### 3. Open & Build in Unity 6
1. Open the **`CineHDMI/`** folder in Unity Hub (`6000.0.85f2` recommended).
2. In the top menu bar, click **`CineHDMI → Build Quest 3 APK`** (runs automated OpenXR, URP, permission, material, and scene setup, then outputs `CineHDMI/Builds/CineHDMI-v1.0.3.apk`).

## License & Attribution

Licensed under the [Apache License 2.0](LICENSE).
Native USB UVC/UAC capture builds on Meta's open-source [`facebookexperimental/usb-video`](https://github.com/facebookexperimental/usb-video) (Apache 2.0).
