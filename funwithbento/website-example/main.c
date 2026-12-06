#define BENTO_IMPLEMENTATION
#include "../bento/bento.h"
#include <SDL3/SDL.h>
#include <mach-o/getsect.h>
#include <mach-o/ldsyms.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *allocate(void *user, SKDLength size, SKDLength align) {
  (void)user;
  void *p;
  return posix_memalign(&p, align < sizeof(void *) ? sizeof(void *) : align,
                        size)
             ? NULL
             : p;
}

static void *resize(void *user, void *old, SKDLength from, SKDLength to,
                    SKDLength align) {
  void *p = allocate(user, to, align);
  if (p && old) {
    memcpy(p, old, from < to ? from : to);
    free(old);
  }
  return p;
}

static void release(void *user, void *p, SKDLength size, SKDLength align) {
  (void)user;
  (void)size;
  (void)align;
  free(p);
}

static SKDBool random_bytes(void *user, void *p, SKDLength size) {
  (void)user;
  arc4random_buf(p, size);
  return true;
}

static void diagnostic(void *user, const SKDDiagnostic *d) {
  (void)user;
  fprintf(stderr, "%.*s:%u:%u: %.*s\n", (int)skd_string_length(d->file),
          skd_slice_data(d->file), d->line, d->column,
          (int)skd_string_length(d->message), skd_slice_data(d->message));
}

