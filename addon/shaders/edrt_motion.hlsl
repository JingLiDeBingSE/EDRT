// EDRT: scene depth + previous/current frame matrices -> half-resolution screen velocity, debug visualization, and floral-style blur.

//

// Conventions (matching the game's cb1):

//   * ED view space is left-handed, +Z forward; depth is reversed-Z: depth 1 = near plane, viewZ = near / depth.

//   * Matrices are row-major with row vectors: clip = (v,1) * M, i.e. clip.x = v.x*M[0][0] + v.y*M[1][0] + v.z*M[2][0] + M[3][0].

//   * M_vs is already folded on the CPU side into "current view space -> previous frame clip space" (edrt::velocity_matrix),

//     so the shader no longer touches camera position or rotation.

//

// One file, four entry points: vs_fullscreen is shared by all three passes; ps_velocity / ps_debug / ps_blur each have one.

// The second pass only does debug visualization; when debug view is on, the CPU side doesn't dispatch the third pass.



// Register order must match the C++ views[]: t0 depth, t1 velocity, t2 stencil, t3 scene color copy.

Texture2D<float> scene_depth : register(t0);

Texture2D<float2> velocity_tex : register(t1);

// The 337 template has no self-ship data (measured: always 0 across the screen), so the predicate doesn't use it for now; the binding stays,

// and if ED restores the stencil bit in the future it can be wired straight back without changing the descriptor layout.

Texture2D<uint> scene_stencil : register(t2);

Texture2D<float4> scene_color : register(t3);



SamplerState depth_point : register(s0);    // depth sampled at the nearest texel; must not interpolate across edges

SamplerState linear_clamp : register(s1);   // shared by velocity upscaling and scene color blur: linear filter + clamp addressing



// Field-for-field aligned with MotionConstants in C++ passes.cpp (112 bytes / 28 32-bit values)

cbuffer EDRTConstants : register(b2)

{

    row_major float4x4 M_vs;  // current view space -> previous frame clip space

    float near_plane;         // camera near plane (meters)

    float tan_half_fov;       // tan(fovY / 2)

    float aspect;             // render aspect ratio

    float velocity_scale;     // overall velocity scale, for tuning the look

    float render_width;       // scene render width (pixels)

    float render_height;      // scene render height (pixels)

    float debug_view;         // 1 = draw velocity to the backbuffer (ps_blur ignores it)

    float blur_taps;          // upper bound on sample count; < 1 = CPU side skips the whole blur pass

    float blur_strength;      // multiplies the velocity vector once more; 0.5 is roughly a 180 deg shutter

    float cockpit_mask_meters;  // pixels closer than this in view space are treated as cockpit; velocity zeroed

    float pad0;                 // pad to a multiple of 16: 7 registers x 16 bytes

    float pad1;

};



struct VSOut

{

    float4 pos : SV_Position;

    float2 uv : TEXCOORD0;

};



// Fullscreen triangle: uv maps linearly to screen position; 0..1 is exactly the visible area

VSOut vs_fullscreen(uint id : SV_VertexID)

{

    VSOut o;

    o.uv = float2((id << 1) & 2, id & 2);

    o.pos = float4(o.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);

    return o;

}



// Per half-resolution pixel: reconstruct the view-space position from depth, project back to the previous frame with the folded matrix, and take the pixel displacement

