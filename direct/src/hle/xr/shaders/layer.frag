#version 450
// One composition layer as one eye sees it (layer_shapes.h fills Layer):
// where the eye's ray meets the layer's surface, that point of its image.
// The result is premultiplied, for the blend factors ONE, ONE_MINUS_SRC_ALPHA.
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 result;
layout(set = 0, binding = 0) uniform sampler2DArray image;
layout(push_constant) uniform Layer {
    vec4 rotation;  // of the eye in the layer's space, a quaternion
    vec4 origin;    // the eye in the layer's space; w: the radius, 0 for an infinite one
    vec4 tangents;  // of the eye's field of view: left, right, up, down
    vec4 shape;     // see the cases below
    vec4 rect;      // the part of the image: offset and extent, 0..1
    vec4 scale;     // of the colour
    vec4 bias;
    ivec4 info;     // shape, first array layer, flags, blend factors (source, destination << 4)
};
const int kQuad = 0, kCylinder = 1, kEquirect = 2, kCube = 3, kProjection = 4;
const int kNoEdgeU = 1, kNoEdgeV = 2, kFlip = 4, kOpaque = 8;
const float kPi = 3.14159265358979;

vec3 rotate(vec4 q, vec3 v) { return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v); }

// Where the ray leaves a sphere or, without y, a cylinder around the origin.
bool leave(vec3 o, vec3 d, float radius, out vec3 p) {
    const float a = dot(d, d), b = dot(o, d), c = dot(o, o) - radius * radius;
    const float root = b * b - a * c;
    const float t = (-b + sqrt(max(root, 0.0))) / a;
    p = vec3(t);
    return root >= 0.0 && t > 0.0;
}

float factor(int f, float alpha) { return f == 0 || f == 5 ? 0.0 : f == 2 ? alpha : f == 3 ? 1.0 - alpha : 1.0; }

void main() {
    const vec3 d = rotate(rotation, vec3(mix(tangents.x, tangents.y, at.x), mix(tangents.z, tangents.w, at.y), -1.0));
    const vec3 o = origin.xyz;
    const float radius = origin.w;
    bool hit = true;
    vec2 uv = vec2(0.0);
    float wrap = 0.0, slice = 0.0;  // how much u jumps behind the viewer
    vec3 p = d;
    if (info.x == kQuad) {  // shape: width, height; seen from the front only
        const float t = -o.z / d.z;
        hit = o.z > 0.0 && t > 0.0;
        p = o + d * t;
        uv = vec2(p.x / shape.x + 0.5, 0.5 - p.y / shape.y);
    } else if (info.x == kCylinder) {  // shape: central angle, aspect ratio
        float r = radius;
        if (radius > 0.0) {
            hit = leave(vec3(o.x, 0.0, o.z), vec3(d.x, 0.0, d.z), radius, p);
            p = o + d * p;
        } else {
            r = length(d.xz);
        }
        wrap = 2.0 * kPi / shape.x;
        uv = vec2(atan(p.x, -p.z) / shape.x + 0.5, 0.5 - p.y * shape.y / (r * shape.x));
    } else if (info.x == kEquirect) {  // shape: scale and bias of u, v over the whole sphere
        if (radius > 0.0) {
            hit = leave(o, d, radius, p);
            p = o + d * p;
        }
        wrap = shape.x;
        uv = vec2(atan(p.x, -p.z) / (2.0 * kPi) + 0.5, 0.5 - atan(p.y, length(p.xz)) / kPi) * shape.xy + shape.zw;
    } else if (info.x == kProjection) {  // shape: the image's tangents; a picture at infinity
        hit = d.z < 0.0;
        const vec2 t = d.xy / -d.z;
        uv = vec2((t.x - shape.x) / (shape.y - shape.x), (t.y - shape.z) / (shape.w - shape.z));
    } else {  // a cube map's faces: +x -x +y -y +z -z, as graphics APIs lay them out
        const vec3 m = abs(d);
        vec3 f;
        if (m.x >= m.y && m.x >= m.z) f = d.x > 0.0 ? vec3(-d.z, -d.y, m.x) : vec3(d.z, -d.y, m.x);
        else if (m.y >= m.z) f = d.y > 0.0 ? vec3(d.x, d.z, m.y) : vec3(d.x, -d.z, m.y);
        else f = d.z > 0.0 ? vec3(d.x, -d.y, m.z) : vec3(-d.x, -d.y, m.z);
        slice = m.x >= m.y && m.x >= m.z ? (d.x > 0.0 ? 0.0 : 1.0) : m.y >= m.z ? (d.y > 0.0 ? 2.0 : 3.0) : (d.z > 0.0 ? 4.0 : 5.0);
        uv = f.xy / f.z * 0.5 + 0.5;
    }
    vec2 dx = dFdx(uv), dy = dFdy(uv);
    if (wrap > 0.0) {
        dx.x -= round(dx.x / wrap) * wrap;
        dy.x -= round(dy.x / wrap) * wrap;
    }
    if (info.x == kCube) {  // the derivatives of another face are none
        dx = clamp(dx, -0.01, 0.01);
        dy = clamp(dy, -0.01, 0.01);
    }
    // The border of the layer, as wide as a pixel.
    const vec2 edge = min(uv, 1.0 - uv) / max(abs(dx) + abs(dy), vec2(1e-6)) + 0.5;
    float cover = hit ? 1.0 : 0.0;
    if ((info.z & kNoEdgeU) == 0) cover *= clamp(edge.x, 0.0, 1.0);
    if ((info.z & kNoEdgeV) == 0) cover *= clamp(edge.y, 0.0, 1.0);
    if ((info.z & kFlip) != 0) uv.y = 1.0 - uv.y;
    const vec2 half_texel = 0.5 / vec2(textureSize(image, 0).xy);
    const vec2 from = rect.xy + half_texel, to = max(rect.xy + rect.zw - half_texel, from);
    vec4 c = textureGrad(image, vec3(clamp(rect.xy + uv * rect.zw, from, to), float(info.y) + slice), dx * rect.zw, dy * rect.zw);
    if ((info.z & kOpaque) != 0) c.a = 1.0;
    const int source = info.w & 15, destination = info.w >> 4;
    // Scale and bias are for colours without the alpha in them.
    const bool premultiplied = source != 2 && c.a > 0.0;
    if (premultiplied) c.rgb /= c.a;
    c = clamp(c * scale + bias, 0.0, 1.0);
    if (premultiplied) c.rgb *= c.a;
    result = vec4(c.rgb * factor(source, c.a), 1.0 - factor(destination, c.a)) * cover;
}