int main(void) {
  unsigned long std_size;
  SKDUint8 *std =
      getsectiondata(&_mh_execute_header, "__TEXT", "__bento_std", &std_size);
  if (!std) {
    fprintf(stderr,
            "build with -Wl,-sectcreate,__TEXT,__bento_std,std.bento\n");
    return 1;
  }
  SKDAllocator heap = {allocate, resize, release, NULL};
  SKDRandom random = {random_bytes, NULL};
  SKDSystem system = {.allocator = &heap, .random = &random};
  SKDReporter reporter = {diagnostic, NULL};
  SKDContext ctx;
  if (!skd_context_init(&ctx, &system, &reporter))
    return 1;

  // Compile std first, so hello.bento can import its smoothstep function.
  size_t shader_size;
  void *shader = SDL_LoadFile("hello.bento", &shader_size);
  if (!shader)
    goto sdl_error;
  SKDString names[] = {SKD_STRING("std.bento"), SKD_STRING("hello.bento")};
  SKDString sources[] = {skd_string_make(std, std_size),
                         skd_string_make(shader, shader_size)};
  SKDIRModule modules[2], linked;
  const SKDIRModule *inputs[] = {&modules[0], &modules[1]};
  for (int i = 0; i < 2; ++i) {
    BTOAST ast;
    BTOParser parser;
    bto_ast_init(&ast, &ctx);
    bto_parse_init(&parser, &ast);
    skd_ir_module_init(&modules[i], &ctx);
    if (bto_parse(&parser, names[i], sources[i], &ctx) ||
        bto_sema(&ast, (SKDIRModules){inputs, i}, &modules[i], NULL, &ctx))
      return 1;
    bto_ast_fini(&ast);
  }
  SDL_free(shader);
  skd_ir_module_init(&linked, &ctx);
  SKDEvalOptions eval = skd_eval_default_options();
  SKDBufferStream output;
  SKDStream *out = skd_buffer_stream_init(&output, &ctx, &heap);
  SKDString lib;
  SKDGenOptions gen = skd_gen_default_options();
  gen.opt = SKD_OPT_ALL;
  if (skd_link(&linked, inputs, 2, &eval, &ctx) ||
      skd_gen(SKD_STRING("AIR"), &linked, &gen, out, &ctx) ||
      skd_buffer_stream_result(&output, &lib))
    return 1;

  // Pass the metallib bytes directly to Metal through SDL's C API.
  if (!SDL_Init(SDL_INIT_VIDEO))
    goto sdl_error;
  SDL_GPUDevice *gpu = SDL_CreateGPUDevice(
      SDL_GPU_SHADERFORMAT_METALLIB | SDL_GPU_SHADERFORMAT_MSL, false, "metal");
  if (!gpu)
    goto sdl_error;
  SDL_GPUShader *fs = SDL_CreateGPUShader(
      gpu, &(SDL_GPUShaderCreateInfo){.code = skd_slice_data(lib),
                                      .code_size = skd_string_length(lib),
                                      .entrypoint = "main",
                                      .format = SDL_GPU_SHADERFORMAT_METALLIB,
                                      .stage = SDL_GPU_SHADERSTAGE_FRAGMENT});
  if (!fs)
    goto sdl_error;
  skd_buffer_stream_fini(&output);
  skd_ir_module_fini(&linked);
  for (int i = 1; i >= 0; --i)
    skd_ir_module_fini(&modules[i]);
  skd_context_fini(&ctx);

  // A fullscreen triangle supplies the same UV to our one fragment.
  const char vs_src[] =
      "#include <metal_stdlib>\nusing namespace metal;\n"
      "struct V { float4 p [[position]]; float2 uv [[user(locn0)]]; };\n"
      "vertex V vert(uint i [[vertex_id]]) { return "
      "{float4(i==1?3:-1,i==2?3:-1,0,1),"
      "float2(0.25,0.75)}; }";
  SDL_GPUShader *vs = SDL_CreateGPUShader(
      gpu, &(SDL_GPUShaderCreateInfo){.code = (const Uint8 *)vs_src,
                                      .code_size = sizeof vs_src,
                                      .entrypoint = "vert",
                                      .format = SDL_GPU_SHADERFORMAT_MSL,
                                      .stage = SDL_GPU_SHADERSTAGE_VERTEX});
  if (!vs)
    goto sdl_error;
  SDL_GPUColorTargetDescription color = {
      .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM};
  SDL_GPUGraphicsPipeline *pipeline = SDL_CreateGPUGraphicsPipeline(
      gpu, &(SDL_GPUGraphicsPipelineCreateInfo){
               .vertex_shader = vs,
               .fragment_shader = fs,
               .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
               .target_info = {.color_target_descriptions = &color,
                               .num_color_targets = 1}});
  if (!pipeline)
    goto sdl_error;
  SDL_GPUTexture *pixel = SDL_CreateGPUTexture(
      gpu,
      &(SDL_GPUTextureCreateInfo){.type = SDL_GPU_TEXTURETYPE_2D,
                                  .format = color.format,
                                  .usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
                                  .width = 1,
                                  .height = 1,
                                  .layer_count_or_depth = 1,
                                  .num_levels = 1});
  SDL_GPUTransferBuffer *download = SDL_CreateGPUTransferBuffer(
      gpu, &(SDL_GPUTransferBufferCreateInfo){
               .usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, .size = 4});
  if (!pixel || !download)
    goto sdl_error;
  SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(gpu);
  if (!cmd)
    goto sdl_error;
  SDL_GPURenderPass *draw = SDL_BeginGPURenderPass(
      cmd,
      &(SDL_GPUColorTargetInfo){.texture = pixel,
                                .load_op = SDL_GPU_LOADOP_CLEAR,
                                .store_op = SDL_GPU_STOREOP_STORE},
      1, NULL);
  SDL_BindGPUGraphicsPipeline(draw, pipeline);
  SDL_DrawGPUPrimitives(draw, 3, 1, 0, 0);
  SDL_EndGPURenderPass(draw);

  SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
  SDL_DownloadFromGPUTexture(
      copy, &(SDL_GPUTextureRegion){.texture = pixel, .w = 1, .h = 1, .d = 1},
      &(SDL_GPUTextureTransferInfo){.transfer_buffer = download});
  SDL_EndGPUCopyPass(copy);
  if (!SDL_SubmitGPUCommandBuffer(cmd) || !SDL_WaitForGPUIdle(gpu))
    goto sdl_error;
  Uint8 *rgba = SDL_MapGPUTransferBuffer(gpu, download, false);
  if (!rgba)
    goto sdl_error;
  printf("RGBA at uv=(0.25, 0.75): %u %u %u %u\n", rgba[0], rgba[1], rgba[2],
         rgba[3]);
  SDL_UnmapGPUTransferBuffer(gpu, download);
  SDL_ReleaseGPUTransferBuffer(gpu, download);
  SDL_ReleaseGPUTexture(gpu, pixel);
  SDL_ReleaseGPUGraphicsPipeline(gpu, pipeline);
  SDL_ReleaseGPUShader(gpu, vs);
  SDL_ReleaseGPUShader(gpu, fs);
  SDL_DestroyGPUDevice(gpu);
  SDL_Quit();
  return 0;

sdl_error:
  fprintf(stderr, "%s\n", SDL_GetError());
  return 1;
}
