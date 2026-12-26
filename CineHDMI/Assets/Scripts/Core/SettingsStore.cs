using System;
using System.IO;
using UnityEngine;

namespace CineHDMI.Core
{
    [Serializable]
    public sealed class AppSettings
    {
        // Screen
        public float screenWidthMeters = 2.2f;
        public bool curvedScreen = false;
        public float curveRadiusMeters = 3.2f;
        public bool lockScreen = false;
        public bool useHardwareOverlay = true;
        public float renderScale = 1.55f;
        public float sharpness = 0.62f;
        public float screenBrightness = 1.0f;
        public bool userFlipY = false;

        // Placement
        public bool hasSavedPose = false;
        public bool snappedToWall = false;
        public float savedPosX = 0f;
        public float savedPosY = 1.55f;
        public float savedPosZ = 2.4f;
        public float savedRotX = 0f;
        public float savedRotY = 0f;
        public float savedRotZ = 0f;
        public float savedRotW = 1f;
        public float wallStandOffMeters = 0.025f;

        // Passthrough & HUD
        public float passthroughBrightness = 1.0f;
        public bool showPerformanceHud = true;

        // Phase 3 (Occlusion) schema slots
        public int occlusionMode = 0; // 0=Off, 1=Hard, 2=Soft
        public bool removeHands = false;
        public float depthBias = 0.06f;
        public bool maskWallBehindScreen = true;

        // Phase 4 (Ambilight) settings
        public bool ambilightEnabled = true;
        public float ambilightIntensity = 1.25f;
        public float ambilightRange = 4.2f;
        public bool perSideAmbilightRange = false;
        public float ambilightRangeTop = 4.2f;
        public float ambilightRangeBottom = 4.2f;
        public float ambilightRangeLeft = 4.2f;
        public float ambilightRangeRight = 4.2f;
        public float ambilightSmoothing = 0.22f;

        public void Clamp()
        {
            screenWidthMeters = Mathf.Clamp(screenWidthMeters, 0.8f, 5.0f);
            curveRadiusMeters = Mathf.Clamp(curveRadiusMeters, 1.8f, 6.0f);
            renderScale = Mathf.Clamp(renderScale, 1.0f, 1.80f);
            sharpness = Mathf.Clamp01(sharpness);
            screenBrightness = Mathf.Clamp(screenBrightness, 0.2f, 1.5f);
            wallStandOffMeters = Mathf.Clamp(wallStandOffMeters, 0.01f, 0.2f);
            passthroughBrightness = Mathf.Clamp(passthroughBrightness, 0.1f, 1.0f);
            occlusionMode = Mathf.Clamp(occlusionMode, 0, 2);
            depthBias = Mathf.Clamp(depthBias, 0f, 0.25f);
            ambilightIntensity = Mathf.Clamp(ambilightIntensity, 0f, 3.0f);
            ambilightRange = Mathf.Clamp(ambilightRange, 0.5f, 8.0f);
            ambilightRangeTop = Mathf.Clamp(ambilightRangeTop, 0.0f, 8.0f);
            ambilightRangeBottom = Mathf.Clamp(ambilightRangeBottom, 0.0f, 8.0f);
            ambilightRangeLeft = Mathf.Clamp(ambilightRangeLeft, 0.0f, 8.0f);
            ambilightRangeRight = Mathf.Clamp(ambilightRangeRight, 0.0f, 8.0f);
            ambilightSmoothing = Mathf.Clamp(ambilightSmoothing, 0.04f, 0.95f);
        }

        public Vector3 SavedPosition => new Vector3(savedPosX, savedPosY, savedPosZ);

        public Quaternion SavedRotation
        {
            get
            {
                var q = new Quaternion(savedRotX, savedRotY, savedRotZ, savedRotW);
                float magSq = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
                return magSq > 0.0001f ? q.normalized : Quaternion.identity;
            }
        }

        public void SetSavedPose(Vector3 pos, Quaternion rot, bool snapped)
        {
            hasSavedPose = true;
            snappedToWall = snapped;
            savedPosX = pos.x;
            savedPosY = pos.y;
            savedPosZ = pos.z;
            Quaternion n = rot.normalized;
            savedRotX = n.x;
            savedRotY = n.y;
            savedRotZ = n.z;
            savedRotW = n.w;
        }
    }

    /// <summary>
    /// Persists user preferences as JSON on disk (with PlayerPrefs backup) using debounced saves.
    /// </summary>
    public sealed class SettingsStore : MonoBehaviour
    {
        private const string PlayerPrefsKey = "QuestAmbilight_SettingsJson";
        private const string FileName = "cinehdmi_settings.json";
        private const float SaveDebounceSeconds = 0.5f;

        private AppSettings _current;
        private bool _dirty;
        private float _saveAtTime;
        private string _filePath;

        public AppSettings Current
        {
            get
            {
                if (_current == null)
                {
                    Load();
                }
                return _current;
            }
        }

        public event Action<AppSettings> OnSettingsChanged;

        private void Awake()
        {
            _filePath = Path.Combine(Application.persistentDataPath, FileName);
            Load();
        }

        private void Update()
        {
            if (_dirty && Time.unscaledTime >= _saveAtTime)
            {
                FlushToDisk();
            }
        }

        private void OnApplicationPause(bool pauseStatus)
        {
            if (pauseStatus && _dirty)
            {
                FlushToDisk();
            }
        }

        private void OnApplicationQuit()
        {
            if (_dirty)
            {
                FlushToDisk();
            }
        }

        public void NotifyChanged(bool immediateSave = false)
        {
            Current.Clamp();
            OnSettingsChanged?.Invoke(Current);

            if (immediateSave)
            {
                FlushToDisk();
            }
            else
            {
                _dirty = true;
                _saveAtTime = Time.unscaledTime + SaveDebounceSeconds;
            }
        }

        public void ResetToDefaults()
        {
            _current = new AppSettings();
            _current.Clamp();
            OnSettingsChanged?.Invoke(_current);
            FlushToDisk();
        }

        private void Load()
        {
            if (string.IsNullOrEmpty(_filePath))
            {
                _filePath = Path.Combine(Application.persistentDataPath, FileName);
            }

            string json = null;
            try
            {
                if (File.Exists(_filePath))
                {
                    json = File.ReadAllText(_filePath);
                }
            }
            catch (Exception e)
            {
                Debug.LogWarning($"[SettingsStore] Failed reading {_filePath}: {e.Message}");
            }

            if (string.IsNullOrEmpty(json))
            {
                json = PlayerPrefs.GetString(PlayerPrefsKey, string.Empty);
            }

            if (!string.IsNullOrEmpty(json))
            {
                try
                {
                    _current = JsonUtility.FromJson<AppSettings>(json) ?? new AppSettings();
                }
                catch (Exception e)
                {
                    Debug.LogWarning($"[SettingsStore] Corrupt settings JSON, resetting: {e.Message}");
                    _current = new AppSettings();
                }
            }
            else
            {
                _current = new AppSettings();
            }

            _current.Clamp();
        }

        private void FlushToDisk()
        {
            _dirty = false;
            try
            {
                string json = JsonUtility.ToJson(Current, true);
                PlayerPrefs.SetString(PlayerPrefsKey, json);
                PlayerPrefs.Save();

                if (!string.IsNullOrEmpty(_filePath))
                {
                    File.WriteAllText(_filePath, json);
                }
            }
            catch (Exception e)
            {
                Debug.LogWarning($"[SettingsStore] Failed saving settings: {e.Message}");
            }
        }
    }
}
