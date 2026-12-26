using CineHDMI.Core;
using CineHDMI.Screen;
using Unity.Collections;
using UnityEngine;
using UnityEngine.Rendering;

namespace CineHDMI.Ambilight
{
    /// <summary>
    /// Samples screen border colors asynchronously at ~25 Hz using a tiny 16x9 downsampled
    /// RenderTexture blit + AsyncGPUReadback (strictly zero synchronous Texture2D.ReadPixels).
    /// Produces 10 edge zone colors: TL1, TL2, TR1, TR2, L, R, BL1, BL2, BR1, BR2.
    /// </summary>
    public sealed class AmbilightSampler : MonoBehaviour
    {
        public const int ZoneCount = 10;
        private const int SampleWidth = 16;
        private const int SampleHeight = 9;
        private const float SampleInterval = 0.04f; // 25 Hz
        private const float SaturationBoost = 1.28f;

        [SerializeField] private SettingsStore settingsStore;
        [SerializeField] private ScreenPlacement screenPlacement;

        private RenderTexture _downsampleRt;
        private readonly Color[] _targetColors = new Color[ZoneCount];
        private bool _readbackPending;
        private bool _alive = true;
        private bool _loggedFirstSample;
        private float _nextSampleTime;
        private int _samplesThisWindow;
        private float _fpsWindowStart;

        public bool HasSample { get; private set; }
        public float SampleHz { get; private set; }

        public Color GetTargetColor(int zoneIndex)
        {
            if (zoneIndex < 0 || zoneIndex >= ZoneCount) return Color.black;
            return _targetColors[zoneIndex];
        }

        private void Awake()
        {
            if (settingsStore == null) settingsStore = FindFirstObjectByType<SettingsStore>();
            if (screenPlacement == null) screenPlacement = FindFirstObjectByType<ScreenPlacement>();

            _downsampleRt = new RenderTexture(SampleWidth, SampleHeight, 0, RenderTextureFormat.ARGB32, RenderTextureReadWrite.sRGB)
            {
                name = "AmbilightDownsample_16x9",
                filterMode = FilterMode.Bilinear,
                wrapMode = TextureWrapMode.Clamp,
                useMipMap = false,
                autoGenerateMips = false
            };
            _downsampleRt.Create();
            _fpsWindowStart = Time.unscaledTime;
        }

        private void OnDestroy()
        {
            _alive = false;
            if (_downsampleRt != null)
            {
                _downsampleRt.Release();
                Destroy(_downsampleRt);
                _downsampleRt = null;
            }
        }

        private void Update()
        {
            if (settingsStore == null || !settingsStore.Current.ambilightEnabled)
            {
                SampleHz = 0f;
                return;
            }

            if (_readbackPending || Time.unscaledTime < _nextSampleTime || _downsampleRt == null)
            {
                return;
            }

            Texture src = screenPlacement != null ? screenPlacement.ActiveVideoTexture : null;
            if (src == null)
            {
                return;
            }

            _nextSampleTime = Time.unscaledTime + SampleInterval;
            Graphics.Blit(src, _downsampleRt);
            _readbackPending = true;
            AsyncGPUReadback.Request(_downsampleRt, 0, TextureFormat.RGBA32, OnReadbackComplete);
        }

        private void OnReadbackComplete(AsyncGPUReadbackRequest req)
        {
            _readbackPending = false;
            if (!_alive)
            {
                return;
            }
            if (req.hasError)
            {
                Debug.LogWarning("[AmbilightSampler] AsyncGPUReadback returned an error.");
                return;
            }

            NativeArray<Color32> pixels = req.GetData<Color32>();
            if (pixels.Length < SampleWidth * SampleHeight)
            {
                return;
            }

            bool flipY = settingsStore != null && settingsStore.Current.userFlipY;

            // Unity bottom-left origin: y=0 bottom, y=8 top (flipped if user toggled Flip Y)
            _targetColors[0] = AverageZone(pixels, 0, 3, 7, 8, flipY);    // TL1
            _targetColors[1] = AverageZone(pixels, 4, 7, 7, 8, flipY);    // TL2
            _targetColors[2] = AverageZone(pixels, 8, 11, 7, 8, flipY);   // TR1
            _targetColors[3] = AverageZone(pixels, 12, 15, 7, 8, flipY);  // TR2
            _targetColors[4] = AverageZone(pixels, 0, 2, 2, 6, flipY);    // L
            _targetColors[5] = AverageZone(pixels, 13, 15, 2, 6, flipY);  // R
            _targetColors[6] = AverageZone(pixels, 0, 3, 0, 1, flipY);    // BL1
            _targetColors[7] = AverageZone(pixels, 4, 7, 0, 1, flipY);    // BL2
            _targetColors[8] = AverageZone(pixels, 8, 11, 0, 1, flipY);   // BR1
            _targetColors[9] = AverageZone(pixels, 12, 15, 0, 1, flipY);  // BR2

            HasSample = true;
            if (!_loggedFirstSample)
            {
                _loggedFirstSample = true;
                Debug.Log($"[AmbilightSampler] First AsyncGPUReadback succeeded (16x9, 10 zones, TL1={_targetColors[0]}, TR2={_targetColors[3]})");
            }

            _samplesThisWindow++;
            float elapsed = Time.unscaledTime - _fpsWindowStart;
            if (elapsed >= 1.0f)
            {
                SampleHz = _samplesThisWindow / elapsed;
                _samplesThisWindow = 0;
                _fpsWindowStart = Time.unscaledTime;
            }
        }

        private static Color AverageZone(NativeArray<Color32> pixels, int x0, int x1, int y0, int y1, bool flipY)
        {
            float r = 0f, g = 0f, b = 0f;
            int count = 0;

            for (int y = y0; y <= y1; y++)
            {
                int sy = flipY ? (SampleHeight - 1 - y) : y;
                int rowOffset = sy * SampleWidth;
                for (int x = x0; x <= x1; x++)
                {
                    Color32 c = pixels[rowOffset + x];
                    r += c.r;
                    g += c.g;
                    b += c.b;
                    count++;
                }
            }

            if (count == 0) return Color.black;
            const float inv = 1f / 255f;
            var avg = new Color((r / count) * inv, (g / count) * inv, (b / count) * inv, 1f);

            // Subtle vividness boost + smooth fade to black on very dark scenes
            Color.RGBToHSV(avg, out float h, out float s, out float v);
            if (v < 0.04f)
            {
                return Color.black;
            }
            float blackFade = Mathf.InverseLerp(0.04f, 0.14f, v);
            s = Mathf.Clamp01(s * SaturationBoost);
            v = Mathf.Clamp01(v * blackFade);
            return Color.HSVToRGB(h, s, v);
        }
    }
}
