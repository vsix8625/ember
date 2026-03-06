#include "hive.h"
#include "glad.h"

#include <SDL3/SDL.h>
#include <stdlib.h>
#include <time.h>
#include <vx/vx.h>

#define PARTICLES_N       10000000
#define GLOBAL_ARENA_SIZE ((PARTICLES_N) * 1024)
#define SCRATCH           ((GLOBAL_ARENA_SIZE) / 2)

struct hive_cell *g_global_cell = nullptr;
//
//----------------------------------------------------------------------------------------------------
// Window

enum engine_flags : u32
{
    OFF = 0,

    RUNNING = 1 << 0,
    FAILURE = 1 << 1,
    READY   = 1 << 2,
};

struct engine
{
    SDL_Window   *window;
    SDL_GLContext gl_ctx;

    struct hive_cell *scratch_arena;

    const char *title;
    u32         width, height;
    u32         target_fps;
    u32         sdl_flags;
    u32         shader;
    u32         vbo;
    u32         vao;

    f32 mouse_x, mouse_y;

    enum engine_flags engine_flags;
};

//----------------------------------------------------------------------------------------------------

static const char *VERT_SRC = "#version 450 core\n"
                              "layout (location = 0) in vec2 a_pos;\n"
                              "layout (location = 1) in float a_life;\n"
                              "layout (location = 2) in float a_size;\n"
                              "layout (location = 3) in float a_seed;\n"
                              "out float v_life;\n"
                              "out float v_seed;\n"
                              "uniform vec2 u_resolution;\n"
                              "void main()\n"
                              "{\n"
                              "    vec2 ndc    = (a_pos / u_resolution) * 2.0 - 1.0;\n"
                              "    ndc.y       = -ndc.y;\n"
                              "    gl_Position  = vec4(ndc, 0.0, 1.0);\n"
                              "    gl_PointSize = a_size;\n"
                              "    v_life       = a_life;\n"
                              "    v_seed       = a_seed;\n"
                              "}\n";

static const char *FRAG_SRC =
    "#version 450 core\n"
    "in float v_life;\n"
    "in float v_seed;\n"
    "out vec4 frag_color;\n"
    "float hash(vec2 p)\n"
    "{\n"
    "    p = fract(p * vec2(234.34, 435.345));\n"
    "    p += dot(p, p + 34.23);\n"
    "    return fract(p.x * p.y);\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    vec2  uv    = gl_PointCoord * 2.0 - 1.0;\n"
    "    float noise = hash(uv * v_seed + v_life) * 0.3;\n"
    "    float dist  = length(uv) + noise;\n"
    "    if (dist > 1.0) discard;\n"
    "    float alpha = (1.0 - dist) * v_life;\n"
    "    vec3 color;\n"
    "    if (v_life > 0.7)\n"
    "        color = mix(vec3(1.0, 0.8, 0.4), vec3(1.0, 1.0, 1.0), (v_life - 0.7) / 0.3);\n"
    "    else if (v_life > 0.4)\n"
    "        color = mix(vec3(1.0, 0.3, 0.0), vec3(1.0, 0.9, 0.3), (v_life - 0.4) / 0.3);\n"
    "    else\n"
    "        color = mix(vec3(0.0), vec3(1.0, 0.3, 0.0), v_life / 0.4);\n"
    "    frag_color = vec4(color, alpha);\n"
    "}\n";

//----------------------------------------------------------------------------------------------------

bool init_ember(void);
void ember_shutdown(struct engine *e);

static u32 shader_compile(const char *src, GLenum type);
static u32 shader_link(const char *vert_src, const char *frag_src);

//----------------------------------------------------------------------------------------------------

