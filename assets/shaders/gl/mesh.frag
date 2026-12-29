#version 330 core

// 3D 网格片段着色器（OpenGL 版，M15.6）。
// 与 assets/shaders/vk/mesh.frag 逐行对应，只改绑定方式：
//   OpenGL：u_Texture 普通采样器、u_Tint / u_ReceiveLight / 选光下标普通 uniform、
//           LightingBlock 走 UBO binding 1；阴影图 u_ShadowCascade(unit 1) / u_ShadowSpot(unit 2)
//           为 compare 采样器（sampler2DArrayShadow，GL 纹理对象 compare 模式）；
//   Vulkan：采样器固定 set 0 / set 2、其余走 push constant、UBO 固定 set 1 / binding 0。
//
// 光照路径：
//   - flags bit0 = 0：兼容默认光（M14 原常量表达式，逐位回归旧场景）；
//   - flags bit0 = 1：LightStack 路径：太阳常驻 + 本地静态光库（64 盏）中按
//     u_LightSel0/1 选中的 K 盏（K = u_LightSel1.w）+ 天穹三色/常量环境 + 距离雾；
//   - flags bit4 = 1：主光 4 级联阴影（3x3 PCF + 级联尾部交叉淡出 + 斜率缩放 bias）；
//   - flags bit5 = 1：聚光阴影图集（按选中光源 shadowSlot 采样对应层）。

in vec3 v_Normal;
in vec2 v_UV;
in vec3 v_WorldPos;
in vec4 v_Weights;

uniform sampler2D u_Texture;
uniform sampler2D u_Layer1;
uniform sampler2D u_Layer2;
uniform sampler2D u_Layer3;
uniform sampler2DArrayShadow u_ShadowCascade;
uniform sampler2DArrayShadow u_ShadowSpot;
uniform vec4 u_Tint;
uniform vec4 u_LayerUvScale;    // M17.4：4 层 uvScale（layer0..3）
uniform float u_Layered;        // M17.4：> 0.5 时按顶点权重混合 4 层
uniform float u_ReceiveLight;   // M15.1.4：< 0.5 = 无光照直出 tint × 贴图（自发光口径）
uniform float u_AlphaCutoff;    // M15.4.2：< 0 关闭 alpha test；>= 0 时 alpha 低于阈值 discard
uniform vec4 u_LightSel0;       // M15.2：选中本地光下标 [0..3]
uniform vec4 u_LightSel1;       // M15.2：选中本地光下标 [4..6]，w = 选中数量

layout(std140) uniform LightingBlock {
    vec4 u_LightPosRange[64];      // 本地光库：xyz 位置，w 范围
    vec4 u_LightDirType[64];       // xyz 指向光源方向，w 类型（0 sun / 1 point / 2 spot）
    vec4 u_LightColorIntensity[64];// rgb 颜色，w 强度
    vec4 u_LightSpot[64];          // x cosInner, y cosOuter, z shadowSlot, w 选光偏置
    vec4 u_SunPosRange;            // 太阳常驻
    vec4 u_SunDirType;
    vec4 u_SunColorIntensity;
    vec4 u_SunSpot;
    vec4 u_AmbientSky[4];          // [0] 天顶，[1] 地平线，[2] 地面
    vec4 u_FogColorMode;           // rgb 雾色，w 模式（0 无 / 1 线性 / 2 指数）
    vec4 u_FogParams;              // x 线性起点，y 线性终点，z 指数密度
    vec4 u_CameraPosFlags;         // xyz 相机位置，w 标志位
    vec4 u_Misc;                   // x 环境强度，y 级联分界带调试，z 光库数量，w 调试视图（M15.6）
    mat4 u_CascadeVP[4];           // M15.3：4 级联光空间矩阵（GL 约定）
    vec4 u_CascadeSplits;          // 各级联远平面（视空间深度）
    vec4 u_CascadeBlend;           // 各级联尾部混合带宽度
    vec4 u_CameraForward;          // xyz 相机前向
    vec4 u_ShadowParams;           // x depthBias, y normalBias, z slopeBias, w z01 标志（1=VK）
    mat4 u_SpotVP[8];              // 聚光阴影图集 8 层矩阵
};

out vec4 FragColor;

const float kCascadeShadowSize = 2048.0;
const float kSpotShadowSize = 512.0;

int SelectedLightIndex(int slot) {
    if (slot == 0) return int(u_LightSel0.x + 0.5);
    if (slot == 1) return int(u_LightSel0.y + 0.5);
    if (slot == 2) return int(u_LightSel0.z + 0.5);
    if (slot == 3) return int(u_LightSel0.w + 0.5);
    if (slot == 4) return int(u_LightSel1.x + 0.5);
    if (slot == 5) return int(u_LightSel1.y + 0.5);
    return int(u_LightSel1.z + 0.5);
}

// 裁剪空间 z → 深度纹理比较参考值：GL 为 [-1,1] → [0,1]；VK 修正后已是 [0,1]。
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

// 主光级联选择 + 尾部交叉淡出（按视空间深度判定，与 CPU 切分口径一致）。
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
    // R2 验收修复：双面渲染（FaceCull::None）下从背面看时翻转法线，
    // 避免地形/薄片背面用正面法线受光产生黑线/阴影自遮蔽。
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

    int selectedCount = int(u_LightSel1.w + 0.5);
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
    if (u_Layered > 0.5) {
        vec4 w = v_Weights;
        base = texture(u_Texture, v_UV * u_LayerUvScale.x) * w.x
             + texture(u_Layer1, v_UV * u_LayerUvScale.y) * w.y
             + texture(u_Layer2, v_UV * u_LayerUvScale.z) * w.z
             + texture(u_Layer3, v_UV * u_LayerUvScale.w) * w.w;
        base *= u_Tint;
    } else {
        base = texture(u_Texture, v_UV) * u_Tint;
    }
    // M15.4.2 alpha test：遮罩材质走不透明深度写入，丢弃低 alpha 片段（叶片/栅格等）。
    if (u_AlphaCutoff >= 0.0 && base.a < u_AlphaCutoff) {
        discard;
    }
    if (u_ReceiveLight < 0.5) {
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

    // 兼容默认光：与 M14 mesh.frag 表达式逐项一致（无光照组件的旧场景逐位回归）。
    if ((flags & 1) == 0) {
        vec3 normal = normalize(v_Normal);
        if (!gl_FrontFacing) {
            normal = -normal;
        }
        const vec3 lightDir = normalize(vec3(0.45, 0.8, 0.35));   // 指向光源的方向（世界空间）
        float ndl = max(dot(normal, lightDir), 0.0);
        float light = 0.28 + 0.72 * ndl;                          // 环境光 + 漫反射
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

    // 距离雾（天穹环境里配置；线性 / 指数二选一）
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
