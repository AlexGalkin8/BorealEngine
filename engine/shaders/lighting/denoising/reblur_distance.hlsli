#ifndef BOREAL_REBLUR_DISTANCE_HLSLI
#define BOREAL_REBLUR_DISTANCE_HLSLI

// REBLUR default camera-depth scaling for diffuse and specular signals.
float reblurDistanceRange(float view_z)
{
    return 3.0 + 0.1 * view_z;
}

#endif // BOREAL_REBLUR_DISTANCE_HLSLI