static bool init_opengl(struct engine *e)
{
    if (e == nullptr)
    {
        vx_errlog("%s: Invalid engine struct", __func__);
        return false;
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 5);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);

    SDL_Window *sdl_win = SDL_CreateWindow(e->title, e->width, e->height, e->sdl_flags);

    if (sdl_win == nullptr)
    {
        vx_errlog("Failed to create window: %s", SDL_GetError());
        return false;
    }

    e->window = sdl_win;

    SDL_GLContext gl_ctx = SDL_GL_CreateContext(e->window);

    if (gl_ctx == nullptr)
    {
        vx_errlog("Failed to create OpenGL context for SDL_Window: %s", SDL_GetError());
        return false;
    }

    e->gl_ctx = gl_ctx;

    if (!gladLoadGLLoader((GLADloadproc) SDL_GL_GetProcAddress))
    {
        vx_errlog("Failed to initialize GLAD");
        return false;
    }

    const char *driver = SDL_GetCurrentVideoDriver();
    vx_log("Driver: %s", driver ? driver : "null");

    const GLubyte *version  = glGetString(GL_VERSION);
    const GLubyte *vendor   = glGetString(GL_VENDOR);
    const GLubyte *renderer = glGetString(GL_RENDERER);
    vx_log("OpenGL Version: %s", version);
    vx_log("Vendor: %s", vendor);
    vx_log("Renderer: %s", renderer);
    i32 major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    vx_log("OpenGL version: %d.%d", major, minor);

    // compile shaders
    u64 pre_shader = SDL_GetTicks();
    vx_printf("Compiling shaders: ");
    e->shader       = shader_link(VERT_SRC, FRAG_SRC);
    u64 post_shader = SDL_GetTicks();
    vx_printf("%lu ms\n", post_shader - pre_shader);

    e->engine_flags |= READY;
    return true;
}

//---------------------------------------------------------------------------------------------------
// shaders

static u32 shader_compile(const char *src, GLenum type)
{
    u32 id = glCreateShader(type);

    glShaderSource(id, 1, &src, nullptr);
    glCompileShader(id);

    i32 ok;
    glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        char log[512];
        glGetShaderInfoLog(id, 512, nullptr, log);
        vx_errlog("Shader compile error: %s", log);
        glDeleteShader(id);
        return 0;
    }

    return id;
}

static u32 shader_link(const char *vert_src, const char *frag_src)
{
    u32 vert = shader_compile(vert_src, GL_VERTEX_SHADER);
    u32 frag = shader_compile(frag_src, GL_FRAGMENT_SHADER);

    if (vert == 0 || frag == 0)
    {
        return 0;
    }

    u32 prog = glCreateProgram();
    glAttachShader(prog, vert);
    glAttachShader(prog, frag);
    glLinkProgram(prog);

    i32 ok;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);

    if (!ok)
    {
        char log[512];
        glGetProgramInfoLog(prog, 512, nullptr, log);
        vx_errlog("Shader link error: %s", log);
        glDeleteProgram(prog);
        return 0;
    }

    glDeleteShader(vert);
    glDeleteShader(frag);

    return prog;
}

//----------------------------------------------------------------------------------------------------
// particles

struct particles
{
    f32 *x, *y, *vx, *vy, *life, *size, *seed;

    u32 count, capacity;
};

struct particles *create_ps(u32 capacity)
{
    struct particles *ps = hive_cell_alloc(g_global_cell, sizeof(struct particles));

    ps->x    = hive_cell_alloc(g_global_cell, capacity * sizeof(f32));
    ps->y    = hive_cell_alloc(g_global_cell, capacity * sizeof(f32));
    ps->vx   = hive_cell_alloc(g_global_cell, capacity * sizeof(f32));
    ps->vy   = hive_cell_alloc(g_global_cell, capacity * sizeof(f32));
    ps->life = hive_cell_alloc(g_global_cell, capacity * sizeof(f32));
    ps->size = hive_cell_alloc(g_global_cell, capacity * sizeof(f32));
    ps->seed = hive_cell_alloc(g_global_cell, capacity * sizeof(f32));

    ps->capacity = capacity;
    ps->count    = 0;

    return ps;
}

static u32 g_rng = 12345;

