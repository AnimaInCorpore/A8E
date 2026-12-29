#version 300 es
precision mediump float;
uniform sampler2D u_sceneTex;
uniform vec2 u_sourceSize;
uniform vec2 u_outputSize;
in vec2 v_uv;
out vec4 outColor;

#define toLinear(c) pow(c, vec3(2.2))
#define toSrgb(c) pow(c, vec3(0.45454545))

const float TWO_PI = 6.2831853;

vec2 warp(vec2 uv){
  vec2 c = uv * 2.0 - 1.0;
  c *= vec2(1.0 + (c.y * c.y) * 0.020, 1.0 + (c.x * c.x) * 0.026);
  return c * 0.5 + 0.5;
}

// Gaussian weights of the previous, current and next sample.
vec3 weights(float offset, float scale){
  vec3 d = offset + vec3(1.0, 0.0, -1.0);
  return exp2(scale * d * d);
}

float scanline(float phase, float luminance){
  float beam = mix(1.20, 0.80, sqrt(luminance));
  float wave = max(0.0, 0.5 - 0.5 * cos(phase * TWO_PI));
  return mix(mix(0.82, 0.95, luminance), 1.0, pow(wave, beam));
}

vec3 shadowMask(vec2 cell){
  float phase = mod(cell.x + mod(cell.y, 2.0), 3.0);
  vec3 lit = vec3(
    step(phase, 0.5),
    step(0.5, phase) * step(phase, 1.5),
    step(1.5, phase)
  );
  return mix(vec3(0.96), vec3(1.005), lit);
}

float tubeCornerMask(vec2 uv){
  vec2 outPx = max(u_outputSize, 1.0);
  float radiusPx = clamp(min(outPx.x, outPx.y) * 0.07, 16.0, 90.0);
  float featherPx = clamp(radiusPx * 0.35, 3.0, 12.0);
  vec2 halfOut = outPx * 0.5;
  vec2 p = uv * outPx - halfOut;
  vec2 halfRect = max(halfOut - radiusPx - 0.5, 1.0);
  vec2 q = abs(p) - halfRect;
  float dist = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radiusPx;
  return 1.0 - smoothstep(-featherPx, featherPx, dist);
}

void main(){
  vec2 uv = warp(v_uv);
  if (uv.x <= 0.0 || uv.x >= 1.0 || uv.y <= 0.0 || uv.y >= 1.0) {
    outColor = vec4(0.0);
    return;
  }

  // The filters work on half pixels horizontally and on scan lines vertically.
  vec2 filterSize = u_sourceSize * vec2(2.0, 1.0);
  vec2 scale = u_outputSize / filterSize;
  vec2 pos = uv * filterSize;
  vec2 cell = floor(pos);
  float column = floor(cell.x * 0.5);
  float right = cell.x - column * 2.0; // 1.0 in the right half of a pixel

  vec2 px = 1.0 / u_sourceSize;
  float x = (column + 0.5) * px.x;
  float xNear = x + (right * 2.0 - 1.0) * px.x; // the neighbor next to this half
  float y = (cell.y + 0.5) * px.y;
  vec3 above = texture(u_sceneTex, vec2(x, y - px.y)).rgb;
  vec3 here = texture(u_sceneTex, vec2(x, y)).rgb;
  vec3 below = texture(u_sceneTex, vec2(x, y + px.y)).rgb;
  vec3 aboveNear = texture(u_sceneTex, vec2(xNear, y - px.y)).rgb;
  vec3 hereNear = texture(u_sceneTex, vec2(xNear, y)).rgb;
  vec3 belowNear = texture(u_sceneTex, vec2(xNear, y + px.y)).rgb;
  vec3 next = texture(u_sceneTex, vec2(x + px.x, y)).rgb;
  vec3 next2 = texture(u_sceneTex, vec2(x + px.x * 2.0, y)).rgb;
  vec3 aboveNext = texture(u_sceneTex, vec2(x + px.x, y - px.y)).rgb;

  // Beam shape: three half pixels, of which two always share one pixel, by
  // three scan lines, blended in linear light.
  vec2 offset = pos - cell - 0.5;
  vec3 wx = weights(offset.x, -1.15);
  float share = mix(wx.x, wx.z, right) / (wx.x + wx.y + wx.z);
  vec3 wy = weights(offset.y, mix(-1.6, -4.0, smoothstep(1.0, 3.0, scale.y)));
  wy /= wy.x + wy.y + wy.z;
  vec3 beam = toSrgb(
    mix(toLinear(above), toLinear(aboveNear), share) * wy.x +
    mix(toLinear(here), toLinear(hereNear), share) * wy.y +
    mix(toLinear(below), toLinear(belowNear), share) * wy.z
  );

  // Composite signal: luma smears over the next half pixels, chroma further
  // and into the next scan line, slightly desaturated.
  vec3 lumaRgb = beam * 0.86 + mix(here * 0.10 + next * 0.04, next * 0.14, right);
  vec3 chromaRgb = beam * 0.62 + mix(
    here * 0.20 + next * 0.16 + next2 * 0.02,
    next * 0.31 + next2 * 0.07,
    right
  );
  chromaRgb = mix(chromaRgb, mix(above, aboveNext, mix(0.2, 0.5, right)), 0.10) * 0.94;
  float luma = dot(lumaRgb, vec3(0.299, 0.587, 0.114));
  float u = dot(chromaRgb, vec3(-0.14713, -0.28886, 0.436));
  float v = dot(chromaRgb, vec3(0.615, -0.51499, -0.10001));
  vec3 color = clamp(
    luma + vec3(1.13983 * v, -0.39465 * u - 0.58060 * v, 2.03211 * u),
    0.0,
    1.0
  );

  // Scan lines, vignette and shadow mask scale the linear light.
  float strength = smoothstep(1.5, 3.5, scale.y);
  float luminance = clamp(dot(toLinear(color), vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
  vec2 d = uv * 2.0 - 1.0;
  vec3 light = vec3(
    mix(1.0, scanline(pos.y - cell.y, luminance), strength) *
    mix(1.0, 1.015, strength) *
    clamp(1.0 - 0.07 * dot(d, d), 0.0, 1.0)
  );
  float maskFade = smoothstep(4.0, 6.0, min(scale.x, scale.y));
  if (maskFade > 0.0) {
    light *= mix(vec3(1.0), shadowMask(floor(gl_FragCoord.xy / scale)), maskFade);
    light *= mix(1.0, 1.005, maskFade);
  }

  outColor = vec4(color * toSrgb(light), tubeCornerMask(uv));
}
