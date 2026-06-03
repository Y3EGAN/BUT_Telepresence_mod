/**
 * render_scene.h - Scene rendering coordination
 *
 * Orchestrates per-frame rendering for the Quest-native stereo viewer.
 * Each decoded camera frame is blitted directly into its eye swapchain.
 */
#pragma once

#include "util_openxr.h"
#include "types/app_state.h"
#include "types/camera_types.h"

/** Initialize shaders, fullscreen geometry, and the CPU-upload texture. */
void init_scene(int textureWidth, int textureHeight, bool reinit = false);

/** Compile and link a shader program (used internally). */
void generate_shader();

/** Set up the quad geometry and texture for the camera image plane. */
void init_image_plane(int textureWidth, int textureHeight);

/** Main render function. Binds the framebuffer and fills the eye with video. */
void render_scene(const XrCompositionLayerProjectionView &layerView, render_target_t &rtarget,
                  const CameraFrame *image);

/** Render a camera frame fullscreen (GL texture or CPU upload). */
int draw_image_fullscreen(const CameraFrame *image);
