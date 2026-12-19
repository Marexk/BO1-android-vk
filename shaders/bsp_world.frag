#version 450

layout(constant_id = 0) const float kAlphaCutoff = 0.0;
layout(constant_id = 1) const int   kBlendMode   = 0; // 0=opaque/atest, 1=alpha, 2=additive, 3=multiply

layout(set = 0, binding = 0) uniform sampler2D uDiffuse;
layout(set = 0, binding = 1) uniform sampler2D uNormal;
layout(set = 0, binding = 2) uniform sampler2D uSpecular;
layout(set = 1, binding = 0) uniform sampler2D uLightmap;
layout(set = 2, binding = 0) uniform samplerCube uReflectionProbe;

struct GpuLight {
    vec4 posRadius;   // xyz = world pos, w = radius
    vec4 colorInt;    // rgb = linear color, w = intensity
    vec4 dirCosOuter; // xyz = spot dir, w = cosHalfFovOuter (<= -1.5 = omni)
    vec4 spotParams;  // x = cosHalfFovInner, y = exponent
};

layout(set = 3, binding = 0) uniform LightBlock {
    uvec4 meta; // x = lightCount
    GpuLight lights[12];
    vec4 lightGains;
    vec4 materialGains;
} uLights;

layout(push_constant) uniform PushConstants {
    mat4 mvp;
    vec4 camPos;          // xyz = camera position, w = fogStart
    vec4 filmTint;        // rgb = mid/light tint, a = filmEnable blend (0..1)
    vec4 filmParams;      // x = saturation, y = contrast, z = bleach, w = fogMaxOpacity
    vec4 fogColorDensity; // rgb = fog color (sRGB), a = fog density (1 / halfwayDist)
} pc;

layout(location = 0) in vec3 fragColor;
layout(location = 1) in vec3 fragNormal;
layout(location = 2) in vec2 fragUv;
layout(location = 3) in float fragDist;
layout(location = 4) in vec3 fragViewDir;
layout(location = 5) in vec2 fragLmUv;
layout(location = 6) in vec4 fragTangent;
layout(location = 7) in vec3 fragWorldPos;

layout(location = 0) out vec4 outColor;

vec2 normalXY(vec4 sampleValue) {
    return (sampleValue.b > 0.45 && sampleValue.a > 0.98 ? sampleValue.rg : sampleValue.ag) * 2.0 - 1.0;
}

