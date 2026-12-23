#include "spider.h"

#ifdef _WIN32

#define COBJMACROS
#include <windows.h>
#include <d3d11_1.h>
#include <stdio.h>

typedef Uint32 (*sdl3_get_props_fn)(void *object);
typedef void *(*sdl3_get_pointer_fn)(Uint32 props, const char *name, void *fallback);

static int g_ready = 0;
static int g_failed = 0;
static ID3D11Device1 *g_device = NULL;
static ID3D11DeviceContext *g_context = NULL;
static sdl3_get_props_fn p_texture_props = NULL;
static sdl3_get_pointer_fn p_get_pointer = NULL;

int spider_gpu_requested(void) {
  return spider_setting_bool("gpu", NULL);
}

void spider_gpu_prepare_sdl(void) {
  if (spider_gpu_requested()) {
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "direct3d11");
  }
}

static void fail(const char *why) {
  if (!g_failed) {
    spider_message(SPIDER_MSG_ERROR,
                   "gpu: %s; pages may stop updating. Run :set gpu false and restart.", why);
    spider_ui_flash("GPU painting failed, see :messages");
  }
  g_failed = 1;
  g_ready = 0;
}

int spider_gpu_init(SDL_Renderer *renderer) {
  if (!spider_gpu_requested() || g_ready || g_failed) {
    return g_ready;
  }
  HMODULE sdl3 = GetModuleHandleW(L"SDL3.dll");
  sdl3_get_props_fn renderer_props =
      sdl3 ? (sdl3_get_props_fn)(void *)GetProcAddress(sdl3, "SDL_GetRendererProperties") : NULL;
  p_texture_props =
      sdl3 ? (sdl3_get_props_fn)(void *)GetProcAddress(sdl3, "SDL_GetTextureProperties") : NULL;
  p_get_pointer =
      sdl3 ? (sdl3_get_pointer_fn)(void *)GetProcAddress(sdl3, "SDL_GetPointerProperty") : NULL;
  if (!renderer_props || !p_texture_props || !p_get_pointer) {
    spider_message(SPIDER_MSG_WARNING, "gpu: needs SDL3 (sdl2-compat); using normal painting");
    g_failed = 1;
    return 0;
  }
  ID3D11Device *device =
      p_get_pointer(renderer_props(renderer), "SDL.renderer.d3d11.device", NULL);
  if (!device) {
    spider_message(SPIDER_MSG_WARNING,
                   "gpu: needs SDL's direct3d11 renderer; using normal painting");
    g_failed = 1;
    return 0;
  }
  if (FAILED(ID3D11Device_QueryInterface(device, &IID_ID3D11Device1, (void **)&g_device))) {
    spider_message(SPIDER_MSG_WARNING, "gpu: Direct3D 11.1 is not available; using normal painting");
    g_failed = 1;
    return 0;
  }
  SDL_Texture *probe = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_BGRA32,
                                         SDL_TEXTUREACCESS_STATIC, 1, 1);
  void *probe_texture =
      probe ? p_get_pointer(p_texture_props(probe), "SDL.texture.d3d11.texture", NULL) : NULL;
  if (probe) {
    SDL_DestroyTexture(probe);
  }
  if (!probe_texture) {
    ID3D11Device1_Release(g_device);
    g_device = NULL;
    spider_message(SPIDER_MSG_WARNING,
                   "gpu: cannot reach SDL's Direct3D textures; using normal painting");
    g_failed = 1;
    return 0;
  }
  ID3D11Device1_GetImmediateContext(g_device, &g_context);
  g_ready = 1;
  spider_message(SPIDER_MSG_INFO, "gpu: pages are drawn through shared Direct3D 11 textures");
  return 1;
}

int spider_gpu_ready(void) {
  return g_ready && !g_failed;
}

int spider_gpu_paint(SDL_Renderer *renderer, SDL_Texture **slot, int *slot_w, int *slot_h,
                     const cef_accelerated_paint_info_t *info) {
  if (!spider_gpu_ready() || !info || !info->shared_texture_handle) {
    return 0;
  }
  ID3D11Texture2D *source = NULL;
  HRESULT opened = ID3D11Device1_OpenSharedResource1(g_device, info->shared_texture_handle,
                                                     &IID_ID3D11Texture2D, (void **)&source);
  if (FAILED(opened)) {
    char why[96];
    snprintf(why, sizeof(why), "cannot open Chromium's shared texture (0x%08lx)",
             (unsigned long)opened);
    fail(why);
    return 0;
  }
  D3D11_TEXTURE2D_DESC desc;
  ID3D11Texture2D_GetDesc(source, &desc);
  Uint32 format = info->format == CEF_COLOR_TYPE_RGBA_8888 ? SDL_PIXELFORMAT_RGBA32
                                                           : SDL_PIXELFORMAT_BGRA32;
  if (!*slot || *slot_w != (int)desc.Width || *slot_h != (int)desc.Height) {
    if (*slot) {
      SDL_DestroyTexture(*slot);
    }
    *slot = SDL_CreateTexture(renderer, format, SDL_TEXTUREACCESS_STATIC, (int)desc.Width,
                              (int)desc.Height);
    if (*slot) {
      SDL_SetTextureBlendMode(*slot, SDL_BLENDMODE_NONE);
    }
    *slot_w = (int)desc.Width;
    *slot_h = (int)desc.Height;
  }
  ID3D11Texture2D *target =
      *slot ? p_get_pointer(p_texture_props(*slot), "SDL.texture.d3d11.texture", NULL) : NULL;
  if (!target) {
    ID3D11Texture2D_Release(source);
    fail("cannot reach SDL's Direct3D texture");
    return 0;
  }
  ID3D11DeviceContext_CopyResource(g_context, (ID3D11Resource *)target, (ID3D11Resource *)source);
  ID3D11DeviceContext_Flush(g_context);
  ID3D11Texture2D_Release(source);
  return 1;
}

