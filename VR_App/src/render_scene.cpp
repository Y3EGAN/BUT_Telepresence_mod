/**
 * render_scene.cpp - Scene rendering implementation
 *
 * Sets up OpenGL ES shaders and geometry for the Quest-native stereo viewer.
 * The main render function blits the decoded camera texture directly into the
 * current eye swapchain image; it does not place the image on a world-space
 * plane or render any navigable VR scene.
 */
#include "pch.h"
#include <GLES3/gl3.h>
#include "util_shader.h"
#include "geometry.h"
#include <GLES2/gl2ext.h>

#include "render_scene.h"
#include "log.h"

static const std::array<float, 4> CLEAR_COLOR{0.02f, 0.02f, 0.02f, 1.0f};

static GLuint cubeVertexBuffer{0}, cubeIndexBuffer{0}, vertexArrayObject{0},
        vertexAttribCoords{0}, vertexAttribTexCoords{0}, texture2D{0};

static shader_obj_t image_shader_object_2d;
static shader_obj_t image_shader_object_oes;

static const char *ImageVertexShaderGlsl = R"_(#version 320 es

    in vec3 position;
    in lowp vec2 texCoord;

    out lowp vec2 v_TexCoord;

    void main() {
       gl_Position = vec4(position.xy * 2.0, 0.0, 1.0);
       v_TexCoord = texCoord;
    }
    )_";

// ----------------------------------------------------------------------------
// LATENCY_RIG_MODE
// ----------------------------------------------------------------------------
// 1 = compile the photon-to-photon measurement shaders. Both fragment shaders
//     sample the center pixel of the streamed frame, threshold its luminance,
//     and paint the whole quad pure white above the threshold or pure black
//     below it. This gives the PT5800B phototransistor a clean binary signal
//     synchronised to the rig's LED pulse.
//
// 0 = normal video rendering. Sample the full texture per-pixel; OES path
//     applies the limited-range (16-235) expansion used for HW-decoded YUV.
//
// The two fragment-shader strings below are the only places this toggle
// affects; the C++ render path (FBO setup, texture binding, draw call) is
// identical either way. Set to 1 while running paper measurements; set
// back to 0 for actual teleoperation viewing.
// ----------------------------------------------------------------------------
#define LATENCY_RIG_MODE 0

#if LATENCY_RIG_MODE
static const char *ImageFragmentShaderGlsl = R"_(#version 320 es
    in lowp vec2 v_TexCoord;

    out lowp vec4 color;

    uniform sampler2D u_Texture;

    const lowp float LATENCY_THRESHOLD = 0.7;

    void main() {
        lowp vec4 c = texture(u_Texture, vec2(0.5, 0.5));
        lowp float Y = dot(c.rgb, vec3(0.299, 0.587, 0.114));
        color = (Y > LATENCY_THRESHOLD) ? vec4(1.0) : vec4(0.0, 0.0, 0.0, 1.0);
    }
    )_";

static const char *ImageFragmentShaderOES = R"_(#version 320 es
    #extension GL_OES_EGL_image_external_essl3 : require

    in lowp vec2 v_TexCoord;
    out lowp vec4 color;

    uniform samplerExternalOES u_Texture;

    const lowp float LATENCY_THRESHOLD = 0.7;

    void main() {
        lowp vec4 c = texture(u_Texture, vec2(0.5, 0.5));

        // Limited-range 16-235 expansion (match normal-mode OES shader).
        lowp vec3 rgb = (c.rgb - vec3(40.0/255.0)) * (255.0/235.0);
        rgb = clamp(rgb, 0.0, 1.0);

        lowp float Y = dot(rgb, vec3(0.299, 0.587, 0.114));
        color = (Y > LATENCY_THRESHOLD) ? vec4(1.0) : vec4(0.0, 0.0, 0.0, 1.0);
    }
    )_";
#else
static const char *ImageFragmentShaderGlsl = R"_(#version 320 es
    in lowp vec2 v_TexCoord;

    out lowp vec4 color;

    uniform sampler2D u_Texture;

    void main() {
        color = texture(u_Texture, v_TexCoord);
    }
    )_";

static const char *ImageFragmentShaderOES = R"_(#version 320 es
    #extension GL_OES_EGL_image_external_essl3 : require

    in lowp vec2 v_TexCoord;
    out lowp vec4 color;

    uniform samplerExternalOES u_Texture;

    void main() {
        lowp vec4 c = texture(u_Texture, v_TexCoord);

        // Assume limited-range 16-235 and expand to full range.
        lowp vec3 rgb = (c.rgb - vec3(40.0/255.0)) * (255.0/235.0);
        rgb = clamp(rgb, 0.0, 1.0);
        rgb = rgb * 0.8;

        color = vec4(rgb, c.a);
    }
    )_";
#endif

static const char *GuiVertexShaderGlsl = R"_(#version 320 es
    in vec3 position;
    in lowp vec4 color;
    out lowp vec4 v_color;

    uniform mat4 u_ModelViewProjection;

    void main(void) {
        gl_Position = u_ModelViewProjection * vec4(position, 1.0);
        v_color = color;
    }
    )_";

static const char *GuiFragmentShaderGlsl = R"_(#version 320 es
    in lowp vec4 v_color;
    out lowp vec4 color;

    void main(void) {
        color = v_color;
    }
)_";

void init_scene(const int textureWidth, const int textureHeight, bool reinit) {
    if (reinit) {
        init_image_plane(textureWidth, textureHeight);
        return;
    }

    // 2D shader (JPEG / SW / GL_TEXTURE_2D)
    generate_shader(&image_shader_object_2d, ImageVertexShaderGlsl, ImageFragmentShaderGlsl);
    // OES shader (HW decoder giving GL_TEXTURE_EXTERNAL_OES)
    generate_shader(&image_shader_object_oes, ImageVertexShaderGlsl, ImageFragmentShaderOES);
    init_image_plane(textureWidth, textureHeight);
}

