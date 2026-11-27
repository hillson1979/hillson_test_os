set(TINYGL_CORE_SOURCES
  src/tinygl/api.c src/tinygl/arrays.c src/tinygl/clear.c
  src/tinygl/clip.c src/tinygl/error.c src/tinygl/get.c
  src/tinygl/image_util.c src/tinygl/init.c src/tinygl/light.c
  src/tinygl/list.c src/tinygl/matrix.c src/tinygl/memory.c
  src/tinygl/misc.c src/tinygl/msghandling.c src/tinygl/select.c
  src/tinygl/specbuf.c src/tinygl/texture.c src/tinygl/vertex.c
  src/tinygl/zbuffer.c src/tinygl/zline.c src/tinygl/zdither.c
  src/tinygl/zmath.c src/tinygl/ztriangle.c src/tinygl/port/runtime.c
)
add_library(tinygl_core STATIC ${TINYGL_CORE_SOURCES})
add_library(opengl STATIC src/gl_context.c ../user/graph_user.c)
target_link_libraries(opengl PUBLIC tinygl_core)
target_include_directories(tinygl_core PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src/tinygl/port/include
  ${CMAKE_CURRENT_SOURCE_DIR}/src/tinygl
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_definitions(tinygl_core PRIVATE
  glClearColor=tgl_glClearColor glClear=tgl_glClear glEnable=tgl_glEnable
  glViewport=tgl_glViewport glMatrixMode=tgl_glMatrixMode glLoadIdentity=tgl_glLoadIdentity
  glPushMatrix=tgl_glPushMatrix glPopMatrix=tgl_glPopMatrix
  glTranslatef=tgl_glTranslatef glRotatef=tgl_glRotatef glFrustum=tgl_glFrustum
  glBegin=tgl_glBegin glEnd=tgl_glEnd glColor4f=tgl_glColor4f
  glTexCoord2f=tgl_glTexCoord2f glVertex3f=tgl_glVertex3f
  glGenTextures=tgl_glGenTextures glBindTexture=tgl_glBindTexture glTexImage2D=tgl_glTexImage2D
)
target_include_directories(opengl PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/../user
  PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src/tinygl/port/include
  ${CMAKE_CURRENT_SOURCE_DIR}/src/tinygl
)
target_compile_features(opengl PUBLIC c_std_99)