float2 ps_velocity(VSOut i) : SV_Target
{
    float depth = scene_depth.SampleLevel(depth_point, i.uv, 0.0);

    // Near plane: a point on the camera plane has no screen displacement
    if (depth >= 0.99999)
    {
        return float2(0.0, 0.0);
    }

    // Infinity (starfield, depth 0): translation produces no displacement, but **rotation does** -- when the real camera turns, stars smear into star trails.
    // Passing a direction vector with w=0 through the same matrix applies only the rotation, dropping translation.
    if (depth <= 0.0)
    {
        const float3 ray = float3((2.0 * i.uv.x - 1.0) * tan_half_fov * aspect,
                                  (1.0 - 2.0 * i.uv.y) * tan_half_fov, 1.0);
        const float4 clip_inf = mul(float4(ray, 0.0), M_vs);
        if (abs(clip_inf.w) < 1e-9)
        {
            return float2(0.0, 0.0);
        }
        const float2 ndc_inf = clip_inf.xy / clip_inf.w;
        const float2 uv_prev_inf = float2(ndc_inf.x * 0.5 + 0.5, 0.5 - ndc_inf.y * 0.5);
        float2 velocity_inf = (uv_prev_inf - i.uv) * float2(render_width, render_height) * velocity_scale;
        if (any(isnan(velocity_inf)) || any(isinf(velocity_inf)))
        {
            return float2(0.0, 0.0);
        }
        return velocity_inf;
    }

    // The cockpit is masked by view-space distance (the 337 template has no self-ship data, always 0 across the screen, so only distance is left):
    // the dashboard and canopy frame are within 3 meters, exterior scenery is beyond 20 meters.
    float view_z = near_plane / depth;
    if (view_z < cockpit_mask_meters)
    {
        return float2(0.0, 0.0);
    }

    float3 v = float3((2.0 * i.uv.x - 1.0) * tan_half_fov * aspect * view_z,
                      (1.0 - 2.0 * i.uv.y) * tan_half_fov * view_z,
                      view_z);

    float4 clip = mul(float4(v, 1.0), M_vs);

    // The point lies on the previous frame's camera plane: the projection is meaningless
    if (abs(clip.w) < 1e-6)
    {
        return float2(0.0, 0.0);
    }

    float2 ndc = clip.xy / clip.w;
    float2 uv_prev = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);

    float2 velocity = (uv_prev - i.uv) * float2(render_width, render_height) * velocity_scale;

    if (any(isnan(velocity)) || any(isinf(velocity)))
    {
        return float2(0.0, 0.0);
    }

    return velocity;
}



// Debug view: 0.5 + 0.5 * clamp(velocity / 16, -1, 1). The divisor is 16 because with VelocityScale=1 real velocities are mostly 1-8 px, and dividing by 128 would make the whole screen look identical. Static pixels are neutral gray (0.5, 0.5, 0.5).

float4 ps_debug(VSOut i) : SV_Target

{

    float2 velocity = velocity_tex.SampleLevel(linear_clamp, i.uv, 0.0);

    float2 color = 0.5 + 0.5 * clamp(velocity / 16.0, -1.0, 1.0);

    return float4(color, 0.5, 1.0);

}



// floral's equal-weight box filter: take taps sample points equidistantly along the pixel's velocity vector and average.

// Sample points fall at the midpoint of each slice (k = 0.5, 1.5, ...), matching that shader in upstream main.cpp:

// A static pixel only samples its own center; a moving pixel covers the whole smear from 0 to velocity.

//

// sRGB: no manual encode/decode here. The copy shares the backbuffer's format; if the backbuffer is *_SRGB, the hardware

// decodes to linear when sampling and encodes back to sRGB when writing, so averaging happens in linear space. Upstream floral on Direct2D averages

// sRGB-encoded values; we follow the current backbuffer's hardware semantics to avoid double encoding darkening or brightening the image.

float4 ps_blur(VSOut i) : SV_Target

{

    float4 center = scene_color.SampleLevel(linear_clamp, i.uv, 0.0);

    if (!(blur_taps >= 1.0))

    {

        return center;  // the CPU doesn't enter this pass when BlurTaps=0; this line is only a fallback

    }



    float2 velocity = velocity_tex.SampleLevel(linear_clamp, i.uv, 0.0) * max(blur_strength, 0.0);

    if (any(isnan(velocity)) || any(isinf(velocity)))

    {

        return center;

    }



    // floral's skip predicate is Manhattan distance: sub-pixel jitter isn't worth an extra sample

    if (abs(velocity.x) + abs(velocity.y) < 0.5)

    {

        return center;

    }



    // About one tap per pixel; beyond the cap shorten the whole vector (velocity and sample count scale together), without cutting the smear's tail

    float samples = clamp(ceil(length(velocity)), 1.0, blur_taps);

    const float len = length(velocity);
    if (len > 128.0)
    {
        velocity *= 128.0 / len;
    }

    float2 stride = velocity / samples;

    float2 pixel = 1.0 / float2(render_width, render_height);



    float4 sum = 0.0;

    [loop] for (float k = 0.5; k < samples; k += 1.0)

    {

        sum += scene_color.SampleLevel(linear_clamp, i.uv + stride * k * pixel, 0.0);

    }

    return sum / samples;

}

