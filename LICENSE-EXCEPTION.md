# Additional permission under GNU GPL version 3 section 7

Kestrel is licensed under the GNU General Public License, version 3 or (at your
option) any later version (see `LICENSE`), with the following additional
permission.

If you modify this Program, or any covered work, by linking or combining it
with any of the following libraries (or modified versions of them), containing
parts covered by the terms of their own licences:

- the Blackmagic Design Desktop Video / DeckLink SDK and drivers,
- the NVIDIA CUDA Toolkit and runtime,
- NVIDIA TensorRT,
- the NVIDIA Optical Flow SDK,
- the NVIDIA graphics driver and its Vulkan implementation,

the licensors of this Program grant you additional permission to convey the
resulting work. Corresponding Source for a non-source form of such a
combination shall not include the source code for the parts of those libraries
used, as well as that of the covered work.

You may remove this additional permission from your copies of Kestrel, in
whole or in part, as described in section 7 of the GNU GPL.

## Why

These libraries are needed for capture cards and GPU acceleration but are not
free software. Without this permission, a binary of Kestrel built with them
could not be shared under the GPL. Kestrel itself stays free software: anyone
who shares Kestrel, changed or not, must share its source under the same terms.

## Third-party code

The permission above can only be granted for code whose authors agree to it.
Code copied into Kestrel from other GPL projects does not carry it unless its
authors grant it too. Such code should
either come with that agreement, or live in a separate process that never links
with the libraries listed above (like the Python web UI, `ui/`).

The same goes for libraries. Ubuntu's FFmpeg is built with GPL parts, so
Kestrel's packages carry their own FFmpeg, built under the LGPL
(`scripts/build-ffmpeg.sh`). If you build Kestrel for yourself, the system's
FFmpeg is fine: the GPL's conditions on combining apply when you pass a build on.
If you do pass one on, build it with `scripts/build-packages.sh`.