static inline u32 xorshift32(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

static inline f32 randf(f32 min, f32 max)
{
    return min + (xorshift32() / (f32) 0xFFFFFFFF) * (max - min);
}

struct fire_config
{
    f32 spawn_rate;   // particles per frame
    f32 decay;        // life decay rate
    f32 turbulence;   // horizontal wobble
    f32 drag_x;       // horizontal drag
    f32 drag_y;       // vertical drag
    f32 upward_bias;  // upward force
    f32 spread;       // spawn spread
};

static void fire_config_default(struct fire_config *cfg)
{
    cfg->spawn_rate  = 500.0f;
    cfg->decay       = 0.9f;
    cfg->turbulence  = 0.15f;
    cfg->drag_x      = 0.98f;
    cfg->drag_y      = 0.97f;
    cfg->upward_bias = 0.05f;
    cfg->spread      = 20.0f;
}

void ps_spawn(struct particles   *ps,
              f32                 emitter_x,
              f32                 emitter_y,
              u32                 amount,
              struct fire_config *cfg)
{
    for (u32 i = 0; i < amount; i++)
    {
        if (ps->count >= ps->capacity)
        {
            break;
        }

        u32 idx = ps->count++;

        ps->size[idx] = randf(6.0f, 14.0f);

        ps->x[idx]    = emitter_x + randf(-cfg->spread, cfg->spread) * (2.0f - randf(0.0f, 0.3f));
        ps->y[idx]    = emitter_y + randf(-5.0f, 5.0f);
        ps->vx[idx]   = randf(-0.3f, 0.3f);
        ps->vy[idx]   = randf(0.3f, 1.2f);
        ps->life[idx] = 1.0f;
        ps->size[idx] = randf(6.0f, 44.0f);
        ps->seed[idx] = randf(0.1f, 100.0f);
    }
}

void ps_update(struct particles *ps, f32 dt, struct fire_config *cfg)
{
    u32 i = 0;
    while (i < ps->count)
    {
        ps->life[i] -= dt * cfg->decay;

        if (ps->life[i] <= 0.0f)
        {
            u32 last    = ps->count - 1;
            ps->x[i]    = ps->x[last];
            ps->y[i]    = ps->y[last];
            ps->vx[i]   = ps->vx[last];
            ps->vy[i]   = ps->vy[last];
            ps->life[i] = ps->life[last];
            ps->size[i] = ps->size[last];
            ps->count--;
            continue;
        }

        f32 life = ps->life[i];

        f32 h_factor = 1.0f - life;

        ps->vx[i] *= cfg->drag_x;
        ps->vy[i] *= cfg->drag_y;
        ps->vx[i] += randf(-cfg->turbulence, cfg->turbulence) * h_factor;
        ps->vy[i] += cfg->upward_bias * life;

        ps->x[i] += ps->vx[i] * dt * 60.0f;
        ps->y[i] += ps->vy[i] * dt * 60.0f;

        ps->size[i] = ps->size[i] * (0.95f + 0.05f * life);

        i++;
    }
}

static bool init_particle_buffers(struct engine *e, struct particles *ps)
{
    if (e == nullptr || ps == nullptr)
    {
        return false;
    }

    glGenVertexArrays(1, &e->vao);
    glGenBuffers(1, &e->vbo);

    glBindVertexArray(e->vao);
    glBindBuffer(GL_ARRAY_BUFFER, e->vbo);

    // allocate GPU buffer — no data yet, just reserve space
    // 4 floats per particle: x, y, life, size
    glBufferData(GL_ARRAY_BUFFER, ps->capacity * 4 * sizeof(f32), nullptr, GL_DYNAMIC_DRAW);

    // layout (location = 0) in vec2 a_pos  — x, y
    glVertexAttribPointer(0,
                          2,
                          GL_FLOAT,
                          GL_FALSE,
                          5 * sizeof(f32),  // stride: 4 floats per particle
                          (void *) 0);      // offset: starts at 0
    glEnableVertexAttribArray(0);

    // layout (location = 1) in float a_life
    glVertexAttribPointer(1,
                          1,
                          GL_FLOAT,
                          GL_FALSE,
                          5 * sizeof(f32),
                          (void *) (2 * sizeof(f32)));  // offset: after x, y
    glEnableVertexAttribArray(1);

    // layout (location = 2) in float a_size
    glVertexAttribPointer(2,
                          1,
                          GL_FLOAT,
                          GL_FALSE,
                          5 * sizeof(f32),
                          (void *) (3 * sizeof(f32)));  // offset: after x, y, life
    glEnableVertexAttribArray(2);

    glVertexAttribPointer(3,
                          1,
                          GL_FLOAT,
                          GL_FALSE,
                          5 * sizeof(f32),
                          (void *) (4 * sizeof(f32)));  // offset: after x, y, life
    glEnableVertexAttribArray(3);

    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    return true;
}

static void ps_upload(struct engine *e, struct particles *ps, u32 vbo)
{
    if (e == nullptr || e->scratch_arena == nullptr || ps == nullptr)
    {
        return;
    }

    f32 *buf = hive_cell_alloc(e->scratch_arena, ps->count * 5 * sizeof(f32));

    for (u32 i = 0; i < ps->count; i++)
    {
        buf[i * 5 + 0] = ps->x[i];
        buf[i * 5 + 1] = ps->y[i];
        buf[i * 5 + 2] = ps->life[i];
        buf[i * 5 + 3] = ps->size[i];
        buf[i * 5 + 4] = ps->seed[i];
    }

    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, ps->count * 5 * sizeof(f32), buf);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    hive_cell_reset(e->scratch_arena);
}

