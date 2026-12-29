#version 450

// 3D 网格片段着色器（Vulkan 版，M15.6）。
// 与 assets/shaders/gl/mesh.frag 逐行对应，只改绑定方式：
//   u_Texture 固定为 set 0 / binding 0 的 combined image sampler；
//   阴影图固定为 set 2 / binding 0（级联 4 层）与 binding 1（聚光 8 层）的 compare 采样器；
//   u_Tint / u_ReceiveLight / u_AlphaCutoff / 选光下标走 push constant（192 字节）；
//   LightingBlock 固定为 set 1 / binding 0 的 std140 UBO（5120 字节）。

layout(location = 0) in vec3 v_Normal;
layout(location = 1) in vec2 v_UV;
layout(location = 2) in vec3 v_WorldPos;
layout(location = 3) in vec4 v_Weights;

layout(push_constant) uniform MeshPush {
    mat4 u_ViewProjection;
    mat4 u_Model;
    vec4 u_Tint;
    float u_ReceiveLight;
    float u_AlphaCutoff;   // M15.4.2：< 0 关闭 alpha test；>= 0 时低于阈值 discard
    float u_Layered;       // M17.4：> 0.5 时按权重混合 4 层
    float u_LayerPad0;
    vec4 u_LightSel0;
    vec4 u_LightSel1;
    vec4 u_LayerUvScale;   // M17.4：4 层 uvScale
} pc;

layout(set = 0, binding = 0) uniform sampler2D u_Texture;
layout(set = 0, binding = 1) uniform sampler2D u_Layer1;
layout(set = 0, binding = 2) uniform sampler2D u_Layer2;
layout(set = 0, binding = 3) uniform sampler2D u_Layer3;
layout(set = 2, binding = 0) uniform sampler2DArrayShadow u_ShadowCascade;
layout(set = 2, binding = 1) uniform sampler2DArrayShadow u_ShadowSpot;

layout(set = 1, binding = 0, std140) uniform LightingBlock {
    vec4 u_LightPosRange[64];
    vec4 u_LightDirType[64];
    vec4 u_LightColorIntensity[64];
    vec4 u_LightSpot[64];
    vec4 u_SunPosRange;
    vec4 u_SunDirType;
    vec4 u_SunColorIntensity;
    vec4 u_SunSpot;
    vec4 u_AmbientSky[4];
    vec4 u_FogColorMode;
    vec4 u_FogParams;
    vec4 u_CameraPosFlags;
    vec4 u_Misc;
    mat4 u_CascadeVP[4];
    vec4 u_CascadeSplits;
    vec4 u_CascadeBlend;
    vec4 u_CameraForward;
    vec4 u_ShadowParams;
    mat4 u_SpotVP[8];
};

layout(location = 0) out vec4 FragColor;

const float kCascadeShadowSize = 2048.0;
const float kSpotShadowSize = 512.0;

int SelectedLightIndex(int slot) {
    if (slot == 0) return int(pc.u_LightSel0.x + 0.5);
    if (slot == 1) return int(pc.u_LightSel0.y + 0.5);
    if (slot == 2) return int(pc.u_LightSel0.z + 0.5);
    if (slot == 3) return int(pc.u_LightSel0.w + 0.5);
    if (slot == 4) return int(pc.u_LightSel1.x + 0.5);
    if (slot == 5) return int(pc.u_LightSel1.y + 0.5);
    return int(pc.u_LightSel1.z + 0.5);
}

float ShadowReference(vec3 ndc) {
    return (u_ShadowParams.w > 0.5) ? ndc.z : (ndc.z * 0.5 + 0.5);
}

float SampleCascadeShadow(int cascade, vec3 worldPos, vec3 n, float ndl) {
    vec4 p = u_CascadeVP[cascade] * vec4(worldPos + n * u_ShadowParams.y, 1.0);
    if (p.w <= 0.0001) {
        return 1.0;
    }
    vec3 ndc = p.xyz / p.w;
    float depth = ShadowReference(ndc);
    if (depth <= 0.0 || depth >= 1.0) {
        return 1.0;
    }
    vec2 uv = ndc.xy * 0.5 + 0.5;
    float texel = 1.0 / kCascadeShadowSize;
    if (uv.x < 2.0 * texel || uv.x > 1.0 - 2.0 * texel || uv.y < 2.0 * texel ||
        uv.y > 1.0 - 2.0 * texel) {
        return 1.0;
    }
    float slope = clamp(sqrt(max(1.0 - ndl * ndl, 0.0)) / max(ndl, 0.15), 0.0, 4.0);
    float ref = depth - (u_ShadowParams.x + u_ShadowParams.z * slope);
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 suv = uv + vec2(float(x), float(y)) * texel;
            sum += texture(u_ShadowCascade, vec4(suv, float(cascade), ref));
        }
    }
    return sum / 9.0;
}

