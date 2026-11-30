#ifndef FLOW_WORKSHOP_VERIFICATION_PROBE_H
#define FLOW_WORKSHOP_VERIFICATION_PROBE_H
#include <SDL3/SDL.h>

/* This header is used only by the native verification job. */
extern unsigned flow_probe_frame;
extern bool flow_probe_resume;

static inline void flow_probe_input(bool pressed[SDL_SCANCODE_COUNT], float *delta)
{
    const char *mode = SDL_getenv("FLOW_WORKSHOP_PROBE");
    if (!mode)
        return;
    flow_probe_resume = SDL_strcmp(mode, "resume") == 0;
    if (++flow_probe_frame == 1)
        pressed[flow_probe_resume ? SDL_SCANCODE_RETURN : SDL_SCANCODE_N] = true;
    if (flow_probe_frame == 31 || (!flow_probe_resume &&
        (flow_probe_frame == 160 || flow_probe_frame == 190 || flow_probe_frame == 315 || flow_probe_frame == 345)))
        pressed[SDL_SCANCODE_E] = true;
    if (!flow_probe_resume && flow_probe_frame == 346)
        pressed[SDL_SCANCODE_F5] = true;
    if (flow_probe_frame == (flow_probe_resume ? 33 : 347))
        pressed[SDL_SCANCODE_ESCAPE] = true;
    *delta = 1.0f / 60;
}

static inline bool flow_probe_right(void)
{
    const unsigned n = flow_probe_frame;
    return (n >= 2 && n <= 30) || (!flow_probe_resume &&
        ((n >= 32 && n <= 159) || (n >= 161 && n <= 189) || (n >= 191 && n <= 314) ||
         (n >= 316 && n <= 344)));
}

static inline bool flow_probe_sample(void)
{
    return !flow_probe_resume && (flow_probe_frame == 29 || flow_probe_frame == 31);
}
#endif
