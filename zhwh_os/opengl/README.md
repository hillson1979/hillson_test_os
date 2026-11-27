# OpenGL

zhwh_os embeds the TinyGL software rasterizer core under `src/tinygl` and
keeps its application-facing API and framebuffer integration in
`src/gl_context.c`. TinyGL is not linked to an X11, GLX, or host window backend.
The adapter obtains a back buffer from TinyGL and presents it through the
user graph ABI.

The copied TinyGL license and copyright notices are retained in
`src/tinygl/LICENCE`. The downloaded vendor package is not needed by either
build system.

Make builds the core as `libtinygl.a`; CMake builds it as `tinygl_core`. Both
keep TinyGL's standard entry points prefixed with `tgl_` internally so the
zhwh_os wrappers can initialize the rendering context and expose the project's
public OpenGL API.

Applications depend on OpenGL; OpenGL presents through the user graph syscall
ABI and must not link kernel graph objects directly.