void init_image_plane(const int textureWidth, const int textureHeight) {

    glGenBuffers(1, &cubeVertexBuffer);
    glBindBuffer(GL_ARRAY_BUFFER, cubeVertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(Geometry::c_quadVertices), Geometry::c_quadVertices,
                 GL_STATIC_DRAW);

    glGenBuffers(1, &cubeIndexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, cubeIndexBuffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(Geometry::c_quadIndices), Geometry::c_quadIndices,
                 GL_STATIC_DRAW);

    vertexAttribCoords = image_shader_object_2d.loc_position;
    vertexAttribTexCoords = image_shader_object_2d.loc_tex_coord;

    glGenVertexArrays(1, &vertexArrayObject);
    glBindVertexArray(vertexArrayObject);
    glEnableVertexAttribArray(vertexAttribCoords);
    glEnableVertexAttribArray(vertexAttribTexCoords);
    glBindBuffer(GL_ARRAY_BUFFER, cubeVertexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, cubeIndexBuffer);
    glVertexAttribPointer(vertexAttribCoords, 3, GL_FLOAT, GL_FALSE, sizeof(Geometry::Vertex),nullptr);
    glVertexAttribPointer(vertexAttribTexCoords, 2, GL_FLOAT, GL_FALSE, sizeof(Geometry::Vertex), reinterpret_cast<const void *>(sizeof(XrVector3f)));

    glGenTextures(1, &texture2D);
    glBindTexture(GL_TEXTURE_2D, texture2D);

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glTexImage2D(GL_TEXTURE_2D, 0, GL_SRGB, textureWidth, textureHeight, 0, GL_SRGB,GL_UNSIGNED_BYTE, nullptr);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void render_scene(const XrCompositionLayerProjectionView &layerView,
                  render_target_t &rtarget, const CameraFrame *cameraFrame) {

    glBindFramebuffer(GL_FRAMEBUFFER, rtarget.fbo_id);
    glViewport(
            static_cast<GLint>(layerView.subImage.imageRect.offset.x),
            static_cast<GLint>(layerView.subImage.imageRect.offset.y),
            static_cast<GLint>(layerView.subImage.imageRect.extent.width),
            static_cast<GLint>(layerView.subImage.imageRect.extent.height)
    );

    glFrontFace(GL_CW);
    glCullFace(GL_BACK);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);

    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rtarget.texc_id, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, rtarget.texz_id, 0);

    glClearColor(CLEAR_COLOR[0], CLEAR_COLOR[1], CLEAR_COLOR[2], CLEAR_COLOR[3]);
    glClearDepthf(1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

    draw_image_fullscreen(cameraFrame);

    glUseProgram(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

int draw_image_fullscreen(const CameraFrame *cameraFrame) {

    if(!cameraFrame) { return 0; }

    // Hold frame.frameMutex for the entire draw. The GStreamer thread takes
    // the same lock when publishing a new sample, so the texture bound below
    // cannot be torn down between glBindTexture and glDrawElements. The
    // Phase 2 glFinish() at the bottom additionally guarantees the GPU has
    // fully consumed the binding before we release the lock — defense in
    // depth against any residual OES update/unref racing the draw.
    std::lock_guard<std::mutex> lk(cameraFrame->frameMutex);

    const bool   hasGl       = cameraFrame->hasGlTexture;
    const GLenum gTargetSnap = cameraFrame->glTarget;
    const GLuint gTexSnap    = cameraFrame->glTexture;
    void* const  dataSnap    = cameraFrame->dataHandle;
    const int    fwSnap      = cameraFrame->frameWidth;
    const int    fhSnap      = cameraFrame->frameHeight;

    const shader_obj_t *shader = nullptr;
    GLenum              target = GL_TEXTURE_2D;

    if (hasGl) {
        target = gTargetSnap;
        if (target == GL_TEXTURE_EXTERNAL_OES) {
            shader = &image_shader_object_oes;
        } else { // treat everything else as 2D
            shader = &image_shader_object_2d;
        }
        if (gTexSnap == 0) return 0;
    } else if (dataSnap) {
        shader = &image_shader_object_2d;
        target = GL_TEXTURE_2D;
        if (fwSnap <= 0 || fhSnap <= 0) return 0;
    } else {
        return 0;
    }

    if (!shader || shader->program == 0 || vertexArrayObject == 0) return 0;

    glUseProgram(shader->program);
    glBindVertexArray(vertexArrayObject);

    glActiveTexture(GL_TEXTURE0);

    if(hasGl) {
        glBindTexture(target, gTexSnap);
        glUniform1i((GLint)shader->loc_texture, 0);
        LOG_DEBUG("GStreamer: rendering GL texture %u (target=0x%x)", gTexSnap, target);
    } else {
        glBindTexture(GL_TEXTURE_2D, texture2D);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_SRGB, fwSnap, fhSnap, 0,
                     GL_SRGB, GL_UNSIGNED_BYTE, dataSnap);
        glUniform1i((GLint)shader->loc_texture, 0);
    }

    glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(ArraySize(Geometry::c_quadIndices)),GL_UNSIGNED_SHORT, nullptr);
    glBindVertexArray(0);

    // Phase 2: drain GPU before releasing the lock so the bound texture is
    // fully consumed before GstGL can overwrite anything. ~1 ms cost per
    // eye render, but eliminates the residual race window inside the driver.
    glFinish();

    return 0;
}