#else

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#define SPIDER_DRM_ARGB8888 0x34325241u
#define SPIDER_DRM_ABGR8888 0x34324241u
#define SPIDER_DRM_MOD_INVALID 0x00ffffffffffffffULL

static int g_ready = 0;
static int g_failed = 0;
static int g_modifiers = 0;
static EGLDisplay g_display = EGL_NO_DISPLAY;
static PFNEGLCREATEIMAGEKHRPROC p_create_image = NULL;
static PFNEGLDESTROYIMAGEKHRPROC p_destroy_image = NULL;
static PFNGLEGLIMAGETARGETTEXTURE2DOESPROC p_target_texture = NULL;
static SDL_Texture *g_scratch = NULL;
static int g_scratch_w = 0;
static int g_scratch_h = 0;

int spider_gpu_requested(void) {
  return spider_setting_bool("gpu", NULL);
}

void spider_gpu_prepare_sdl(void) {
  if (!spider_gpu_requested()) {
    return;
  }
  SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengles2");
  SDL_SetHint(SDL_HINT_VIDEO_X11_FORCE_EGL, "1");
}

int spider_gpu_init(SDL_Renderer *renderer) {
  if (!spider_gpu_requested() || g_ready || g_failed) {
    return g_ready;
  }
  SDL_RendererInfo info;
  if (SDL_GetRendererInfo(renderer, &info) != 0 || strcmp(info.name, "opengles2") != 0) {
    spider_message(SPIDER_MSG_WARNING, "gpu: renderer is %s, not opengles2; using CPU painting",
                   SDL_GetRendererInfo(renderer, &info) == 0 ? info.name : "unknown");
    g_failed = 1;
    return 0;
  }
  void *egl = dlopen("libEGL.so.1", RTLD_LAZY | RTLD_NOLOAD);
  if (!egl) {
    egl = dlopen("libEGL.so.1", RTLD_LAZY);
  }
  PFNEGLGETPROCADDRESSPROC get_proc =
      egl ? (PFNEGLGETPROCADDRESSPROC)dlsym(egl, "eglGetProcAddress") : NULL;
  EGLDisplay (*get_display)(void) =
      egl ? (EGLDisplay(*)(void))dlsym(egl, "eglGetCurrentDisplay") : NULL;
  const char *(*query)(EGLDisplay, EGLint) =
      egl ? (const char *(*)(EGLDisplay, EGLint))dlsym(egl, "eglQueryString") : NULL;
  if (!get_proc || !get_display || !query) {
    spider_message(SPIDER_MSG_WARNING, "gpu: libEGL not available; using CPU painting");
    g_failed = 1;
    return 0;
  }
  g_display = get_display();
  const char *ext = g_display != EGL_NO_DISPLAY ? query(g_display, EGL_EXTENSIONS) : NULL;
  if (!ext || !strstr(ext, "EGL_EXT_image_dma_buf_import")) {
    spider_message(SPIDER_MSG_WARNING,
                   "gpu: EGL_EXT_image_dma_buf_import missing; using CPU painting");
    g_failed = 1;
    return 0;
  }
  g_modifiers = strstr(ext, "EGL_EXT_image_dma_buf_import_modifiers") != NULL;
  p_create_image = (PFNEGLCREATEIMAGEKHRPROC)get_proc("eglCreateImageKHR");
  p_destroy_image = (PFNEGLDESTROYIMAGEKHRPROC)get_proc("eglDestroyImageKHR");
  p_target_texture =
      (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)get_proc("glEGLImageTargetTexture2DOES");
  if (!p_create_image || !p_destroy_image || !p_target_texture) {
    spider_message(SPIDER_MSG_WARNING, "gpu: EGLImage entry points missing; using CPU painting");
    g_failed = 1;
    return 0;
  }
  g_ready = 1;
  spider_message(SPIDER_MSG_INFO, "gpu: shared-texture painting enabled");
  return 1;
}

int spider_gpu_ready(void) {
  return g_ready && !g_failed;
}

static void fail(const char *why) {
  if (!g_failed) {
    spider_message(SPIDER_MSG_ERROR,
                   "gpu: %s; pages may stop updating. Run :set gpu false and restart.", why);
    spider_ui_flash("GPU painting failed, see :messages");
  }
  g_failed = 1;
}

