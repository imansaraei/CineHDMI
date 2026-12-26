using Meta.XR.MRUtilityKit;
using CineHDMI.Core;
using CineHDMI.Screen;
using UnityEngine;

namespace CineHDMI.Ambilight
{
    /// <summary>
    /// Drives MRUK EffectMesh (Meta/MRUK/Scene/HighlightsAndShadows) and 6 per-pixel
    /// URP Point Lights arranged around the cinema screen edges for Philips Ambilight-style
    /// real-world wall, ceiling, floor, and furniture relighting.
    /// </summary>
    public sealed class RelightingController : MonoBehaviour
    {
        private static readonly int DepthBiasId = Shader.PropertyToID("_EnvironmentDepthBias");
        private static readonly int PosRangeArrayId = Shader.PropertyToID("_AmbilightPosRange");
        private static readonly int ColorArrayId = Shader.PropertyToID("_AmbilightColor");
        private static readonly string[] LightNames =
        {
            "Ambilight_TL1", "Ambilight_TL2", "Ambilight_TR1", "Ambilight_TR2",
            "Ambilight_L", "Ambilight_R",
            "Ambilight_BL1", "Ambilight_BL2", "Ambilight_BR1", "Ambilight_BR2"
        };

        [SerializeField] private EffectMesh effectMesh;
        [SerializeField] private Material relightingMaterial;
        [SerializeField] private Transform screenRoot;
        [SerializeField] private AmbilightSampler sampler;
        [SerializeField] private SettingsStore settingsStore;
        [SerializeField] private ScreenPlacement screenPlacement;

        private readonly Light[] _lights = new Light[AmbilightSampler.ZoneCount];
        private readonly Color[] _currentColors = new Color[AmbilightSampler.ZoneCount];
        private readonly Vector4[] _posRangeBuf = new Vector4[AmbilightSampler.ZoneCount];
        private readonly Vector4[] _colorBuf = new Vector4[AmbilightSampler.ZoneCount];
        private float _lastPositionedWidth = -1f;
        private bool _loggedMeshSpawn;

        public string StatusLabel
        {
            get
            {
                if (settingsStore == null || !settingsStore.Current.ambilightEnabled)
                    return "Off (GPU Saved)";
                if (screenPlacement != null && !screenPlacement.IsRoomLoaded)
                    return "No Room Scan";
                if (effectMesh != null && effectMesh.EffectMeshObjects.Count == 0)
                    return "Waiting for Room Mesh...";
                return (settingsStore != null && settingsStore.Current.perSideAmbilightRange)
                    ? "Active · 10 Zones (Per-Side)"
                    : "Active · 10 Zones";
            }
        }

        public Color GetCurrentLightColor(int index)
        {
            if (index < 0 || index >= _currentColors.Length) return Color.black;
            return _currentColors[index];
        }

        private void Awake()
        {
            if (settingsStore == null) settingsStore = FindFirstObjectByType<SettingsStore>();
            if (screenPlacement == null) screenPlacement = FindFirstObjectByType<ScreenPlacement>();
            if (sampler == null) sampler = FindFirstObjectByType<AmbilightSampler>();
            if (effectMesh == null) effectMesh = FindFirstObjectByType<EffectMesh>(FindObjectsInactive.Include);

            if (effectMesh != null)
            {
                effectMesh.CastShadow = false;
                effectMesh.Labels =
                    MRUKAnchor.SceneLabels.WALL_FACE |
                    MRUKAnchor.SceneLabels.INNER_WALL_FACE |
                    MRUKAnchor.SceneLabels.CEILING |
                    MRUKAnchor.SceneLabels.FLOOR;
                effectMesh.CutHoles =
                    MRUKAnchor.SceneLabels.DOOR_FRAME |
                    MRUKAnchor.SceneLabels.WINDOW_FRAME;
            }

            CreateLights();
        }

        private void Start()
        {
            PositionLights();
            ApplyEnabledState(settingsStore == null || settingsStore.Current.ambilightEnabled);
        }

        private void CreateLights()
        {
            Transform parent = screenRoot != null ? screenRoot : transform;
            for (int i = 0; i < AmbilightSampler.ZoneCount; i++)
            {
                Transform existing = parent.Find(LightNames[i]);
                GameObject go = existing != null ? existing.gameObject : new GameObject(LightNames[i]);
                if (existing == null) go.transform.SetParent(parent, false);

                var l = go.GetComponent<Light>() ?? go.AddComponent<Light>();
                l.type = LightType.Point;
                l.shadows = LightShadows.None;
                l.cullingMask = 0; // Evaluated analytically by AmbilightRoomRelight.shader (zero URP light-loop overhead)
                l.color = Color.black;
                l.intensity = 0f;
                l.range = 4.2f;
                _lights[i] = l;
                _currentColors[i] = Color.black;
            }
        }

