# Native NVIDIA NGX (Linux Vulkan)

This directory contains the first stage of a native Linux NGX backend. It is
separate from the Windows-only Streamline integration.

Build with an NVIDIA DLSS SDK checkout:

```bash
scons platform=linuxbsd target=editor use_streamline=no \
  use_ngx=yes ngx_sdk_path=/path/to/NVIDIA-DLSS
```

The SDK path must contain:

- `include/nvsdk_ngx_vk.h`
- `lib/Linux_x86_64/libnvsdk_ngx.a`

At runtime, place the desired feature libraries from
`lib/Linux_x86_64/rel/` beside the Godot executable. Ray Reconstruction uses
`libnvidia-ngx-dlssd.so.*`.

The current stage:

- requests NGX's Vulkan instance and device extensions;
- initializes and shuts down NGX with Godot's Vulkan handles;
- queries and logs DLSS and Ray Reconstruction capability;
- leaves evaluation on the existing Streamline backend.

The next stage is an NGX implementation of `RendererRD::DLSSEffect` that creates
and evaluates `NVSDK_NGX_Feature_RayReconstruction` with the path tracer's
color, depth, motion-vector, albedo, normal/roughness, and hit-distance buffers.

The NVIDIA headers and libraries are proprietary and are not vendored into
Godot. Supplying `ngx_sdk_path` means accepting NVIDIA's RTX SDK license.
