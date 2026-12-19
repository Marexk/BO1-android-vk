#version 450
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;
layout(binding=0) uniform sampler2D source;
layout(binding=1) uniform sampler2D glow;
layout(push_constant) uniform Params {
    vec4 bands[3];
    vec4 contrastMix;
    vec3 bleach;
    uint edges;
    int mode;
    float strength, threshold, spread;
    float exposure, saturation, contrast, vignette;
    float rays, sharp;
    int debug;
    float unused;
} pc;

vec3 sampleAt(vec2 offset) { return texture(source, uv + offset).rgb; }

void main() {
    vec2 d = 1.0 / vec2(textureSize(source, 0));
    if (pc.mode == 0) {
        vec3 c = (sampleAt(d) + sampleAt(-d) + sampleAt(vec2(d.x,-d.y))
                  + sampleAt(vec2(-d.x,d.y))) * 0.25;
        float peak = max(c.r,max(c.g,c.b));
        float knee = clamp(peak - pc.threshold + 0.35, 0.0, 0.7);
        color = vec4(c * max(knee*knee/1.4, peak-pc.threshold) / max(peak,0.001), 1);
        return;
    }
    if (pc.mode < 3) {
        vec2 stepUV = pc.mode == 1 ? vec2(d.x,0) : vec2(0,d.y);
        stepUV *= pc.spread;
        vec3 c = sampleAt(vec2(0)) * 0.227027;
        c += (sampleAt(stepUV*1.384615)+sampleAt(-stepUV*1.384615))*0.316216;
        c += (sampleAt(stepUV*3.230769)+sampleAt(-stepUV*3.230769))*0.070270;
        // Scatter only very bright, visible sources. Work at quarter resolution.
        if (pc.mode == 2 && pc.rays > 0.0) {
            vec2 dir = (vec2(0.5,0.12)-uv)*0.24;
            vec3 shafts = vec3(0);
            for (int i=1;i<=8;++i) {
                float f = float(i)/8.0;
                vec3 bright = sampleAt(dir*f);
                shafts += max(bright-vec3(1.2),vec3(0))*(1.0-f*0.75);
            }
            c += shafts * (pc.rays * 0.038) * vec3(1.0,0.90,0.72);
        }
        color = vec4(c,1);
        return;
    }
    vec3 lit = sampleAt(vec2(0));
    if (pc.debug == 1 || pc.debug == 2) {
        color = vec4(pc.debug == 1 ? sqrt(max(lit,vec3(0))) : lit,1);
        return;
    }
    if (pc.sharp > 0.0 && pc.debug == 0) {
        vec3 avg = 0.25 * (sampleAt(vec2(d.x,0)) + sampleAt(vec2(-d.x,0))
                         + sampleAt(vec2(0,d.y)) + sampleAt(vec2(0,-d.y)));
        lit = max(vec3(0),lit + clamp(lit-avg,-0.5*lit,0.5*lit)*pc.sharp);
    }
    vec3 halo = pc.strength > 0 ? texture(glow,uv).rgb * pc.strength : vec3(0);
    if (pc.debug == 5) lit = halo;
    if (pc.debug == 0) lit = (lit + halo) * pc.exposure;
    // Filmic ACES tone mapping (in linear HDR space)
    lit = (lit * (2.51 * lit + 0.03)) / (lit * (2.43 * lit + 0.59) + 0.14);

    // Three VisionSet ranges, interpolated using the map's feather widths.
    if (pc.contrastMix.w > 0.001 && pc.debug == 0) {
        float luma = dot(lit,vec3(0.2126,0.7152,0.0722));
        vec4 e = unpackUnorm4x8(pc.edges);
        float low = 1.0-smoothstep(e.x,max(e.y,e.x+0.001),luma);
        float high = smoothstep(e.z,max(e.w,e.z+0.001),luma);
        vec3 weight = vec3(low,max(0.0,1.0-low-high),high);
        vec4 band = pc.bands[0]*weight.x+pc.bands[1]*weight.y+pc.bands[2]*weight.z;
        vec3 graded = mix(vec3(luma),lit,band.a);
        graded = (graded*band.rgb-0.5)*dot(pc.contrastMix.rgb,weight)+0.5;
        graded = mix(graded,vec3(luma)*band.rgb,dot(pc.bleach,weight)*0.45);
        lit = mix(lit,max(graded,vec3(0)),pc.contrastMix.w);
    }
    if (pc.debug == 0) {
        float luma = dot(lit,vec3(0.2126,0.7152,0.0722));
        lit = mix(vec3(luma),lit,pc.saturation);
        lit = (lit - 0.18) * pc.contrast + 0.18;
        vec2 q = uv*2.0-1.0;
        lit *= 1.0 - pc.vignette * smoothstep(0.22,1.9,dot(q,q));
    }
    color = vec4(sqrt(max(lit,vec3(0))),1);
}
