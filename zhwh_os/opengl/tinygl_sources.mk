TINYGL_CORE_SOURCES := \
  src/tinygl/api.c src/tinygl/arrays.c src/tinygl/clear.c \
  src/tinygl/clip.c src/tinygl/error.c src/tinygl/get.c \
  src/tinygl/image_util.c src/tinygl/init.c src/tinygl/light.c \
  src/tinygl/list.c src/tinygl/matrix.c src/tinygl/memory.c \
  src/tinygl/misc.c src/tinygl/msghandling.c src/tinygl/select.c \
  src/tinygl/specbuf.c src/tinygl/texture.c src/tinygl/vertex.c \
  src/tinygl/zbuffer.c src/tinygl/zline.c src/tinygl/zdither.c \
  src/tinygl/zmath.c src/tinygl/ztriangle.c \
  src/tinygl/port/runtime.c

TINYGL_OBJECTS := $(patsubst src/tinygl/%.c,tinygl-build/%.o,$(filter src/tinygl/%.c,$(TINYGL_CORE_SOURCES))) \
                  

tinygl-core: libtinygl.a

libtinygl.a: $(TINYGL_OBJECTS)
	$(AR) rcs $@ $^

tinygl-build/%.o: src/tinygl/%.c
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I src/tinygl/port/include -I src/tinygl -I include -I ../include -I ../user \
	  -DglClearColor=tgl_glClearColor -DglClear=tgl_glClear -DglEnable=tgl_glEnable \
	  -DglViewport=tgl_glViewport -DglMatrixMode=tgl_glMatrixMode -DglLoadIdentity=tgl_glLoadIdentity \
	  -DglPushMatrix=tgl_glPushMatrix -DglPopMatrix=tgl_glPopMatrix \
	  -DglTranslatef=tgl_glTranslatef -DglRotatef=tgl_glRotatef -DglFrustum=tgl_glFrustum \
	  -DglBegin=tgl_glBegin -DglEnd=tgl_glEnd -DglColor4f=tgl_glColor4f \
	  -DglTexCoord2f=tgl_glTexCoord2f -DglVertex3f=tgl_glVertex3f \
	  -DglGenTextures=tgl_glGenTextures -DglBindTexture=tgl_glBindTexture \
	  -DglTexImage2D=tgl_glTexImage2D -c $< -o $@