void main() {
    uint debug = uLights.meta.w;
    if (fragLmUv.x < -3.5) {
        // Vertical tagged box FX. Feather the edges to avoid opaque quad silhouettes.
        bool marker = fragLmUv.x < -4.5;
        float h = 1.0 - fragUv.y;
        float x = (fragUv.x - 0.5) * 2.0;
        float width = marker ? 0.48 : 0.48 + 0.5*h;
        float mask = exp(-3.0*x*x/(width*width)) * (1.0-smoothstep(0.8,1.0,abs(x)));
        float fade = smoothstep(0.0,0.035,h) * (1.0-smoothstep(marker ? 0.75 : 0.05,1.0,h));
        outColor = vec4(fragColor * uLights.lightGains.w, mask * fade * (marker ? 0.24 : 0.52));
        return;
    }
    if (fragLmUv.x < -2.5) {
        // Depth-tested outdoor radiance, seen only through real openings.
        float height = clamp(-normalize(fragViewDir).z, 0.0, 1.0);
        vec3 sky = mix(vec3(9.5,8.7,7.2),vec3(6.8,8.0,10.0),height);
        outColor = vec4(sky * uLights.materialGains.z,1);
        return;
    }
    bool water = abs(fragTangent.w) > 3.5;
    vec4 tex;
    if (water) {
        // Water materials store linear near/far colors rather than a color image.
        vec4 nearColor = texelFetch(uDiffuse, ivec2(0,0), 0);
        vec3 farColor = texelFetch(uDiffuse, ivec2(1,0), 0).rgb;
        tex = vec4(sqrt(mix(nearColor.rgb, farColor, smoothstep(0.0, 2048.0, fragDist))), nearColor.a);
    } else {
        tex = texture(uDiffuse, fragUv);
    }
    if (kAlphaCutoff > 0.0 && tex.a < kAlphaCutoff) discard;

    // Authentic BO1 exponential fog (rb_fog.cpp: density = 1 / halfwayDist -> exp2(-d * density))
    float fogStart   = max(pc.camPos.w, 0.0);
    float fogDensity = max(pc.fogColorDensity.a, 0.0);
    float fogMaxOp   = clamp(pc.filmParams.w, 0.0, 1.0);
    float fogDist    = max(0.0, fragDist - fogStart);
    float fogAmount  = clamp(1.0 - exp2(-fogDist * fogDensity), 0.0, fogMaxOp);

    // Multiplicative decals (scorch, dirt, stained glass): blend smoothly toward neutral 1.0 with fog
    if (kBlendMode == 3) {
        vec3 mulCol = mix(vec3(1.0), tex.rgb, tex.a * (1.0 - fogAmount));
        outColor = vec4(mulCol, 1.0);
        return;
    }

    vec3 albedo = tex.rgb * tex.rgb;
    bool scroll = !water && abs(fragTangent.w) > 2.5;
    bool emissive = !water && !scroll && abs(fragTangent.w) > 1.5 && kBlendMode == 0;
    if (debug == 1u) { outColor = vec4(albedo,tex.a); return; }
    if (debug == 3u) albedo = vec3(1);
    if (scroll) {
        // The inactive pad has a diffuse base plus two scroll textures.
        // Keep the ring dim so the white specular mask cannot turn it into a mirror.
        vec3 base = albedo * vec3(0.055,0.075,0.105);
        vec3 effect = vec3(0);
        if (uLights.meta.z != 0u) {
            float t = uLights.materialGains.w;
            vec3 mask = texture(uNormal,fragUv).rgb;
            vec3 layer = texture(uSpecular,fragUv + vec2(0.0, t*0.02)).rgb;
            effect = (mask*0.035 + mask*layer*0.10) * uLights.lightGains.w;
        }
        outColor = vec4(debug == 4u ? effect : base + effect,1);
        return;
    }
    if (!water && (fragLmUv.x < -1.5 || kBlendMode == 2)) {
        vec3 glow = albedo * fragColor * (kBlendMode == 2 ? 1.4 : 2.8);
        if (emissive) glow += albedo * tex.a * 4.8;
        vec3 fog = kBlendMode == 2 ? vec3(0) : pc.fogColorDensity.rgb * pc.fogColorDensity.rgb;
        outColor = vec4(mix(glow * uLights.lightGains.w, fog, fogAmount), tex.a);
        return;
    }

    const float exposure = 0.36;
    vec3 Ng = normalize(fragNormal);
    vec3 N = Ng;
    if (uLights.meta.y != 0u) {
        vec3 T = fragTangent.xyz - Ng * dot(Ng, fragTangent.xyz);
        T = length(T) > 0.001 ? normalize(T) :
            normalize(cross(abs(Ng.z) < 0.99 ? vec3(0,0,1) : vec3(1,0,0), Ng));
        vec3 B = cross(Ng,T) * (fragTangent.w < 0.0 ? -1.0 : 1.0);
        vec2 xy;
        if (water) {
            vec4 speed = round(texelFetch(uDiffuse, ivec2(1,1), 0) * 10.0) * 0.01;
            float t = uLights.materialGains.w;
            vec2 coarse = normalXY(texture(uNormal, fragUv + t * speed.xy));
            vec2 fine = normalXY(texture(uSpecular, fragUv * 4.0 - t * speed.zw));
            xy = (coarse + fine) * 0.5;
        } else {
            xy = normalXY(texture(uNormal, fragUv));
        }
        N = normalize(T * xy.x + B * xy.y + Ng * sqrt(max(1.0-dot(xy,xy),0.001)));
    }
    if (debug == 2u) { outColor=vec4(N*0.5+0.5,tex.a); return; }
    if (debug == 4u) {
        outColor=vec4(emissive ? albedo * tex.a * 4.8 * uLights.lightGains.w : vec3(0),tex.a);
        return;
    }
    vec3 V = normalize(fragViewDir);
    vec4 specMap = vec4(0);
    if (uLights.materialGains.x > 0.0) {
        if (water) {
            specMap = texelFetch(uDiffuse, ivec2(0,1), 0);
            specMap.rgb = sqrt(specMap.rgb);
        } else {
            specMap = texture(uSpecular, fragUv);
        }
    }
    vec3 spec = specMap.rgb * specMap.rgb * uLights.materialGains.x;
    float gloss = clamp(specMap.a,0.06,1.0);
    float power = exp2(gloss * 7.0 + 2.0);
    float mask = max(spec.r,max(spec.g,spec.b));
    float fresnel = pow(1.0-max(dot(N,V),0.0),4.0);
    vec3 env = vec3(0);
    if (uLights.materialGains.y > 0.0 && (mask > 0.025 || kBlendMode == 1)) {
        vec3 probe = texture(uReflectionProbe,reflect(-V,N)).rgb;
        env = probe * probe * exposure * uLights.materialGains.y;
    }
    vec3 reflection = env * spec * (0.25+0.75*fresnel) * (0.15+0.85*gloss);
    vec3 diffuse = vec3(0), highlight = vec3(0);
    for (uint i=0u; i<min(uLights.meta.x,12u); ++i) {
        GpuLight light = uLights.lights[i];
        vec3 delta = light.posRadius.xyz - fragWorldPos;
        float r = light.posRadius.w;
        float d2 = dot(delta,delta);
        if (r <= 0.0 || d2 >= r*r) continue;
        float d = sqrt(max(d2,0.0001));
        vec3 L = delta / d;
        float ndl = max(dot(N,L),0.0);
        if (ndl <= 0.001) continue;
        float atten = clamp(1.0-d/r,0.0,1.0);
        atten *= atten;
        if (light.dirCosOuter.w > -1.5)
            atten *= smoothstep(light.dirCosOuter.w,light.spotParams.x,dot(-L,normalize(light.dirCosOuter.xyz)));
        vec3 radiance = light.colorInt.rgb * (light.colorInt.w * atten * exposure * uLights.lightGains.z);
        diffuse += radiance * ndl;
        if (mask > 0.01)
            highlight += radiance * spec * pow(max(dot(N,normalize(L+V)),0.0),power) * (0.35+gloss*1.6);
    }

    vec3 key = normalize(vec3(0.42,0.34,0.84));
    float shine = pow(max(dot(N,normalize(key+V)),0.0),power);
    vec3 lit;
    float alpha = tex.a;
    if (fragLmUv.x >= 0.0) {
        vec3 lm = texture(uLightmap,fragLmUv).rgb;
        vec3 baked = lm * lm * 16.0 * exposure * uLights.lightGains.x + vec3(0.0006,0.0007,0.0009);
        float relief = clamp(0.75+0.25*dot(N,normalize(Ng+key*0.35)),0.5,1.28);
        lit = albedo * mix(vec3(1),fragColor,0.55) * (baked*relief+diffuse)
            + spec * shine * (0.2+gloss*1.2) * baked + highlight
            + reflection * clamp(dot(baked+diffuse,vec3(0.9))+0.12,0.05,1.3);
        if (!water && kBlendMode == 1 && uLights.materialGains.y > 0.0) {
            vec3 glass = env * (0.35+0.95*fresnel) * (0.55+0.45*gloss);
            alpha = clamp(alpha*0.35+0.08+fresnel*0.2+dot(glass,vec3(0.299,0.587,0.114))*0.85,0.08,0.65);
            lit = lit*0.5 + glass;
        }
    } else {
        vec3 grid = max(fragColor * fragColor * 4.0, vec3(0.085,0.085,0.095)) * exposure * uLights.lightGains.y;
        // Grid already averages 56 incident directions. Modulate around that
        // ambient level rather than shadowing the indirect term a second time.
        float fill = 0.88 + 0.24 * max(dot(N,key),0.0) + 0.12 * N.z;
        lit = albedo * (grid*fill+diffuse) + spec * shine * (0.25+gloss*1.4) * grid
            + highlight + reflection * (0.4+0.8*mask) * clamp(dot(grid+diffuse,vec3(1))+0.15,0.06,1.3);
    }
    if (emissive) lit += albedo * tex.a * 4.8 * uLights.lightGains.w;
    outColor = vec4(mix(lit,pc.fogColorDensity.rgb*pc.fogColorDensity.rgb,fogAmount),alpha);
}
