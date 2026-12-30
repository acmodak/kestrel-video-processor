# ArtCNN shaders

`ArtCNN_C4F16.glsl` and `ArtCNN_C4F32.glsl`, unchanged from
https://github.com/Artoriuz/ArtCNN (folder `GLSL`) at commit `0837e53`.
MIT licence: see `LICENSE` and the notice at the top of each file.

They double the size of a picture's luma plane with a small neural network.
Kestrel builds them into `kestreld` (`src/gpu/ai_upscaler.cpp`) for the setting
`scaling.ai_upscaler`.