int spider_gpu_paint(SDL_Renderer *renderer, SDL_Texture **slot, int *slot_w, int *slot_h,
                     const cef_accelerated_paint_info_t *info) {
  if (!spider_gpu_ready() || !info || info->plane_count < 1) {
    return 0;
  }
  int w = info->extra.coded_size.width;
  int h = info->extra.coded_size.height;
  if (w <= 0 || h <= 0) {
    return 0;
  }
  EGLAttrib attrs[64];
  int n = 0;
  attrs[n++] = EGL_WIDTH;
  attrs[n++] = w;
  attrs[n++] = EGL_HEIGHT;
  attrs[n++] = h;
  attrs[n++] = EGL_LINUX_DRM_FOURCC_EXT;
  attrs[n++] = info->format == CEF_COLOR_TYPE_RGBA_8888 ? SPIDER_DRM_ABGR8888
                                                        : SPIDER_DRM_ARGB8888;
  static const EGLint fd_keys[] = {EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE1_FD_EXT,
                                   EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE3_FD_EXT};
  static const EGLint offset_keys[] = {
      EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT,
      EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT};
  static const EGLint pitch_keys[] = {EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT,
                                      EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT};
  static const EGLint lo_keys[] = {
      EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT,
      EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT};
  static const EGLint hi_keys[] = {
      EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT,
      EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT};
  int planes = info->plane_count > 4 ? 4 : info->plane_count;
  for (int i = 0; i < planes; i++) {
    attrs[n++] = fd_keys[i];
    attrs[n++] = info->planes[i].fd;
    attrs[n++] = offset_keys[i];
    attrs[n++] = (EGLAttrib)info->planes[i].offset;
    attrs[n++] = pitch_keys[i];
    attrs[n++] = (EGLAttrib)info->planes[i].stride;
    if (g_modifiers && info->modifier != SPIDER_DRM_MOD_INVALID) {
      attrs[n++] = lo_keys[i];
      attrs[n++] = (EGLAttrib)(info->modifier & 0xffffffffu);
      attrs[n++] = hi_keys[i];
      attrs[n++] = (EGLAttrib)(info->modifier >> 32);
    }
  }
  attrs[n++] = EGL_NONE;
  EGLint attrs32[64];
  for (int i = 0; i < n; i++) {
    attrs32[i] = (EGLint)attrs[i];
  }
  EGLImageKHR image =
      p_create_image(g_display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attrs32);
  if (image == EGL_NO_IMAGE_KHR) {
    fail("eglCreateImageKHR rejected the dmabuf");
    return 0;
  }
  if (!g_scratch || g_scratch_w != w || g_scratch_h != h) {
    if (g_scratch) {
      SDL_DestroyTexture(g_scratch);
    }
    g_scratch = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
                                  w, h);
    g_scratch_w = w;
    g_scratch_h = h;
    if (g_scratch) {
      SDL_SetTextureBlendMode(g_scratch, SDL_BLENDMODE_NONE);
    }
  }
  SDL_Rect src = {0, 0, w, h};
  const cef_rect_t *visible = &info->extra.visible_rect;
  if (visible->width > 0 && visible->height > 0 && visible->x + visible->width <= w &&
      visible->y + visible->height <= h) {
    src.x = visible->x;
    src.y = visible->y;
    src.w = visible->width;
    src.h = visible->height;
  }
  if (!*slot || *slot_w != src.w || *slot_h != src.h) {
    if (*slot) {
      SDL_DestroyTexture(*slot);
    }
    *slot = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET,
                              src.w, src.h);
    *slot_w = src.w;
    *slot_h = src.h;
    if (*slot) {
      SDL_SetTextureBlendMode(*slot, SDL_BLENDMODE_NONE);
    }
  }
  if (!g_scratch || !*slot) {
    p_destroy_image(g_display, image);
    fail("could not create textures");
    return 0;
  }
  float tw = 0;
  float th = 0;
  if (SDL_GL_BindTexture(g_scratch, &tw, &th) != 0) {
    p_destroy_image(g_display, image);
    fail("SDL_GL_BindTexture failed");
    return 0;
  }
  p_target_texture(GL_TEXTURE_2D, (GLeglImageOES)image);
  SDL_GL_UnbindTexture(g_scratch);
  SDL_Texture *previous = SDL_GetRenderTarget(renderer);
  SDL_SetRenderTarget(renderer, *slot);
  SDL_RenderCopy(renderer, g_scratch, &src, NULL);
  SDL_SetRenderTarget(renderer, previous);
  SDL_RenderFlush(renderer);
  p_destroy_image(g_display, image);
  static int first = 1;
  if (first) {
    first = 0;
    spider_message(SPIDER_MSG_INFO, "gpu: first frame imported (%dx%d, %d plane%s)", w, h,
                   info->plane_count, info->plane_count == 1 ? "" : "s");
  }
  return 1;
}

#endif
