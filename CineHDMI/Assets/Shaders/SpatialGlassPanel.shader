Shader "CineHDMI/SpatialGlassPanel"
{
    Properties
    {
        _GlassTint ("Optical Glass Tint", Color) = (0.76, 0.88, 0.96, 1.0)
        _EdgeTint ("Polished Edge Glint", Color) = (0.92, 0.97, 1.0, 1.0)
        _ScrimColor ("Liquid Glass Depth Scrim", Color) = (0.08, 0.12, 0.18, 1.0)
        _BaseOpacity ("Front Glass Opacity", Range(0.08, 0.85)) = 0.42
        _EdgeOpacity ("Edge Fresnel Opacity", Range(0.15, 0.95)) = 0.78
        _Roughness ("Glass Polish Roughness", Range(0.02, 0.5)) = 0.08
        _EnvironmentDepthBias ("Environment Depth Bias", Range(0.0, 0.25)) = 0.06
    }

    SubShader
    {
        Tags { "RenderPipeline"="UniversalPipeline" "RenderType"="Transparent" "Queue"="Transparent-20" }
        LOD 100
        Cull Back
        ZWrite Off
        ZTest LEqual
        Blend One OneMinusSrcAlpha, One OneMinusSrcAlpha

        Pass
        {
            Name "LiquidGlassPanelForward"
            Tags { "LightMode"="UniversalForward" }

            HLSLPROGRAM
            #pragma vertex vert
            #pragma fragment frag
            #pragma multi_compile_instancing
            #pragma multi_compile _ HARD_OCCLUSION SOFT_OCCLUSION

            #include "Packages/com.unity.render-pipelines.universal/ShaderLibrary/Core.hlsl"
            #include "Packages/com.meta.xr.sdk.core/Shaders/EnvironmentDepth/URP/EnvironmentOcclusionURP.hlsl"

            CBUFFER_START(UnityPerMaterial)
                half4 _GlassTint;
                half4 _EdgeTint;
                half4 _ScrimColor;
                half _BaseOpacity;
                half _EdgeOpacity;
                half _Roughness;
                float _EnvironmentDepthBias;
            CBUFFER_END

            struct Attributes
            {
                float4 positionOS : POSITION;
                float3 normalOS : NORMAL;
                float2 uv : TEXCOORD0;
                UNITY_VERTEX_INPUT_INSTANCE_ID
            };

            struct Varyings
            {
                float4 positionCS : SV_POSITION;
                float3 positionWS : TEXCOORD0;
                float3 normalWS : TEXCOORD1;
                float2 uv : TEXCOORD2;
                float3 normalOS : TEXCOORD3;
                META_DEPTH_VERTEX_OUTPUT(4)
                UNITY_VERTEX_INPUT_INSTANCE_ID
                UNITY_VERTEX_OUTPUT_STEREO
            };

            Varyings vert(Attributes input)
            {
                Varyings output;
                UNITY_SETUP_INSTANCE_ID(input);
                UNITY_TRANSFER_INSTANCE_ID(input, output);
                UNITY_INITIALIZE_VERTEX_OUTPUT_STEREO(output);

                VertexPositionInputs posInputs = GetVertexPositionInputs(input.positionOS.xyz);
                output.positionCS = posInputs.positionCS;
                output.positionWS = posInputs.positionWS;
                output.normalWS = TransformObjectToWorldNormal(input.normalOS);
                output.uv = input.uv;
                output.normalOS = input.normalOS;
                META_DEPTH_INITIALIZE_VERTEX_OUTPUT(output, input.positionOS.xyz);
                return output;
            }

            half4 frag(Varyings input) : SV_Target
            {
                UNITY_SETUP_INSTANCE_ID(input);
                UNITY_SETUP_STEREO_EYE_INDEX_POST_VERTEX(input);

                half3 N = normalize(input.normalWS);
                half3 V = normalize(GetWorldSpaceViewDir(input.positionWS));

                half fresnel = pow(1.0h - saturate(dot(N, V)), 2.6h);
                half sideFactor = saturate(1.0h - abs((half)input.normalOS.z));
                half faceFactor = 1.0h - sideFactor;

                // Dual studio specular highlights matching CinemaBezel.shader
                half3 L1 = normalize(half3(0.35h, 0.80h, -0.48h));
                half3 L2 = normalize(half3(-0.58h, -0.22h, -0.78h));
                half3 H1 = normalize(L1 + V);
                half3 H2 = normalize(L2 + V);

                half shininess = lerp(220.0h, 24.0h, _Roughness);
                half spec1 = pow(saturate(dot(N, H1)), shininess) * 0.90h;
                half spec2 = pow(saturate(dot(N, H2)), shininess * 0.65h) * 0.45h;
                half spec = spec1 + spec2;

                // Front/back Liquid Glass face: subtle dark scrim + top-left diagonal optical sheen + Fresnel glow
                half diagSheen = saturate(input.uv.y * 0.55h + (1.0h - input.uv.x) * 0.45h);
                half sheenBand = smoothstep(0.42h, 0.98h, diagSheen) * 0.14h;
                half3 faceRgb = lerp(_ScrimColor.rgb, _GlassTint.rgb, saturate(sheenBand + fresnel * 0.42h))
                              + _EdgeTint.rgb * (sheenBand * 0.45h);

                // Inner perimeter hairline glow on front/back faces
                float2 edgeDist = min(input.uv, 1.0 - input.uv);
                float minEdge = min(edgeDist.x, edgeDist.y);
                half innerRim = smoothstep(0.022, 0.002, minEdge) * faceFactor;
                faceRgb += _EdgeTint.rgb * (innerRim * 0.24h);

                // Cut-glass 2.0 cm edge & 45-degree micro-bevels matching the cinema screen slab
                half3 edgeRgb = _GlassTint.rgb * (0.28h + 0.35h * sideFactor + 0.35h * fresnel) + _EdgeTint.rgb * spec * 1.15h;

                half faceAlpha = saturate(_BaseOpacity + fresnel * 0.26h + innerRim * 0.20h);
                half edgeAlpha = saturate(lerp(_BaseOpacity, _EdgeOpacity, saturate(fresnel * 0.85h + sideFactor * 0.45h)) + spec * 0.65h);
                half alpha = lerp(faceAlpha, edgeAlpha, sideFactor);

                half3 rgb = lerp(faceRgb, edgeRgb, sideFactor) * alpha + spec * 0.35h * _EdgeTint.rgb;

                half4 finalColor = half4(rgb, alpha);
                META_DEPTH_OCCLUDE_OUTPUT_PREMULTIPLY(input, finalColor, _EnvironmentDepthBias);
                if (finalColor.a <= 0.004h) discard;
                return finalColor;
            }
            ENDHLSL
        }
    }
    FallBack Off
}
