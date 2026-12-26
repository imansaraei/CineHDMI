using UnityEngine;

namespace CineHDMI.UI
{
    /// <summary>
    /// Generates crisp, anti-aliased SDF 9-slice sprites once at runtime for the
    /// Horizon-style Spatial Glass UI (zero external asset bloat, zero per-frame GC).
    /// </summary>
    public static class UiSkinGenerator
    {
        private static Sprite _cardSprite;
        private static Sprite _pillButtonSprite;
        private static Sprite _capsuleSprite;
        private static Sprite _circleKnobSprite;
        private static Sprite _ringCursorSprite;

        public static Sprite CardSprite => _cardSprite ??= BuildRoundedRectSprite(96, 96, 18f, 24, 1.6f, 0.24f, 0.06f, 0.0f);
        public static Sprite PillButtonSprite => _pillButtonSprite ??= BuildRoundedRectSprite(96, 96, 16f, 22, 1.5f, 0.30f, 0.14f, -0.06f);
        public static Sprite CapsuleSprite => _capsuleSprite ??= BuildRoundedRectSprite(96, 64, 30f, 31, 1.4f, 0.22f, 0.05f, 0.0f);
        public static Sprite CircleKnobSprite => _circleKnobSprite ??= BuildCircleSprite(64, 0.33f, 0.48f, false);
        public static Sprite RingCursorSprite => _ringCursorSprite ??= BuildCircleSprite(64, 0.34f, 0.48f, true);

        private static Sprite BuildRoundedRectSprite(
            int width,
            int height,
            float cornerRadius,
            int sliceBorder,
            float borderThickness,
            float borderHighlightAlpha,
            float topSheen,
            float bottomShade)
        {
            var tex = new Texture2D(width, height, TextureFormat.RGBA32, false)
            {
                name = $"UiRounded_{width}x{height}",
                wrapMode = TextureWrapMode.Clamp,
                filterMode = FilterMode.Bilinear
            };

            var pixels = new Color32[width * height];
            float hx = width * 0.5f - 1.0f;
            float hy = height * 0.5f - 1.0f;

            for (int y = 0; y < height; y++)
            {
                float ny = (float)y / (height - 1);
                float py = (y + 0.5f) - height * 0.5f;
                for (int x = 0; x < width; x++)
                {
                    float px = (x + 0.5f) - width * 0.5f;
                    float dist = RoundedRectSdf(px, py, hx, hy, cornerRadius);

                    float bodyAlpha = Mathf.Clamp01(0.5f - dist);
                    // Subtle vertical gradient (stays neutral-white so Image.color tints cleanly)
                    float shade = Mathf.Lerp(1.0f + bottomShade, 1.0f + topSheen, ny);

                    // Soft anti-aliased hairline rim (brighter along top edge)
                    float rimMask = bodyAlpha * Mathf.Clamp01(1.0f - Mathf.Max(0f, -dist - 0.35f) / borderThickness);
                    float topRimBoost = Mathf.Lerp(0.55f, 1.35f, ny);
                    float lum = Mathf.Clamp01(shade + rimMask * borderHighlightAlpha * topRimBoost);

                    byte rgb = (byte)Mathf.RoundToInt(lum * 255f);
                    byte a = (byte)Mathf.RoundToInt(bodyAlpha * 255f);
                    pixels[y * width + x] = new Color32(rgb, rgb, rgb, a);
                }
            }

            tex.SetPixels32(pixels);
            tex.Apply(false, true);

            var border = new Vector4(sliceBorder, sliceBorder, sliceBorder, sliceBorder);
            return Sprite.Create(tex, new Rect(0f, 0f, width, height), new Vector2(0.5f, 0.5f), 100f, 0, SpriteMeshType.FullRect, border);
        }

        private static Sprite BuildCircleSprite(int size, float innerRadiusNorm, float outerGlowNorm, bool hollowRing)
        {
            var tex = new Texture2D(size, size, TextureFormat.RGBA32, false)
            {
                name = hollowRing ? "UiRingCursor" : "UiCircleKnob",
                wrapMode = TextureWrapMode.Clamp,
                filterMode = FilterMode.Bilinear
            };

            var pixels = new Color32[size * size];
            for (int y = 0; y < size; y++)
            {
                float py = (y + 0.5f) / size - 0.5f;
                for (int x = 0; x < size; x++)
                {
                    float px = (x + 0.5f) / size - 0.5f;
                    float r = Mathf.Sqrt(px * px + py * py);
                    float alpha;

                    if (hollowRing)
                    {
                        float ring = Mathf.Clamp01(1f - Mathf.Abs(r - innerRadiusNorm) / 0.055f);
                        float dot = Mathf.Clamp01(1f - (r - 0.09f) / 0.04f);
                        float halo = Mathf.Clamp01(1f - r / outerGlowNorm) * 0.25f;
                        alpha = Mathf.Clamp01(Mathf.Max(ring, dot * 0.85f) + halo);
                    }
                    else
                    {
                        float core = Mathf.Clamp01(0.5f - (r - innerRadiusNorm) * size);
                        float glow = Mathf.Clamp01(1f - (r - innerRadiusNorm) / (outerGlowNorm - innerRadiusNorm));
                        glow *= glow * 0.42f;
                        alpha = Mathf.Clamp01(core + (1f - core) * glow);
                    }

                    byte a = (byte)Mathf.RoundToInt(alpha * 255f);
                    pixels[y * size + x] = new Color32(255, 255, 255, a);
                }
            }

            tex.SetPixels32(pixels);
            tex.Apply(false, true);
            return Sprite.Create(tex, new Rect(0f, 0f, size, size), new Vector2(0.5f, 0.5f), 100f);
        }

        private static float RoundedRectSdf(float px, float py, float hx, float hy, float r)
        {
            float qx = Mathf.Abs(px) - hx + r;
            float qy = Mathf.Abs(py) - hy + r;
            float ox = Mathf.Max(qx, 0f);
            float oy = Mathf.Max(qy, 0f);
            return Mathf.Sqrt(ox * ox + oy * oy) + Mathf.Min(Mathf.Max(qx, qy), 0f) - r;
        }
    }
}