float SampleSpotShadow(int slot, vec3 worldPos, vec3 n) {
    vec4 p = u_SpotVP[slot] * vec4(worldPos + n * u_ShadowParams.y, 1.0);
    if (p.w <= 0.0001) {
        return 1.0;
    }
    vec3 ndc = p.xyz / p.w;
    float depth = ShadowReference(ndc);
    if (depth <= 0.0 || depth >= 1.0) {
        return 1.0;
    }
    vec2 uv = ndc.xy * 0.5 + 0.5;
    float texel = 1.0 / kSpotShadowSize;
    if (uv.x < 2.0 * texel || uv.x > 1.0 - 2.0 * texel || uv.y < 2.0 * texel ||
        uv.y > 1.0 - 2.0 * texel) {
        return 1.0;
    }
    float ref = depth - u_ShadowParams.x * 0.5;
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 suv = uv + vec2(float(x), float(y)) * texel;
            sum += texture(u_ShadowSpot, vec4(suv, float(slot), ref));
        }
    }
    return sum / 9.0;
}

float ComputeSunShadow(vec3 n, float ndl) {
    float viewDepth = dot(v_WorldPos - u_CameraPosFlags.xyz, u_CameraForward.xyz);
    int cascade = 0;
    if (viewDepth > u_CascadeSplits.x) cascade = 1;
    if (viewDepth > u_CascadeSplits.y) cascade = 2;
    if (viewDepth > u_CascadeSplits.z) cascade = 3;
    float shadow = SampleCascadeShadow(cascade, v_WorldPos, n, ndl);
    if (cascade < 3) {
        float split = (cascade == 0) ? u_CascadeSplits.x
                                     : ((cascade == 1) ? u_CascadeSplits.y : u_CascadeSplits.z);
        float blend = (cascade == 0) ? u_CascadeBlend.x
                                     : ((cascade == 1) ? u_CascadeBlend.y : u_CascadeBlend.z);
        if (blend > 0.0001 && viewDepth > split - blend) {
            float t = clamp((viewDepth - (split - blend)) / blend, 0.0, 1.0);
            shadow = mix(shadow, SampleCascadeShadow(cascade + 1, v_WorldPos, n, ndl), t);
        }
    }
    return shadow;
}

vec3 ComputeLighting(int flags) {
    vec3 n = normalize(v_Normal);
    // R2 验收修复：双面渲染下从背面看时翻转法线（与 gl/mesh.frag 同口径）。
    if (!gl_FrontFacing) {
        n = -n;
    }
    vec3 sum;
    if ((flags & 8) != 0) {
        vec3 sky = mix(u_AmbientSky[1].rgb, u_AmbientSky[0].rgb, clamp(n.y, 0.0, 1.0));
        sky = mix(sky, u_AmbientSky[2].rgb, clamp(-n.y, 0.0, 1.0));
        sum = sky * u_Misc.x;
    } else {
        sum = vec3(u_Misc.x);
    }

    if ((flags & 4) != 0) {
        float ndl = max(dot(n, u_SunDirType.xyz), 0.0);
        float shadow = 1.0;
        if (ndl > 0.0 && (flags & 16) != 0) {
            shadow = ComputeSunShadow(n, ndl);
        }
        sum += u_SunColorIntensity.rgb * (u_SunColorIntensity.w * ndl * shadow);
    }

    int selectedCount = int(pc.u_LightSel1.w + 0.5);
    for (int s = 0; s < selectedCount; ++s) {
        int idx = SelectedLightIndex(s);
        if (idx < 0 || idx >= 64) {
            continue;
        }
        int type = int(u_LightDirType[idx].w + 0.5);
        vec3 toLight = u_LightPosRange[idx].xyz - v_WorldPos;
        float dist = length(toLight);
        float range = max(u_LightPosRange[idx].w, 0.0001);
        float att = clamp(1.0 - dist / range, 0.0, 1.0);
        att *= att;
        if (att <= 0.0) {
            continue;
        }
        vec3 L = toLight / max(dist, 0.0001);
        float ndl = max(dot(n, L), 0.0);
        if (type == 2) {
            // 光轴 = 光源本地 -Z（Light.h 约定）；u_LightDirType 存 +Z（指向光源），
            // 轴上着色点的 L（指向光源）与 +Z 同向，故取 dot(L, dir) —— 写 -L 会把光反投。
            float cosAngle = dot(L, u_LightDirType[idx].xyz);
            att *= smoothstep(u_LightSpot[idx].y, u_LightSpot[idx].x, cosAngle);
            float slot = u_LightSpot[idx].z;
            if (att > 0.0 && slot >= 0.0 && (flags & 32) != 0) {
                att *= SampleSpotShadow(int(slot + 0.5), v_WorldPos, n);
            }
        }
        sum += u_LightColorIntensity[idx].rgb * (u_LightColorIntensity[idx].w * att * ndl);
    }
    return sum;
}