static void ps_draw(struct engine *e, struct particles *ps)
{
    if (e == nullptr || e->scratch_arena == nullptr || ps == nullptr)
    {
        return;
    }

    ps_upload(e, ps, e->vbo);

    glUseProgram(e->shader);
    glUniform2f(glGetUniformLocation(e->shader, "u_resolution"), (f32) e->width, (f32) e->height);

    glEnable(GL_PROGRAM_POINT_SIZE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);

    glBindVertexArray(e->vao);
    glDrawArrays(GL_POINTS, 0, (i32) ps->count);
    glBindVertexArray(0);
}

//----------------------------------------------------------------------------------------------------

static bool begin_frame(struct engine *e)
{
    if (e == nullptr || e->window == nullptr)
    {
        vx_errlog("%s: Invalid engine struct", __func__);
        return false;
    }

    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glViewport(0, 0, e->width, e->height);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

    return true;
}

static bool end_frame(struct engine *e)
{
    if (e == nullptr || e->window == nullptr)
    {
        vx_errlog("%s: Invalid engine struct", __func__);
        return false;
    }

    SDL_GL_SwapWindow(e->window);
    return true;
}

static void engine_loop(struct engine *e, struct particles *ps)
{
    if (e == nullptr)
    {
        vx_errlog("%s: Invalid engine struct", __func__);
        return;
    }

    struct fire_config cfg;
    fire_config_default(&cfg);

    SDL_Event event;

    // u32 frame_delay = 1000 / e->target_fps;
    u64 last_time = SDL_GetTicks();
    f32 dt        = 0.0f;

    u64 t0 = SDL_GetTicks();

    f32 fps   = 0.0f;
    u32 frame = 0;

    e->engine_flags |= RUNNING;
    while (e->engine_flags & RUNNING)
    {
        u64 now = SDL_GetTicks();

        dt        = (f32) (now - last_time) / 1000.0f;
        last_time = now;

        while (SDL_PollEvent(&event))
        {
            switch (event.type)
            {
                case SDL_EVENT_QUIT:
                {
                    e->engine_flags &= ~RUNNING;
                    break;
                }

                case SDL_EVENT_WINDOW_RESIZED:
                {
                    i32 w, h;
                    SDL_GetWindowSizeInPixels(e->window, &w, &h);
                    e->width  = (u32) w;
                    e->height = (u32) h;
                    break;
                }

                case SDL_EVENT_MOUSE_MOTION:
                {
                    if (event.motion.state & SDL_BUTTON_LMASK)
                    {
                        e->mouse_x = event.motion.x;
                        e->mouse_y = event.motion.y;
                    }
                    break;
                }

                // Key down event
                case SDL_EVENT_KEY_DOWN:
                {
                    switch (event.key.key)
                    {
                        case SDLK_F12:
                        {
                            e->engine_flags &= ~RUNNING;
                            break;
                        }
                        case SDLK_F11:
                        {
                            u32 flags = SDL_GetWindowFlags(e->window);
                            if (flags & SDL_WINDOW_FULLSCREEN)
                            {
                                SDL_SetWindowFullscreen(e->window, false);
                            }
                            else
                            {
                                SDL_SetWindowFullscreen(e->window, true);
                            }
                            break;
                        }

                        case SDLK_1:
                            cfg.decay += 0.01f;
                            break;
                        case SDLK_2:
                        {
                            if (cfg.decay > 0.0f)
                            {
                                cfg.decay -= 0.01f;
                            }
                            break;
                        }
                        case SDLK_3:
                            cfg.turbulence += 0.05f;
                            break;
                        case SDLK_4:
                            cfg.turbulence -= 0.05f;
                            break;
                        case SDLK_5:
                            cfg.upward_bias += 0.02f;
                            break;
                        case SDLK_6:
                            cfg.upward_bias -= 0.02f;
                            break;
                        case SDLK_7:
                            cfg.spread += 2.0f;
                            break;
                        case SDLK_8:
                            cfg.spread -= 2.0f;
                            break;

                        case SDLK_9:
                            cfg.decay += 0.05f;
                            vx_printf("\ndecay: %.2f\n", cfg.decay);
                            fflush(stdout);
                            break;

                        case SDLK_P:
                            cfg.spawn_rate += 5.0f;
                            vx_printf("\nRate: %.2f\n", cfg.spawn_rate);
                            fflush(stdout);
                            break;

                        case SDLK_0:
                            fire_config_default(&cfg);
                            break;

                        default:
                            break;
                    }
                }  //----------------------- Key down event

                default:
                    break;
            }
        }  // end of poll event

        if (!begin_frame(e))
        {
            break;
        }

        //--------

        ps_spawn(ps, e->mouse_x, e->mouse_y, (u32) cfg.spawn_rate, &cfg);
        ps_update(ps, dt, &cfg);
        ps_draw(e, ps);

        //--------

        frame++;
        if (frame % e->target_fps == 0)
        {
            u64 elapsed = SDL_GetTicks() - t0;
            fps         = 60000.0f / (f32) elapsed;
            t0          = SDL_GetTicks();
            vx_printf("\r%u | FPS: %.1f", ps->count, fps);
            fflush(stdout);
        }

        if (!end_frame(e))
        {
            break;
        }
    }
}

