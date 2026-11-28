#version 450

// A moving light's shadow map: the distance from the light to what the face shows.
layout(location = 0) in float v_distance;
layout(location = 0) out vec4 out_distance;

void main()
{
    out_distance = vec4(v_distance, 0.0, 0.0, 0.0);
}