        private void PositionLights()
        {
            if (screenPlacement == null) return;
            float w = screenPlacement.ScreenWidthMeters;
            if (Mathf.Abs(w - _lastPositionedWidth) < 0.005f) return;
            _lastPositionedWidth = w;

            float halfW = w * 0.5f;
            float halfH = screenPlacement.ScreenHeightMeters * 0.5f;
            // Place slightly forward toward room (-Z) so every light has positive dot(N, L)
            // onto the wall behind the TV AND nearby ceiling, floor, and side walls.
            const float zForward = -0.22f;

            _lights[0].transform.localPosition = new Vector3(-halfW * 0.75f,   halfH + 0.06f,  zForward); // TL1
            _lights[1].transform.localPosition = new Vector3(-halfW * 0.25f,   halfH + 0.06f,  zForward); // TL2
            _lights[2].transform.localPosition = new Vector3( halfW * 0.25f,   halfH + 0.06f,  zForward); // TR1
            _lights[3].transform.localPosition = new Vector3( halfW * 0.75f,   halfH + 0.06f,  zForward); // TR2
            _lights[4].transform.localPosition = new Vector3(-(halfW + 0.08f), 0f,             zForward); // L
            _lights[5].transform.localPosition = new Vector3(  halfW + 0.08f,  0f,             zForward); // R
            _lights[6].transform.localPosition = new Vector3(-halfW * 0.75f, -(halfH + 0.06f), zForward); // BL1
            _lights[7].transform.localPosition = new Vector3(-halfW * 0.25f, -(halfH + 0.06f), zForward); // BL2
            _lights[8].transform.localPosition = new Vector3( halfW * 0.25f, -(halfH + 0.06f), zForward); // BR1
            _lights[9].transform.localPosition = new Vector3( halfW * 0.75f, -(halfH + 0.06f), zForward); // BR2
        }

        private static float GetZoneRange(AppSettings s, int zoneIndex)
        {
            if (!s.perSideAmbilightRange) return s.ambilightRange;
            switch (zoneIndex)
            {
                case 0: return Mathf.Min(s.ambilightRangeTop, s.ambilightRangeLeft);      // TL1
                case 1:                                                                  // TL2
                case 2: return s.ambilightRangeTop;                                      // TR1
                case 3: return Mathf.Min(s.ambilightRangeTop, s.ambilightRangeRight);     // TR2
                case 4: return s.ambilightRangeLeft;                                     // L
                case 5: return s.ambilightRangeRight;                                    // R
                case 6: return Mathf.Min(s.ambilightRangeBottom, s.ambilightRangeLeft);   // BL1
                case 7:                                                                  // BL2
                case 8: return s.ambilightRangeBottom;                                   // BR1
                case 9: return Mathf.Min(s.ambilightRangeBottom, s.ambilightRangeRight);  // BR2
                default: return s.ambilightRange;
            }
        }

        private void Update()
        {
            if (settingsStore == null) return;
            AppSettings s = settingsStore.Current;

            if (!_loggedMeshSpawn && effectMesh != null && effectMesh.EffectMeshObjects.Count > 0)
            {
                _loggedMeshSpawn = true;
                effectMesh.CastShadow = false;
                Debug.Log($"[RelightingController] EffectMesh active with {effectMesh.EffectMeshObjects.Count} room surfaces (castShadows=false)");
            }

            ApplyEnabledState(s.ambilightEnabled);
            if (!s.ambilightEnabled)
            {
                return;
            }

            PositionLights();

            if (relightingMaterial != null && relightingMaterial.HasProperty(DepthBiasId))
            {
                relightingMaterial.SetFloat(DepthBiasId, s.depthBias);
            }

            // Low smoothing = snappy game sync; high smoothing = dreamy cinema glow
            float rate = Mathf.Lerp(22f, 2.5f, s.ambilightSmoothing);
            float t = 1f - Mathf.Exp(-rate * Time.unscaledDeltaTime);
            // Scaled so total room brightness with 10 zones matches the balanced 6-zone level
            float intensity = s.ambilightIntensity * 1.45f;

            for (int i = 0; i < AmbilightSampler.ZoneCount; i++)
            {
                Light l = _lights[i];
                if (l == null) continue;
                Color target = (sampler != null && sampler.HasSample) ? sampler.GetTargetColor(i) : Color.black;
                Color blended = Color.Lerp(_currentColors[i], target, t);
                _currentColors[i] = blended;
                l.color = blended;

                Vector3 lp = l.transform.position;
                float zoneRange = GetZoneRange(s, i);
                if (zoneRange < 0.05f)
                {
                    l.intensity = 0f;
                    l.range = 0.1f;
                    _posRangeBuf[i] = new Vector4(lp.x, lp.y, lp.z, 0.1f);
                    _colorBuf[i] = Vector4.zero;
                }
                else
                {
                    l.intensity = intensity;
                    l.range = zoneRange;
                    _posRangeBuf[i] = new Vector4(lp.x, lp.y, lp.z, zoneRange);
                    Color lin = blended.linear;
                    _colorBuf[i] = new Vector4(lin.r * intensity, lin.g * intensity, lin.b * intensity, 1f);
                }
            }

            if (relightingMaterial != null)
            {
                relightingMaterial.SetVectorArray(PosRangeArrayId, _posRangeBuf);
                relightingMaterial.SetVectorArray(ColorArrayId, _colorBuf);
            }
        }

        private void ApplyEnabledState(bool enabledState)
        {
            if (effectMesh != null && effectMesh.HideMesh == enabledState)
            {
                effectMesh.HideMesh = !enabledState;
            }
            for (int i = 0; i < _lights.Length; i++)
            {
                if (_lights[i] != null && _lights[i].enabled != enabledState)
                {
                    _lights[i].enabled = enabledState;
                }
            }
        }
    }
}