i32 main(i32 argc, char **argv)
{
    if (!init_ember())
    {
        return 1;
    }
    vx_log("Ember initialized");
    vx_log("PID: %d", getpid());

    u32 arg_width  = 400;
    u32 arg_height = 400;
    u32 arg_fps    = 60;

    //---
    // CLI

    if (argc > 1)
    {
        char *end = nullptr;

        i64 v = strtol(argv[1], &end, 10);

        if (end != argv[1] && *end == '\0')
        {
            arg_width = (u32) v;
        }
    }

    if (argc > 2)
    {
        char *end = nullptr;

        i64 v = strtol(argv[2], &end, 10);

        if (end != argv[2] && *end == '\0')
        {
            arg_height = (u32) v;
        }
    }

    if (argc > 3)
    {
        char *end = nullptr;

        i64 v = strtol(argv[3], &end, 10);

        if (end != argv[2] && *end == '\0')
        {
            arg_fps = (u32) v;
        }
    }
    vx_log("Resolution: %ux%u: %ufps", arg_width, arg_height, arg_fps);

    //---

    i8 exit_code = 0;

    struct engine *e = hive_cell_alloc(g_global_cell, sizeof(struct engine));

    if (e == nullptr)
    {
        exit_code = -1;
        goto shutdown;
    }
    e->sdl_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_OPENGL;

    e->title      = "ember";
    e->width      = arg_width;
    e->height     = arg_height;
    e->target_fps = arg_fps;
    e->mouse_x    = e->width / 2.0f;
    e->mouse_y    = e->height / 2.0f;

    e->scratch_arena = hive_cell_create("scratch-cell", SCRATCH);

    //---

    if (!init_opengl(e))
    {
        vx_errlog("Failed to initialize OpenGL");
        exit_code = -1;
        goto shutdown;
    }

    struct particles *ps = create_ps(PARTICLES_N);
    init_particle_buffers(e, ps);

    //---
    // LOOP

    vx_log("Pre loop");
    engine_loop(e, ps);

shutdown:
    ember_shutdown(e);
    return exit_code;
}

//----------------------------------------------------------------------------------------------------

bool init_ember(void)
{
    srand((unsigned int) time(NULL));

    if (!hive_init())
    {
        return false;
    }
    g_global_cell = hive_cell_create("global-cell", GLOBAL_ARENA_SIZE);

    if (g_global_cell == nullptr)
    {
        return false;
    }
    vx_log("Hive initialized");

    const char *xdg_session_type = getenv("XDG_SESSION_TYPE");
    const char *wayland_display  = getenv("WAYLAND_DISPLAY");

    if ((xdg_session_type && strcmp(xdg_session_type, "wayland") == 0) ||
        (wayland_display && strlen(wayland_display) > 0))
    {
        SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "wayland", SDL_HINT_OVERRIDE);
        vx_log("Detected Wayland, setting SDL_HINT_VIDEO_DRIVER=wayland");
    }
    else
    {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
        vx_log("Falling back to SDL_HINT_VIDEO_DRIVER=x11");
    }

    if (!SDL_Init(SDL_INIT_VIDEO))
    {
        SDL_Log("%s", SDL_GetError());
        return false;
    }
    vx_log("SDL3 initialized");

    return true;
}

void ember_shutdown(struct engine *e)
{
    if (e == nullptr)
    {
        return;
    }

    if (e->gl_ctx)
    {
        SDL_GL_DestroyContext(e->gl_ctx);
    }

    if (e->window)
    {
        SDL_DestroyWindow(e->window);
    }

    if (e->scratch_arena)
    {
        hive_cell_destroy(e->scratch_arena);
    }

    SDL_Quit();
    hive_shutdown();
}
