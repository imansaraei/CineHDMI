Shader "CineHDMI/LiquidGlassBubble"
{
    Properties
    {
        _GlassTint ("Optical Glass Tint", Color) = (0.76, 0.88, 0.96, 1.0)
        _EdgeTint ("Polished Edge Glint", Color) = (0.92, 0.97, 1.0, 1.0)
        _ActiveColor ("Active Cyan Tint", Color) = (0.26, 0.84, 1.0, 1.0)
        _HoverAmount ("Hover Amount", Range(0.0, 1.0)) = 0.0
        _ActiveAmount ("Active Amount", Range(0.0, 1.0)) = 0.0
        _EnvironmentDepthBias ("Environment Depth Bias", Range(0.0, 0.25)) = 0.06
    }

    SubShader
    {
        Tags { "RenderPipeline"="UniversalPipeline" "RenderType"="Transparent" "Queue"="Transparent+5" }
        LOD 100
        Cull Back
        ZWrite Off
        ZTest LEqual
        Blend One OneMinusSrcAlpha, One OneMinusSrcAlpha

        Pass
        {
            Name "LiquidGlassBubbleForward"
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
                half4 _ActiveColor;
                float _EnvironmentDepthBias;
            CBUFFER_END

            UNITY_INSTANCING_BUFFER_START(BubbleProps)
                UNITY_DEFINE_INSTANCED_PROP(half, _HoverAmount)
                UNITY_DEFINE_INSTANCED_PROP(half, _ActiveAmount)
            UNITY_INSTANCING_BUFFER_END(BubbleProps)

            struct Attributes
            {
                float4 positionOS : POSITION;
                float3 normalOS : NORMAL;
                UNITY_VERTEX_INPUT_INSTANCE_ID
            };

            struct Varyings
            {
                float4 positionCS : SV_POSITION;
                float3 positionWS : TEXCOORD0;
                float3 normalWS : TEXCOORD1;
                META_DEPTH_VERTEX_OUTPUT(2)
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
                META_DEPTH_INITIALIZE_VERTEX_OUTPUT(output, input.positionOS.xyz);
                return output;
            }

            half4 frag(Varyings input) : SV_Target
            {
                UNITY_SETUP_INSTANCE_ID(input);
                UNITY_SETUP_STEREO_EYE_INDEX_POST_VERTEX(input);

                half hover = UNITY_ACCESS_INSTANCED_PROP(BubbleProps, _HoverAmount);
                half active = UNITY_ACCESS_INSTANCED_PROP(BubbleProps, _ActiveAmount);

                half3 N = normalize(input.normalWS);
                half3 V = normalize(GetWorldSpaceViewDir(input.positionWS));
                half ndv = saturate(dot(N, V));

                // Luminous Fresnel meniscus rim around a clear liquid-glass center
                half fresnel = pow(1.0h - ndv, 2.2h);
                half rimTight = pow(1.0h - ndv, 5.0h);

                // Dual studio droplet highlights (crisp top-left drop + soft lower bounce)
                half3 L1 = normalize(half3(-0.38h, 0.78h, -0.50h));
                half3 L2 = normalize(half3(0.46h, -0.55h, -0.70h));
                half spec1 = pow(saturate(dot(N, normalize(L1 + V))), 96.0h) * 1.15h;
                half spec2 = pow(saturate(dot(N, normalize(L2 + V))), 28.0h) * 0.30h;

                half3 tint = lerp(_GlassTint.rgb, _ActiveColor.rgb, active * 0.85h);
                half3 coreTint = lerp(half3(0.08h, 0.14h, 0.22h), tint, saturate(0.28h + hover * 0.28h + active * 0.45h));

                half baseAlpha = lerp(0.24h, 0.44h, saturate(hover * 0.65h + active * 0.85h));
                half rimAlpha = lerp(0.76h, 0.94h, saturate(hover * 0.5h + active * 0.7h));
                half alpha = saturate(lerp(baseAlpha, rimAlpha, fresnel) + (spec1 + spec2) * 0.45h);

                half3 edgeColor = lerp(_EdgeTint.rgb, _ActiveColor.rgb, active * 0.55h);
                half3 rgb = lerp(coreTint, edgeColor, saturate(fresnel * 0.78h + rimTight * 0.35h)) * alpha
                          + _EdgeTint.rgb * (spec1 * 0.85h + spec2 * 0.25h)
                          + _ActiveColor.rgb * (active * 0.16h + hover * 0.08h) * fresnel;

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