void main() {
    vec4 base;
    if (pc.u_Layered > 0.5) {
        vec4 w = v_Weights;
        base = texture(u_Texture, v_UV * pc.u_LayerUvScale.x) * w.x
             + texture(u_Layer1, v_UV * pc.u_LayerUvScale.y) * w.y
             + texture(u_Layer2, v_UV * pc.u_LayerUvScale.z) * w.z
             + texture(u_Layer3, v_UV * pc.u_LayerUvScale.w) * w.w;
        base *= pc.u_Tint;
    } else {
        base = texture(u_Texture, v_UV) * pc.u_Tint;
    }
    // M15.4.2 alpha test：与 gl/mesh.frag 同口径。
    if (pc.u_AlphaCutoff >= 0.0 && base.a < pc.u_AlphaCutoff) {
        discard;
    }
    if (pc.u_ReceiveLight < 0.5) {
        FragColor = base;
        return;
    }
    // M15.6 渲染调试视图（u_Misc.w）：1 法线 / 2 深度 / 5 过绘制（0 = Lit）
    int debugView = int(u_Misc.w + 0.5);
    if (debugView == 1) {
        FragColor = vec4(normalize(v_Normal) * 0.5 + 0.5, 1.0);
        return;
    }
    if (debugView == 2) {
        float debugDepth = dot(v_WorldPos - u_CameraPosFlags.xyz, u_CameraForward.xyz);
        FragColor = vec4(vec3(clamp(1.0 - debugDepth / max(u_FogParams.w, 0.001), 0.0, 1.0)), 1.0);
        return;
    }
    if (debugView == 5) {
        FragColor = vec4(vec3(0.1), 1.0);
        return;
    }
    int flags = int(u_CameraPosFlags.w + 0.5);

    if ((flags & 1) == 0) {
        vec3 normal = normalize(v_Normal);
        if (!gl_FrontFacing) {
            normal = -normal;
        }
        const vec3 lightDir = normalize(vec3(0.45, 0.8, 0.35));
        float ndl = max(dot(normal, lightDir), 0.0);
        float light = 0.28 + 0.72 * ndl;
        FragColor = vec4(base.rgb * light, base.a);
        return;
    }

    vec3 color = base.rgb * ComputeLighting(flags);

    // M15.3.5 级联分界带可视化：按视空间深度平涂 4 级联颜色（红/橙/绿/蓝），
    // 尾部混合带在两级颜色间渐变；随相机与级联距离滑条实时变化。
    if (u_Misc.y > 0.5 && (flags & 16) != 0) {
        float viewDepth = dot(v_WorldPos - u_CameraPosFlags.xyz, u_CameraForward.xyz);
        int cascade = 0;
        if (viewDepth > u_CascadeSplits.x) cascade = 1;
        if (viewDepth > u_CascadeSplits.y) cascade = 2;
        if (viewDepth > u_CascadeSplits.z) cascade = 3;
        vec3 c0 = vec3(1.0, 0.25, 0.25);
        vec3 c1 = vec3(1.0, 0.65, 0.20);
        vec3 c2 = vec3(0.30, 0.95, 0.40);
        vec3 c3 = vec3(0.30, 0.60, 1.0);
        vec3 tint = (cascade == 0) ? c0 : ((cascade == 1) ? c1 : ((cascade == 2) ? c2 : c3));
        if (cascade < 3) {
            float split = (cascade == 0) ? u_CascadeSplits.x
                                         : ((cascade == 1) ? u_CascadeSplits.y : u_CascadeSplits.z);
            float blend = (cascade == 0) ? u_CascadeBlend.x
                                         : ((cascade == 1) ? u_CascadeBlend.y : u_CascadeBlend.z);
            if (blend > 0.0001 && viewDepth > split - blend) {
                float t = clamp((viewDepth - (split - blend)) / blend, 0.0, 1.0);
                vec3 nextTint = (cascade == 0) ? c1 : ((cascade == 1) ? c2 : c3);
                tint = mix(tint, nextTint, t);
            }
        }
        float luma = dot(color, vec3(0.299, 0.587, 0.114));
        color = tint * (0.35 + 0.85 * clamp(luma, 0.0, 1.0));
    }
    if ((flags & 2) != 0) {
        float dist = length(u_CameraPosFlags.xyz - v_WorldPos);
        int mode = int(u_FogColorMode.w + 0.5);
        float fogFactor = 0.0;
        if (mode == 1) {
            fogFactor = clamp((dist - u_FogParams.x) / max(u_FogParams.y - u_FogParams.x, 0.0001),
                              0.0, 1.0);
        } else if (mode == 2) {
            fogFactor = clamp(1.0 - exp(-u_FogParams.z * dist), 0.0, 1.0);
        }
        color = mix(color, u_FogColorMode.rgb, fogFactor);
    }
    FragColor = vec4(color, base.a);
}
