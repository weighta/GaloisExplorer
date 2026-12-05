/* gl.h - self-contained OpenGL 4.6 core-profile loader for MGFE (Windows; no <GL/gl.h>, no third-party code).
 *
 * The Windows SDK only ships OpenGL 1.1, so this header defines the GL types, the core-profile constants and one
 * function pointer per entry point. Every pointer is named mgfe_glXxx and the standard name is a macro for it
 * (#define glXxx mgfe_glXxx), so other modules simply write ordinary OpenGL:
 *
 *     #include "gl.h"
 *     GLuint buf; glCreateBuffers(1, &buf); glNamedBufferStorage(buf, size, data, GL_DYNAMIC_STORAGE_BIT);
 *
 * Loading: platform_win32.c creates the core context and calls gl_load() while it is current. gl_load() fetches
 * GL 1.0/1.1 entry points with GetProcAddress(opengl32.dll) and everything newer with wglGetProcAddress (the
 * values 0, 1, 2, 3 and -1 count as failure). It returns true when every function up to GL 4.3 (the minimum MGFE
 * supports) was found. Newer functions the driver lacks stay NULL: test the pointer (if (glClipControl) ...) or
 * gl_version_at_least(4, 5) before using them. gl_missing() lists every name that failed to load.
 *
 * Contents: 1270 constants and 598 functions (GL 1.0 - 4.6 core, deprecated fixed-function API excluded).
 * Debug callbacks use GLAPIENTRY:  static void GLAPIENTRY on_gl_debug(GLenum source, GLenum type, ...);
 * Do not include <GL/gl.h>, <GL/glext.h> or <GL/glcorearb.h> anywhere in the program; this header blocks them.
 * Owner: platform-gl-camera. Generated from a function table, then kept as ordinary hand-editable C. */
#ifndef MGFE_GL_H
#define MGFE_GL_H

#if defined(__gl_h_) || defined(__GL_H__) || defined(__gl_glcorearb_h_) || defined(__glext_h_) || defined(__gl_glext_h_)
#error "include gl.h instead of <GL/gl.h>, <GL/glext.h> or <GL/glcorearb.h>"
#endif
/* Claim the include guards of the system headers so that they become no-ops if included later. */
#define __gl_h_ 1
#define __GL_H__ 1
#define __gl_glcorearb_h_ 1
#define __glext_h_ 1
#define __gl_glext_h_ 1

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Calling convention of GL entry points (WINAPI on Windows; ignored by x64 compilers). */
#if defined(_WIN32)
#define GLAPIENTRY __stdcall
#else
#define GLAPIENTRY
#endif

/* ================================================================================================ types === */
typedef unsigned int   GLenum;
typedef unsigned char  GLboolean;
typedef unsigned int   GLbitfield;
typedef void           GLvoid;
typedef int8_t         GLbyte;
typedef uint8_t        GLubyte;
typedef int16_t        GLshort;
typedef uint16_t       GLushort;
typedef int            GLint;
typedef unsigned int   GLuint;
typedef int            GLsizei;
typedef float          GLfloat;
typedef float          GLclampf;
typedef double         GLdouble;
typedef double         GLclampd;
typedef char           GLchar;
typedef uint16_t       GLhalf;
typedef int32_t        GLfixed;
typedef ptrdiff_t      GLintptr;
typedef ptrdiff_t      GLsizeiptr;
typedef int64_t        GLint64;
typedef uint64_t       GLuint64;
typedef struct __GLsync *GLsync;
typedef void (GLAPIENTRY *GLDEBUGPROC)(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length,
                                       const GLchar *message, const void *userParam);

/* ============================================================================================ constants === */
/* ---- GL 1.0 / 1.1 ---- */
#define GL_DEPTH_BUFFER_BIT                                            0x00000100
#define GL_STENCIL_BUFFER_BIT                                          0x00000400
#define GL_COLOR_BUFFER_BIT                                            0x00004000
#define GL_FALSE                                                       0
#define GL_TRUE                                                        1
#define GL_POINTS                                                      0x0000
#define GL_LINES                                                       0x0001
#define GL_LINE_LOOP                                                   0x0002
#define GL_LINE_STRIP                                                  0x0003
#define GL_TRIANGLES                                                   0x0004
#define GL_TRIANGLE_STRIP                                              0x0005
#define GL_TRIANGLE_FAN                                                0x0006
#define GL_QUADS                                                       0x0007
#define GL_NEVER                                                       0x0200
#define GL_LESS                                                        0x0201
#define GL_EQUAL                                                       0x0202
#define GL_LEQUAL                                                      0x0203
#define GL_GREATER                                                     0x0204
#define GL_NOTEQUAL                                                    0x0205
#define GL_GEQUAL                                                      0x0206
#define GL_ALWAYS                                                      0x0207
#define GL_ZERO                                                        0
#define GL_ONE                                                         1
#define GL_SRC_COLOR                                                   0x0300
#define GL_ONE_MINUS_SRC_COLOR                                         0x0301
#define GL_SRC_ALPHA                                                   0x0302
#define GL_ONE_MINUS_SRC_ALPHA                                         0x0303
#define GL_DST_ALPHA                                                   0x0304
#define GL_ONE_MINUS_DST_ALPHA                                         0x0305
#define GL_DST_COLOR                                                   0x0306
#define GL_ONE_MINUS_DST_COLOR                                         0x0307
#define GL_SRC_ALPHA_SATURATE                                          0x0308
#define GL_NONE                                                        0
#define GL_FRONT_LEFT                                                  0x0400
#define GL_FRONT_RIGHT                                                 0x0401
#define GL_BACK_LEFT                                                   0x0402
#define GL_BACK_RIGHT                                                  0x0403
#define GL_FRONT                                                       0x0404
#define GL_BACK                                                        0x0405
#define GL_LEFT                                                        0x0406
#define GL_RIGHT                                                       0x0407
#define GL_FRONT_AND_BACK                                              0x0408
#define GL_NO_ERROR                                                    0
#define GL_INVALID_ENUM                                                0x0500
#define GL_INVALID_VALUE                                               0x0501
#define GL_INVALID_OPERATION                                           0x0502
#define GL_STACK_OVERFLOW                                              0x0503
#define GL_STACK_UNDERFLOW                                             0x0504
#define GL_OUT_OF_MEMORY                                               0x0505
#define GL_INVALID_FRAMEBUFFER_OPERATION                               0x0506
#define GL_CONTEXT_LOST                                                0x0507
#define GL_CW                                                          0x0900
#define GL_CCW                                                         0x0901
#define GL_POINT_SIZE                                                  0x0B11
#define GL_POINT_SIZE_RANGE                                            0x0B12
#define GL_POINT_SIZE_GRANULARITY                                      0x0B13
#define GL_LINE_SMOOTH                                                 0x0B20
#define GL_LINE_WIDTH                                                  0x0B21
#define GL_LINE_WIDTH_RANGE                                            0x0B22
#define GL_LINE_WIDTH_GRANULARITY                                      0x0B23
#define GL_POLYGON_MODE                                                0x0B40
#define GL_POLYGON_SMOOTH                                              0x0B41
#define GL_CULL_FACE                                                   0x0B44
#define GL_CULL_FACE_MODE                                              0x0B45
#define GL_FRONT_FACE                                                  0x0B46
#define GL_DEPTH_RANGE                                                 0x0B70
#define GL_DEPTH_TEST                                                  0x0B71
#define GL_DEPTH_WRITEMASK                                             0x0B72
#define GL_DEPTH_CLEAR_VALUE                                           0x0B73
#define GL_DEPTH_FUNC                                                  0x0B74
#define GL_STENCIL_TEST                                                0x0B90
#define GL_STENCIL_CLEAR_VALUE                                         0x0B91
#define GL_STENCIL_FUNC                                                0x0B92
#define GL_STENCIL_VALUE_MASK                                          0x0B93
#define GL_STENCIL_FAIL                                                0x0B94
#define GL_STENCIL_PASS_DEPTH_FAIL                                     0x0B95
#define GL_STENCIL_PASS_DEPTH_PASS                                     0x0B96
#define GL_STENCIL_REF                                                 0x0B97
#define GL_STENCIL_WRITEMASK                                           0x0B98
#define GL_VIEWPORT                                                    0x0BA2
#define GL_DITHER                                                      0x0BD0
#define GL_BLEND_DST                                                   0x0BE0
#define GL_BLEND_SRC                                                   0x0BE1
#define GL_BLEND                                                       0x0BE2
#define GL_LOGIC_OP_MODE                                               0x0BF0
#define GL_COLOR_LOGIC_OP                                              0x0BF2
#define GL_DRAW_BUFFER                                                 0x0C01
#define GL_READ_BUFFER                                                 0x0C02
#define GL_SCISSOR_BOX                                                 0x0C10
#define GL_SCISSOR_TEST                                                0x0C11
#define GL_COLOR_CLEAR_VALUE                                           0x0C22
#define GL_COLOR_WRITEMASK                                             0x0C23
#define GL_DOUBLEBUFFER                                                0x0C32
#define GL_STEREO                                                      0x0C33
#define GL_LINE_SMOOTH_HINT                                            0x0C52
#define GL_POLYGON_SMOOTH_HINT                                         0x0C53
#define GL_UNPACK_SWAP_BYTES                                           0x0CF0
#define GL_UNPACK_LSB_FIRST                                            0x0CF1
#define GL_UNPACK_ROW_LENGTH                                           0x0CF2
#define GL_UNPACK_SKIP_ROWS                                            0x0CF3
#define GL_UNPACK_SKIP_PIXELS                                          0x0CF4
#define GL_UNPACK_ALIGNMENT                                            0x0CF5
#define GL_PACK_SWAP_BYTES                                             0x0D00
#define GL_PACK_LSB_FIRST                                              0x0D01
#define GL_PACK_ROW_LENGTH                                             0x0D02
#define GL_PACK_SKIP_ROWS                                              0x0D03
#define GL_PACK_SKIP_PIXELS                                            0x0D04
#define GL_PACK_ALIGNMENT                                              0x0D05
#define GL_MAX_CLIP_DISTANCES                                          0x0D32
#define GL_MAX_TEXTURE_SIZE                                            0x0D33
#define GL_MAX_VIEWPORT_DIMS                                           0x0D3A
#define GL_SUBPIXEL_BITS                                               0x0D50
#define GL_TEXTURE_1D                                                  0x0DE0
#define GL_TEXTURE_2D                                                  0x0DE1
#define GL_TEXTURE_WIDTH                                               0x1000
#define GL_TEXTURE_HEIGHT                                              0x1001
#define GL_TEXTURE_INTERNAL_FORMAT                                     0x1003
#define GL_TEXTURE_BORDER_COLOR                                        0x1004
#define GL_TEXTURE_TARGET                                              0x1006
#define GL_DONT_CARE                                                   0x1100
#define GL_FASTEST                                                     0x1101
#define GL_NICEST                                                      0x1102
#define GL_BYTE                                                        0x1400
#define GL_UNSIGNED_BYTE                                               0x1401
#define GL_SHORT                                                       0x1402
#define GL_UNSIGNED_SHORT                                              0x1403
#define GL_INT                                                         0x1404
#define GL_UNSIGNED_INT                                                0x1405
#define GL_FLOAT                                                       0x1406
#define GL_DOUBLE                                                      0x140A
#define GL_HALF_FLOAT                                                  0x140B
#define GL_FIXED                                                       0x140C
#define GL_CLEAR                                                       0x1500
#define GL_AND                                                         0x1501
#define GL_AND_REVERSE                                                 0x1502
#define GL_COPY                                                        0x1503
#define GL_AND_INVERTED                                                0x1504
#define GL_NOOP                                                        0x1505
#define GL_XOR                                                         0x1506
#define GL_OR                                                          0x1507
#define GL_NOR                                                         0x1508
#define GL_EQUIV                                                       0x1509
#define GL_INVERT                                                      0x150A
#define GL_OR_REVERSE                                                  0x150B
#define GL_COPY_INVERTED                                               0x150C
#define GL_OR_INVERTED                                                 0x150D
#define GL_NAND                                                        0x150E
#define GL_SET                                                         0x150F
#define GL_TEXTURE                                                     0x1702
#define GL_COLOR                                                       0x1800
#define GL_DEPTH                                                       0x1801
#define GL_STENCIL                                                     0x1802
#define GL_STENCIL_INDEX                                               0x1901
#define GL_DEPTH_COMPONENT                                             0x1902
#define GL_RED                                                         0x1903
#define GL_GREEN                                                       0x1904
#define GL_BLUE                                                        0x1905
#define GL_ALPHA                                                       0x1906
#define GL_RGB                                                         0x1907
#define GL_RGBA                                                        0x1908
#define GL_POINT                                                       0x1B00
#define GL_LINE                                                        0x1B01
#define GL_FILL                                                        0x1B02
#define GL_KEEP                                                        0x1E00
#define GL_REPLACE                                                     0x1E01
#define GL_INCR                                                        0x1E02
#define GL_DECR                                                        0x1E03
#define GL_VENDOR                                                      0x1F00
#define GL_RENDERER                                                    0x1F01
#define GL_VERSION                                                     0x1F02
#define GL_EXTENSIONS                                                  0x1F03
#define GL_NEAREST                                                     0x2600
#define GL_LINEAR                                                      0x2601
#define GL_NEAREST_MIPMAP_NEAREST                                      0x2700
#define GL_LINEAR_MIPMAP_NEAREST                                       0x2701
#define GL_NEAREST_MIPMAP_LINEAR                                       0x2702
#define GL_LINEAR_MIPMAP_LINEAR                                        0x2703
#define GL_TEXTURE_MAG_FILTER                                          0x2800
#define GL_TEXTURE_MIN_FILTER                                          0x2801
#define GL_TEXTURE_WRAP_S                                              0x2802
#define GL_TEXTURE_WRAP_T                                              0x2803
#define GL_REPEAT                                                      0x2901
#define GL_POLYGON_OFFSET_UNITS                                        0x2A00
#define GL_POLYGON_OFFSET_POINT                                        0x2A01
#define GL_POLYGON_OFFSET_LINE                                         0x2A02
#define GL_R3_G3_B2                                                    0x2A10
#define GL_POLYGON_OFFSET_FILL                                         0x8037
#define GL_POLYGON_OFFSET_FACTOR                                       0x8038
#define GL_RGB4                                                        0x804F
#define GL_RGB5                                                        0x8050
#define GL_RGB8                                                        0x8051
#define GL_RGB10                                                       0x8052
#define GL_RGB12                                                       0x8053
#define GL_RGB16                                                       0x8054
#define GL_RGBA2                                                       0x8055
#define GL_RGBA4                                                       0x8056
#define GL_RGB5_A1                                                     0x8057
#define GL_RGBA8                                                       0x8058
#define GL_RGB10_A2                                                    0x8059
#define GL_RGBA12                                                      0x805A
#define GL_RGBA16                                                      0x805B
#define GL_TEXTURE_RED_SIZE                                            0x805C
#define GL_TEXTURE_GREEN_SIZE                                          0x805D
#define GL_TEXTURE_BLUE_SIZE                                           0x805E
#define GL_TEXTURE_ALPHA_SIZE                                          0x805F
#define GL_PROXY_TEXTURE_1D                                            0x8063
#define GL_PROXY_TEXTURE_2D                                            0x8064
#define GL_TEXTURE_BINDING_1D                                          0x8068
#define GL_TEXTURE_BINDING_2D                                          0x8069
#define GL_VERTEX_ARRAY                                                0x8074

/* ---- GL 1.2 - 1.5 ---- */
#define GL_UNSIGNED_BYTE_3_3_2                                         0x8032
#define GL_UNSIGNED_SHORT_4_4_4_4                                      0x8033
#define GL_UNSIGNED_SHORT_5_5_5_1                                      0x8034
#define GL_UNSIGNED_INT_8_8_8_8                                        0x8035
#define GL_UNSIGNED_INT_10_10_10_2                                     0x8036
#define GL_TEXTURE_BINDING_3D                                          0x806A
#define GL_PACK_SKIP_IMAGES                                            0x806B
#define GL_PACK_IMAGE_HEIGHT                                           0x806C
#define GL_UNPACK_SKIP_IMAGES                                          0x806D
#define GL_UNPACK_IMAGE_HEIGHT                                         0x806E
#define GL_TEXTURE_3D                                                  0x806F
#define GL_PROXY_TEXTURE_3D                                            0x8070
#define GL_TEXTURE_DEPTH                                               0x8071
#define GL_TEXTURE_WRAP_R                                              0x8072
#define GL_MAX_3D_TEXTURE_SIZE                                         0x8073
#define GL_UNSIGNED_BYTE_2_3_3_REV                                     0x8362
#define GL_UNSIGNED_SHORT_5_6_5                                        0x8363
#define GL_UNSIGNED_SHORT_5_6_5_REV                                    0x8364
#define GL_UNSIGNED_SHORT_4_4_4_4_REV                                  0x8365
#define GL_UNSIGNED_SHORT_1_5_5_5_REV                                  0x8366
#define GL_UNSIGNED_INT_8_8_8_8_REV                                    0x8367
#define GL_UNSIGNED_INT_2_10_10_10_REV                                 0x8368
#define GL_BGR                                                         0x80E0
#define GL_BGRA                                                        0x80E1
#define GL_MAX_ELEMENTS_VERTICES                                       0x80E8
#define GL_MAX_ELEMENTS_INDICES                                        0x80E9
#define GL_CLAMP_TO_BORDER                                             0x812D
#define GL_CLAMP_TO_EDGE                                               0x812F
#define GL_TEXTURE_MIN_LOD                                             0x813A
#define GL_TEXTURE_MAX_LOD                                             0x813B
#define GL_TEXTURE_BASE_LEVEL                                          0x813C
#define GL_TEXTURE_MAX_LEVEL                                           0x813D
#define GL_SMOOTH_POINT_SIZE_RANGE                                     0x0B12
#define GL_SMOOTH_POINT_SIZE_GRANULARITY                               0x0B13
#define GL_SMOOTH_LINE_WIDTH_RANGE                                     0x0B22
#define GL_SMOOTH_LINE_WIDTH_GRANULARITY                               0x0B23
#define GL_ALIASED_LINE_WIDTH_RANGE                                    0x846E
#define GL_ACTIVE_TEXTURE                                              0x84E0
#define GL_MULTISAMPLE                                                 0x809D
#define GL_SAMPLE_ALPHA_TO_COVERAGE                                    0x809E
#define GL_SAMPLE_ALPHA_TO_ONE                                         0x809F
#define GL_SAMPLE_COVERAGE                                             0x80A0
#define GL_SAMPLE_BUFFERS                                              0x80A8
#define GL_SAMPLES                                                     0x80A9
#define GL_SAMPLE_COVERAGE_VALUE                                       0x80AA
#define GL_SAMPLE_COVERAGE_INVERT                                      0x80AB
#define GL_TEXTURE_CUBE_MAP                                            0x8513
#define GL_TEXTURE_BINDING_CUBE_MAP                                    0x8514
#define GL_TEXTURE_CUBE_MAP_POSITIVE_X                                 0x8515
#define GL_TEXTURE_CUBE_MAP_NEGATIVE_X                                 0x8516
#define GL_TEXTURE_CUBE_MAP_POSITIVE_Y                                 0x8517
#define GL_TEXTURE_CUBE_MAP_NEGATIVE_Y                                 0x8518
#define GL_TEXTURE_CUBE_MAP_POSITIVE_Z                                 0x8519
#define GL_TEXTURE_CUBE_MAP_NEGATIVE_Z                                 0x851A
#define GL_PROXY_TEXTURE_CUBE_MAP                                      0x851B
#define GL_MAX_CUBE_MAP_TEXTURE_SIZE                                   0x851C
#define GL_COMPRESSED_RGB                                              0x84ED
#define GL_COMPRESSED_RGBA                                             0x84EE
#define GL_TEXTURE_COMPRESSION_HINT                                    0x84EF
#define GL_TEXTURE_COMPRESSED_IMAGE_SIZE                               0x86A0
#define GL_TEXTURE_COMPRESSED                                          0x86A1
#define GL_NUM_COMPRESSED_TEXTURE_FORMATS                              0x86A2
#define GL_COMPRESSED_TEXTURE_FORMATS                                  0x86A3
#define GL_BLEND_DST_RGB                                               0x80C8
#define GL_BLEND_SRC_RGB                                               0x80C9
#define GL_BLEND_DST_ALPHA                                             0x80CA
#define GL_BLEND_SRC_ALPHA                                             0x80CB
#define GL_POINT_FADE_THRESHOLD_SIZE                                   0x8128
#define GL_DEPTH_COMPONENT16                                           0x81A5
#define GL_DEPTH_COMPONENT24                                           0x81A6
#define GL_DEPTH_COMPONENT32                                           0x81A7
#define GL_MIRRORED_REPEAT                                             0x8370
#define GL_MAX_TEXTURE_LOD_BIAS                                        0x84FD
#define GL_TEXTURE_LOD_BIAS                                            0x8501
#define GL_INCR_WRAP                                                   0x8507
#define GL_DECR_WRAP                                                   0x8508
#define GL_TEXTURE_DEPTH_SIZE                                          0x884A
#define GL_TEXTURE_COMPARE_MODE                                        0x884C
#define GL_TEXTURE_COMPARE_FUNC                                        0x884D
#define GL_BLEND_COLOR                                                 0x8005
#define GL_BLEND_EQUATION                                              0x8009
#define GL_CONSTANT_COLOR                                              0x8001
#define GL_ONE_MINUS_CONSTANT_COLOR                                    0x8002
#define GL_CONSTANT_ALPHA                                              0x8003
#define GL_ONE_MINUS_CONSTANT_ALPHA                                    0x8004
#define GL_FUNC_ADD                                                    0x8006
#define GL_FUNC_REVERSE_SUBTRACT                                       0x800B
#define GL_FUNC_SUBTRACT                                               0x800A
#define GL_MIN                                                         0x8007
#define GL_MAX                                                         0x8008
#define GL_BUFFER_SIZE                                                 0x8764
#define GL_BUFFER_USAGE                                                0x8765
#define GL_QUERY_COUNTER_BITS                                          0x8864
#define GL_CURRENT_QUERY                                               0x8865
#define GL_QUERY_RESULT                                                0x8866
#define GL_QUERY_RESULT_AVAILABLE                                      0x8867
#define GL_ARRAY_BUFFER                                                0x8892
#define GL_ELEMENT_ARRAY_BUFFER                                        0x8893
#define GL_ARRAY_BUFFER_BINDING                                        0x8894
#define GL_ELEMENT_ARRAY_BUFFER_BINDING                                0x8895
#define GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING                          0x889F
#define GL_READ_ONLY                                                   0x88B8
#define GL_WRITE_ONLY                                                  0x88B9
#define GL_READ_WRITE                                                  0x88BA
#define GL_BUFFER_ACCESS                                               0x88BB
#define GL_BUFFER_MAPPED                                               0x88BC
#define GL_BUFFER_MAP_POINTER                                          0x88BD
#define GL_STREAM_DRAW                                                 0x88E0
#define GL_STREAM_READ                                                 0x88E1
#define GL_STREAM_COPY                                                 0x88E2
#define GL_STATIC_DRAW                                                 0x88E4
#define GL_STATIC_READ                                                 0x88E5
#define GL_STATIC_COPY                                                 0x88E6
#define GL_DYNAMIC_DRAW                                                0x88E8
#define GL_DYNAMIC_READ                                                0x88E9
#define GL_DYNAMIC_COPY                                                0x88EA
#define GL_SAMPLES_PASSED                                              0x8914
#define GL_SRC1_ALPHA                                                  0x8589

/* ---- GL 2.0 / 2.1 ---- */
#define GL_BLEND_EQUATION_RGB                                          0x8009
#define GL_VERTEX_ATTRIB_ARRAY_ENABLED                                 0x8622
#define GL_VERTEX_ATTRIB_ARRAY_SIZE                                    0x8623
#define GL_VERTEX_ATTRIB_ARRAY_STRIDE                                  0x8624
#define GL_VERTEX_ATTRIB_ARRAY_TYPE                                    0x8625
#define GL_CURRENT_VERTEX_ATTRIB                                       0x8626
#define GL_VERTEX_PROGRAM_POINT_SIZE                                   0x8642
#define GL_VERTEX_ATTRIB_ARRAY_POINTER                                 0x8645
#define GL_STENCIL_BACK_FUNC                                           0x8800
#define GL_STENCIL_BACK_FAIL                                           0x8801
#define GL_STENCIL_BACK_PASS_DEPTH_FAIL                                0x8802
#define GL_STENCIL_BACK_PASS_DEPTH_PASS                                0x8803
#define GL_MAX_DRAW_BUFFERS                                            0x8824
#define GL_BLEND_EQUATION_ALPHA                                        0x883D
#define GL_MAX_VERTEX_ATTRIBS                                          0x8869
#define GL_VERTEX_ATTRIB_ARRAY_NORMALIZED                              0x886A
#define GL_MAX_TEXTURE_IMAGE_UNITS                                     0x8872
#define GL_FRAGMENT_SHADER                                             0x8B30
#define GL_VERTEX_SHADER                                               0x8B31
#define GL_MAX_FRAGMENT_UNIFORM_COMPONENTS                             0x8B49
#define GL_MAX_VERTEX_UNIFORM_COMPONENTS                               0x8B4A
#define GL_MAX_VARYING_FLOATS                                          0x8B4B
#define GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS                              0x8B4C
#define GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS                            0x8B4D
#define GL_SHADER_TYPE                                                 0x8B4F
#define GL_FLOAT_VEC2                                                  0x8B50
#define GL_FLOAT_VEC3                                                  0x8B51
#define GL_FLOAT_VEC4                                                  0x8B52
#define GL_INT_VEC2                                                    0x8B53
#define GL_INT_VEC3                                                    0x8B54
#define GL_INT_VEC4                                                    0x8B55
#define GL_BOOL                                                        0x8B56
#define GL_BOOL_VEC2                                                   0x8B57
#define GL_BOOL_VEC3                                                   0x8B58
#define GL_BOOL_VEC4                                                   0x8B59
#define GL_FLOAT_MAT2                                                  0x8B5A
#define GL_FLOAT_MAT3                                                  0x8B5B
#define GL_FLOAT_MAT4                                                  0x8B5C
#define GL_SAMPLER_1D                                                  0x8B5D
#define GL_SAMPLER_2D                                                  0x8B5E
#define GL_SAMPLER_3D                                                  0x8B5F
#define GL_SAMPLER_CUBE                                                0x8B60
#define GL_SAMPLER_1D_SHADOW                                           0x8B61
#define GL_SAMPLER_2D_SHADOW                                           0x8B62
#define GL_DELETE_STATUS                                               0x8B80
#define GL_COMPILE_STATUS                                              0x8B81
#define GL_LINK_STATUS                                                 0x8B82
#define GL_VALIDATE_STATUS                                             0x8B83
#define GL_INFO_LOG_LENGTH                                             0x8B84
#define GL_ATTACHED_SHADERS                                            0x8B85
#define GL_ACTIVE_UNIFORMS                                             0x8B86
#define GL_ACTIVE_UNIFORM_MAX_LENGTH                                   0x8B87
#define GL_SHADER_SOURCE_LENGTH                                        0x8B88
#define GL_ACTIVE_ATTRIBUTES                                           0x8B89
#define GL_ACTIVE_ATTRIBUTE_MAX_LENGTH                                 0x8B8A
#define GL_FRAGMENT_SHADER_DERIVATIVE_HINT                             0x8B8B
#define GL_SHADING_LANGUAGE_VERSION                                    0x8B8C
#define GL_CURRENT_PROGRAM                                             0x8B8D
#define GL_POINT_SPRITE_COORD_ORIGIN                                   0x8CA0
#define GL_LOWER_LEFT                                                  0x8CA1
#define GL_UPPER_LEFT                                                  0x8CA2
#define GL_STENCIL_BACK_REF                                            0x8CA3
#define GL_STENCIL_BACK_VALUE_MASK                                     0x8CA4
#define GL_STENCIL_BACK_WRITEMASK                                      0x8CA5
#define GL_PIXEL_PACK_BUFFER                                           0x88EB
#define GL_PIXEL_UNPACK_BUFFER                                         0x88EC
#define GL_PIXEL_PACK_BUFFER_BINDING                                   0x88ED
#define GL_PIXEL_UNPACK_BUFFER_BINDING                                 0x88EF
#define GL_FLOAT_MAT2x3                                                0x8B65
#define GL_FLOAT_MAT2x4                                                0x8B66
#define GL_FLOAT_MAT3x2                                                0x8B67
#define GL_FLOAT_MAT3x4                                                0x8B68
#define GL_FLOAT_MAT4x2                                                0x8B69
#define GL_FLOAT_MAT4x3                                                0x8B6A
#define GL_SRGB                                                        0x8C40
#define GL_SRGB8                                                       0x8C41
#define GL_SRGB_ALPHA                                                  0x8C42
#define GL_SRGB8_ALPHA8                                                0x8C43
#define GL_COMPRESSED_SRGB                                             0x8C48
#define GL_COMPRESSED_SRGB_ALPHA                                       0x8C49

/* ---- GL 3.0 ---- */
#define GL_COMPARE_REF_TO_TEXTURE                                      0x884E
#define GL_MAJOR_VERSION                                               0x821B
#define GL_MINOR_VERSION                                               0x821C
#define GL_NUM_EXTENSIONS                                              0x821D
#define GL_CONTEXT_FLAGS                                               0x821E
#define GL_COMPRESSED_RED                                              0x8225
#define GL_COMPRESSED_RG                                               0x8226
#define GL_CONTEXT_FLAG_FORWARD_COMPATIBLE_BIT                         0x00000001
#define GL_RGBA32F                                                     0x8814
#define GL_RGB32F                                                      0x8815
#define GL_RGBA16F                                                     0x881A
#define GL_RGB16F                                                      0x881B
#define GL_VERTEX_ATTRIB_ARRAY_INTEGER                                 0x88FD
#define GL_MAX_ARRAY_TEXTURE_LAYERS                                    0x88FF
#define GL_MIN_PROGRAM_TEXEL_OFFSET                                    0x8904
#define GL_MAX_PROGRAM_TEXEL_OFFSET                                    0x8905
#define GL_CLAMP_READ_COLOR                                            0x891C
#define GL_FIXED_ONLY                                                  0x891D
#define GL_MAX_VARYING_COMPONENTS                                      0x8B4B
#define GL_TEXTURE_1D_ARRAY                                            0x8C18
#define GL_PROXY_TEXTURE_1D_ARRAY                                      0x8C19
#define GL_TEXTURE_2D_ARRAY                                            0x8C1A
#define GL_PROXY_TEXTURE_2D_ARRAY                                      0x8C1B
#define GL_TEXTURE_BINDING_1D_ARRAY                                    0x8C1C
#define GL_TEXTURE_BINDING_2D_ARRAY                                    0x8C1D
#define GL_R11F_G11F_B10F                                              0x8C3A
#define GL_UNSIGNED_INT_10F_11F_11F_REV                                0x8C3B
#define GL_RGB9_E5                                                     0x8C3D
#define GL_UNSIGNED_INT_5_9_9_9_REV                                    0x8C3E
#define GL_TEXTURE_SHARED_SIZE                                         0x8C3F
#define GL_TRANSFORM_FEEDBACK_VARYING_MAX_LENGTH                       0x8C76
#define GL_TRANSFORM_FEEDBACK_BUFFER_MODE                              0x8C7F
#define GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS                  0x8C80
#define GL_TRANSFORM_FEEDBACK_VARYINGS                                 0x8C83
#define GL_TRANSFORM_FEEDBACK_BUFFER_START                             0x8C84
#define GL_TRANSFORM_FEEDBACK_BUFFER_SIZE                              0x8C85
#define GL_PRIMITIVES_GENERATED                                        0x8C87
#define GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN                       0x8C88
#define GL_RASTERIZER_DISCARD                                          0x8C89
#define GL_MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS               0x8C8A
#define GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS                     0x8C8B
#define GL_INTERLEAVED_ATTRIBS                                         0x8C8C
#define GL_SEPARATE_ATTRIBS                                            0x8C8D
#define GL_TRANSFORM_FEEDBACK_BUFFER                                   0x8C8E
#define GL_TRANSFORM_FEEDBACK_BUFFER_BINDING                           0x8C8F
#define GL_RGBA32UI                                                    0x8D70
#define GL_RGB32UI                                                     0x8D71
#define GL_RGBA16UI                                                    0x8D76
#define GL_RGB16UI                                                     0x8D77
#define GL_RGBA8UI                                                     0x8D7C
#define GL_RGB8UI                                                      0x8D7D
#define GL_RGBA32I                                                     0x8D82
#define GL_RGB32I                                                      0x8D83
#define GL_RGBA16I                                                     0x8D88
#define GL_RGB16I                                                      0x8D89
#define GL_RGBA8I                                                      0x8D8E
#define GL_RGB8I                                                       0x8D8F
#define GL_RED_INTEGER                                                 0x8D94
#define GL_GREEN_INTEGER                                               0x8D95
#define GL_BLUE_INTEGER                                                0x8D96
#define GL_RGB_INTEGER                                                 0x8D98
#define GL_RGBA_INTEGER                                                0x8D99
#define GL_BGR_INTEGER                                                 0x8D9A
#define GL_BGRA_INTEGER                                                0x8D9B
#define GL_SAMPLER_1D_ARRAY                                            0x8DC0
#define GL_SAMPLER_2D_ARRAY                                            0x8DC1
#define GL_SAMPLER_1D_ARRAY_SHADOW                                     0x8DC3
#define GL_SAMPLER_2D_ARRAY_SHADOW                                     0x8DC4
#define GL_SAMPLER_CUBE_SHADOW                                         0x8DC5
#define GL_UNSIGNED_INT_VEC2                                           0x8DC6
#define GL_UNSIGNED_INT_VEC3                                           0x8DC7
#define GL_UNSIGNED_INT_VEC4                                           0x8DC8
#define GL_INT_SAMPLER_1D                                              0x8DC9
#define GL_INT_SAMPLER_2D                                              0x8DCA
#define GL_INT_SAMPLER_3D                                              0x8DCB
#define GL_INT_SAMPLER_CUBE                                            0x8DCC
#define GL_INT_SAMPLER_1D_ARRAY                                        0x8DCE
#define GL_INT_SAMPLER_2D_ARRAY                                        0x8DCF
#define GL_UNSIGNED_INT_SAMPLER_1D                                     0x8DD1
#define GL_UNSIGNED_INT_SAMPLER_2D                                     0x8DD2
#define GL_UNSIGNED_INT_SAMPLER_3D                                     0x8DD3
#define GL_UNSIGNED_INT_SAMPLER_CUBE                                   0x8DD4
#define GL_UNSIGNED_INT_SAMPLER_1D_ARRAY                               0x8DD6
#define GL_UNSIGNED_INT_SAMPLER_2D_ARRAY                               0x8DD7
#define GL_QUERY_WAIT                                                  0x8E13
#define GL_QUERY_NO_WAIT                                               0x8E14
#define GL_QUERY_BY_REGION_WAIT                                        0x8E15
#define GL_QUERY_BY_REGION_NO_WAIT                                     0x8E16
#define GL_BUFFER_ACCESS_FLAGS                                         0x911F
#define GL_BUFFER_MAP_LENGTH                                           0x9120
#define GL_BUFFER_MAP_OFFSET                                           0x9121
#define GL_DEPTH_COMPONENT32F                                          0x8CAC
#define GL_DEPTH32F_STENCIL8                                           0x8CAD
#define GL_FLOAT_32_UNSIGNED_INT_24_8_REV                              0x8DAD
#define GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING                       0x8210
#define GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE                       0x8211
#define GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE                             0x8212
#define GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE                           0x8213
#define GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE                            0x8214
#define GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE                           0x8215
#define GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE                           0x8216
#define GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE                         0x8217
#define GL_FRAMEBUFFER_DEFAULT                                         0x8218
#define GL_FRAMEBUFFER_UNDEFINED                                       0x8219
#define GL_DEPTH_STENCIL_ATTACHMENT                                    0x821A
#define GL_MAX_RENDERBUFFER_SIZE                                       0x84E8
#define GL_DEPTH_STENCIL                                               0x84F9
#define GL_UNSIGNED_INT_24_8                                           0x84FA
#define GL_DEPTH24_STENCIL8                                            0x88F0
#define GL_TEXTURE_STENCIL_SIZE                                        0x88F1
#define GL_TEXTURE_RED_TYPE                                            0x8C10
#define GL_TEXTURE_GREEN_TYPE                                          0x8C11
#define GL_TEXTURE_BLUE_TYPE                                           0x8C12
#define GL_TEXTURE_ALPHA_TYPE                                          0x8C13
#define GL_TEXTURE_DEPTH_TYPE                                          0x8C16
#define GL_UNSIGNED_NORMALIZED                                         0x8C17
#define GL_FRAMEBUFFER_BINDING                                         0x8CA6
#define GL_DRAW_FRAMEBUFFER_BINDING                                    0x8CA6
#define GL_RENDERBUFFER_BINDING                                        0x8CA7
#define GL_READ_FRAMEBUFFER                                            0x8CA8
#define GL_DRAW_FRAMEBUFFER                                            0x8CA9
#define GL_READ_FRAMEBUFFER_BINDING                                    0x8CAA
#define GL_RENDERBUFFER_SAMPLES                                        0x8CAB
#define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE                          0x8CD0
#define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME                          0x8CD1
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL                        0x8CD2
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE                0x8CD3
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LAYER                        0x8CD4
#define GL_FRAMEBUFFER_COMPLETE                                        0x8CD5
#define GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT                           0x8CD6
#define GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT                   0x8CD7
#define GL_FRAMEBUFFER_INCOMPLETE_DRAW_BUFFER                          0x8CDB
#define GL_FRAMEBUFFER_INCOMPLETE_READ_BUFFER                          0x8CDC
#define GL_FRAMEBUFFER_UNSUPPORTED                                     0x8CDD
#define GL_MAX_COLOR_ATTACHMENTS                                       0x8CDF
#define GL_DEPTH_ATTACHMENT                                            0x8D00
#define GL_STENCIL_ATTACHMENT                                          0x8D20
#define GL_FRAMEBUFFER                                                 0x8D40
#define GL_RENDERBUFFER                                                0x8D41
#define GL_RENDERBUFFER_WIDTH                                          0x8D42
#define GL_RENDERBUFFER_HEIGHT                                         0x8D43
#define GL_RENDERBUFFER_INTERNAL_FORMAT                                0x8D44
#define GL_STENCIL_INDEX1                                              0x8D46
#define GL_STENCIL_INDEX4                                              0x8D47
#define GL_STENCIL_INDEX8                                              0x8D48
#define GL_STENCIL_INDEX16                                             0x8D49
#define GL_RENDERBUFFER_RED_SIZE                                       0x8D50
#define GL_RENDERBUFFER_GREEN_SIZE                                     0x8D51
#define GL_RENDERBUFFER_BLUE_SIZE                                      0x8D52
#define GL_RENDERBUFFER_ALPHA_SIZE                                     0x8D53
#define GL_RENDERBUFFER_DEPTH_SIZE                                     0x8D54
#define GL_RENDERBUFFER_STENCIL_SIZE                                   0x8D55
#define GL_FRAMEBUFFER_INCOMPLETE_MULTISAMPLE                          0x8D56
#define GL_MAX_SAMPLES                                                 0x8D57
#define GL_FRAMEBUFFER_SRGB                                            0x8DB9
#define GL_MAP_READ_BIT                                                0x0001
#define GL_MAP_WRITE_BIT                                               0x0002
#define GL_MAP_INVALIDATE_RANGE_BIT                                    0x0004
#define GL_MAP_INVALIDATE_BUFFER_BIT                                   0x0008
#define GL_MAP_FLUSH_EXPLICIT_BIT                                      0x0010
#define GL_MAP_UNSYNCHRONIZED_BIT                                      0x0020
#define GL_COMPRESSED_RED_RGTC1                                        0x8DBB
#define GL_COMPRESSED_SIGNED_RED_RGTC1                                 0x8DBC
#define GL_COMPRESSED_RG_RGTC2                                         0x8DBD
#define GL_COMPRESSED_SIGNED_RG_RGTC2                                  0x8DBE
#define GL_RG                                                          0x8227
#define GL_RG_INTEGER                                                  0x8228
#define GL_R8                                                          0x8229
#define GL_R16                                                         0x822A
#define GL_RG8                                                         0x822B
#define GL_RG16                                                        0x822C
#define GL_R16F                                                        0x822D
#define GL_R32F                                                        0x822E
#define GL_RG16F                                                       0x822F
#define GL_RG32F                                                       0x8230
#define GL_R8I                                                         0x8231
#define GL_R8UI                                                        0x8232
#define GL_R16I                                                        0x8233
#define GL_R16UI                                                       0x8234
#define GL_R32I                                                        0x8235
#define GL_R32UI                                                       0x8236
#define GL_RG8I                                                        0x8237
#define GL_RG8UI                                                       0x8238
#define GL_RG16I                                                       0x8239
#define GL_RG16UI                                                      0x823A
#define GL_RG32I                                                       0x823B
#define GL_RG32UI                                                      0x823C
#define GL_VERTEX_ARRAY_BINDING                                        0x85B5

/* ---- GL 3.1 ---- */
#define GL_SAMPLER_2D_RECT                                             0x8B63
#define GL_SAMPLER_2D_RECT_SHADOW                                      0x8B64
#define GL_SAMPLER_BUFFER                                              0x8DC2
#define GL_INT_SAMPLER_2D_RECT                                         0x8DCD
#define GL_INT_SAMPLER_BUFFER                                          0x8DD0
#define GL_UNSIGNED_INT_SAMPLER_2D_RECT                                0x8DD5
#define GL_UNSIGNED_INT_SAMPLER_BUFFER                                 0x8DD8
#define GL_TEXTURE_BUFFER                                              0x8C2A
#define GL_MAX_TEXTURE_BUFFER_SIZE                                     0x8C2B
#define GL_TEXTURE_BINDING_BUFFER                                      0x8C2C
#define GL_TEXTURE_BUFFER_DATA_STORE_BINDING                           0x8C2D
#define GL_TEXTURE_RECTANGLE                                           0x84F5
#define GL_TEXTURE_BINDING_RECTANGLE                                   0x84F6
#define GL_PROXY_TEXTURE_RECTANGLE                                     0x84F7
#define GL_MAX_RECTANGLE_TEXTURE_SIZE                                  0x84F8
#define GL_R8_SNORM                                                    0x8F94
#define GL_RG8_SNORM                                                   0x8F95
#define GL_RGB8_SNORM                                                  0x8F96
#define GL_RGBA8_SNORM                                                 0x8F97
#define GL_R16_SNORM                                                   0x8F98
#define GL_RG16_SNORM                                                  0x8F99
#define GL_RGB16_SNORM                                                 0x8F9A
#define GL_RGBA16_SNORM                                                0x8F9B
#define GL_SIGNED_NORMALIZED                                           0x8F9C
#define GL_PRIMITIVE_RESTART                                           0x8F9D
#define GL_PRIMITIVE_RESTART_INDEX                                     0x8F9E
#define GL_COPY_READ_BUFFER                                            0x8F36
#define GL_COPY_WRITE_BUFFER                                           0x8F37
#define GL_UNIFORM_BUFFER                                              0x8A11
#define GL_UNIFORM_BUFFER_BINDING                                      0x8A28
#define GL_UNIFORM_BUFFER_START                                        0x8A29
#define GL_UNIFORM_BUFFER_SIZE                                         0x8A2A
#define GL_MAX_VERTEX_UNIFORM_BLOCKS                                   0x8A2B
#define GL_MAX_GEOMETRY_UNIFORM_BLOCKS                                 0x8A2C
#define GL_MAX_FRAGMENT_UNIFORM_BLOCKS                                 0x8A2D
#define GL_MAX_COMBINED_UNIFORM_BLOCKS                                 0x8A2E
#define GL_MAX_UNIFORM_BUFFER_BINDINGS                                 0x8A2F
#define GL_MAX_UNIFORM_BLOCK_SIZE                                      0x8A30
#define GL_MAX_COMBINED_VERTEX_UNIFORM_COMPONENTS                      0x8A31
#define GL_MAX_COMBINED_GEOMETRY_UNIFORM_COMPONENTS                    0x8A32
#define GL_MAX_COMBINED_FRAGMENT_UNIFORM_COMPONENTS                    0x8A33
#define GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT                             0x8A34
#define GL_ACTIVE_UNIFORM_BLOCK_MAX_NAME_LENGTH                        0x8A35
#define GL_ACTIVE_UNIFORM_BLOCKS                                       0x8A36
#define GL_UNIFORM_TYPE                                                0x8A37
#define GL_UNIFORM_SIZE                                                0x8A38
#define GL_UNIFORM_NAME_LENGTH                                         0x8A39
#define GL_UNIFORM_BLOCK_INDEX                                         0x8A3A
#define GL_UNIFORM_OFFSET                                              0x8A3B
#define GL_UNIFORM_ARRAY_STRIDE                                        0x8A3C
#define GL_UNIFORM_MATRIX_STRIDE                                       0x8A3D
#define GL_UNIFORM_IS_ROW_MAJOR                                        0x8A3E
#define GL_UNIFORM_BLOCK_BINDING                                       0x8A3F
#define GL_UNIFORM_BLOCK_DATA_SIZE                                     0x8A40
#define GL_UNIFORM_BLOCK_NAME_LENGTH                                   0x8A41
#define GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS                               0x8A42
#define GL_UNIFORM_BLOCK_ACTIVE_UNIFORM_INDICES                        0x8A43
#define GL_UNIFORM_BLOCK_REFERENCED_BY_VERTEX_SHADER                   0x8A44
#define GL_UNIFORM_BLOCK_REFERENCED_BY_GEOMETRY_SHADER                 0x8A45
#define GL_UNIFORM_BLOCK_REFERENCED_BY_FRAGMENT_SHADER                 0x8A46
#define GL_INVALID_INDEX                                               0xFFFFFFFFu

/* ---- GL 3.2 ---- */
#define GL_CONTEXT_CORE_PROFILE_BIT                                    0x00000001
#define GL_CONTEXT_COMPATIBILITY_PROFILE_BIT                           0x00000002
#define GL_LINES_ADJACENCY                                             0x000A
#define GL_LINE_STRIP_ADJACENCY                                        0x000B
#define GL_TRIANGLES_ADJACENCY                                         0x000C
#define GL_TRIANGLE_STRIP_ADJACENCY                                    0x000D
#define GL_PROGRAM_POINT_SIZE                                          0x8642
#define GL_MAX_GEOMETRY_TEXTURE_IMAGE_UNITS                            0x8C29
#define GL_FRAMEBUFFER_ATTACHMENT_LAYERED                              0x8DA7
#define GL_FRAMEBUFFER_INCOMPLETE_LAYER_TARGETS                        0x8DA8
#define GL_GEOMETRY_SHADER                                             0x8DD9
#define GL_GEOMETRY_VERTICES_OUT                                       0x8916
#define GL_GEOMETRY_INPUT_TYPE                                         0x8917
#define GL_GEOMETRY_OUTPUT_TYPE                                        0x8918
#define GL_MAX_GEOMETRY_UNIFORM_COMPONENTS                             0x8DDF
#define GL_MAX_GEOMETRY_OUTPUT_VERTICES                                0x8DE0
#define GL_MAX_GEOMETRY_TOTAL_OUTPUT_COMPONENTS                        0x8DE1
#define GL_MAX_VERTEX_OUTPUT_COMPONENTS                                0x9122
#define GL_MAX_GEOMETRY_INPUT_COMPONENTS                               0x9123
#define GL_MAX_GEOMETRY_OUTPUT_COMPONENTS                              0x9124
#define GL_MAX_FRAGMENT_INPUT_COMPONENTS                               0x9125
#define GL_CONTEXT_PROFILE_MASK                                        0x9126
#define GL_DEPTH_CLAMP                                                 0x864F
#define GL_QUADS_FOLLOW_PROVOKING_VERTEX_CONVENTION                    0x8E4C
#define GL_FIRST_VERTEX_CONVENTION                                     0x8E4D
#define GL_LAST_VERTEX_CONVENTION                                      0x8E4E
#define GL_PROVOKING_VERTEX                                            0x8E4F
#define GL_TEXTURE_CUBE_MAP_SEAMLESS                                   0x884F
#define GL_MAX_SERVER_WAIT_TIMEOUT                                     0x9111
#define GL_OBJECT_TYPE                                                 0x9112
#define GL_SYNC_CONDITION                                              0x9113
#define GL_SYNC_STATUS                                                 0x9114
#define GL_SYNC_FLAGS                                                  0x9115
#define GL_SYNC_FENCE                                                  0x9116
#define GL_SYNC_GPU_COMMANDS_COMPLETE                                  0x9117
#define GL_UNSIGNALED                                                  0x9118
#define GL_SIGNALED                                                    0x9119
#define GL_ALREADY_SIGNALED                                            0x911A
#define GL_TIMEOUT_EXPIRED                                             0x911B
#define GL_CONDITION_SATISFIED                                         0x911C
#define GL_WAIT_FAILED                                                 0x911D
#define GL_TIMEOUT_IGNORED                                             0xFFFFFFFFFFFFFFFFull
#define GL_SYNC_FLUSH_COMMANDS_BIT                                     0x00000001
#define GL_SAMPLE_POSITION                                             0x8E50
#define GL_SAMPLE_MASK                                                 0x8E51
#define GL_SAMPLE_MASK_VALUE                                           0x8E52
#define GL_MAX_SAMPLE_MASK_WORDS                                       0x8E59
#define GL_TEXTURE_2D_MULTISAMPLE                                      0x9100
#define GL_PROXY_TEXTURE_2D_MULTISAMPLE                                0x9101
#define GL_TEXTURE_2D_MULTISAMPLE_ARRAY                                0x9102
#define GL_PROXY_TEXTURE_2D_MULTISAMPLE_ARRAY                          0x9103
#define GL_TEXTURE_BINDING_2D_MULTISAMPLE                              0x9104
#define GL_TEXTURE_BINDING_2D_MULTISAMPLE_ARRAY                        0x9105
#define GL_TEXTURE_SAMPLES                                             0x9106
#define GL_TEXTURE_FIXED_SAMPLE_LOCATIONS                              0x9107
#define GL_SAMPLER_2D_MULTISAMPLE                                      0x9108
#define GL_INT_SAMPLER_2D_MULTISAMPLE                                  0x9109
#define GL_UNSIGNED_INT_SAMPLER_2D_MULTISAMPLE                         0x910A
#define GL_SAMPLER_2D_MULTISAMPLE_ARRAY                                0x910B
#define GL_INT_SAMPLER_2D_MULTISAMPLE_ARRAY                            0x910C
#define GL_UNSIGNED_INT_SAMPLER_2D_MULTISAMPLE_ARRAY                   0x910D
#define GL_MAX_COLOR_TEXTURE_SAMPLES                                   0x910E
#define GL_MAX_DEPTH_TEXTURE_SAMPLES                                   0x910F
#define GL_MAX_INTEGER_SAMPLES                                         0x9110

/* ---- GL 3.3 ---- */
#define GL_VERTEX_ATTRIB_ARRAY_DIVISOR                                 0x88FE
#define GL_SRC1_COLOR                                                  0x88F9
#define GL_ONE_MINUS_SRC1_COLOR                                        0x88FA
#define GL_ONE_MINUS_SRC1_ALPHA                                        0x88FB
#define GL_MAX_DUAL_SOURCE_DRAW_BUFFERS                                0x88FC
#define GL_ANY_SAMPLES_PASSED                                          0x8C2F
#define GL_SAMPLER_BINDING                                             0x8919
#define GL_RGB10_A2UI                                                  0x906F
#define GL_TEXTURE_SWIZZLE_R                                           0x8E42
#define GL_TEXTURE_SWIZZLE_G                                           0x8E43
#define GL_TEXTURE_SWIZZLE_B                                           0x8E44
#define GL_TEXTURE_SWIZZLE_A                                           0x8E45
#define GL_TEXTURE_SWIZZLE_RGBA                                        0x8E46
#define GL_TIME_ELAPSED                                                0x88BF
#define GL_TIMESTAMP                                                   0x8E28
#define GL_INT_2_10_10_10_REV                                          0x8D9F

/* ---- GL 4.0 ---- */
#define GL_SAMPLE_SHADING                                              0x8C36
#define GL_MIN_SAMPLE_SHADING_VALUE                                    0x8C37
#define GL_MIN_PROGRAM_TEXTURE_GATHER_OFFSET                           0x8E5E
#define GL_MAX_PROGRAM_TEXTURE_GATHER_OFFSET                           0x8E5F
#define GL_TEXTURE_CUBE_MAP_ARRAY                                      0x9009
#define GL_TEXTURE_BINDING_CUBE_MAP_ARRAY                              0x900A
#define GL_PROXY_TEXTURE_CUBE_MAP_ARRAY                                0x900B
#define GL_SAMPLER_CUBE_MAP_ARRAY                                      0x900C
#define GL_SAMPLER_CUBE_MAP_ARRAY_SHADOW                               0x900D
#define GL_INT_SAMPLER_CUBE_MAP_ARRAY                                  0x900E
#define GL_UNSIGNED_INT_SAMPLER_CUBE_MAP_ARRAY                         0x900F
#define GL_DRAW_INDIRECT_BUFFER                                        0x8F3F
#define GL_DRAW_INDIRECT_BUFFER_BINDING                                0x8F43
#define GL_GEOMETRY_SHADER_INVOCATIONS                                 0x887F
#define GL_MAX_GEOMETRY_SHADER_INVOCATIONS                             0x8E5A
#define GL_MIN_FRAGMENT_INTERPOLATION_OFFSET                           0x8E5B
#define GL_MAX_FRAGMENT_INTERPOLATION_OFFSET                           0x8E5C
#define GL_FRAGMENT_INTERPOLATION_OFFSET_BITS                          0x8E5D
#define GL_MAX_VERTEX_STREAMS                                          0x8E71
#define GL_DOUBLE_VEC2                                                 0x8FFC
#define GL_DOUBLE_VEC3                                                 0x8FFD
#define GL_DOUBLE_VEC4                                                 0x8FFE
#define GL_DOUBLE_MAT2                                                 0x8F46
#define GL_DOUBLE_MAT3                                                 0x8F47
#define GL_DOUBLE_MAT4                                                 0x8F48
#define GL_DOUBLE_MAT2x3                                               0x8F49
#define GL_DOUBLE_MAT2x4                                               0x8F4A
#define GL_DOUBLE_MAT3x2                                               0x8F4B
#define GL_DOUBLE_MAT3x4                                               0x8F4C
#define GL_DOUBLE_MAT4x2                                               0x8F4D
#define GL_DOUBLE_MAT4x3                                               0x8F4E
#define GL_ACTIVE_SUBROUTINES                                          0x8DE5
#define GL_ACTIVE_SUBROUTINE_UNIFORMS                                  0x8DE6
#define GL_ACTIVE_SUBROUTINE_UNIFORM_LOCATIONS                         0x8E47
#define GL_ACTIVE_SUBROUTINE_MAX_LENGTH                                0x8E48
#define GL_ACTIVE_SUBROUTINE_UNIFORM_MAX_LENGTH                        0x8E49
#define GL_MAX_SUBROUTINES                                             0x8DE7
#define GL_MAX_SUBROUTINE_UNIFORM_LOCATIONS                            0x8DE8
#define GL_NUM_COMPATIBLE_SUBROUTINES                                  0x8E4A
#define GL_COMPATIBLE_SUBROUTINES                                      0x8E4B
#define GL_PATCHES                                                     0x000E
#define GL_PATCH_VERTICES                                              0x8E72
#define GL_PATCH_DEFAULT_INNER_LEVEL                                   0x8E73
#define GL_PATCH_DEFAULT_OUTER_LEVEL                                   0x8E74
#define GL_TESS_CONTROL_OUTPUT_VERTICES                                0x8E75
#define GL_TESS_GEN_MODE                                               0x8E76
#define GL_TESS_GEN_SPACING                                            0x8E77
#define GL_TESS_GEN_VERTEX_ORDER                                       0x8E78
#define GL_TESS_GEN_POINT_MODE                                         0x8E79
#define GL_ISOLINES                                                    0x8E7A
#define GL_FRACTIONAL_ODD                                              0x8E7B
#define GL_FRACTIONAL_EVEN                                             0x8E7C
#define GL_MAX_PATCH_VERTICES                                          0x8E7D
#define GL_MAX_TESS_GEN_LEVEL                                          0x8E7E
#define GL_MAX_TESS_CONTROL_UNIFORM_COMPONENTS                         0x8E7F
#define GL_MAX_TESS_EVALUATION_UNIFORM_COMPONENTS                      0x8E80
#define GL_MAX_TESS_CONTROL_TEXTURE_IMAGE_UNITS                        0x8E81
#define GL_MAX_TESS_EVALUATION_TEXTURE_IMAGE_UNITS                     0x8E82
#define GL_MAX_TESS_CONTROL_OUTPUT_COMPONENTS                          0x8E83
#define GL_MAX_TESS_PATCH_COMPONENTS                                   0x8E84
#define GL_MAX_TESS_CONTROL_TOTAL_OUTPUT_COMPONENTS                    0x8E85
#define GL_MAX_TESS_EVALUATION_OUTPUT_COMPONENTS                       0x8E86
#define GL_MAX_TESS_CONTROL_UNIFORM_BLOCKS                             0x8E89
#define GL_MAX_TESS_EVALUATION_UNIFORM_BLOCKS                          0x8E8A
#define GL_MAX_TESS_CONTROL_INPUT_COMPONENTS                           0x886C
#define GL_MAX_TESS_EVALUATION_INPUT_COMPONENTS                        0x886D
#define GL_MAX_COMBINED_TESS_CONTROL_UNIFORM_COMPONENTS                0x8E1E
#define GL_MAX_COMBINED_TESS_EVALUATION_UNIFORM_COMPONENTS             0x8E1F
#define GL_TESS_EVALUATION_SHADER                                      0x8E87
#define GL_TESS_CONTROL_SHADER                                         0x8E88
#define GL_TRANSFORM_FEEDBACK                                          0x8E22
#define GL_TRANSFORM_FEEDBACK_BUFFER_PAUSED                            0x8E23
#define GL_TRANSFORM_FEEDBACK_BUFFER_ACTIVE                            0x8E24
#define GL_TRANSFORM_FEEDBACK_BINDING                                  0x8E25
#define GL_MAX_TRANSFORM_FEEDBACK_BUFFERS                              0x8E70

/* ---- GL 4.1 ---- */
#define GL_IMPLEMENTATION_COLOR_READ_TYPE                              0x8B9A
#define GL_IMPLEMENTATION_COLOR_READ_FORMAT                            0x8B9B
#define GL_LOW_FLOAT                                                   0x8DF0
#define GL_MEDIUM_FLOAT                                                0x8DF1
#define GL_HIGH_FLOAT                                                  0x8DF2
#define GL_LOW_INT                                                     0x8DF3
#define GL_MEDIUM_INT                                                  0x8DF4
#define GL_HIGH_INT                                                    0x8DF5
#define GL_SHADER_COMPILER                                             0x8DFA
#define GL_SHADER_BINARY_FORMATS                                       0x8DF8
#define GL_NUM_SHADER_BINARY_FORMATS                                   0x8DF9
#define GL_MAX_VERTEX_UNIFORM_VECTORS                                  0x8DFB
#define GL_MAX_VARYING_VECTORS                                         0x8DFC
#define GL_MAX_FRAGMENT_UNIFORM_VECTORS                                0x8DFD
#define GL_RGB565                                                      0x8D62
#define GL_PROGRAM_BINARY_RETRIEVABLE_HINT                             0x8257
#define GL_PROGRAM_BINARY_LENGTH                                       0x8741
#define GL_NUM_PROGRAM_BINARY_FORMATS                                  0x87FE
#define GL_PROGRAM_BINARY_FORMATS                                      0x87FF
#define GL_VERTEX_SHADER_BIT                                           0x00000001
#define GL_FRAGMENT_SHADER_BIT                                         0x00000002
#define GL_GEOMETRY_SHADER_BIT                                         0x00000004
#define GL_TESS_CONTROL_SHADER_BIT                                     0x00000008
#define GL_TESS_EVALUATION_SHADER_BIT                                  0x00000010
#define GL_ALL_SHADER_BITS                                             0xFFFFFFFFu
#define GL_PROGRAM_SEPARABLE                                           0x8258
#define GL_ACTIVE_PROGRAM                                              0x8259
#define GL_PROGRAM_PIPELINE_BINDING                                    0x825A
#define GL_MAX_VIEWPORTS                                               0x825B
#define GL_VIEWPORT_SUBPIXEL_BITS                                      0x825C
#define GL_VIEWPORT_BOUNDS_RANGE                                       0x825D
#define GL_LAYER_PROVOKING_VERTEX                                      0x825E
#define GL_VIEWPORT_INDEX_PROVOKING_VERTEX                             0x825F
#define GL_UNDEFINED_VERTEX                                            0x8260

/* ---- GL 4.2 ---- */
#define GL_COPY_READ_BUFFER_BINDING                                    0x8F36
#define GL_COPY_WRITE_BUFFER_BINDING                                   0x8F37
#define GL_TRANSFORM_FEEDBACK_ACTIVE                                   0x8E24
#define GL_TRANSFORM_FEEDBACK_PAUSED                                   0x8E23
#define GL_UNPACK_COMPRESSED_BLOCK_WIDTH                               0x9127
#define GL_UNPACK_COMPRESSED_BLOCK_HEIGHT                              0x9128
#define GL_UNPACK_COMPRESSED_BLOCK_DEPTH                               0x9129
#define GL_UNPACK_COMPRESSED_BLOCK_SIZE                                0x912A
#define GL_PACK_COMPRESSED_BLOCK_WIDTH                                 0x912B
#define GL_PACK_COMPRESSED_BLOCK_HEIGHT                                0x912C
#define GL_PACK_COMPRESSED_BLOCK_DEPTH                                 0x912D
#define GL_PACK_COMPRESSED_BLOCK_SIZE                                  0x912E
#define GL_NUM_SAMPLE_COUNTS                                           0x9380
#define GL_MIN_MAP_BUFFER_ALIGNMENT                                    0x90BC
#define GL_ATOMIC_COUNTER_BUFFER                                       0x92C0
#define GL_ATOMIC_COUNTER_BUFFER_BINDING                               0x92C1
#define GL_ATOMIC_COUNTER_BUFFER_START                                 0x92C2
#define GL_ATOMIC_COUNTER_BUFFER_SIZE                                  0x92C3
#define GL_ATOMIC_COUNTER_BUFFER_DATA_SIZE                             0x92C4
#define GL_ATOMIC_COUNTER_BUFFER_ACTIVE_ATOMIC_COUNTERS                0x92C5
#define GL_ATOMIC_COUNTER_BUFFER_ACTIVE_ATOMIC_COUNTER_INDICES         0x92C6
#define GL_ATOMIC_COUNTER_BUFFER_REFERENCED_BY_VERTEX_SHADER           0x92C7
#define GL_ATOMIC_COUNTER_BUFFER_REFERENCED_BY_TESS_CONTROL_SHADER     0x92C8
#define GL_ATOMIC_COUNTER_BUFFER_REFERENCED_BY_TESS_EVALUATION_SHADER  0x92C9
#define GL_ATOMIC_COUNTER_BUFFER_REFERENCED_BY_GEOMETRY_SHADER         0x92CA
#define GL_ATOMIC_COUNTER_BUFFER_REFERENCED_BY_FRAGMENT_SHADER         0x92CB
#define GL_MAX_VERTEX_ATOMIC_COUNTER_BUFFERS                           0x92CC
#define GL_MAX_TESS_CONTROL_ATOMIC_COUNTER_BUFFERS                     0x92CD
#define GL_MAX_TESS_EVALUATION_ATOMIC_COUNTER_BUFFERS                  0x92CE
#define GL_MAX_GEOMETRY_ATOMIC_COUNTER_BUFFERS                         0x92CF
#define GL_MAX_FRAGMENT_ATOMIC_COUNTER_BUFFERS                         0x92D0
#define GL_MAX_COMBINED_ATOMIC_COUNTER_BUFFERS                         0x92D1
#define GL_MAX_VERTEX_ATOMIC_COUNTERS                                  0x92D2
#define GL_MAX_TESS_CONTROL_ATOMIC_COUNTERS                            0x92D3
#define GL_MAX_TESS_EVALUATION_ATOMIC_COUNTERS                         0x92D4
#define GL_MAX_GEOMETRY_ATOMIC_COUNTERS                                0x92D5
#define GL_MAX_FRAGMENT_ATOMIC_COUNTERS                                0x92D6
#define GL_MAX_COMBINED_ATOMIC_COUNTERS                                0x92D7
#define GL_MAX_ATOMIC_COUNTER_BUFFER_SIZE                              0x92D8
#define GL_MAX_ATOMIC_COUNTER_BUFFER_BINDINGS                          0x92DC
#define GL_ACTIVE_ATOMIC_COUNTER_BUFFERS                               0x92D9
#define GL_UNIFORM_ATOMIC_COUNTER_BUFFER_INDEX                         0x92DA
#define GL_UNSIGNED_INT_ATOMIC_COUNTER                                 0x92DB
#define GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT                             0x00000001
#define GL_ELEMENT_ARRAY_BARRIER_BIT                                   0x00000002
#define GL_UNIFORM_BARRIER_BIT                                         0x00000004
#define GL_TEXTURE_FETCH_BARRIER_BIT                                   0x00000008
#define GL_SHADER_IMAGE_ACCESS_BARRIER_BIT                             0x00000020
#define GL_COMMAND_BARRIER_BIT                                         0x00000040
#define GL_PIXEL_BUFFER_BARRIER_BIT                                    0x00000080
#define GL_TEXTURE_UPDATE_BARRIER_BIT                                  0x00000100
#define GL_BUFFER_UPDATE_BARRIER_BIT                                   0x00000200
#define GL_FRAMEBUFFER_BARRIER_BIT                                     0x00000400
#define GL_TRANSFORM_FEEDBACK_BARRIER_BIT                              0x00000800
#define GL_ATOMIC_COUNTER_BARRIER_BIT                                  0x00001000
#define GL_ALL_BARRIER_BITS                                            0xFFFFFFFFu
#define GL_MAX_IMAGE_UNITS                                             0x8F38
#define GL_MAX_COMBINED_IMAGE_UNITS_AND_FRAGMENT_OUTPUTS               0x8F39
#define GL_IMAGE_BINDING_NAME                                          0x8F3A
#define GL_IMAGE_BINDING_LEVEL                                         0x8F3B
#define GL_IMAGE_BINDING_LAYERED                                       0x8F3C
#define GL_IMAGE_BINDING_LAYER                                         0x8F3D
#define GL_IMAGE_BINDING_ACCESS                                        0x8F3E
#define GL_IMAGE_1D                                                    0x904C
#define GL_IMAGE_2D                                                    0x904D
#define GL_IMAGE_3D                                                    0x904E
#define GL_IMAGE_2D_RECT                                               0x904F
#define GL_IMAGE_CUBE                                                  0x9050
#define GL_IMAGE_BUFFER                                                0x9051
#define GL_IMAGE_1D_ARRAY                                              0x9052
#define GL_IMAGE_2D_ARRAY                                              0x9053
#define GL_IMAGE_CUBE_MAP_ARRAY                                        0x9054
#define GL_IMAGE_2D_MULTISAMPLE                                        0x9055
#define GL_IMAGE_2D_MULTISAMPLE_ARRAY                                  0x9056
#define GL_INT_IMAGE_1D                                                0x9057
#define GL_INT_IMAGE_2D                                                0x9058
#define GL_INT_IMAGE_3D                                                0x9059
#define GL_INT_IMAGE_2D_RECT                                           0x905A
#define GL_INT_IMAGE_CUBE                                              0x905B
#define GL_INT_IMAGE_BUFFER                                            0x905C
#define GL_INT_IMAGE_1D_ARRAY                                          0x905D
#define GL_INT_IMAGE_2D_ARRAY                                          0x905E
#define GL_INT_IMAGE_CUBE_MAP_ARRAY                                    0x905F
#define GL_INT_IMAGE_2D_MULTISAMPLE                                    0x9060
#define GL_INT_IMAGE_2D_MULTISAMPLE_ARRAY                              0x9061
#define GL_UNSIGNED_INT_IMAGE_1D                                       0x9062
#define GL_UNSIGNED_INT_IMAGE_2D                                       0x9063
#define GL_UNSIGNED_INT_IMAGE_3D                                       0x9064
#define GL_UNSIGNED_INT_IMAGE_2D_RECT                                  0x9065
#define GL_UNSIGNED_INT_IMAGE_CUBE                                     0x9066
#define GL_UNSIGNED_INT_IMAGE_BUFFER                                   0x9067
#define GL_UNSIGNED_INT_IMAGE_1D_ARRAY                                 0x9068
#define GL_UNSIGNED_INT_IMAGE_2D_ARRAY                                 0x9069
#define GL_UNSIGNED_INT_IMAGE_CUBE_MAP_ARRAY                           0x906A
#define GL_UNSIGNED_INT_IMAGE_2D_MULTISAMPLE                           0x906B
#define GL_UNSIGNED_INT_IMAGE_2D_MULTISAMPLE_ARRAY                     0x906C
#define GL_MAX_IMAGE_SAMPLES                                           0x906D
#define GL_IMAGE_BINDING_FORMAT                                        0x906E
#define GL_IMAGE_FORMAT_COMPATIBILITY_TYPE                             0x90C7
#define GL_IMAGE_FORMAT_COMPATIBILITY_BY_SIZE                          0x90C8
#define GL_IMAGE_FORMAT_COMPATIBILITY_BY_CLASS                         0x90C9
#define GL_MAX_VERTEX_IMAGE_UNIFORMS                                   0x90CA
#define GL_MAX_TESS_CONTROL_IMAGE_UNIFORMS                             0x90CB
#define GL_MAX_TESS_EVALUATION_IMAGE_UNIFORMS                          0x90CC
#define GL_MAX_GEOMETRY_IMAGE_UNIFORMS                                 0x90CD
#define GL_MAX_FRAGMENT_IMAGE_UNIFORMS                                 0x90CE
#define GL_MAX_COMBINED_IMAGE_UNIFORMS                                 0x90CF
#define GL_COMPRESSED_RGBA_BPTC_UNORM                                  0x8E8C
#define GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM                            0x8E8D
#define GL_COMPRESSED_RGB_BPTC_SIGNED_FLOAT                            0x8E8E
#define GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT                          0x8E8F
#define GL_TEXTURE_IMMUTABLE_FORMAT                                    0x912F

/* ---- GL 4.3 ---- */
#define GL_NUM_SHADING_LANGUAGE_VERSIONS                               0x82E9
#define GL_VERTEX_ATTRIB_ARRAY_LONG                                    0x874E
#define GL_COMPRESSED_RGB8_ETC2                                        0x9274
#define GL_COMPRESSED_SRGB8_ETC2                                       0x9275
#define GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2                    0x9276
#define GL_COMPRESSED_SRGB8_PUNCHTHROUGH_ALPHA1_ETC2                   0x9277
#define GL_COMPRESSED_RGBA8_ETC2_EAC                                   0x9278
#define GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC                            0x9279
#define GL_COMPRESSED_R11_EAC                                          0x9270
#define GL_COMPRESSED_SIGNED_R11_EAC                                   0x9271
#define GL_COMPRESSED_RG11_EAC                                         0x9272
#define GL_COMPRESSED_SIGNED_RG11_EAC                                  0x9273
#define GL_PRIMITIVE_RESTART_FIXED_INDEX                               0x8D69
#define GL_ANY_SAMPLES_PASSED_CONSERVATIVE                             0x8D6A
#define GL_MAX_ELEMENT_INDEX                                           0x8D6B
#define GL_COMPUTE_SHADER                                              0x91B9
#define GL_MAX_COMPUTE_UNIFORM_BLOCKS                                  0x91BB
#define GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS                             0x91BC
#define GL_MAX_COMPUTE_IMAGE_UNIFORMS                                  0x91BD
#define GL_MAX_COMPUTE_SHARED_MEMORY_SIZE                              0x8262
#define GL_MAX_COMPUTE_UNIFORM_COMPONENTS                              0x8263
#define GL_MAX_COMPUTE_ATOMIC_COUNTER_BUFFERS                          0x8264
#define GL_MAX_COMPUTE_ATOMIC_COUNTERS                                 0x8265
#define GL_MAX_COMBINED_COMPUTE_UNIFORM_COMPONENTS                     0x8266
#define GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS                          0x90EB
#define GL_MAX_COMPUTE_WORK_GROUP_COUNT                                0x91BE
#define GL_MAX_COMPUTE_WORK_GROUP_SIZE                                 0x91BF
#define GL_COMPUTE_WORK_GROUP_SIZE                                     0x8267
#define GL_UNIFORM_BLOCK_REFERENCED_BY_COMPUTE_SHADER                  0x90EC
#define GL_ATOMIC_COUNTER_BUFFER_REFERENCED_BY_COMPUTE_SHADER          0x90ED
#define GL_DISPATCH_INDIRECT_BUFFER                                    0x90EE
#define GL_DISPATCH_INDIRECT_BUFFER_BINDING                            0x90EF
#define GL_COMPUTE_SHADER_BIT                                          0x00000020
#define GL_DEBUG_OUTPUT_SYNCHRONOUS                                    0x8242
#define GL_DEBUG_NEXT_LOGGED_MESSAGE_LENGTH                            0x8243
#define GL_DEBUG_CALLBACK_FUNCTION                                     0x8244
#define GL_DEBUG_CALLBACK_USER_PARAM                                   0x8245
#define GL_DEBUG_SOURCE_API                                            0x8246
#define GL_DEBUG_SOURCE_WINDOW_SYSTEM                                  0x8247
#define GL_DEBUG_SOURCE_SHADER_COMPILER                                0x8248
#define GL_DEBUG_SOURCE_THIRD_PARTY                                    0x8249
#define GL_DEBUG_SOURCE_APPLICATION                                    0x824A
#define GL_DEBUG_SOURCE_OTHER                                          0x824B
#define GL_DEBUG_TYPE_ERROR                                            0x824C
#define GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR                              0x824D
#define GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR                               0x824E
#define GL_DEBUG_TYPE_PORTABILITY                                      0x824F
#define GL_DEBUG_TYPE_PERFORMANCE                                      0x8250
#define GL_DEBUG_TYPE_OTHER                                            0x8251
#define GL_MAX_DEBUG_MESSAGE_LENGTH                                    0x9143
#define GL_MAX_DEBUG_LOGGED_MESSAGES                                   0x9144
#define GL_DEBUG_LOGGED_MESSAGES                                       0x9145
#define GL_DEBUG_SEVERITY_HIGH                                         0x9146
#define GL_DEBUG_SEVERITY_MEDIUM                                       0x9147
#define GL_DEBUG_SEVERITY_LOW                                          0x9148
#define GL_DEBUG_TYPE_MARKER                                           0x8268
#define GL_DEBUG_TYPE_PUSH_GROUP                                       0x8269
#define GL_DEBUG_TYPE_POP_GROUP                                        0x826A
#define GL_DEBUG_SEVERITY_NOTIFICATION                                 0x826B
#define GL_MAX_DEBUG_GROUP_STACK_DEPTH                                 0x826C
#define GL_DEBUG_GROUP_STACK_DEPTH                                     0x826D
#define GL_BUFFER                                                      0x82E0
#define GL_SHADER                                                      0x82E1
#define GL_PROGRAM                                                     0x82E2
#define GL_QUERY                                                       0x82E3
#define GL_PROGRAM_PIPELINE                                            0x82E4
#define GL_SAMPLER                                                     0x82E6
#define GL_MAX_LABEL_LENGTH                                            0x82E8
#define GL_DEBUG_OUTPUT                                                0x92E0
#define GL_CONTEXT_FLAG_DEBUG_BIT                                      0x00000002
#define GL_MAX_UNIFORM_LOCATIONS                                       0x826E
#define GL_FRAMEBUFFER_DEFAULT_WIDTH                                   0x9310
#define GL_FRAMEBUFFER_DEFAULT_HEIGHT                                  0x9311
#define GL_FRAMEBUFFER_DEFAULT_LAYERS                                  0x9312
#define GL_FRAMEBUFFER_DEFAULT_SAMPLES                                 0x9313
#define GL_FRAMEBUFFER_DEFAULT_FIXED_SAMPLE_LOCATIONS                  0x9314
#define GL_MAX_FRAMEBUFFER_WIDTH                                       0x9315
#define GL_MAX_FRAMEBUFFER_HEIGHT                                      0x9316
#define GL_MAX_FRAMEBUFFER_LAYERS                                      0x9317
#define GL_MAX_FRAMEBUFFER_SAMPLES                                     0x9318
#define GL_INTERNALFORMAT_SUPPORTED                                    0x826F
#define GL_INTERNALFORMAT_PREFERRED                                    0x8270
#define GL_UNIFORM                                                     0x92E1
#define GL_UNIFORM_BLOCK                                               0x92E2
#define GL_PROGRAM_INPUT                                               0x92E3
#define GL_PROGRAM_OUTPUT                                              0x92E4
#define GL_BUFFER_VARIABLE                                             0x92E5
#define GL_SHADER_STORAGE_BLOCK                                        0x92E6
#define GL_IS_PER_PATCH                                                0x92E7
#define GL_VERTEX_SUBROUTINE                                           0x92E8
#define GL_TESS_CONTROL_SUBROUTINE                                     0x92E9
#define GL_TESS_EVALUATION_SUBROUTINE                                  0x92EA
#define GL_GEOMETRY_SUBROUTINE                                         0x92EB
#define GL_FRAGMENT_SUBROUTINE                                         0x92EC
#define GL_COMPUTE_SUBROUTINE                                          0x92ED
#define GL_VERTEX_SUBROUTINE_UNIFORM                                   0x92EE
#define GL_TESS_CONTROL_SUBROUTINE_UNIFORM                             0x92EF
#define GL_TESS_EVALUATION_SUBROUTINE_UNIFORM                          0x92F0
#define GL_GEOMETRY_SUBROUTINE_UNIFORM                                 0x92F1
#define GL_FRAGMENT_SUBROUTINE_UNIFORM                                 0x92F2
#define GL_COMPUTE_SUBROUTINE_UNIFORM                                  0x92F3
#define GL_TRANSFORM_FEEDBACK_VARYING                                  0x92F4
#define GL_ACTIVE_RESOURCES                                            0x92F5
#define GL_MAX_NAME_LENGTH                                             0x92F6
#define GL_MAX_NUM_ACTIVE_VARIABLES                                    0x92F7
#define GL_MAX_NUM_COMPATIBLE_SUBROUTINES                              0x92F8
#define GL_NAME_LENGTH                                                 0x92F9
#define GL_TYPE                                                        0x92FA
#define GL_ARRAY_SIZE                                                  0x92FB
#define GL_OFFSET                                                      0x92FC
#define GL_BLOCK_INDEX                                                 0x92FD
#define GL_ARRAY_STRIDE                                                0x92FE
#define GL_MATRIX_STRIDE                                               0x92FF
#define GL_IS_ROW_MAJOR                                                0x9300
#define GL_ATOMIC_COUNTER_BUFFER_INDEX                                 0x9301
#define GL_BUFFER_BINDING                                              0x9302
#define GL_BUFFER_DATA_SIZE                                            0x9303
#define GL_NUM_ACTIVE_VARIABLES                                        0x9304
#define GL_ACTIVE_VARIABLES                                            0x9305
#define GL_REFERENCED_BY_VERTEX_SHADER                                 0x9306
#define GL_REFERENCED_BY_TESS_CONTROL_SHADER                           0x9307
#define GL_REFERENCED_BY_TESS_EVALUATION_SHADER                        0x9308
#define GL_REFERENCED_BY_GEOMETRY_SHADER                               0x9309
#define GL_REFERENCED_BY_FRAGMENT_SHADER                               0x930A
#define GL_REFERENCED_BY_COMPUTE_SHADER                                0x930B
#define GL_TOP_LEVEL_ARRAY_SIZE                                        0x930C
#define GL_TOP_LEVEL_ARRAY_STRIDE                                      0x930D
#define GL_LOCATION                                                    0x930E
#define GL_LOCATION_INDEX                                              0x930F
#define GL_SHADER_STORAGE_BUFFER                                       0x90D2
#define GL_SHADER_STORAGE_BUFFER_BINDING                               0x90D3
#define GL_SHADER_STORAGE_BUFFER_START                                 0x90D4
#define GL_SHADER_STORAGE_BUFFER_SIZE                                  0x90D5
#define GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS                            0x90D6
#define GL_MAX_GEOMETRY_SHADER_STORAGE_BLOCKS                          0x90D7
#define GL_MAX_TESS_CONTROL_SHADER_STORAGE_BLOCKS                      0x90D8
#define GL_MAX_TESS_EVALUATION_SHADER_STORAGE_BLOCKS                   0x90D9
#define GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS                          0x90DA
#define GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS                           0x90DB
#define GL_MAX_COMBINED_SHADER_STORAGE_BLOCKS                          0x90DC
#define GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS                          0x90DD
#define GL_MAX_SHADER_STORAGE_BLOCK_SIZE                               0x90DE
#define GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT                      0x90DF
#define GL_SHADER_STORAGE_BARRIER_BIT                                  0x00002000
#define GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES                        0x8F39
#define GL_DEPTH_STENCIL_TEXTURE_MODE                                  0x90EA
#define GL_TEXTURE_BUFFER_OFFSET                                       0x919D
#define GL_TEXTURE_BUFFER_SIZE                                         0x919E
#define GL_TEXTURE_BUFFER_OFFSET_ALIGNMENT                             0x919F
#define GL_TEXTURE_VIEW_MIN_LEVEL                                      0x82DB
#define GL_TEXTURE_VIEW_NUM_LEVELS                                     0x82DC
#define GL_TEXTURE_VIEW_MIN_LAYER                                      0x82DD
#define GL_TEXTURE_VIEW_NUM_LAYERS                                     0x82DE
#define GL_TEXTURE_IMMUTABLE_LEVELS                                    0x82DF
#define GL_VERTEX_ATTRIB_BINDING                                       0x82D4
#define GL_VERTEX_ATTRIB_RELATIVE_OFFSET                               0x82D5
#define GL_VERTEX_BINDING_DIVISOR                                      0x82D6
#define GL_VERTEX_BINDING_OFFSET                                       0x82D7
#define GL_VERTEX_BINDING_STRIDE                                       0x82D8
#define GL_MAX_VERTEX_ATTRIB_RELATIVE_OFFSET                           0x82D9
#define GL_MAX_VERTEX_ATTRIB_BINDINGS                                  0x82DA
#define GL_VERTEX_BINDING_BUFFER                                       0x8F4F
#define GL_DISPLAY_LIST                                                0x82E7

/* ---- GL 4.4 ---- */
#define GL_MAX_VERTEX_ATTRIB_STRIDE                                    0x82E5
#define GL_PRIMITIVE_RESTART_FOR_PATCHES_SUPPORTED                     0x8221
#define GL_TEXTURE_BUFFER_BINDING                                      0x8C2A
#define GL_MAP_PERSISTENT_BIT                                          0x0040
#define GL_MAP_COHERENT_BIT                                            0x0080
#define GL_DYNAMIC_STORAGE_BIT                                         0x0100
#define GL_CLIENT_STORAGE_BIT                                          0x0200
#define GL_CLIENT_MAPPED_BUFFER_BARRIER_BIT                            0x00004000
#define GL_BUFFER_IMMUTABLE_STORAGE                                    0x821F
#define GL_BUFFER_STORAGE_FLAGS                                        0x8220
#define GL_CLEAR_TEXTURE                                               0x9365
#define GL_LOCATION_COMPONENT                                          0x934A
#define GL_TRANSFORM_FEEDBACK_BUFFER_INDEX                             0x934B
#define GL_TRANSFORM_FEEDBACK_BUFFER_STRIDE                            0x934C
#define GL_QUERY_BUFFER                                                0x9192
#define GL_QUERY_BUFFER_BARRIER_BIT                                    0x00008000
#define GL_QUERY_BUFFER_BINDING                                        0x9193
#define GL_QUERY_RESULT_NO_WAIT                                        0x9194
#define GL_MIRROR_CLAMP_TO_EDGE                                        0x8743

/* ---- GL 4.5 ---- */
#define GL_NEGATIVE_ONE_TO_ONE                                         0x935E
#define GL_ZERO_TO_ONE                                                 0x935F
#define GL_CLIP_ORIGIN                                                 0x935C
#define GL_CLIP_DEPTH_MODE                                             0x935D
#define GL_QUERY_WAIT_INVERTED                                         0x8E17
#define GL_QUERY_NO_WAIT_INVERTED                                      0x8E18
#define GL_QUERY_BY_REGION_WAIT_INVERTED                               0x8E19
#define GL_QUERY_BY_REGION_NO_WAIT_INVERTED                            0x8E1A
#define GL_MAX_CULL_DISTANCES                                          0x82F9
#define GL_MAX_COMBINED_CLIP_AND_CULL_DISTANCES                        0x82FA
#define GL_QUERY_TARGET                                                0x82EA
#define GL_GUILTY_CONTEXT_RESET                                        0x8253
#define GL_INNOCENT_CONTEXT_RESET                                      0x8254
#define GL_UNKNOWN_CONTEXT_RESET                                       0x8255
#define GL_RESET_NOTIFICATION_STRATEGY                                 0x8256
#define GL_LOSE_CONTEXT_ON_RESET                                       0x8252
#define GL_NO_RESET_NOTIFICATION                                       0x8261
#define GL_CONTEXT_FLAG_ROBUST_ACCESS_BIT                              0x00000004
#define GL_CONTEXT_RELEASE_BEHAVIOR                                    0x82FB
#define GL_CONTEXT_RELEASE_BEHAVIOR_FLUSH                              0x82FC

/* ---- GL 4.6 ---- */
#define GL_SHADER_BINARY_FORMAT_SPIR_V                                 0x9551
#define GL_SPIR_V_BINARY                                               0x9552
#define GL_PARAMETER_BUFFER                                            0x80EE
#define GL_PARAMETER_BUFFER_BINDING                                    0x80EF
#define GL_CONTEXT_FLAG_NO_ERROR_BIT                                   0x00000008
#define GL_VERTICES_SUBMITTED                                          0x82EE
#define GL_PRIMITIVES_SUBMITTED                                        0x82EF
#define GL_VERTEX_SHADER_INVOCATIONS                                   0x82F0
#define GL_TESS_CONTROL_SHADER_PATCHES                                 0x82F1
#define GL_TESS_EVALUATION_SHADER_INVOCATIONS                          0x82F2
#define GL_GEOMETRY_SHADER_PRIMITIVES_EMITTED                          0x82F3
#define GL_FRAGMENT_SHADER_INVOCATIONS                                 0x82F4
#define GL_COMPUTE_SHADER_INVOCATIONS                                  0x82F5
#define GL_CLIPPING_INPUT_PRIMITIVES                                   0x82F6
#define GL_CLIPPING_OUTPUT_PRIMITIVES                                  0x82F7
#define GL_POLYGON_OFFSET_CLAMP                                        0x8E1B
#define GL_SPIR_V_EXTENSIONS                                           0x9553
#define GL_NUM_SPIR_V_EXTENSIONS                                       0x9554
#define GL_TEXTURE_MAX_ANISOTROPY                                      0x84FE
#define GL_MAX_TEXTURE_ANISOTROPY                                      0x84FF
#define GL_TRANSFORM_FEEDBACK_OVERFLOW                                 0x82EC
#define GL_TRANSFORM_FEEDBACK_STREAM_OVERFLOW                          0x82ED

/* ---- texture units, draw buffers, colour attachments, clip distances ---- */
#define GL_TEXTURE0                                                    0x84C0
#define GL_TEXTURE1                                                    0x84C1
#define GL_TEXTURE2                                                    0x84C2
#define GL_TEXTURE3                                                    0x84C3
#define GL_TEXTURE4                                                    0x84C4
#define GL_TEXTURE5                                                    0x84C5
#define GL_TEXTURE6                                                    0x84C6
#define GL_TEXTURE7                                                    0x84C7
#define GL_TEXTURE8                                                    0x84C8
#define GL_TEXTURE9                                                    0x84C9
#define GL_TEXTURE10                                                   0x84CA
#define GL_TEXTURE11                                                   0x84CB
#define GL_TEXTURE12                                                   0x84CC
#define GL_TEXTURE13                                                   0x84CD
#define GL_TEXTURE14                                                   0x84CE
#define GL_TEXTURE15                                                   0x84CF
#define GL_TEXTURE16                                                   0x84D0
#define GL_TEXTURE17                                                   0x84D1
#define GL_TEXTURE18                                                   0x84D2
#define GL_TEXTURE19                                                   0x84D3
#define GL_TEXTURE20                                                   0x84D4
#define GL_TEXTURE21                                                   0x84D5
#define GL_TEXTURE22                                                   0x84D6
#define GL_TEXTURE23                                                   0x84D7
#define GL_TEXTURE24                                                   0x84D8
#define GL_TEXTURE25                                                   0x84D9
#define GL_TEXTURE26                                                   0x84DA
#define GL_TEXTURE27                                                   0x84DB
#define GL_TEXTURE28                                                   0x84DC
#define GL_TEXTURE29                                                   0x84DD
#define GL_TEXTURE30                                                   0x84DE
#define GL_TEXTURE31                                                   0x84DF
#define GL_DRAW_BUFFER0                                                0x8825
#define GL_DRAW_BUFFER1                                                0x8826
#define GL_DRAW_BUFFER2                                                0x8827
#define GL_DRAW_BUFFER3                                                0x8828
#define GL_DRAW_BUFFER4                                                0x8829
#define GL_DRAW_BUFFER5                                                0x882A
#define GL_DRAW_BUFFER6                                                0x882B
#define GL_DRAW_BUFFER7                                                0x882C
#define GL_DRAW_BUFFER8                                                0x882D
#define GL_DRAW_BUFFER9                                                0x882E
#define GL_DRAW_BUFFER10                                               0x882F
#define GL_DRAW_BUFFER11                                               0x8830
#define GL_DRAW_BUFFER12                                               0x8831
#define GL_DRAW_BUFFER13                                               0x8832
#define GL_DRAW_BUFFER14                                               0x8833
#define GL_DRAW_BUFFER15                                               0x8834
#define GL_COLOR_ATTACHMENT0                                           0x8CE0
#define GL_COLOR_ATTACHMENT1                                           0x8CE1
#define GL_COLOR_ATTACHMENT2                                           0x8CE2
#define GL_COLOR_ATTACHMENT3                                           0x8CE3
#define GL_COLOR_ATTACHMENT4                                           0x8CE4
#define GL_COLOR_ATTACHMENT5                                           0x8CE5
#define GL_COLOR_ATTACHMENT6                                           0x8CE6
#define GL_COLOR_ATTACHMENT7                                           0x8CE7
#define GL_COLOR_ATTACHMENT8                                           0x8CE8
#define GL_COLOR_ATTACHMENT9                                           0x8CE9
#define GL_COLOR_ATTACHMENT10                                          0x8CEA
#define GL_COLOR_ATTACHMENT11                                          0x8CEB
#define GL_COLOR_ATTACHMENT12                                          0x8CEC
#define GL_COLOR_ATTACHMENT13                                          0x8CED
#define GL_COLOR_ATTACHMENT14                                          0x8CEE
#define GL_COLOR_ATTACHMENT15                                          0x8CEF
#define GL_COLOR_ATTACHMENT16                                          0x8CF0
#define GL_COLOR_ATTACHMENT17                                          0x8CF1
#define GL_COLOR_ATTACHMENT18                                          0x8CF2
#define GL_COLOR_ATTACHMENT19                                          0x8CF3
#define GL_COLOR_ATTACHMENT20                                          0x8CF4
#define GL_COLOR_ATTACHMENT21                                          0x8CF5
#define GL_COLOR_ATTACHMENT22                                          0x8CF6
#define GL_COLOR_ATTACHMENT23                                          0x8CF7
#define GL_COLOR_ATTACHMENT24                                          0x8CF8
#define GL_COLOR_ATTACHMENT25                                          0x8CF9
#define GL_COLOR_ATTACHMENT26                                          0x8CFA
#define GL_COLOR_ATTACHMENT27                                          0x8CFB
#define GL_COLOR_ATTACHMENT28                                          0x8CFC
#define GL_COLOR_ATTACHMENT29                                          0x8CFD
#define GL_COLOR_ATTACHMENT30                                          0x8CFE
#define GL_COLOR_ATTACHMENT31                                          0x8CFF
#define GL_CLIP_DISTANCE0                                              0x3000
#define GL_CLIP_DISTANCE1                                              0x3001
#define GL_CLIP_DISTANCE2                                              0x3002
#define GL_CLIP_DISTANCE3                                              0x3003
#define GL_CLIP_DISTANCE4                                              0x3004
#define GL_CLIP_DISTANCE5                                              0x3005
#define GL_CLIP_DISTANCE6                                              0x3006
#define GL_CLIP_DISTANCE7                                              0x3007

/* ============================================================================================ functions === */
/* For each entry point: the Khronos-style pointer type, the pointer, and the standard name as a macro. */

/* ---- GL 1.0 (exported by opengl32.dll) ---- */
typedef void (GLAPIENTRY *PFNGLCULLFACEPROC)(GLenum mode);
extern PFNGLCULLFACEPROC mgfe_glCullFace;
#define glCullFace mgfe_glCullFace
typedef void (GLAPIENTRY *PFNGLFRONTFACEPROC)(GLenum mode);
extern PFNGLFRONTFACEPROC mgfe_glFrontFace;
#define glFrontFace mgfe_glFrontFace
typedef void (GLAPIENTRY *PFNGLHINTPROC)(GLenum target, GLenum mode);
extern PFNGLHINTPROC mgfe_glHint;
#define glHint mgfe_glHint
typedef void (GLAPIENTRY *PFNGLLINEWIDTHPROC)(GLfloat width);
extern PFNGLLINEWIDTHPROC mgfe_glLineWidth;
#define glLineWidth mgfe_glLineWidth
typedef void (GLAPIENTRY *PFNGLPOINTSIZEPROC)(GLfloat size);
extern PFNGLPOINTSIZEPROC mgfe_glPointSize;
#define glPointSize mgfe_glPointSize
typedef void (GLAPIENTRY *PFNGLPOLYGONMODEPROC)(GLenum face, GLenum mode);
extern PFNGLPOLYGONMODEPROC mgfe_glPolygonMode;
#define glPolygonMode mgfe_glPolygonMode
typedef void (GLAPIENTRY *PFNGLSCISSORPROC)(GLint x, GLint y, GLsizei width, GLsizei height);
extern PFNGLSCISSORPROC mgfe_glScissor;
#define glScissor mgfe_glScissor
typedef void (GLAPIENTRY *PFNGLTEXPARAMETERFPROC)(GLenum target, GLenum pname, GLfloat param);
extern PFNGLTEXPARAMETERFPROC mgfe_glTexParameterf;
#define glTexParameterf mgfe_glTexParameterf
typedef void (GLAPIENTRY *PFNGLTEXPARAMETERFVPROC)(GLenum target, GLenum pname, const GLfloat *params);
extern PFNGLTEXPARAMETERFVPROC mgfe_glTexParameterfv;
#define glTexParameterfv mgfe_glTexParameterfv
typedef void (GLAPIENTRY *PFNGLTEXPARAMETERIPROC)(GLenum target, GLenum pname, GLint param);
extern PFNGLTEXPARAMETERIPROC mgfe_glTexParameteri;
#define glTexParameteri mgfe_glTexParameteri
typedef void (GLAPIENTRY *PFNGLTEXPARAMETERIVPROC)(GLenum target, GLenum pname, const GLint *params);
extern PFNGLTEXPARAMETERIVPROC mgfe_glTexParameteriv;
#define glTexParameteriv mgfe_glTexParameteriv
typedef void (GLAPIENTRY *PFNGLTEXIMAGE1DPROC)(GLenum target, GLint level, GLint internalformat, GLsizei width, GLint border, GLenum format, GLenum type, const void *pixels);
extern PFNGLTEXIMAGE1DPROC mgfe_glTexImage1D;
#define glTexImage1D mgfe_glTexImage1D
typedef void (GLAPIENTRY *PFNGLTEXIMAGE2DPROC)(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const void *pixels);
extern PFNGLTEXIMAGE2DPROC mgfe_glTexImage2D;
#define glTexImage2D mgfe_glTexImage2D
typedef void (GLAPIENTRY *PFNGLDRAWBUFFERPROC)(GLenum buf);
extern PFNGLDRAWBUFFERPROC mgfe_glDrawBuffer;
#define glDrawBuffer mgfe_glDrawBuffer
typedef void (GLAPIENTRY *PFNGLCLEARPROC)(GLbitfield mask);
extern PFNGLCLEARPROC mgfe_glClear;
#define glClear mgfe_glClear
typedef void (GLAPIENTRY *PFNGLCLEARCOLORPROC)(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha);
extern PFNGLCLEARCOLORPROC mgfe_glClearColor;
#define glClearColor mgfe_glClearColor
typedef void (GLAPIENTRY *PFNGLCLEARSTENCILPROC)(GLint s);
extern PFNGLCLEARSTENCILPROC mgfe_glClearStencil;
#define glClearStencil mgfe_glClearStencil
typedef void (GLAPIENTRY *PFNGLCLEARDEPTHPROC)(GLdouble depth);
extern PFNGLCLEARDEPTHPROC mgfe_glClearDepth;
#define glClearDepth mgfe_glClearDepth
typedef void (GLAPIENTRY *PFNGLSTENCILMASKPROC)(GLuint mask);
extern PFNGLSTENCILMASKPROC mgfe_glStencilMask;
#define glStencilMask mgfe_glStencilMask
typedef void (GLAPIENTRY *PFNGLCOLORMASKPROC)(GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha);
extern PFNGLCOLORMASKPROC mgfe_glColorMask;
#define glColorMask mgfe_glColorMask
typedef void (GLAPIENTRY *PFNGLDEPTHMASKPROC)(GLboolean flag);
extern PFNGLDEPTHMASKPROC mgfe_glDepthMask;
#define glDepthMask mgfe_glDepthMask
typedef void (GLAPIENTRY *PFNGLDISABLEPROC)(GLenum cap);
extern PFNGLDISABLEPROC mgfe_glDisable;
#define glDisable mgfe_glDisable
typedef void (GLAPIENTRY *PFNGLENABLEPROC)(GLenum cap);
extern PFNGLENABLEPROC mgfe_glEnable;
#define glEnable mgfe_glEnable
typedef void (GLAPIENTRY *PFNGLFINISHPROC)(void);
extern PFNGLFINISHPROC mgfe_glFinish;
#define glFinish mgfe_glFinish
typedef void (GLAPIENTRY *PFNGLFLUSHPROC)(void);
extern PFNGLFLUSHPROC mgfe_glFlush;
#define glFlush mgfe_glFlush
typedef void (GLAPIENTRY *PFNGLBLENDFUNCPROC)(GLenum sfactor, GLenum dfactor);
extern PFNGLBLENDFUNCPROC mgfe_glBlendFunc;
#define glBlendFunc mgfe_glBlendFunc
typedef void (GLAPIENTRY *PFNGLLOGICOPPROC)(GLenum opcode);
extern PFNGLLOGICOPPROC mgfe_glLogicOp;
#define glLogicOp mgfe_glLogicOp
typedef void (GLAPIENTRY *PFNGLSTENCILFUNCPROC)(GLenum func, GLint ref, GLuint mask);
extern PFNGLSTENCILFUNCPROC mgfe_glStencilFunc;
#define glStencilFunc mgfe_glStencilFunc
typedef void (GLAPIENTRY *PFNGLSTENCILOPPROC)(GLenum fail, GLenum zfail, GLenum zpass);
extern PFNGLSTENCILOPPROC mgfe_glStencilOp;
#define glStencilOp mgfe_glStencilOp
typedef void (GLAPIENTRY *PFNGLDEPTHFUNCPROC)(GLenum func);
extern PFNGLDEPTHFUNCPROC mgfe_glDepthFunc;
#define glDepthFunc mgfe_glDepthFunc
typedef void (GLAPIENTRY *PFNGLPIXELSTOREFPROC)(GLenum pname, GLfloat param);
extern PFNGLPIXELSTOREFPROC mgfe_glPixelStoref;
#define glPixelStoref mgfe_glPixelStoref
typedef void (GLAPIENTRY *PFNGLPIXELSTOREIPROC)(GLenum pname, GLint param);
extern PFNGLPIXELSTOREIPROC mgfe_glPixelStorei;
#define glPixelStorei mgfe_glPixelStorei
typedef void (GLAPIENTRY *PFNGLREADBUFFERPROC)(GLenum src);
extern PFNGLREADBUFFERPROC mgfe_glReadBuffer;
#define glReadBuffer mgfe_glReadBuffer
typedef void (GLAPIENTRY *PFNGLREADPIXELSPROC)(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void *pixels);
extern PFNGLREADPIXELSPROC mgfe_glReadPixels;
#define glReadPixels mgfe_glReadPixels
typedef void (GLAPIENTRY *PFNGLGETBOOLEANVPROC)(GLenum pname, GLboolean *data);
extern PFNGLGETBOOLEANVPROC mgfe_glGetBooleanv;
#define glGetBooleanv mgfe_glGetBooleanv
typedef void (GLAPIENTRY *PFNGLGETDOUBLEVPROC)(GLenum pname, GLdouble *data);
extern PFNGLGETDOUBLEVPROC mgfe_glGetDoublev;
#define glGetDoublev mgfe_glGetDoublev
typedef GLenum (GLAPIENTRY *PFNGLGETERRORPROC)(void);
extern PFNGLGETERRORPROC mgfe_glGetError;
#define glGetError mgfe_glGetError
typedef void (GLAPIENTRY *PFNGLGETFLOATVPROC)(GLenum pname, GLfloat *data);
extern PFNGLGETFLOATVPROC mgfe_glGetFloatv;
#define glGetFloatv mgfe_glGetFloatv
typedef void (GLAPIENTRY *PFNGLGETINTEGERVPROC)(GLenum pname, GLint *data);
extern PFNGLGETINTEGERVPROC mgfe_glGetIntegerv;
#define glGetIntegerv mgfe_glGetIntegerv
typedef const GLubyte* (GLAPIENTRY *PFNGLGETSTRINGPROC)(GLenum name);
extern PFNGLGETSTRINGPROC mgfe_glGetString;
#define glGetString mgfe_glGetString
typedef void (GLAPIENTRY *PFNGLGETTEXIMAGEPROC)(GLenum target, GLint level, GLenum format, GLenum type, void *pixels);
extern PFNGLGETTEXIMAGEPROC mgfe_glGetTexImage;
#define glGetTexImage mgfe_glGetTexImage
typedef void (GLAPIENTRY *PFNGLGETTEXPARAMETERFVPROC)(GLenum target, GLenum pname, GLfloat *params);
extern PFNGLGETTEXPARAMETERFVPROC mgfe_glGetTexParameterfv;
#define glGetTexParameterfv mgfe_glGetTexParameterfv
typedef void (GLAPIENTRY *PFNGLGETTEXPARAMETERIVPROC)(GLenum target, GLenum pname, GLint *params);
extern PFNGLGETTEXPARAMETERIVPROC mgfe_glGetTexParameteriv;
#define glGetTexParameteriv mgfe_glGetTexParameteriv
typedef void (GLAPIENTRY *PFNGLGETTEXLEVELPARAMETERFVPROC)(GLenum target, GLint level, GLenum pname, GLfloat *params);
extern PFNGLGETTEXLEVELPARAMETERFVPROC mgfe_glGetTexLevelParameterfv;
#define glGetTexLevelParameterfv mgfe_glGetTexLevelParameterfv
typedef void (GLAPIENTRY *PFNGLGETTEXLEVELPARAMETERIVPROC)(GLenum target, GLint level, GLenum pname, GLint *params);
extern PFNGLGETTEXLEVELPARAMETERIVPROC mgfe_glGetTexLevelParameteriv;
#define glGetTexLevelParameteriv mgfe_glGetTexLevelParameteriv
typedef GLboolean (GLAPIENTRY *PFNGLISENABLEDPROC)(GLenum cap);
extern PFNGLISENABLEDPROC mgfe_glIsEnabled;
#define glIsEnabled mgfe_glIsEnabled
typedef void (GLAPIENTRY *PFNGLDEPTHRANGEPROC)(GLdouble n, GLdouble f);
extern PFNGLDEPTHRANGEPROC mgfe_glDepthRange;
#define glDepthRange mgfe_glDepthRange
typedef void (GLAPIENTRY *PFNGLVIEWPORTPROC)(GLint x, GLint y, GLsizei width, GLsizei height);
extern PFNGLVIEWPORTPROC mgfe_glViewport;
#define glViewport mgfe_glViewport

/* ---- GL 1.1 (exported by opengl32.dll) ---- */
typedef void (GLAPIENTRY *PFNGLDRAWARRAYSPROC)(GLenum mode, GLint first, GLsizei count);
extern PFNGLDRAWARRAYSPROC mgfe_glDrawArrays;
#define glDrawArrays mgfe_glDrawArrays
typedef void (GLAPIENTRY *PFNGLDRAWELEMENTSPROC)(GLenum mode, GLsizei count, GLenum type, const void *indices);
extern PFNGLDRAWELEMENTSPROC mgfe_glDrawElements;
#define glDrawElements mgfe_glDrawElements
typedef void (GLAPIENTRY *PFNGLGETPOINTERVPROC)(GLenum pname, void **params);
extern PFNGLGETPOINTERVPROC mgfe_glGetPointerv;
#define glGetPointerv mgfe_glGetPointerv
typedef void (GLAPIENTRY *PFNGLPOLYGONOFFSETPROC)(GLfloat factor, GLfloat units);
extern PFNGLPOLYGONOFFSETPROC mgfe_glPolygonOffset;
#define glPolygonOffset mgfe_glPolygonOffset
typedef void (GLAPIENTRY *PFNGLCOPYTEXIMAGE1DPROC)(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei width, GLint border);
extern PFNGLCOPYTEXIMAGE1DPROC mgfe_glCopyTexImage1D;
#define glCopyTexImage1D mgfe_glCopyTexImage1D
typedef void (GLAPIENTRY *PFNGLCOPYTEXIMAGE2DPROC)(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei width, GLsizei height, GLint border);
extern PFNGLCOPYTEXIMAGE2DPROC mgfe_glCopyTexImage2D;
#define glCopyTexImage2D mgfe_glCopyTexImage2D
typedef void (GLAPIENTRY *PFNGLCOPYTEXSUBIMAGE1DPROC)(GLenum target, GLint level, GLint xoffset, GLint x, GLint y, GLsizei width);
extern PFNGLCOPYTEXSUBIMAGE1DPROC mgfe_glCopyTexSubImage1D;
#define glCopyTexSubImage1D mgfe_glCopyTexSubImage1D
typedef void (GLAPIENTRY *PFNGLCOPYTEXSUBIMAGE2DPROC)(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height);
extern PFNGLCOPYTEXSUBIMAGE2DPROC mgfe_glCopyTexSubImage2D;
#define glCopyTexSubImage2D mgfe_glCopyTexSubImage2D
typedef void (GLAPIENTRY *PFNGLTEXSUBIMAGE1DPROC)(GLenum target, GLint level, GLint xoffset, GLsizei width, GLenum format, GLenum type, const void *pixels);
extern PFNGLTEXSUBIMAGE1DPROC mgfe_glTexSubImage1D;
#define glTexSubImage1D mgfe_glTexSubImage1D
typedef void (GLAPIENTRY *PFNGLTEXSUBIMAGE2DPROC)(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels);
extern PFNGLTEXSUBIMAGE2DPROC mgfe_glTexSubImage2D;
#define glTexSubImage2D mgfe_glTexSubImage2D
typedef void (GLAPIENTRY *PFNGLBINDTEXTUREPROC)(GLenum target, GLuint texture);
extern PFNGLBINDTEXTUREPROC mgfe_glBindTexture;
#define glBindTexture mgfe_glBindTexture
typedef void (GLAPIENTRY *PFNGLDELETETEXTURESPROC)(GLsizei n, const GLuint *textures);
extern PFNGLDELETETEXTURESPROC mgfe_glDeleteTextures;
#define glDeleteTextures mgfe_glDeleteTextures
typedef void (GLAPIENTRY *PFNGLGENTEXTURESPROC)(GLsizei n, GLuint *textures);
extern PFNGLGENTEXTURESPROC mgfe_glGenTextures;
#define glGenTextures mgfe_glGenTextures
typedef GLboolean (GLAPIENTRY *PFNGLISTEXTUREPROC)(GLuint texture);
extern PFNGLISTEXTUREPROC mgfe_glIsTexture;
#define glIsTexture mgfe_glIsTexture

/* ---- GL 1.2 ---- */
typedef void (GLAPIENTRY *PFNGLDRAWRANGEELEMENTSPROC)(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void *indices);
extern PFNGLDRAWRANGEELEMENTSPROC mgfe_glDrawRangeElements;
#define glDrawRangeElements mgfe_glDrawRangeElements
typedef void (GLAPIENTRY *PFNGLTEXIMAGE3DPROC)(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLsizei depth, GLint border, GLenum format, GLenum type, const void *pixels);
extern PFNGLTEXIMAGE3DPROC mgfe_glTexImage3D;
#define glTexImage3D mgfe_glTexImage3D
typedef void (GLAPIENTRY *PFNGLTEXSUBIMAGE3DPROC)(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const void *pixels);
extern PFNGLTEXSUBIMAGE3DPROC mgfe_glTexSubImage3D;
#define glTexSubImage3D mgfe_glTexSubImage3D
typedef void (GLAPIENTRY *PFNGLCOPYTEXSUBIMAGE3DPROC)(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLint x, GLint y, GLsizei width, GLsizei height);
extern PFNGLCOPYTEXSUBIMAGE3DPROC mgfe_glCopyTexSubImage3D;
#define glCopyTexSubImage3D mgfe_glCopyTexSubImage3D

/* ---- GL 1.3 ---- */
typedef void (GLAPIENTRY *PFNGLACTIVETEXTUREPROC)(GLenum texture);
extern PFNGLACTIVETEXTUREPROC mgfe_glActiveTexture;
#define glActiveTexture mgfe_glActiveTexture
typedef void (GLAPIENTRY *PFNGLSAMPLECOVERAGEPROC)(GLfloat value, GLboolean invert);
extern PFNGLSAMPLECOVERAGEPROC mgfe_glSampleCoverage;
#define glSampleCoverage mgfe_glSampleCoverage
typedef void (GLAPIENTRY *PFNGLCOMPRESSEDTEXIMAGE3DPROC)(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height, GLsizei depth, GLint border, GLsizei imageSize, const void *data);
extern PFNGLCOMPRESSEDTEXIMAGE3DPROC mgfe_glCompressedTexImage3D;
#define glCompressedTexImage3D mgfe_glCompressedTexImage3D
typedef void (GLAPIENTRY *PFNGLCOMPRESSEDTEXIMAGE2DPROC)(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height, GLint border, GLsizei imageSize, const void *data);
extern PFNGLCOMPRESSEDTEXIMAGE2DPROC mgfe_glCompressedTexImage2D;
#define glCompressedTexImage2D mgfe_glCompressedTexImage2D
typedef void (GLAPIENTRY *PFNGLCOMPRESSEDTEXIMAGE1DPROC)(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLint border, GLsizei imageSize, const void *data);
extern PFNGLCOMPRESSEDTEXIMAGE1DPROC mgfe_glCompressedTexImage1D;
#define glCompressedTexImage1D mgfe_glCompressedTexImage1D
typedef void (GLAPIENTRY *PFNGLCOMPRESSEDTEXSUBIMAGE3DPROC)(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLsizei imageSize, const void *data);
extern PFNGLCOMPRESSEDTEXSUBIMAGE3DPROC mgfe_glCompressedTexSubImage3D;
#define glCompressedTexSubImage3D mgfe_glCompressedTexSubImage3D
typedef void (GLAPIENTRY *PFNGLCOMPRESSEDTEXSUBIMAGE2DPROC)(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLsizei imageSize, const void *data);
extern PFNGLCOMPRESSEDTEXSUBIMAGE2DPROC mgfe_glCompressedTexSubImage2D;
#define glCompressedTexSubImage2D mgfe_glCompressedTexSubImage2D
typedef void (GLAPIENTRY *PFNGLCOMPRESSEDTEXSUBIMAGE1DPROC)(GLenum target, GLint level, GLint xoffset, GLsizei width, GLenum format, GLsizei imageSize, const void *data);
extern PFNGLCOMPRESSEDTEXSUBIMAGE1DPROC mgfe_glCompressedTexSubImage1D;
#define glCompressedTexSubImage1D mgfe_glCompressedTexSubImage1D
typedef void (GLAPIENTRY *PFNGLGETCOMPRESSEDTEXIMAGEPROC)(GLenum target, GLint level, void *img);
extern PFNGLGETCOMPRESSEDTEXIMAGEPROC mgfe_glGetCompressedTexImage;
#define glGetCompressedTexImage mgfe_glGetCompressedTexImage

/* ---- GL 1.4 ---- */
typedef void (GLAPIENTRY *PFNGLBLENDFUNCSEPARATEPROC)(GLenum sfactorRGB, GLenum dfactorRGB, GLenum sfactorAlpha, GLenum dfactorAlpha);
extern PFNGLBLENDFUNCSEPARATEPROC mgfe_glBlendFuncSeparate;
#define glBlendFuncSeparate mgfe_glBlendFuncSeparate
typedef void (GLAPIENTRY *PFNGLMULTIDRAWARRAYSPROC)(GLenum mode, const GLint *first, const GLsizei *count, GLsizei drawcount);
extern PFNGLMULTIDRAWARRAYSPROC mgfe_glMultiDrawArrays;
#define glMultiDrawArrays mgfe_glMultiDrawArrays
typedef void (GLAPIENTRY *PFNGLMULTIDRAWELEMENTSPROC)(GLenum mode, const GLsizei *count, GLenum type, const void *const *indices, GLsizei drawcount);
extern PFNGLMULTIDRAWELEMENTSPROC mgfe_glMultiDrawElements;
#define glMultiDrawElements mgfe_glMultiDrawElements
typedef void (GLAPIENTRY *PFNGLPOINTPARAMETERFPROC)(GLenum pname, GLfloat param);
extern PFNGLPOINTPARAMETERFPROC mgfe_glPointParameterf;
#define glPointParameterf mgfe_glPointParameterf
typedef void (GLAPIENTRY *PFNGLPOINTPARAMETERFVPROC)(GLenum pname, const GLfloat *params);
extern PFNGLPOINTPARAMETERFVPROC mgfe_glPointParameterfv;
#define glPointParameterfv mgfe_glPointParameterfv
typedef void (GLAPIENTRY *PFNGLPOINTPARAMETERIPROC)(GLenum pname, GLint param);
extern PFNGLPOINTPARAMETERIPROC mgfe_glPointParameteri;
#define glPointParameteri mgfe_glPointParameteri
typedef void (GLAPIENTRY *PFNGLPOINTPARAMETERIVPROC)(GLenum pname, const GLint *params);
extern PFNGLPOINTPARAMETERIVPROC mgfe_glPointParameteriv;
#define glPointParameteriv mgfe_glPointParameteriv
typedef void (GLAPIENTRY *PFNGLBLENDCOLORPROC)(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha);
extern PFNGLBLENDCOLORPROC mgfe_glBlendColor;
#define glBlendColor mgfe_glBlendColor
typedef void (GLAPIENTRY *PFNGLBLENDEQUATIONPROC)(GLenum mode);
extern PFNGLBLENDEQUATIONPROC mgfe_glBlendEquation;
#define glBlendEquation mgfe_glBlendEquation

/* ---- GL 1.5 ---- */
typedef void (GLAPIENTRY *PFNGLGENQUERIESPROC)(GLsizei n, GLuint *ids);
extern PFNGLGENQUERIESPROC mgfe_glGenQueries;
#define glGenQueries mgfe_glGenQueries
typedef void (GLAPIENTRY *PFNGLDELETEQUERIESPROC)(GLsizei n, const GLuint *ids);
extern PFNGLDELETEQUERIESPROC mgfe_glDeleteQueries;
#define glDeleteQueries mgfe_glDeleteQueries
typedef GLboolean (GLAPIENTRY *PFNGLISQUERYPROC)(GLuint id);
extern PFNGLISQUERYPROC mgfe_glIsQuery;
#define glIsQuery mgfe_glIsQuery
typedef void (GLAPIENTRY *PFNGLBEGINQUERYPROC)(GLenum target, GLuint id);
extern PFNGLBEGINQUERYPROC mgfe_glBeginQuery;
#define glBeginQuery mgfe_glBeginQuery
typedef void (GLAPIENTRY *PFNGLENDQUERYPROC)(GLenum target);
extern PFNGLENDQUERYPROC mgfe_glEndQuery;
#define glEndQuery mgfe_glEndQuery
typedef void (GLAPIENTRY *PFNGLGETQUERYIVPROC)(GLenum target, GLenum pname, GLint *params);
extern PFNGLGETQUERYIVPROC mgfe_glGetQueryiv;
#define glGetQueryiv mgfe_glGetQueryiv
typedef void (GLAPIENTRY *PFNGLGETQUERYOBJECTIVPROC)(GLuint id, GLenum pname, GLint *params);
extern PFNGLGETQUERYOBJECTIVPROC mgfe_glGetQueryObjectiv;
#define glGetQueryObjectiv mgfe_glGetQueryObjectiv
typedef void (GLAPIENTRY *PFNGLGETQUERYOBJECTUIVPROC)(GLuint id, GLenum pname, GLuint *params);
extern PFNGLGETQUERYOBJECTUIVPROC mgfe_glGetQueryObjectuiv;
#define glGetQueryObjectuiv mgfe_glGetQueryObjectuiv
typedef void (GLAPIENTRY *PFNGLBINDBUFFERPROC)(GLenum target, GLuint buffer);
extern PFNGLBINDBUFFERPROC mgfe_glBindBuffer;
#define glBindBuffer mgfe_glBindBuffer
typedef void (GLAPIENTRY *PFNGLDELETEBUFFERSPROC)(GLsizei n, const GLuint *buffers);
extern PFNGLDELETEBUFFERSPROC mgfe_glDeleteBuffers;
#define glDeleteBuffers mgfe_glDeleteBuffers
typedef void (GLAPIENTRY *PFNGLGENBUFFERSPROC)(GLsizei n, GLuint *buffers);
extern PFNGLGENBUFFERSPROC mgfe_glGenBuffers;
#define glGenBuffers mgfe_glGenBuffers
typedef GLboolean (GLAPIENTRY *PFNGLISBUFFERPROC)(GLuint buffer);
extern PFNGLISBUFFERPROC mgfe_glIsBuffer;
#define glIsBuffer mgfe_glIsBuffer
typedef void (GLAPIENTRY *PFNGLBUFFERDATAPROC)(GLenum target, GLsizeiptr size, const void *data, GLenum usage);
extern PFNGLBUFFERDATAPROC mgfe_glBufferData;
#define glBufferData mgfe_glBufferData
typedef void (GLAPIENTRY *PFNGLBUFFERSUBDATAPROC)(GLenum target, GLintptr offset, GLsizeiptr size, const void *data);
extern PFNGLBUFFERSUBDATAPROC mgfe_glBufferSubData;
#define glBufferSubData mgfe_glBufferSubData
typedef void (GLAPIENTRY *PFNGLGETBUFFERSUBDATAPROC)(GLenum target, GLintptr offset, GLsizeiptr size, void *data);
extern PFNGLGETBUFFERSUBDATAPROC mgfe_glGetBufferSubData;
#define glGetBufferSubData mgfe_glGetBufferSubData
typedef void* (GLAPIENTRY *PFNGLMAPBUFFERPROC)(GLenum target, GLenum access);
extern PFNGLMAPBUFFERPROC mgfe_glMapBuffer;
#define glMapBuffer mgfe_glMapBuffer
typedef GLboolean (GLAPIENTRY *PFNGLUNMAPBUFFERPROC)(GLenum target);
extern PFNGLUNMAPBUFFERPROC mgfe_glUnmapBuffer;
#define glUnmapBuffer mgfe_glUnmapBuffer
typedef void (GLAPIENTRY *PFNGLGETBUFFERPARAMETERIVPROC)(GLenum target, GLenum pname, GLint *params);
extern PFNGLGETBUFFERPARAMETERIVPROC mgfe_glGetBufferParameteriv;
#define glGetBufferParameteriv mgfe_glGetBufferParameteriv
typedef void (GLAPIENTRY *PFNGLGETBUFFERPOINTERVPROC)(GLenum target, GLenum pname, void **params);
extern PFNGLGETBUFFERPOINTERVPROC mgfe_glGetBufferPointerv;
#define glGetBufferPointerv mgfe_glGetBufferPointerv

/* ---- GL 2.0 (glVertexAttrib*: the float/Nub subset) ---- */
typedef void (GLAPIENTRY *PFNGLBLENDEQUATIONSEPARATEPROC)(GLenum modeRGB, GLenum modeAlpha);
extern PFNGLBLENDEQUATIONSEPARATEPROC mgfe_glBlendEquationSeparate;
#define glBlendEquationSeparate mgfe_glBlendEquationSeparate
typedef void (GLAPIENTRY *PFNGLDRAWBUFFERSPROC)(GLsizei n, const GLenum *bufs);
extern PFNGLDRAWBUFFERSPROC mgfe_glDrawBuffers;
#define glDrawBuffers mgfe_glDrawBuffers
typedef void (GLAPIENTRY *PFNGLSTENCILOPSEPARATEPROC)(GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass);
extern PFNGLSTENCILOPSEPARATEPROC mgfe_glStencilOpSeparate;
#define glStencilOpSeparate mgfe_glStencilOpSeparate
typedef void (GLAPIENTRY *PFNGLSTENCILFUNCSEPARATEPROC)(GLenum face, GLenum func, GLint ref, GLuint mask);
extern PFNGLSTENCILFUNCSEPARATEPROC mgfe_glStencilFuncSeparate;
#define glStencilFuncSeparate mgfe_glStencilFuncSeparate
typedef void (GLAPIENTRY *PFNGLSTENCILMASKSEPARATEPROC)(GLenum face, GLuint mask);
extern PFNGLSTENCILMASKSEPARATEPROC mgfe_glStencilMaskSeparate;
#define glStencilMaskSeparate mgfe_glStencilMaskSeparate
typedef void (GLAPIENTRY *PFNGLATTACHSHADERPROC)(GLuint program, GLuint shader);
extern PFNGLATTACHSHADERPROC mgfe_glAttachShader;
#define glAttachShader mgfe_glAttachShader
typedef void (GLAPIENTRY *PFNGLBINDATTRIBLOCATIONPROC)(GLuint program, GLuint index, const GLchar *name);
extern PFNGLBINDATTRIBLOCATIONPROC mgfe_glBindAttribLocation;
#define glBindAttribLocation mgfe_glBindAttribLocation
typedef void (GLAPIENTRY *PFNGLCOMPILESHADERPROC)(GLuint shader);
extern PFNGLCOMPILESHADERPROC mgfe_glCompileShader;
#define glCompileShader mgfe_glCompileShader
typedef GLuint (GLAPIENTRY *PFNGLCREATEPROGRAMPROC)(void);
extern PFNGLCREATEPROGRAMPROC mgfe_glCreateProgram;
#define glCreateProgram mgfe_glCreateProgram
typedef GLuint (GLAPIENTRY *PFNGLCREATESHADERPROC)(GLenum type);
extern PFNGLCREATESHADERPROC mgfe_glCreateShader;
#define glCreateShader mgfe_glCreateShader
typedef void (GLAPIENTRY *PFNGLDELETEPROGRAMPROC)(GLuint program);
extern PFNGLDELETEPROGRAMPROC mgfe_glDeleteProgram;
#define glDeleteProgram mgfe_glDeleteProgram
typedef void (GLAPIENTRY *PFNGLDELETESHADERPROC)(GLuint shader);
extern PFNGLDELETESHADERPROC mgfe_glDeleteShader;
#define glDeleteShader mgfe_glDeleteShader
typedef void (GLAPIENTRY *PFNGLDETACHSHADERPROC)(GLuint program, GLuint shader);
extern PFNGLDETACHSHADERPROC mgfe_glDetachShader;
#define glDetachShader mgfe_glDetachShader
typedef void (GLAPIENTRY *PFNGLDISABLEVERTEXATTRIBARRAYPROC)(GLuint index);
extern PFNGLDISABLEVERTEXATTRIBARRAYPROC mgfe_glDisableVertexAttribArray;
#define glDisableVertexAttribArray mgfe_glDisableVertexAttribArray
typedef void (GLAPIENTRY *PFNGLENABLEVERTEXATTRIBARRAYPROC)(GLuint index);
extern PFNGLENABLEVERTEXATTRIBARRAYPROC mgfe_glEnableVertexAttribArray;
#define glEnableVertexAttribArray mgfe_glEnableVertexAttribArray
typedef void (GLAPIENTRY *PFNGLGETACTIVEATTRIBPROC)(GLuint program, GLuint index, GLsizei bufSize, GLsizei *length, GLint *size, GLenum *type, GLchar *name);
extern PFNGLGETACTIVEATTRIBPROC mgfe_glGetActiveAttrib;
#define glGetActiveAttrib mgfe_glGetActiveAttrib
typedef void (GLAPIENTRY *PFNGLGETACTIVEUNIFORMPROC)(GLuint program, GLuint index, GLsizei bufSize, GLsizei *length, GLint *size, GLenum *type, GLchar *name);
extern PFNGLGETACTIVEUNIFORMPROC mgfe_glGetActiveUniform;
#define glGetActiveUniform mgfe_glGetActiveUniform
typedef void (GLAPIENTRY *PFNGLGETATTACHEDSHADERSPROC)(GLuint program, GLsizei maxCount, GLsizei *count, GLuint *shaders);
extern PFNGLGETATTACHEDSHADERSPROC mgfe_glGetAttachedShaders;
#define glGetAttachedShaders mgfe_glGetAttachedShaders
typedef GLint (GLAPIENTRY *PFNGLGETATTRIBLOCATIONPROC)(GLuint program, const GLchar *name);
extern PFNGLGETATTRIBLOCATIONPROC mgfe_glGetAttribLocation;
#define glGetAttribLocation mgfe_glGetAttribLocation
typedef void (GLAPIENTRY *PFNGLGETPROGRAMIVPROC)(GLuint program, GLenum pname, GLint *params);
extern PFNGLGETPROGRAMIVPROC mgfe_glGetProgramiv;
#define glGetProgramiv mgfe_glGetProgramiv
typedef void (GLAPIENTRY *PFNGLGETPROGRAMINFOLOGPROC)(GLuint program, GLsizei bufSize, GLsizei *length, GLchar *infoLog);
extern PFNGLGETPROGRAMINFOLOGPROC mgfe_glGetProgramInfoLog;
#define glGetProgramInfoLog mgfe_glGetProgramInfoLog
typedef void (GLAPIENTRY *PFNGLGETSHADERIVPROC)(GLuint shader, GLenum pname, GLint *params);
extern PFNGLGETSHADERIVPROC mgfe_glGetShaderiv;
#define glGetShaderiv mgfe_glGetShaderiv
typedef void (GLAPIENTRY *PFNGLGETSHADERINFOLOGPROC)(GLuint shader, GLsizei bufSize, GLsizei *length, GLchar *infoLog);
extern PFNGLGETSHADERINFOLOGPROC mgfe_glGetShaderInfoLog;
#define glGetShaderInfoLog mgfe_glGetShaderInfoLog
typedef void (GLAPIENTRY *PFNGLGETSHADERSOURCEPROC)(GLuint shader, GLsizei bufSize, GLsizei *length, GLchar *source);
extern PFNGLGETSHADERSOURCEPROC mgfe_glGetShaderSource;
#define glGetShaderSource mgfe_glGetShaderSource
typedef GLint (GLAPIENTRY *PFNGLGETUNIFORMLOCATIONPROC)(GLuint program, const GLchar *name);
extern PFNGLGETUNIFORMLOCATIONPROC mgfe_glGetUniformLocation;
#define glGetUniformLocation mgfe_glGetUniformLocation
typedef void (GLAPIENTRY *PFNGLGETUNIFORMFVPROC)(GLuint program, GLint location, GLfloat *params);
extern PFNGLGETUNIFORMFVPROC mgfe_glGetUniformfv;
#define glGetUniformfv mgfe_glGetUniformfv
typedef void (GLAPIENTRY *PFNGLGETUNIFORMIVPROC)(GLuint program, GLint location, GLint *params);
extern PFNGLGETUNIFORMIVPROC mgfe_glGetUniformiv;
#define glGetUniformiv mgfe_glGetUniformiv
typedef void (GLAPIENTRY *PFNGLGETVERTEXATTRIBDVPROC)(GLuint index, GLenum pname, GLdouble *params);
extern PFNGLGETVERTEXATTRIBDVPROC mgfe_glGetVertexAttribdv;
#define glGetVertexAttribdv mgfe_glGetVertexAttribdv
typedef void (GLAPIENTRY *PFNGLGETVERTEXATTRIBFVPROC)(GLuint index, GLenum pname, GLfloat *params);
extern PFNGLGETVERTEXATTRIBFVPROC mgfe_glGetVertexAttribfv;
#define glGetVertexAttribfv mgfe_glGetVertexAttribfv
typedef void (GLAPIENTRY *PFNGLGETVERTEXATTRIBIVPROC)(GLuint index, GLenum pname, GLint *params);
extern PFNGLGETVERTEXATTRIBIVPROC mgfe_glGetVertexAttribiv;
#define glGetVertexAttribiv mgfe_glGetVertexAttribiv
typedef void (GLAPIENTRY *PFNGLGETVERTEXATTRIBPOINTERVPROC)(GLuint index, GLenum pname, void **pointer);
extern PFNGLGETVERTEXATTRIBPOINTERVPROC mgfe_glGetVertexAttribPointerv;
#define glGetVertexAttribPointerv mgfe_glGetVertexAttribPointerv
typedef GLboolean (GLAPIENTRY *PFNGLISPROGRAMPROC)(GLuint program);
extern PFNGLISPROGRAMPROC mgfe_glIsProgram;
#define glIsProgram mgfe_glIsProgram
typedef GLboolean (GLAPIENTRY *PFNGLISSHADERPROC)(GLuint shader);
extern PFNGLISSHADERPROC mgfe_glIsShader;
#define glIsShader mgfe_glIsShader
typedef void (GLAPIENTRY *PFNGLLINKPROGRAMPROC)(GLuint program);
extern PFNGLLINKPROGRAMPROC mgfe_glLinkProgram;
#define glLinkProgram mgfe_glLinkProgram
typedef void (GLAPIENTRY *PFNGLSHADERSOURCEPROC)(GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length);
extern PFNGLSHADERSOURCEPROC mgfe_glShaderSource;
#define glShaderSource mgfe_glShaderSource
typedef void (GLAPIENTRY *PFNGLUSEPROGRAMPROC)(GLuint program);
extern PFNGLUSEPROGRAMPROC mgfe_glUseProgram;
#define glUseProgram mgfe_glUseProgram
typedef void (GLAPIENTRY *PFNGLUNIFORM1FPROC)(GLint location, GLfloat v0);
extern PFNGLUNIFORM1FPROC mgfe_glUniform1f;
#define glUniform1f mgfe_glUniform1f
typedef void (GLAPIENTRY *PFNGLUNIFORM2FPROC)(GLint location, GLfloat v0, GLfloat v1);
extern PFNGLUNIFORM2FPROC mgfe_glUniform2f;
#define glUniform2f mgfe_glUniform2f
typedef void (GLAPIENTRY *PFNGLUNIFORM3FPROC)(GLint location, GLfloat v0, GLfloat v1, GLfloat v2);
extern PFNGLUNIFORM3FPROC mgfe_glUniform3f;
#define glUniform3f mgfe_glUniform3f
typedef void (GLAPIENTRY *PFNGLUNIFORM4FPROC)(GLint location, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3);
extern PFNGLUNIFORM4FPROC mgfe_glUniform4f;
#define glUniform4f mgfe_glUniform4f
typedef void (GLAPIENTRY *PFNGLUNIFORM1IPROC)(GLint location, GLint v0);
extern PFNGLUNIFORM1IPROC mgfe_glUniform1i;
#define glUniform1i mgfe_glUniform1i
typedef void (GLAPIENTRY *PFNGLUNIFORM2IPROC)(GLint location, GLint v0, GLint v1);
extern PFNGLUNIFORM2IPROC mgfe_glUniform2i;
#define glUniform2i mgfe_glUniform2i
typedef void (GLAPIENTRY *PFNGLUNIFORM3IPROC)(GLint location, GLint v0, GLint v1, GLint v2);
extern PFNGLUNIFORM3IPROC mgfe_glUniform3i;
#define glUniform3i mgfe_glUniform3i
typedef void (GLAPIENTRY *PFNGLUNIFORM4IPROC)(GLint location, GLint v0, GLint v1, GLint v2, GLint v3);
extern PFNGLUNIFORM4IPROC mgfe_glUniform4i;
#define glUniform4i mgfe_glUniform4i
typedef void (GLAPIENTRY *PFNGLUNIFORM1FVPROC)(GLint location, GLsizei count, const GLfloat *value);
extern PFNGLUNIFORM1FVPROC mgfe_glUniform1fv;
#define glUniform1fv mgfe_glUniform1fv
typedef void (GLAPIENTRY *PFNGLUNIFORM2FVPROC)(GLint location, GLsizei count, const GLfloat *value);
extern PFNGLUNIFORM2FVPROC mgfe_glUniform2fv;
#define glUniform2fv mgfe_glUniform2fv
typedef void (GLAPIENTRY *PFNGLUNIFORM3FVPROC)(GLint location, GLsizei count, const GLfloat *value);
extern PFNGLUNIFORM3FVPROC mgfe_glUniform3fv;
#define glUniform3fv mgfe_glUniform3fv
typedef void (GLAPIENTRY *PFNGLUNIFORM4FVPROC)(GLint location, GLsizei count, const GLfloat *value);
extern PFNGLUNIFORM4FVPROC mgfe_glUniform4fv;
#define glUniform4fv mgfe_glUniform4fv
typedef void (GLAPIENTRY *PFNGLUNIFORM1IVPROC)(GLint location, GLsizei count, const GLint *value);
extern PFNGLUNIFORM1IVPROC mgfe_glUniform1iv;
#define glUniform1iv mgfe_glUniform1iv
typedef void (GLAPIENTRY *PFNGLUNIFORM2IVPROC)(GLint location, GLsizei count, const GLint *value);
extern PFNGLUNIFORM2IVPROC mgfe_glUniform2iv;
#define glUniform2iv mgfe_glUniform2iv
typedef void (GLAPIENTRY *PFNGLUNIFORM3IVPROC)(GLint location, GLsizei count, const GLint *value);
extern PFNGLUNIFORM3IVPROC mgfe_glUniform3iv;
#define glUniform3iv mgfe_glUniform3iv
typedef void (GLAPIENTRY *PFNGLUNIFORM4IVPROC)(GLint location, GLsizei count, const GLint *value);
extern PFNGLUNIFORM4IVPROC mgfe_glUniform4iv;
#define glUniform4iv mgfe_glUniform4iv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX2FVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLUNIFORMMATRIX2FVPROC mgfe_glUniformMatrix2fv;
#define glUniformMatrix2fv mgfe_glUniformMatrix2fv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX3FVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLUNIFORMMATRIX3FVPROC mgfe_glUniformMatrix3fv;
#define glUniformMatrix3fv mgfe_glUniformMatrix3fv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX4FVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLUNIFORMMATRIX4FVPROC mgfe_glUniformMatrix4fv;
#define glUniformMatrix4fv mgfe_glUniformMatrix4fv
typedef void (GLAPIENTRY *PFNGLVALIDATEPROGRAMPROC)(GLuint program);
extern PFNGLVALIDATEPROGRAMPROC mgfe_glValidateProgram;
#define glValidateProgram mgfe_glValidateProgram
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIB1FPROC)(GLuint index, GLfloat x);
extern PFNGLVERTEXATTRIB1FPROC mgfe_glVertexAttrib1f;
#define glVertexAttrib1f mgfe_glVertexAttrib1f
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIB1FVPROC)(GLuint index, const GLfloat *v);
extern PFNGLVERTEXATTRIB1FVPROC mgfe_glVertexAttrib1fv;
#define glVertexAttrib1fv mgfe_glVertexAttrib1fv
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIB2FPROC)(GLuint index, GLfloat x, GLfloat y);
extern PFNGLVERTEXATTRIB2FPROC mgfe_glVertexAttrib2f;
#define glVertexAttrib2f mgfe_glVertexAttrib2f
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIB2FVPROC)(GLuint index, const GLfloat *v);
extern PFNGLVERTEXATTRIB2FVPROC mgfe_glVertexAttrib2fv;
#define glVertexAttrib2fv mgfe_glVertexAttrib2fv
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIB3FPROC)(GLuint index, GLfloat x, GLfloat y, GLfloat z);
extern PFNGLVERTEXATTRIB3FPROC mgfe_glVertexAttrib3f;
#define glVertexAttrib3f mgfe_glVertexAttrib3f
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIB3FVPROC)(GLuint index, const GLfloat *v);
extern PFNGLVERTEXATTRIB3FVPROC mgfe_glVertexAttrib3fv;
#define glVertexAttrib3fv mgfe_glVertexAttrib3fv
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIB4FPROC)(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w);
extern PFNGLVERTEXATTRIB4FPROC mgfe_glVertexAttrib4f;
#define glVertexAttrib4f mgfe_glVertexAttrib4f
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIB4FVPROC)(GLuint index, const GLfloat *v);
extern PFNGLVERTEXATTRIB4FVPROC mgfe_glVertexAttrib4fv;
#define glVertexAttrib4fv mgfe_glVertexAttrib4fv
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIB4NUBPROC)(GLuint index, GLubyte x, GLubyte y, GLubyte z, GLubyte w);
extern PFNGLVERTEXATTRIB4NUBPROC mgfe_glVertexAttrib4Nub;
#define glVertexAttrib4Nub mgfe_glVertexAttrib4Nub
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBPOINTERPROC)(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void *pointer);
extern PFNGLVERTEXATTRIBPOINTERPROC mgfe_glVertexAttribPointer;
#define glVertexAttribPointer mgfe_glVertexAttribPointer

/* ---- GL 2.1 ---- */
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX2X3FVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLUNIFORMMATRIX2X3FVPROC mgfe_glUniformMatrix2x3fv;
#define glUniformMatrix2x3fv mgfe_glUniformMatrix2x3fv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX3X2FVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLUNIFORMMATRIX3X2FVPROC mgfe_glUniformMatrix3x2fv;
#define glUniformMatrix3x2fv mgfe_glUniformMatrix3x2fv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX2X4FVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLUNIFORMMATRIX2X4FVPROC mgfe_glUniformMatrix2x4fv;
#define glUniformMatrix2x4fv mgfe_glUniformMatrix2x4fv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX4X2FVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLUNIFORMMATRIX4X2FVPROC mgfe_glUniformMatrix4x2fv;
#define glUniformMatrix4x2fv mgfe_glUniformMatrix4x2fv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX3X4FVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLUNIFORMMATRIX3X4FVPROC mgfe_glUniformMatrix3x4fv;
#define glUniformMatrix3x4fv mgfe_glUniformMatrix3x4fv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX4X3FVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLUNIFORMMATRIX4X3FVPROC mgfe_glUniformMatrix4x3fv;
#define glUniformMatrix4x3fv mgfe_glUniformMatrix4x3fv

/* ---- GL 3.0 (glVertexAttribI*: common subset) ---- */
typedef void (GLAPIENTRY *PFNGLCOLORMASKIPROC)(GLuint index, GLboolean r, GLboolean g, GLboolean b, GLboolean a);
extern PFNGLCOLORMASKIPROC mgfe_glColorMaski;
#define glColorMaski mgfe_glColorMaski
typedef void (GLAPIENTRY *PFNGLGETBOOLEANI_VPROC)(GLenum target, GLuint index, GLboolean *data);
extern PFNGLGETBOOLEANI_VPROC mgfe_glGetBooleani_v;
#define glGetBooleani_v mgfe_glGetBooleani_v
typedef void (GLAPIENTRY *PFNGLGETINTEGERI_VPROC)(GLenum target, GLuint index, GLint *data);
extern PFNGLGETINTEGERI_VPROC mgfe_glGetIntegeri_v;
#define glGetIntegeri_v mgfe_glGetIntegeri_v
typedef void (GLAPIENTRY *PFNGLENABLEIPROC)(GLenum target, GLuint index);
extern PFNGLENABLEIPROC mgfe_glEnablei;
#define glEnablei mgfe_glEnablei
typedef void (GLAPIENTRY *PFNGLDISABLEIPROC)(GLenum target, GLuint index);
extern PFNGLDISABLEIPROC mgfe_glDisablei;
#define glDisablei mgfe_glDisablei
typedef GLboolean (GLAPIENTRY *PFNGLISENABLEDIPROC)(GLenum target, GLuint index);
extern PFNGLISENABLEDIPROC mgfe_glIsEnabledi;
#define glIsEnabledi mgfe_glIsEnabledi
typedef void (GLAPIENTRY *PFNGLBEGINTRANSFORMFEEDBACKPROC)(GLenum primitiveMode);
extern PFNGLBEGINTRANSFORMFEEDBACKPROC mgfe_glBeginTransformFeedback;
#define glBeginTransformFeedback mgfe_glBeginTransformFeedback
typedef void (GLAPIENTRY *PFNGLENDTRANSFORMFEEDBACKPROC)(void);
extern PFNGLENDTRANSFORMFEEDBACKPROC mgfe_glEndTransformFeedback;
#define glEndTransformFeedback mgfe_glEndTransformFeedback
typedef void (GLAPIENTRY *PFNGLBINDBUFFERRANGEPROC)(GLenum target, GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size);
extern PFNGLBINDBUFFERRANGEPROC mgfe_glBindBufferRange;
#define glBindBufferRange mgfe_glBindBufferRange
typedef void (GLAPIENTRY *PFNGLBINDBUFFERBASEPROC)(GLenum target, GLuint index, GLuint buffer);
extern PFNGLBINDBUFFERBASEPROC mgfe_glBindBufferBase;
#define glBindBufferBase mgfe_glBindBufferBase
typedef void (GLAPIENTRY *PFNGLTRANSFORMFEEDBACKVARYINGSPROC)(GLuint program, GLsizei count, const GLchar *const *varyings, GLenum bufferMode);
extern PFNGLTRANSFORMFEEDBACKVARYINGSPROC mgfe_glTransformFeedbackVaryings;
#define glTransformFeedbackVaryings mgfe_glTransformFeedbackVaryings
typedef void (GLAPIENTRY *PFNGLGETTRANSFORMFEEDBACKVARYINGPROC)(GLuint program, GLuint index, GLsizei bufSize, GLsizei *length, GLsizei *size, GLenum *type, GLchar *name);
extern PFNGLGETTRANSFORMFEEDBACKVARYINGPROC mgfe_glGetTransformFeedbackVarying;
#define glGetTransformFeedbackVarying mgfe_glGetTransformFeedbackVarying
typedef void (GLAPIENTRY *PFNGLCLAMPCOLORPROC)(GLenum target, GLenum clamp);
extern PFNGLCLAMPCOLORPROC mgfe_glClampColor;
#define glClampColor mgfe_glClampColor
typedef void (GLAPIENTRY *PFNGLBEGINCONDITIONALRENDERPROC)(GLuint id, GLenum mode);
extern PFNGLBEGINCONDITIONALRENDERPROC mgfe_glBeginConditionalRender;
#define glBeginConditionalRender mgfe_glBeginConditionalRender
typedef void (GLAPIENTRY *PFNGLENDCONDITIONALRENDERPROC)(void);
extern PFNGLENDCONDITIONALRENDERPROC mgfe_glEndConditionalRender;
#define glEndConditionalRender mgfe_glEndConditionalRender
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBIPOINTERPROC)(GLuint index, GLint size, GLenum type, GLsizei stride, const void *pointer);
extern PFNGLVERTEXATTRIBIPOINTERPROC mgfe_glVertexAttribIPointer;
#define glVertexAttribIPointer mgfe_glVertexAttribIPointer
typedef void (GLAPIENTRY *PFNGLGETVERTEXATTRIBIIVPROC)(GLuint index, GLenum pname, GLint *params);
extern PFNGLGETVERTEXATTRIBIIVPROC mgfe_glGetVertexAttribIiv;
#define glGetVertexAttribIiv mgfe_glGetVertexAttribIiv
typedef void (GLAPIENTRY *PFNGLGETVERTEXATTRIBIUIVPROC)(GLuint index, GLenum pname, GLuint *params);
extern PFNGLGETVERTEXATTRIBIUIVPROC mgfe_glGetVertexAttribIuiv;
#define glGetVertexAttribIuiv mgfe_glGetVertexAttribIuiv
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBI1IPROC)(GLuint index, GLint x);
extern PFNGLVERTEXATTRIBI1IPROC mgfe_glVertexAttribI1i;
#define glVertexAttribI1i mgfe_glVertexAttribI1i
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBI2IPROC)(GLuint index, GLint x, GLint y);
extern PFNGLVERTEXATTRIBI2IPROC mgfe_glVertexAttribI2i;
#define glVertexAttribI2i mgfe_glVertexAttribI2i
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBI3IPROC)(GLuint index, GLint x, GLint y, GLint z);
extern PFNGLVERTEXATTRIBI3IPROC mgfe_glVertexAttribI3i;
#define glVertexAttribI3i mgfe_glVertexAttribI3i
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBI4IPROC)(GLuint index, GLint x, GLint y, GLint z, GLint w);
extern PFNGLVERTEXATTRIBI4IPROC mgfe_glVertexAttribI4i;
#define glVertexAttribI4i mgfe_glVertexAttribI4i
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBI1UIPROC)(GLuint index, GLuint x);
extern PFNGLVERTEXATTRIBI1UIPROC mgfe_glVertexAttribI1ui;
#define glVertexAttribI1ui mgfe_glVertexAttribI1ui
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBI2UIPROC)(GLuint index, GLuint x, GLuint y);
extern PFNGLVERTEXATTRIBI2UIPROC mgfe_glVertexAttribI2ui;
#define glVertexAttribI2ui mgfe_glVertexAttribI2ui
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBI3UIPROC)(GLuint index, GLuint x, GLuint y, GLuint z);
extern PFNGLVERTEXATTRIBI3UIPROC mgfe_glVertexAttribI3ui;
#define glVertexAttribI3ui mgfe_glVertexAttribI3ui
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBI4UIPROC)(GLuint index, GLuint x, GLuint y, GLuint z, GLuint w);
extern PFNGLVERTEXATTRIBI4UIPROC mgfe_glVertexAttribI4ui;
#define glVertexAttribI4ui mgfe_glVertexAttribI4ui
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBI4IVPROC)(GLuint index, const GLint *v);
extern PFNGLVERTEXATTRIBI4IVPROC mgfe_glVertexAttribI4iv;
#define glVertexAttribI4iv mgfe_glVertexAttribI4iv
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBI4UIVPROC)(GLuint index, const GLuint *v);
extern PFNGLVERTEXATTRIBI4UIVPROC mgfe_glVertexAttribI4uiv;
#define glVertexAttribI4uiv mgfe_glVertexAttribI4uiv
typedef void (GLAPIENTRY *PFNGLGETUNIFORMUIVPROC)(GLuint program, GLint location, GLuint *params);
extern PFNGLGETUNIFORMUIVPROC mgfe_glGetUniformuiv;
#define glGetUniformuiv mgfe_glGetUniformuiv
typedef void (GLAPIENTRY *PFNGLBINDFRAGDATALOCATIONPROC)(GLuint program, GLuint color, const GLchar *name);
extern PFNGLBINDFRAGDATALOCATIONPROC mgfe_glBindFragDataLocation;
#define glBindFragDataLocation mgfe_glBindFragDataLocation
typedef GLint (GLAPIENTRY *PFNGLGETFRAGDATALOCATIONPROC)(GLuint program, const GLchar *name);
extern PFNGLGETFRAGDATALOCATIONPROC mgfe_glGetFragDataLocation;
#define glGetFragDataLocation mgfe_glGetFragDataLocation
typedef void (GLAPIENTRY *PFNGLUNIFORM1UIPROC)(GLint location, GLuint v0);
extern PFNGLUNIFORM1UIPROC mgfe_glUniform1ui;
#define glUniform1ui mgfe_glUniform1ui
typedef void (GLAPIENTRY *PFNGLUNIFORM2UIPROC)(GLint location, GLuint v0, GLuint v1);
extern PFNGLUNIFORM2UIPROC mgfe_glUniform2ui;
#define glUniform2ui mgfe_glUniform2ui
typedef void (GLAPIENTRY *PFNGLUNIFORM3UIPROC)(GLint location, GLuint v0, GLuint v1, GLuint v2);
extern PFNGLUNIFORM3UIPROC mgfe_glUniform3ui;
#define glUniform3ui mgfe_glUniform3ui
typedef void (GLAPIENTRY *PFNGLUNIFORM4UIPROC)(GLint location, GLuint v0, GLuint v1, GLuint v2, GLuint v3);
extern PFNGLUNIFORM4UIPROC mgfe_glUniform4ui;
#define glUniform4ui mgfe_glUniform4ui
typedef void (GLAPIENTRY *PFNGLUNIFORM1UIVPROC)(GLint location, GLsizei count, const GLuint *value);
extern PFNGLUNIFORM1UIVPROC mgfe_glUniform1uiv;
#define glUniform1uiv mgfe_glUniform1uiv
typedef void (GLAPIENTRY *PFNGLUNIFORM2UIVPROC)(GLint location, GLsizei count, const GLuint *value);
extern PFNGLUNIFORM2UIVPROC mgfe_glUniform2uiv;
#define glUniform2uiv mgfe_glUniform2uiv
typedef void (GLAPIENTRY *PFNGLUNIFORM3UIVPROC)(GLint location, GLsizei count, const GLuint *value);
extern PFNGLUNIFORM3UIVPROC mgfe_glUniform3uiv;
#define glUniform3uiv mgfe_glUniform3uiv
typedef void (GLAPIENTRY *PFNGLUNIFORM4UIVPROC)(GLint location, GLsizei count, const GLuint *value);
extern PFNGLUNIFORM4UIVPROC mgfe_glUniform4uiv;
#define glUniform4uiv mgfe_glUniform4uiv
typedef void (GLAPIENTRY *PFNGLTEXPARAMETERIIVPROC)(GLenum target, GLenum pname, const GLint *params);
extern PFNGLTEXPARAMETERIIVPROC mgfe_glTexParameterIiv;
#define glTexParameterIiv mgfe_glTexParameterIiv
typedef void (GLAPIENTRY *PFNGLTEXPARAMETERIUIVPROC)(GLenum target, GLenum pname, const GLuint *params);
extern PFNGLTEXPARAMETERIUIVPROC mgfe_glTexParameterIuiv;
#define glTexParameterIuiv mgfe_glTexParameterIuiv
typedef void (GLAPIENTRY *PFNGLGETTEXPARAMETERIIVPROC)(GLenum target, GLenum pname, GLint *params);
extern PFNGLGETTEXPARAMETERIIVPROC mgfe_glGetTexParameterIiv;
#define glGetTexParameterIiv mgfe_glGetTexParameterIiv
typedef void (GLAPIENTRY *PFNGLGETTEXPARAMETERIUIVPROC)(GLenum target, GLenum pname, GLuint *params);
extern PFNGLGETTEXPARAMETERIUIVPROC mgfe_glGetTexParameterIuiv;
#define glGetTexParameterIuiv mgfe_glGetTexParameterIuiv
typedef void (GLAPIENTRY *PFNGLCLEARBUFFERIVPROC)(GLenum buffer, GLint drawbuffer, const GLint *value);
extern PFNGLCLEARBUFFERIVPROC mgfe_glClearBufferiv;
#define glClearBufferiv mgfe_glClearBufferiv
typedef void (GLAPIENTRY *PFNGLCLEARBUFFERUIVPROC)(GLenum buffer, GLint drawbuffer, const GLuint *value);
extern PFNGLCLEARBUFFERUIVPROC mgfe_glClearBufferuiv;
#define glClearBufferuiv mgfe_glClearBufferuiv
typedef void (GLAPIENTRY *PFNGLCLEARBUFFERFVPROC)(GLenum buffer, GLint drawbuffer, const GLfloat *value);
extern PFNGLCLEARBUFFERFVPROC mgfe_glClearBufferfv;
#define glClearBufferfv mgfe_glClearBufferfv
typedef void (GLAPIENTRY *PFNGLCLEARBUFFERFIPROC)(GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil);
extern PFNGLCLEARBUFFERFIPROC mgfe_glClearBufferfi;
#define glClearBufferfi mgfe_glClearBufferfi
typedef const GLubyte* (GLAPIENTRY *PFNGLGETSTRINGIPROC)(GLenum name, GLuint index);
extern PFNGLGETSTRINGIPROC mgfe_glGetStringi;
#define glGetStringi mgfe_glGetStringi
typedef GLboolean (GLAPIENTRY *PFNGLISRENDERBUFFERPROC)(GLuint renderbuffer);
extern PFNGLISRENDERBUFFERPROC mgfe_glIsRenderbuffer;
#define glIsRenderbuffer mgfe_glIsRenderbuffer
typedef void (GLAPIENTRY *PFNGLBINDRENDERBUFFERPROC)(GLenum target, GLuint renderbuffer);
extern PFNGLBINDRENDERBUFFERPROC mgfe_glBindRenderbuffer;
#define glBindRenderbuffer mgfe_glBindRenderbuffer
typedef void (GLAPIENTRY *PFNGLDELETERENDERBUFFERSPROC)(GLsizei n, const GLuint *renderbuffers);
extern PFNGLDELETERENDERBUFFERSPROC mgfe_glDeleteRenderbuffers;
#define glDeleteRenderbuffers mgfe_glDeleteRenderbuffers
typedef void (GLAPIENTRY *PFNGLGENRENDERBUFFERSPROC)(GLsizei n, GLuint *renderbuffers);
extern PFNGLGENRENDERBUFFERSPROC mgfe_glGenRenderbuffers;
#define glGenRenderbuffers mgfe_glGenRenderbuffers
typedef void (GLAPIENTRY *PFNGLRENDERBUFFERSTORAGEPROC)(GLenum target, GLenum internalformat, GLsizei width, GLsizei height);
extern PFNGLRENDERBUFFERSTORAGEPROC mgfe_glRenderbufferStorage;
#define glRenderbufferStorage mgfe_glRenderbufferStorage
typedef void (GLAPIENTRY *PFNGLGETRENDERBUFFERPARAMETERIVPROC)(GLenum target, GLenum pname, GLint *params);
extern PFNGLGETRENDERBUFFERPARAMETERIVPROC mgfe_glGetRenderbufferParameteriv;
#define glGetRenderbufferParameteriv mgfe_glGetRenderbufferParameteriv
typedef GLboolean (GLAPIENTRY *PFNGLISFRAMEBUFFERPROC)(GLuint framebuffer);
extern PFNGLISFRAMEBUFFERPROC mgfe_glIsFramebuffer;
#define glIsFramebuffer mgfe_glIsFramebuffer
typedef void (GLAPIENTRY *PFNGLBINDFRAMEBUFFERPROC)(GLenum target, GLuint framebuffer);
extern PFNGLBINDFRAMEBUFFERPROC mgfe_glBindFramebuffer;
#define glBindFramebuffer mgfe_glBindFramebuffer
typedef void (GLAPIENTRY *PFNGLDELETEFRAMEBUFFERSPROC)(GLsizei n, const GLuint *framebuffers);
extern PFNGLDELETEFRAMEBUFFERSPROC mgfe_glDeleteFramebuffers;
#define glDeleteFramebuffers mgfe_glDeleteFramebuffers
typedef void (GLAPIENTRY *PFNGLGENFRAMEBUFFERSPROC)(GLsizei n, GLuint *framebuffers);
extern PFNGLGENFRAMEBUFFERSPROC mgfe_glGenFramebuffers;
#define glGenFramebuffers mgfe_glGenFramebuffers
typedef GLenum (GLAPIENTRY *PFNGLCHECKFRAMEBUFFERSTATUSPROC)(GLenum target);
extern PFNGLCHECKFRAMEBUFFERSTATUSPROC mgfe_glCheckFramebufferStatus;
#define glCheckFramebufferStatus mgfe_glCheckFramebufferStatus
typedef void (GLAPIENTRY *PFNGLFRAMEBUFFERTEXTURE1DPROC)(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level);
extern PFNGLFRAMEBUFFERTEXTURE1DPROC mgfe_glFramebufferTexture1D;
#define glFramebufferTexture1D mgfe_glFramebufferTexture1D
typedef void (GLAPIENTRY *PFNGLFRAMEBUFFERTEXTURE2DPROC)(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level);
extern PFNGLFRAMEBUFFERTEXTURE2DPROC mgfe_glFramebufferTexture2D;
#define glFramebufferTexture2D mgfe_glFramebufferTexture2D
typedef void (GLAPIENTRY *PFNGLFRAMEBUFFERTEXTURE3DPROC)(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level, GLint zoffset);
extern PFNGLFRAMEBUFFERTEXTURE3DPROC mgfe_glFramebufferTexture3D;
#define glFramebufferTexture3D mgfe_glFramebufferTexture3D
typedef void (GLAPIENTRY *PFNGLFRAMEBUFFERRENDERBUFFERPROC)(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer);
extern PFNGLFRAMEBUFFERRENDERBUFFERPROC mgfe_glFramebufferRenderbuffer;
#define glFramebufferRenderbuffer mgfe_glFramebufferRenderbuffer
typedef void (GLAPIENTRY *PFNGLGETFRAMEBUFFERATTACHMENTPARAMETERIVPROC)(GLenum target, GLenum attachment, GLenum pname, GLint *params);
extern PFNGLGETFRAMEBUFFERATTACHMENTPARAMETERIVPROC mgfe_glGetFramebufferAttachmentParameteriv;
#define glGetFramebufferAttachmentParameteriv mgfe_glGetFramebufferAttachmentParameteriv
typedef void (GLAPIENTRY *PFNGLGENERATEMIPMAPPROC)(GLenum target);
extern PFNGLGENERATEMIPMAPPROC mgfe_glGenerateMipmap;
#define glGenerateMipmap mgfe_glGenerateMipmap
typedef void (GLAPIENTRY *PFNGLBLITFRAMEBUFFERPROC)(GLint srcX0, GLint srcY0, GLint srcX1, GLint srcY1, GLint dstX0, GLint dstY0, GLint dstX1, GLint dstY1, GLbitfield mask, GLenum filter);
extern PFNGLBLITFRAMEBUFFERPROC mgfe_glBlitFramebuffer;
#define glBlitFramebuffer mgfe_glBlitFramebuffer
typedef void (GLAPIENTRY *PFNGLRENDERBUFFERSTORAGEMULTISAMPLEPROC)(GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height);
extern PFNGLRENDERBUFFERSTORAGEMULTISAMPLEPROC mgfe_glRenderbufferStorageMultisample;
#define glRenderbufferStorageMultisample mgfe_glRenderbufferStorageMultisample
typedef void (GLAPIENTRY *PFNGLFRAMEBUFFERTEXTURELAYERPROC)(GLenum target, GLenum attachment, GLuint texture, GLint level, GLint layer);
extern PFNGLFRAMEBUFFERTEXTURELAYERPROC mgfe_glFramebufferTextureLayer;
#define glFramebufferTextureLayer mgfe_glFramebufferTextureLayer
typedef void* (GLAPIENTRY *PFNGLMAPBUFFERRANGEPROC)(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access);
extern PFNGLMAPBUFFERRANGEPROC mgfe_glMapBufferRange;
#define glMapBufferRange mgfe_glMapBufferRange
typedef void (GLAPIENTRY *PFNGLFLUSHMAPPEDBUFFERRANGEPROC)(GLenum target, GLintptr offset, GLsizeiptr length);
extern PFNGLFLUSHMAPPEDBUFFERRANGEPROC mgfe_glFlushMappedBufferRange;
#define glFlushMappedBufferRange mgfe_glFlushMappedBufferRange
typedef void (GLAPIENTRY *PFNGLBINDVERTEXARRAYPROC)(GLuint array);
extern PFNGLBINDVERTEXARRAYPROC mgfe_glBindVertexArray;
#define glBindVertexArray mgfe_glBindVertexArray
typedef void (GLAPIENTRY *PFNGLDELETEVERTEXARRAYSPROC)(GLsizei n, const GLuint *arrays);
extern PFNGLDELETEVERTEXARRAYSPROC mgfe_glDeleteVertexArrays;
#define glDeleteVertexArrays mgfe_glDeleteVertexArrays
typedef void (GLAPIENTRY *PFNGLGENVERTEXARRAYSPROC)(GLsizei n, GLuint *arrays);
extern PFNGLGENVERTEXARRAYSPROC mgfe_glGenVertexArrays;
#define glGenVertexArrays mgfe_glGenVertexArrays
typedef GLboolean (GLAPIENTRY *PFNGLISVERTEXARRAYPROC)(GLuint array);
extern PFNGLISVERTEXARRAYPROC mgfe_glIsVertexArray;
#define glIsVertexArray mgfe_glIsVertexArray

/* ---- GL 3.1 ---- */
typedef void (GLAPIENTRY *PFNGLDRAWARRAYSINSTANCEDPROC)(GLenum mode, GLint first, GLsizei count, GLsizei instancecount);
extern PFNGLDRAWARRAYSINSTANCEDPROC mgfe_glDrawArraysInstanced;
#define glDrawArraysInstanced mgfe_glDrawArraysInstanced
typedef void (GLAPIENTRY *PFNGLDRAWELEMENTSINSTANCEDPROC)(GLenum mode, GLsizei count, GLenum type, const void *indices, GLsizei instancecount);
extern PFNGLDRAWELEMENTSINSTANCEDPROC mgfe_glDrawElementsInstanced;
#define glDrawElementsInstanced mgfe_glDrawElementsInstanced
typedef void (GLAPIENTRY *PFNGLTEXBUFFERPROC)(GLenum target, GLenum internalformat, GLuint buffer);
extern PFNGLTEXBUFFERPROC mgfe_glTexBuffer;
#define glTexBuffer mgfe_glTexBuffer
typedef void (GLAPIENTRY *PFNGLPRIMITIVERESTARTINDEXPROC)(GLuint index);
extern PFNGLPRIMITIVERESTARTINDEXPROC mgfe_glPrimitiveRestartIndex;
#define glPrimitiveRestartIndex mgfe_glPrimitiveRestartIndex
typedef void (GLAPIENTRY *PFNGLCOPYBUFFERSUBDATAPROC)(GLenum readTarget, GLenum writeTarget, GLintptr readOffset, GLintptr writeOffset, GLsizeiptr size);
extern PFNGLCOPYBUFFERSUBDATAPROC mgfe_glCopyBufferSubData;
#define glCopyBufferSubData mgfe_glCopyBufferSubData
typedef void (GLAPIENTRY *PFNGLGETUNIFORMINDICESPROC)(GLuint program, GLsizei uniformCount, const GLchar *const *uniformNames, GLuint *uniformIndices);
extern PFNGLGETUNIFORMINDICESPROC mgfe_glGetUniformIndices;
#define glGetUniformIndices mgfe_glGetUniformIndices
typedef void (GLAPIENTRY *PFNGLGETACTIVEUNIFORMSIVPROC)(GLuint program, GLsizei uniformCount, const GLuint *uniformIndices, GLenum pname, GLint *params);
extern PFNGLGETACTIVEUNIFORMSIVPROC mgfe_glGetActiveUniformsiv;
#define glGetActiveUniformsiv mgfe_glGetActiveUniformsiv
typedef void (GLAPIENTRY *PFNGLGETACTIVEUNIFORMNAMEPROC)(GLuint program, GLuint uniformIndex, GLsizei bufSize, GLsizei *length, GLchar *uniformName);
extern PFNGLGETACTIVEUNIFORMNAMEPROC mgfe_glGetActiveUniformName;
#define glGetActiveUniformName mgfe_glGetActiveUniformName
typedef GLuint (GLAPIENTRY *PFNGLGETUNIFORMBLOCKINDEXPROC)(GLuint program, const GLchar *uniformBlockName);
extern PFNGLGETUNIFORMBLOCKINDEXPROC mgfe_glGetUniformBlockIndex;
#define glGetUniformBlockIndex mgfe_glGetUniformBlockIndex
typedef void (GLAPIENTRY *PFNGLGETACTIVEUNIFORMBLOCKIVPROC)(GLuint program, GLuint uniformBlockIndex, GLenum pname, GLint *params);
extern PFNGLGETACTIVEUNIFORMBLOCKIVPROC mgfe_glGetActiveUniformBlockiv;
#define glGetActiveUniformBlockiv mgfe_glGetActiveUniformBlockiv
typedef void (GLAPIENTRY *PFNGLGETACTIVEUNIFORMBLOCKNAMEPROC)(GLuint program, GLuint uniformBlockIndex, GLsizei bufSize, GLsizei *length, GLchar *uniformBlockName);
extern PFNGLGETACTIVEUNIFORMBLOCKNAMEPROC mgfe_glGetActiveUniformBlockName;
#define glGetActiveUniformBlockName mgfe_glGetActiveUniformBlockName
typedef void (GLAPIENTRY *PFNGLUNIFORMBLOCKBINDINGPROC)(GLuint program, GLuint uniformBlockIndex, GLuint uniformBlockBinding);
extern PFNGLUNIFORMBLOCKBINDINGPROC mgfe_glUniformBlockBinding;
#define glUniformBlockBinding mgfe_glUniformBlockBinding

/* ---- GL 3.2 ---- */
typedef void (GLAPIENTRY *PFNGLDRAWELEMENTSBASEVERTEXPROC)(GLenum mode, GLsizei count, GLenum type, const void *indices, GLint basevertex);
extern PFNGLDRAWELEMENTSBASEVERTEXPROC mgfe_glDrawElementsBaseVertex;
#define glDrawElementsBaseVertex mgfe_glDrawElementsBaseVertex
typedef void (GLAPIENTRY *PFNGLDRAWRANGEELEMENTSBASEVERTEXPROC)(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void *indices, GLint basevertex);
extern PFNGLDRAWRANGEELEMENTSBASEVERTEXPROC mgfe_glDrawRangeElementsBaseVertex;
#define glDrawRangeElementsBaseVertex mgfe_glDrawRangeElementsBaseVertex
typedef void (GLAPIENTRY *PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXPROC)(GLenum mode, GLsizei count, GLenum type, const void *indices, GLsizei instancecount, GLint basevertex);
extern PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXPROC mgfe_glDrawElementsInstancedBaseVertex;
#define glDrawElementsInstancedBaseVertex mgfe_glDrawElementsInstancedBaseVertex
typedef void (GLAPIENTRY *PFNGLMULTIDRAWELEMENTSBASEVERTEXPROC)(GLenum mode, const GLsizei *count, GLenum type, const void *const *indices, GLsizei drawcount, const GLint *basevertex);
extern PFNGLMULTIDRAWELEMENTSBASEVERTEXPROC mgfe_glMultiDrawElementsBaseVertex;
#define glMultiDrawElementsBaseVertex mgfe_glMultiDrawElementsBaseVertex
typedef void (GLAPIENTRY *PFNGLPROVOKINGVERTEXPROC)(GLenum mode);
extern PFNGLPROVOKINGVERTEXPROC mgfe_glProvokingVertex;
#define glProvokingVertex mgfe_glProvokingVertex
typedef GLsync (GLAPIENTRY *PFNGLFENCESYNCPROC)(GLenum condition, GLbitfield flags);
extern PFNGLFENCESYNCPROC mgfe_glFenceSync;
#define glFenceSync mgfe_glFenceSync
typedef GLboolean (GLAPIENTRY *PFNGLISSYNCPROC)(GLsync sync);
extern PFNGLISSYNCPROC mgfe_glIsSync;
#define glIsSync mgfe_glIsSync
typedef void (GLAPIENTRY *PFNGLDELETESYNCPROC)(GLsync sync);
extern PFNGLDELETESYNCPROC mgfe_glDeleteSync;
#define glDeleteSync mgfe_glDeleteSync
typedef GLenum (GLAPIENTRY *PFNGLCLIENTWAITSYNCPROC)(GLsync sync, GLbitfield flags, GLuint64 timeout);
extern PFNGLCLIENTWAITSYNCPROC mgfe_glClientWaitSync;
#define glClientWaitSync mgfe_glClientWaitSync
typedef void (GLAPIENTRY *PFNGLWAITSYNCPROC)(GLsync sync, GLbitfield flags, GLuint64 timeout);
extern PFNGLWAITSYNCPROC mgfe_glWaitSync;
#define glWaitSync mgfe_glWaitSync
typedef void (GLAPIENTRY *PFNGLGETINTEGER64VPROC)(GLenum pname, GLint64 *data);
extern PFNGLGETINTEGER64VPROC mgfe_glGetInteger64v;
#define glGetInteger64v mgfe_glGetInteger64v
typedef void (GLAPIENTRY *PFNGLGETSYNCIVPROC)(GLsync sync, GLenum pname, GLsizei count, GLsizei *length, GLint *values);
extern PFNGLGETSYNCIVPROC mgfe_glGetSynciv;
#define glGetSynciv mgfe_glGetSynciv
typedef void (GLAPIENTRY *PFNGLGETINTEGER64I_VPROC)(GLenum target, GLuint index, GLint64 *data);
extern PFNGLGETINTEGER64I_VPROC mgfe_glGetInteger64i_v;
#define glGetInteger64i_v mgfe_glGetInteger64i_v
typedef void (GLAPIENTRY *PFNGLGETBUFFERPARAMETERI64VPROC)(GLenum target, GLenum pname, GLint64 *params);
extern PFNGLGETBUFFERPARAMETERI64VPROC mgfe_glGetBufferParameteri64v;
#define glGetBufferParameteri64v mgfe_glGetBufferParameteri64v
typedef void (GLAPIENTRY *PFNGLFRAMEBUFFERTEXTUREPROC)(GLenum target, GLenum attachment, GLuint texture, GLint level);
extern PFNGLFRAMEBUFFERTEXTUREPROC mgfe_glFramebufferTexture;
#define glFramebufferTexture mgfe_glFramebufferTexture
typedef void (GLAPIENTRY *PFNGLTEXIMAGE2DMULTISAMPLEPROC)(GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height, GLboolean fixedsamplelocations);
extern PFNGLTEXIMAGE2DMULTISAMPLEPROC mgfe_glTexImage2DMultisample;
#define glTexImage2DMultisample mgfe_glTexImage2DMultisample
typedef void (GLAPIENTRY *PFNGLTEXIMAGE3DMULTISAMPLEPROC)(GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height, GLsizei depth, GLboolean fixedsamplelocations);
extern PFNGLTEXIMAGE3DMULTISAMPLEPROC mgfe_glTexImage3DMultisample;
#define glTexImage3DMultisample mgfe_glTexImage3DMultisample
typedef void (GLAPIENTRY *PFNGLGETMULTISAMPLEFVPROC)(GLenum pname, GLuint index, GLfloat *val);
extern PFNGLGETMULTISAMPLEFVPROC mgfe_glGetMultisamplefv;
#define glGetMultisamplefv mgfe_glGetMultisamplefv
typedef void (GLAPIENTRY *PFNGLSAMPLEMASKIPROC)(GLuint maskNumber, GLbitfield mask);
extern PFNGLSAMPLEMASKIPROC mgfe_glSampleMaski;
#define glSampleMaski mgfe_glSampleMaski

/* ---- GL 3.3 ---- */
typedef void (GLAPIENTRY *PFNGLBINDFRAGDATALOCATIONINDEXEDPROC)(GLuint program, GLuint colorNumber, GLuint index, const GLchar *name);
extern PFNGLBINDFRAGDATALOCATIONINDEXEDPROC mgfe_glBindFragDataLocationIndexed;
#define glBindFragDataLocationIndexed mgfe_glBindFragDataLocationIndexed
typedef GLint (GLAPIENTRY *PFNGLGETFRAGDATAINDEXPROC)(GLuint program, const GLchar *name);
extern PFNGLGETFRAGDATAINDEXPROC mgfe_glGetFragDataIndex;
#define glGetFragDataIndex mgfe_glGetFragDataIndex
typedef void (GLAPIENTRY *PFNGLGENSAMPLERSPROC)(GLsizei count, GLuint *samplers);
extern PFNGLGENSAMPLERSPROC mgfe_glGenSamplers;
#define glGenSamplers mgfe_glGenSamplers
typedef void (GLAPIENTRY *PFNGLDELETESAMPLERSPROC)(GLsizei count, const GLuint *samplers);
extern PFNGLDELETESAMPLERSPROC mgfe_glDeleteSamplers;
#define glDeleteSamplers mgfe_glDeleteSamplers
typedef GLboolean (GLAPIENTRY *PFNGLISSAMPLERPROC)(GLuint sampler);
extern PFNGLISSAMPLERPROC mgfe_glIsSampler;
#define glIsSampler mgfe_glIsSampler
typedef void (GLAPIENTRY *PFNGLBINDSAMPLERPROC)(GLuint unit, GLuint sampler);
extern PFNGLBINDSAMPLERPROC mgfe_glBindSampler;
#define glBindSampler mgfe_glBindSampler
typedef void (GLAPIENTRY *PFNGLSAMPLERPARAMETERIPROC)(GLuint sampler, GLenum pname, GLint param);
extern PFNGLSAMPLERPARAMETERIPROC mgfe_glSamplerParameteri;
#define glSamplerParameteri mgfe_glSamplerParameteri
typedef void (GLAPIENTRY *PFNGLSAMPLERPARAMETERIVPROC)(GLuint sampler, GLenum pname, const GLint *param);
extern PFNGLSAMPLERPARAMETERIVPROC mgfe_glSamplerParameteriv;
#define glSamplerParameteriv mgfe_glSamplerParameteriv
typedef void (GLAPIENTRY *PFNGLSAMPLERPARAMETERFPROC)(GLuint sampler, GLenum pname, GLfloat param);
extern PFNGLSAMPLERPARAMETERFPROC mgfe_glSamplerParameterf;
#define glSamplerParameterf mgfe_glSamplerParameterf
typedef void (GLAPIENTRY *PFNGLSAMPLERPARAMETERFVPROC)(GLuint sampler, GLenum pname, const GLfloat *param);
extern PFNGLSAMPLERPARAMETERFVPROC mgfe_glSamplerParameterfv;
#define glSamplerParameterfv mgfe_glSamplerParameterfv
typedef void (GLAPIENTRY *PFNGLSAMPLERPARAMETERIIVPROC)(GLuint sampler, GLenum pname, const GLint *param);
extern PFNGLSAMPLERPARAMETERIIVPROC mgfe_glSamplerParameterIiv;
#define glSamplerParameterIiv mgfe_glSamplerParameterIiv
typedef void (GLAPIENTRY *PFNGLSAMPLERPARAMETERIUIVPROC)(GLuint sampler, GLenum pname, const GLuint *param);
extern PFNGLSAMPLERPARAMETERIUIVPROC mgfe_glSamplerParameterIuiv;
#define glSamplerParameterIuiv mgfe_glSamplerParameterIuiv
typedef void (GLAPIENTRY *PFNGLGETSAMPLERPARAMETERIVPROC)(GLuint sampler, GLenum pname, GLint *params);
extern PFNGLGETSAMPLERPARAMETERIVPROC mgfe_glGetSamplerParameteriv;
#define glGetSamplerParameteriv mgfe_glGetSamplerParameteriv
typedef void (GLAPIENTRY *PFNGLGETSAMPLERPARAMETERIIVPROC)(GLuint sampler, GLenum pname, GLint *params);
extern PFNGLGETSAMPLERPARAMETERIIVPROC mgfe_glGetSamplerParameterIiv;
#define glGetSamplerParameterIiv mgfe_glGetSamplerParameterIiv
typedef void (GLAPIENTRY *PFNGLGETSAMPLERPARAMETERFVPROC)(GLuint sampler, GLenum pname, GLfloat *params);
extern PFNGLGETSAMPLERPARAMETERFVPROC mgfe_glGetSamplerParameterfv;
#define glGetSamplerParameterfv mgfe_glGetSamplerParameterfv
typedef void (GLAPIENTRY *PFNGLGETSAMPLERPARAMETERIUIVPROC)(GLuint sampler, GLenum pname, GLuint *params);
extern PFNGLGETSAMPLERPARAMETERIUIVPROC mgfe_glGetSamplerParameterIuiv;
#define glGetSamplerParameterIuiv mgfe_glGetSamplerParameterIuiv
typedef void (GLAPIENTRY *PFNGLQUERYCOUNTERPROC)(GLuint id, GLenum target);
extern PFNGLQUERYCOUNTERPROC mgfe_glQueryCounter;
#define glQueryCounter mgfe_glQueryCounter
typedef void (GLAPIENTRY *PFNGLGETQUERYOBJECTI64VPROC)(GLuint id, GLenum pname, GLint64 *params);
extern PFNGLGETQUERYOBJECTI64VPROC mgfe_glGetQueryObjecti64v;
#define glGetQueryObjecti64v mgfe_glGetQueryObjecti64v
typedef void (GLAPIENTRY *PFNGLGETQUERYOBJECTUI64VPROC)(GLuint id, GLenum pname, GLuint64 *params);
extern PFNGLGETQUERYOBJECTUI64VPROC mgfe_glGetQueryObjectui64v;
#define glGetQueryObjectui64v mgfe_glGetQueryObjectui64v
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBDIVISORPROC)(GLuint index, GLuint divisor);
extern PFNGLVERTEXATTRIBDIVISORPROC mgfe_glVertexAttribDivisor;
#define glVertexAttribDivisor mgfe_glVertexAttribDivisor

/* ---- GL 4.0 ---- */
typedef void (GLAPIENTRY *PFNGLMINSAMPLESHADINGPROC)(GLfloat value);
extern PFNGLMINSAMPLESHADINGPROC mgfe_glMinSampleShading;
#define glMinSampleShading mgfe_glMinSampleShading
typedef void (GLAPIENTRY *PFNGLBLENDEQUATIONIPROC)(GLuint buf, GLenum mode);
extern PFNGLBLENDEQUATIONIPROC mgfe_glBlendEquationi;
#define glBlendEquationi mgfe_glBlendEquationi
typedef void (GLAPIENTRY *PFNGLBLENDEQUATIONSEPARATEIPROC)(GLuint buf, GLenum modeRGB, GLenum modeAlpha);
extern PFNGLBLENDEQUATIONSEPARATEIPROC mgfe_glBlendEquationSeparatei;
#define glBlendEquationSeparatei mgfe_glBlendEquationSeparatei
typedef void (GLAPIENTRY *PFNGLBLENDFUNCIPROC)(GLuint buf, GLenum src, GLenum dst);
extern PFNGLBLENDFUNCIPROC mgfe_glBlendFunci;
#define glBlendFunci mgfe_glBlendFunci
typedef void (GLAPIENTRY *PFNGLBLENDFUNCSEPARATEIPROC)(GLuint buf, GLenum srcRGB, GLenum dstRGB, GLenum srcAlpha, GLenum dstAlpha);
extern PFNGLBLENDFUNCSEPARATEIPROC mgfe_glBlendFuncSeparatei;
#define glBlendFuncSeparatei mgfe_glBlendFuncSeparatei
typedef void (GLAPIENTRY *PFNGLDRAWARRAYSINDIRECTPROC)(GLenum mode, const void *indirect);
extern PFNGLDRAWARRAYSINDIRECTPROC mgfe_glDrawArraysIndirect;
#define glDrawArraysIndirect mgfe_glDrawArraysIndirect
typedef void (GLAPIENTRY *PFNGLDRAWELEMENTSINDIRECTPROC)(GLenum mode, GLenum type, const void *indirect);
extern PFNGLDRAWELEMENTSINDIRECTPROC mgfe_glDrawElementsIndirect;
#define glDrawElementsIndirect mgfe_glDrawElementsIndirect
typedef void (GLAPIENTRY *PFNGLUNIFORM1DPROC)(GLint location, GLdouble x);
extern PFNGLUNIFORM1DPROC mgfe_glUniform1d;
#define glUniform1d mgfe_glUniform1d
typedef void (GLAPIENTRY *PFNGLUNIFORM2DPROC)(GLint location, GLdouble x, GLdouble y);
extern PFNGLUNIFORM2DPROC mgfe_glUniform2d;
#define glUniform2d mgfe_glUniform2d
typedef void (GLAPIENTRY *PFNGLUNIFORM3DPROC)(GLint location, GLdouble x, GLdouble y, GLdouble z);
extern PFNGLUNIFORM3DPROC mgfe_glUniform3d;
#define glUniform3d mgfe_glUniform3d
typedef void (GLAPIENTRY *PFNGLUNIFORM4DPROC)(GLint location, GLdouble x, GLdouble y, GLdouble z, GLdouble w);
extern PFNGLUNIFORM4DPROC mgfe_glUniform4d;
#define glUniform4d mgfe_glUniform4d
typedef void (GLAPIENTRY *PFNGLUNIFORM1DVPROC)(GLint location, GLsizei count, const GLdouble *value);
extern PFNGLUNIFORM1DVPROC mgfe_glUniform1dv;
#define glUniform1dv mgfe_glUniform1dv
typedef void (GLAPIENTRY *PFNGLUNIFORM2DVPROC)(GLint location, GLsizei count, const GLdouble *value);
extern PFNGLUNIFORM2DVPROC mgfe_glUniform2dv;
#define glUniform2dv mgfe_glUniform2dv
typedef void (GLAPIENTRY *PFNGLUNIFORM3DVPROC)(GLint location, GLsizei count, const GLdouble *value);
extern PFNGLUNIFORM3DVPROC mgfe_glUniform3dv;
#define glUniform3dv mgfe_glUniform3dv
typedef void (GLAPIENTRY *PFNGLUNIFORM4DVPROC)(GLint location, GLsizei count, const GLdouble *value);
extern PFNGLUNIFORM4DVPROC mgfe_glUniform4dv;
#define glUniform4dv mgfe_glUniform4dv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX2DVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLdouble *value);
extern PFNGLUNIFORMMATRIX2DVPROC mgfe_glUniformMatrix2dv;
#define glUniformMatrix2dv mgfe_glUniformMatrix2dv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX3DVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLdouble *value);
extern PFNGLUNIFORMMATRIX3DVPROC mgfe_glUniformMatrix3dv;
#define glUniformMatrix3dv mgfe_glUniformMatrix3dv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX4DVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLdouble *value);
extern PFNGLUNIFORMMATRIX4DVPROC mgfe_glUniformMatrix4dv;
#define glUniformMatrix4dv mgfe_glUniformMatrix4dv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX2X3DVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLdouble *value);
extern PFNGLUNIFORMMATRIX2X3DVPROC mgfe_glUniformMatrix2x3dv;
#define glUniformMatrix2x3dv mgfe_glUniformMatrix2x3dv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX2X4DVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLdouble *value);
extern PFNGLUNIFORMMATRIX2X4DVPROC mgfe_glUniformMatrix2x4dv;
#define glUniformMatrix2x4dv mgfe_glUniformMatrix2x4dv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX3X2DVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLdouble *value);
extern PFNGLUNIFORMMATRIX3X2DVPROC mgfe_glUniformMatrix3x2dv;
#define glUniformMatrix3x2dv mgfe_glUniformMatrix3x2dv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX3X4DVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLdouble *value);
extern PFNGLUNIFORMMATRIX3X4DVPROC mgfe_glUniformMatrix3x4dv;
#define glUniformMatrix3x4dv mgfe_glUniformMatrix3x4dv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX4X2DVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLdouble *value);
extern PFNGLUNIFORMMATRIX4X2DVPROC mgfe_glUniformMatrix4x2dv;
#define glUniformMatrix4x2dv mgfe_glUniformMatrix4x2dv
typedef void (GLAPIENTRY *PFNGLUNIFORMMATRIX4X3DVPROC)(GLint location, GLsizei count, GLboolean transpose, const GLdouble *value);
extern PFNGLUNIFORMMATRIX4X3DVPROC mgfe_glUniformMatrix4x3dv;
#define glUniformMatrix4x3dv mgfe_glUniformMatrix4x3dv
typedef void (GLAPIENTRY *PFNGLGETUNIFORMDVPROC)(GLuint program, GLint location, GLdouble *params);
extern PFNGLGETUNIFORMDVPROC mgfe_glGetUniformdv;
#define glGetUniformdv mgfe_glGetUniformdv
typedef GLint (GLAPIENTRY *PFNGLGETSUBROUTINEUNIFORMLOCATIONPROC)(GLuint program, GLenum shadertype, const GLchar *name);
extern PFNGLGETSUBROUTINEUNIFORMLOCATIONPROC mgfe_glGetSubroutineUniformLocation;
#define glGetSubroutineUniformLocation mgfe_glGetSubroutineUniformLocation
typedef GLuint (GLAPIENTRY *PFNGLGETSUBROUTINEINDEXPROC)(GLuint program, GLenum shadertype, const GLchar *name);
extern PFNGLGETSUBROUTINEINDEXPROC mgfe_glGetSubroutineIndex;
#define glGetSubroutineIndex mgfe_glGetSubroutineIndex
typedef void (GLAPIENTRY *PFNGLGETACTIVESUBROUTINEUNIFORMIVPROC)(GLuint program, GLenum shadertype, GLuint index, GLenum pname, GLint *values);
extern PFNGLGETACTIVESUBROUTINEUNIFORMIVPROC mgfe_glGetActiveSubroutineUniformiv;
#define glGetActiveSubroutineUniformiv mgfe_glGetActiveSubroutineUniformiv
typedef void (GLAPIENTRY *PFNGLGETACTIVESUBROUTINEUNIFORMNAMEPROC)(GLuint program, GLenum shadertype, GLuint index, GLsizei bufSize, GLsizei *length, GLchar *name);
extern PFNGLGETACTIVESUBROUTINEUNIFORMNAMEPROC mgfe_glGetActiveSubroutineUniformName;
#define glGetActiveSubroutineUniformName mgfe_glGetActiveSubroutineUniformName
typedef void (GLAPIENTRY *PFNGLGETACTIVESUBROUTINENAMEPROC)(GLuint program, GLenum shadertype, GLuint index, GLsizei bufSize, GLsizei *length, GLchar *name);
extern PFNGLGETACTIVESUBROUTINENAMEPROC mgfe_glGetActiveSubroutineName;
#define glGetActiveSubroutineName mgfe_glGetActiveSubroutineName
typedef void (GLAPIENTRY *PFNGLUNIFORMSUBROUTINESUIVPROC)(GLenum shadertype, GLsizei count, const GLuint *indices);
extern PFNGLUNIFORMSUBROUTINESUIVPROC mgfe_glUniformSubroutinesuiv;
#define glUniformSubroutinesuiv mgfe_glUniformSubroutinesuiv
typedef void (GLAPIENTRY *PFNGLGETUNIFORMSUBROUTINEUIVPROC)(GLenum shadertype, GLint location, GLuint *params);
extern PFNGLGETUNIFORMSUBROUTINEUIVPROC mgfe_glGetUniformSubroutineuiv;
#define glGetUniformSubroutineuiv mgfe_glGetUniformSubroutineuiv
typedef void (GLAPIENTRY *PFNGLGETPROGRAMSTAGEIVPROC)(GLuint program, GLenum shadertype, GLenum pname, GLint *values);
extern PFNGLGETPROGRAMSTAGEIVPROC mgfe_glGetProgramStageiv;
#define glGetProgramStageiv mgfe_glGetProgramStageiv
typedef void (GLAPIENTRY *PFNGLPATCHPARAMETERIPROC)(GLenum pname, GLint value);
extern PFNGLPATCHPARAMETERIPROC mgfe_glPatchParameteri;
#define glPatchParameteri mgfe_glPatchParameteri
typedef void (GLAPIENTRY *PFNGLPATCHPARAMETERFVPROC)(GLenum pname, const GLfloat *values);
extern PFNGLPATCHPARAMETERFVPROC mgfe_glPatchParameterfv;
#define glPatchParameterfv mgfe_glPatchParameterfv
typedef void (GLAPIENTRY *PFNGLBINDTRANSFORMFEEDBACKPROC)(GLenum target, GLuint id);
extern PFNGLBINDTRANSFORMFEEDBACKPROC mgfe_glBindTransformFeedback;
#define glBindTransformFeedback mgfe_glBindTransformFeedback
typedef void (GLAPIENTRY *PFNGLDELETETRANSFORMFEEDBACKSPROC)(GLsizei n, const GLuint *ids);
extern PFNGLDELETETRANSFORMFEEDBACKSPROC mgfe_glDeleteTransformFeedbacks;
#define glDeleteTransformFeedbacks mgfe_glDeleteTransformFeedbacks
typedef void (GLAPIENTRY *PFNGLGENTRANSFORMFEEDBACKSPROC)(GLsizei n, GLuint *ids);
extern PFNGLGENTRANSFORMFEEDBACKSPROC mgfe_glGenTransformFeedbacks;
#define glGenTransformFeedbacks mgfe_glGenTransformFeedbacks
typedef GLboolean (GLAPIENTRY *PFNGLISTRANSFORMFEEDBACKPROC)(GLuint id);
extern PFNGLISTRANSFORMFEEDBACKPROC mgfe_glIsTransformFeedback;
#define glIsTransformFeedback mgfe_glIsTransformFeedback
typedef void (GLAPIENTRY *PFNGLPAUSETRANSFORMFEEDBACKPROC)(void);
extern PFNGLPAUSETRANSFORMFEEDBACKPROC mgfe_glPauseTransformFeedback;
#define glPauseTransformFeedback mgfe_glPauseTransformFeedback
typedef void (GLAPIENTRY *PFNGLRESUMETRANSFORMFEEDBACKPROC)(void);
extern PFNGLRESUMETRANSFORMFEEDBACKPROC mgfe_glResumeTransformFeedback;
#define glResumeTransformFeedback mgfe_glResumeTransformFeedback
typedef void (GLAPIENTRY *PFNGLDRAWTRANSFORMFEEDBACKPROC)(GLenum mode, GLuint id);
extern PFNGLDRAWTRANSFORMFEEDBACKPROC mgfe_glDrawTransformFeedback;
#define glDrawTransformFeedback mgfe_glDrawTransformFeedback
typedef void (GLAPIENTRY *PFNGLDRAWTRANSFORMFEEDBACKSTREAMPROC)(GLenum mode, GLuint id, GLuint stream);
extern PFNGLDRAWTRANSFORMFEEDBACKSTREAMPROC mgfe_glDrawTransformFeedbackStream;
#define glDrawTransformFeedbackStream mgfe_glDrawTransformFeedbackStream
typedef void (GLAPIENTRY *PFNGLBEGINQUERYINDEXEDPROC)(GLenum target, GLuint index, GLuint id);
extern PFNGLBEGINQUERYINDEXEDPROC mgfe_glBeginQueryIndexed;
#define glBeginQueryIndexed mgfe_glBeginQueryIndexed
typedef void (GLAPIENTRY *PFNGLENDQUERYINDEXEDPROC)(GLenum target, GLuint index);
extern PFNGLENDQUERYINDEXEDPROC mgfe_glEndQueryIndexed;
#define glEndQueryIndexed mgfe_glEndQueryIndexed
typedef void (GLAPIENTRY *PFNGLGETQUERYINDEXEDIVPROC)(GLenum target, GLuint index, GLenum pname, GLint *params);
extern PFNGLGETQUERYINDEXEDIVPROC mgfe_glGetQueryIndexediv;
#define glGetQueryIndexediv mgfe_glGetQueryIndexediv

/* ---- GL 4.1 (glVertexAttribL*: subset) ---- */
typedef void (GLAPIENTRY *PFNGLRELEASESHADERCOMPILERPROC)(void);
extern PFNGLRELEASESHADERCOMPILERPROC mgfe_glReleaseShaderCompiler;
#define glReleaseShaderCompiler mgfe_glReleaseShaderCompiler
typedef void (GLAPIENTRY *PFNGLSHADERBINARYPROC)(GLsizei count, const GLuint *shaders, GLenum binaryFormat, const void *binary, GLsizei length);
extern PFNGLSHADERBINARYPROC mgfe_glShaderBinary;
#define glShaderBinary mgfe_glShaderBinary
typedef void (GLAPIENTRY *PFNGLGETSHADERPRECISIONFORMATPROC)(GLenum shadertype, GLenum precisiontype, GLint *range, GLint *precision);
extern PFNGLGETSHADERPRECISIONFORMATPROC mgfe_glGetShaderPrecisionFormat;
#define glGetShaderPrecisionFormat mgfe_glGetShaderPrecisionFormat
typedef void (GLAPIENTRY *PFNGLDEPTHRANGEFPROC)(GLfloat n, GLfloat f);
extern PFNGLDEPTHRANGEFPROC mgfe_glDepthRangef;
#define glDepthRangef mgfe_glDepthRangef
typedef void (GLAPIENTRY *PFNGLCLEARDEPTHFPROC)(GLfloat d);
extern PFNGLCLEARDEPTHFPROC mgfe_glClearDepthf;
#define glClearDepthf mgfe_glClearDepthf
typedef void (GLAPIENTRY *PFNGLGETPROGRAMBINARYPROC)(GLuint program, GLsizei bufSize, GLsizei *length, GLenum *binaryFormat, void *binary);
extern PFNGLGETPROGRAMBINARYPROC mgfe_glGetProgramBinary;
#define glGetProgramBinary mgfe_glGetProgramBinary
typedef void (GLAPIENTRY *PFNGLPROGRAMBINARYPROC)(GLuint program, GLenum binaryFormat, const void *binary, GLsizei length);
extern PFNGLPROGRAMBINARYPROC mgfe_glProgramBinary;
#define glProgramBinary mgfe_glProgramBinary
typedef void (GLAPIENTRY *PFNGLPROGRAMPARAMETERIPROC)(GLuint program, GLenum pname, GLint value);
extern PFNGLPROGRAMPARAMETERIPROC mgfe_glProgramParameteri;
#define glProgramParameteri mgfe_glProgramParameteri
typedef void (GLAPIENTRY *PFNGLUSEPROGRAMSTAGESPROC)(GLuint pipeline, GLbitfield stages, GLuint program);
extern PFNGLUSEPROGRAMSTAGESPROC mgfe_glUseProgramStages;
#define glUseProgramStages mgfe_glUseProgramStages
typedef void (GLAPIENTRY *PFNGLACTIVESHADERPROGRAMPROC)(GLuint pipeline, GLuint program);
extern PFNGLACTIVESHADERPROGRAMPROC mgfe_glActiveShaderProgram;
#define glActiveShaderProgram mgfe_glActiveShaderProgram
typedef GLuint (GLAPIENTRY *PFNGLCREATESHADERPROGRAMVPROC)(GLenum type, GLsizei count, const GLchar *const *strings);
extern PFNGLCREATESHADERPROGRAMVPROC mgfe_glCreateShaderProgramv;
#define glCreateShaderProgramv mgfe_glCreateShaderProgramv
typedef void (GLAPIENTRY *PFNGLBINDPROGRAMPIPELINEPROC)(GLuint pipeline);
extern PFNGLBINDPROGRAMPIPELINEPROC mgfe_glBindProgramPipeline;
#define glBindProgramPipeline mgfe_glBindProgramPipeline
typedef void (GLAPIENTRY *PFNGLDELETEPROGRAMPIPELINESPROC)(GLsizei n, const GLuint *pipelines);
extern PFNGLDELETEPROGRAMPIPELINESPROC mgfe_glDeleteProgramPipelines;
#define glDeleteProgramPipelines mgfe_glDeleteProgramPipelines
typedef void (GLAPIENTRY *PFNGLGENPROGRAMPIPELINESPROC)(GLsizei n, GLuint *pipelines);
extern PFNGLGENPROGRAMPIPELINESPROC mgfe_glGenProgramPipelines;
#define glGenProgramPipelines mgfe_glGenProgramPipelines
typedef GLboolean (GLAPIENTRY *PFNGLISPROGRAMPIPELINEPROC)(GLuint pipeline);
extern PFNGLISPROGRAMPIPELINEPROC mgfe_glIsProgramPipeline;
#define glIsProgramPipeline mgfe_glIsProgramPipeline
typedef void (GLAPIENTRY *PFNGLGETPROGRAMPIPELINEIVPROC)(GLuint pipeline, GLenum pname, GLint *params);
extern PFNGLGETPROGRAMPIPELINEIVPROC mgfe_glGetProgramPipelineiv;
#define glGetProgramPipelineiv mgfe_glGetProgramPipelineiv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM1IPROC)(GLuint program, GLint location, GLint v0);
extern PFNGLPROGRAMUNIFORM1IPROC mgfe_glProgramUniform1i;
#define glProgramUniform1i mgfe_glProgramUniform1i
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM2IPROC)(GLuint program, GLint location, GLint v0, GLint v1);
extern PFNGLPROGRAMUNIFORM2IPROC mgfe_glProgramUniform2i;
#define glProgramUniform2i mgfe_glProgramUniform2i
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM3IPROC)(GLuint program, GLint location, GLint v0, GLint v1, GLint v2);
extern PFNGLPROGRAMUNIFORM3IPROC mgfe_glProgramUniform3i;
#define glProgramUniform3i mgfe_glProgramUniform3i
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM4IPROC)(GLuint program, GLint location, GLint v0, GLint v1, GLint v2, GLint v3);
extern PFNGLPROGRAMUNIFORM4IPROC mgfe_glProgramUniform4i;
#define glProgramUniform4i mgfe_glProgramUniform4i
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM1UIPROC)(GLuint program, GLint location, GLuint v0);
extern PFNGLPROGRAMUNIFORM1UIPROC mgfe_glProgramUniform1ui;
#define glProgramUniform1ui mgfe_glProgramUniform1ui
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM2UIPROC)(GLuint program, GLint location, GLuint v0, GLuint v1);
extern PFNGLPROGRAMUNIFORM2UIPROC mgfe_glProgramUniform2ui;
#define glProgramUniform2ui mgfe_glProgramUniform2ui
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM3UIPROC)(GLuint program, GLint location, GLuint v0, GLuint v1, GLuint v2);
extern PFNGLPROGRAMUNIFORM3UIPROC mgfe_glProgramUniform3ui;
#define glProgramUniform3ui mgfe_glProgramUniform3ui
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM4UIPROC)(GLuint program, GLint location, GLuint v0, GLuint v1, GLuint v2, GLuint v3);
extern PFNGLPROGRAMUNIFORM4UIPROC mgfe_glProgramUniform4ui;
#define glProgramUniform4ui mgfe_glProgramUniform4ui
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM1FPROC)(GLuint program, GLint location, GLfloat v0);
extern PFNGLPROGRAMUNIFORM1FPROC mgfe_glProgramUniform1f;
#define glProgramUniform1f mgfe_glProgramUniform1f
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM2FPROC)(GLuint program, GLint location, GLfloat v0, GLfloat v1);
extern PFNGLPROGRAMUNIFORM2FPROC mgfe_glProgramUniform2f;
#define glProgramUniform2f mgfe_glProgramUniform2f
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM3FPROC)(GLuint program, GLint location, GLfloat v0, GLfloat v1, GLfloat v2);
extern PFNGLPROGRAMUNIFORM3FPROC mgfe_glProgramUniform3f;
#define glProgramUniform3f mgfe_glProgramUniform3f
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM4FPROC)(GLuint program, GLint location, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3);
extern PFNGLPROGRAMUNIFORM4FPROC mgfe_glProgramUniform4f;
#define glProgramUniform4f mgfe_glProgramUniform4f
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM1DPROC)(GLuint program, GLint location, GLdouble v0);
extern PFNGLPROGRAMUNIFORM1DPROC mgfe_glProgramUniform1d;
#define glProgramUniform1d mgfe_glProgramUniform1d
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM2DPROC)(GLuint program, GLint location, GLdouble v0, GLdouble v1);
extern PFNGLPROGRAMUNIFORM2DPROC mgfe_glProgramUniform2d;
#define glProgramUniform2d mgfe_glProgramUniform2d
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM3DPROC)(GLuint program, GLint location, GLdouble v0, GLdouble v1, GLdouble v2);
extern PFNGLPROGRAMUNIFORM3DPROC mgfe_glProgramUniform3d;
#define glProgramUniform3d mgfe_glProgramUniform3d
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM4DPROC)(GLuint program, GLint location, GLdouble v0, GLdouble v1, GLdouble v2, GLdouble v3);
extern PFNGLPROGRAMUNIFORM4DPROC mgfe_glProgramUniform4d;
#define glProgramUniform4d mgfe_glProgramUniform4d
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM1IVPROC)(GLuint program, GLint location, GLsizei count, const GLint *value);
extern PFNGLPROGRAMUNIFORM1IVPROC mgfe_glProgramUniform1iv;
#define glProgramUniform1iv mgfe_glProgramUniform1iv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM2IVPROC)(GLuint program, GLint location, GLsizei count, const GLint *value);
extern PFNGLPROGRAMUNIFORM2IVPROC mgfe_glProgramUniform2iv;
#define glProgramUniform2iv mgfe_glProgramUniform2iv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM3IVPROC)(GLuint program, GLint location, GLsizei count, const GLint *value);
extern PFNGLPROGRAMUNIFORM3IVPROC mgfe_glProgramUniform3iv;
#define glProgramUniform3iv mgfe_glProgramUniform3iv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM4IVPROC)(GLuint program, GLint location, GLsizei count, const GLint *value);
extern PFNGLPROGRAMUNIFORM4IVPROC mgfe_glProgramUniform4iv;
#define glProgramUniform4iv mgfe_glProgramUniform4iv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM1UIVPROC)(GLuint program, GLint location, GLsizei count, const GLuint *value);
extern PFNGLPROGRAMUNIFORM1UIVPROC mgfe_glProgramUniform1uiv;
#define glProgramUniform1uiv mgfe_glProgramUniform1uiv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM2UIVPROC)(GLuint program, GLint location, GLsizei count, const GLuint *value);
extern PFNGLPROGRAMUNIFORM2UIVPROC mgfe_glProgramUniform2uiv;
#define glProgramUniform2uiv mgfe_glProgramUniform2uiv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM3UIVPROC)(GLuint program, GLint location, GLsizei count, const GLuint *value);
extern PFNGLPROGRAMUNIFORM3UIVPROC mgfe_glProgramUniform3uiv;
#define glProgramUniform3uiv mgfe_glProgramUniform3uiv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM4UIVPROC)(GLuint program, GLint location, GLsizei count, const GLuint *value);
extern PFNGLPROGRAMUNIFORM4UIVPROC mgfe_glProgramUniform4uiv;
#define glProgramUniform4uiv mgfe_glProgramUniform4uiv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM1FVPROC)(GLuint program, GLint location, GLsizei count, const GLfloat *value);
extern PFNGLPROGRAMUNIFORM1FVPROC mgfe_glProgramUniform1fv;
#define glProgramUniform1fv mgfe_glProgramUniform1fv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM2FVPROC)(GLuint program, GLint location, GLsizei count, const GLfloat *value);
extern PFNGLPROGRAMUNIFORM2FVPROC mgfe_glProgramUniform2fv;
#define glProgramUniform2fv mgfe_glProgramUniform2fv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM3FVPROC)(GLuint program, GLint location, GLsizei count, const GLfloat *value);
extern PFNGLPROGRAMUNIFORM3FVPROC mgfe_glProgramUniform3fv;
#define glProgramUniform3fv mgfe_glProgramUniform3fv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM4FVPROC)(GLuint program, GLint location, GLsizei count, const GLfloat *value);
extern PFNGLPROGRAMUNIFORM4FVPROC mgfe_glProgramUniform4fv;
#define glProgramUniform4fv mgfe_glProgramUniform4fv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM1DVPROC)(GLuint program, GLint location, GLsizei count, const GLdouble *value);
extern PFNGLPROGRAMUNIFORM1DVPROC mgfe_glProgramUniform1dv;
#define glProgramUniform1dv mgfe_glProgramUniform1dv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM2DVPROC)(GLuint program, GLint location, GLsizei count, const GLdouble *value);
extern PFNGLPROGRAMUNIFORM2DVPROC mgfe_glProgramUniform2dv;
#define glProgramUniform2dv mgfe_glProgramUniform2dv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM3DVPROC)(GLuint program, GLint location, GLsizei count, const GLdouble *value);
extern PFNGLPROGRAMUNIFORM3DVPROC mgfe_glProgramUniform3dv;
#define glProgramUniform3dv mgfe_glProgramUniform3dv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORM4DVPROC)(GLuint program, GLint location, GLsizei count, const GLdouble *value);
extern PFNGLPROGRAMUNIFORM4DVPROC mgfe_glProgramUniform4dv;
#define glProgramUniform4dv mgfe_glProgramUniform4dv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORMMATRIX2FVPROC)(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLPROGRAMUNIFORMMATRIX2FVPROC mgfe_glProgramUniformMatrix2fv;
#define glProgramUniformMatrix2fv mgfe_glProgramUniformMatrix2fv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORMMATRIX3FVPROC)(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLPROGRAMUNIFORMMATRIX3FVPROC mgfe_glProgramUniformMatrix3fv;
#define glProgramUniformMatrix3fv mgfe_glProgramUniformMatrix3fv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORMMATRIX4FVPROC)(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLPROGRAMUNIFORMMATRIX4FVPROC mgfe_glProgramUniformMatrix4fv;
#define glProgramUniformMatrix4fv mgfe_glProgramUniformMatrix4fv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORMMATRIX2X3FVPROC)(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLPROGRAMUNIFORMMATRIX2X3FVPROC mgfe_glProgramUniformMatrix2x3fv;
#define glProgramUniformMatrix2x3fv mgfe_glProgramUniformMatrix2x3fv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORMMATRIX3X2FVPROC)(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLPROGRAMUNIFORMMATRIX3X2FVPROC mgfe_glProgramUniformMatrix3x2fv;
#define glProgramUniformMatrix3x2fv mgfe_glProgramUniformMatrix3x2fv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORMMATRIX2X4FVPROC)(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLPROGRAMUNIFORMMATRIX2X4FVPROC mgfe_glProgramUniformMatrix2x4fv;
#define glProgramUniformMatrix2x4fv mgfe_glProgramUniformMatrix2x4fv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORMMATRIX4X2FVPROC)(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLPROGRAMUNIFORMMATRIX4X2FVPROC mgfe_glProgramUniformMatrix4x2fv;
#define glProgramUniformMatrix4x2fv mgfe_glProgramUniformMatrix4x2fv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORMMATRIX3X4FVPROC)(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLPROGRAMUNIFORMMATRIX3X4FVPROC mgfe_glProgramUniformMatrix3x4fv;
#define glProgramUniformMatrix3x4fv mgfe_glProgramUniformMatrix3x4fv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORMMATRIX4X3FVPROC)(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value);
extern PFNGLPROGRAMUNIFORMMATRIX4X3FVPROC mgfe_glProgramUniformMatrix4x3fv;
#define glProgramUniformMatrix4x3fv mgfe_glProgramUniformMatrix4x3fv
typedef void (GLAPIENTRY *PFNGLPROGRAMUNIFORMMATRIX4DVPROC)(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLdouble *value);
extern PFNGLPROGRAMUNIFORMMATRIX4DVPROC mgfe_glProgramUniformMatrix4dv;
#define glProgramUniformMatrix4dv mgfe_glProgramUniformMatrix4dv
typedef void (GLAPIENTRY *PFNGLVALIDATEPROGRAMPIPELINEPROC)(GLuint pipeline);
extern PFNGLVALIDATEPROGRAMPIPELINEPROC mgfe_glValidateProgramPipeline;
#define glValidateProgramPipeline mgfe_glValidateProgramPipeline
typedef void (GLAPIENTRY *PFNGLGETPROGRAMPIPELINEINFOLOGPROC)(GLuint pipeline, GLsizei bufSize, GLsizei *length, GLchar *infoLog);
extern PFNGLGETPROGRAMPIPELINEINFOLOGPROC mgfe_glGetProgramPipelineInfoLog;
#define glGetProgramPipelineInfoLog mgfe_glGetProgramPipelineInfoLog
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBL1DPROC)(GLuint index, GLdouble x);
extern PFNGLVERTEXATTRIBL1DPROC mgfe_glVertexAttribL1d;
#define glVertexAttribL1d mgfe_glVertexAttribL1d
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBL4DPROC)(GLuint index, GLdouble x, GLdouble y, GLdouble z, GLdouble w);
extern PFNGLVERTEXATTRIBL4DPROC mgfe_glVertexAttribL4d;
#define glVertexAttribL4d mgfe_glVertexAttribL4d
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBLPOINTERPROC)(GLuint index, GLint size, GLenum type, GLsizei stride, const void *pointer);
extern PFNGLVERTEXATTRIBLPOINTERPROC mgfe_glVertexAttribLPointer;
#define glVertexAttribLPointer mgfe_glVertexAttribLPointer
typedef void (GLAPIENTRY *PFNGLGETVERTEXATTRIBLDVPROC)(GLuint index, GLenum pname, GLdouble *params);
extern PFNGLGETVERTEXATTRIBLDVPROC mgfe_glGetVertexAttribLdv;
#define glGetVertexAttribLdv mgfe_glGetVertexAttribLdv
typedef void (GLAPIENTRY *PFNGLVIEWPORTARRAYVPROC)(GLuint first, GLsizei count, const GLfloat *v);
extern PFNGLVIEWPORTARRAYVPROC mgfe_glViewportArrayv;
#define glViewportArrayv mgfe_glViewportArrayv
typedef void (GLAPIENTRY *PFNGLVIEWPORTINDEXEDFPROC)(GLuint index, GLfloat x, GLfloat y, GLfloat w, GLfloat h);
extern PFNGLVIEWPORTINDEXEDFPROC mgfe_glViewportIndexedf;
#define glViewportIndexedf mgfe_glViewportIndexedf
typedef void (GLAPIENTRY *PFNGLVIEWPORTINDEXEDFVPROC)(GLuint index, const GLfloat *v);
extern PFNGLVIEWPORTINDEXEDFVPROC mgfe_glViewportIndexedfv;
#define glViewportIndexedfv mgfe_glViewportIndexedfv
typedef void (GLAPIENTRY *PFNGLSCISSORARRAYVPROC)(GLuint first, GLsizei count, const GLint *v);
extern PFNGLSCISSORARRAYVPROC mgfe_glScissorArrayv;
#define glScissorArrayv mgfe_glScissorArrayv
typedef void (GLAPIENTRY *PFNGLSCISSORINDEXEDPROC)(GLuint index, GLint left, GLint bottom, GLsizei width, GLsizei height);
extern PFNGLSCISSORINDEXEDPROC mgfe_glScissorIndexed;
#define glScissorIndexed mgfe_glScissorIndexed
typedef void (GLAPIENTRY *PFNGLSCISSORINDEXEDVPROC)(GLuint index, const GLint *v);
extern PFNGLSCISSORINDEXEDVPROC mgfe_glScissorIndexedv;
#define glScissorIndexedv mgfe_glScissorIndexedv
typedef void (GLAPIENTRY *PFNGLDEPTHRANGEARRAYVPROC)(GLuint first, GLsizei count, const GLdouble *v);
extern PFNGLDEPTHRANGEARRAYVPROC mgfe_glDepthRangeArrayv;
#define glDepthRangeArrayv mgfe_glDepthRangeArrayv
typedef void (GLAPIENTRY *PFNGLDEPTHRANGEINDEXEDPROC)(GLuint index, GLdouble n, GLdouble f);
extern PFNGLDEPTHRANGEINDEXEDPROC mgfe_glDepthRangeIndexed;
#define glDepthRangeIndexed mgfe_glDepthRangeIndexed
typedef void (GLAPIENTRY *PFNGLGETFLOATI_VPROC)(GLenum target, GLuint index, GLfloat *data);
extern PFNGLGETFLOATI_VPROC mgfe_glGetFloati_v;
#define glGetFloati_v mgfe_glGetFloati_v
typedef void (GLAPIENTRY *PFNGLGETDOUBLEI_VPROC)(GLenum target, GLuint index, GLdouble *data);
extern PFNGLGETDOUBLEI_VPROC mgfe_glGetDoublei_v;
#define glGetDoublei_v mgfe_glGetDoublei_v

/* ---- GL 4.2 ---- */
typedef void (GLAPIENTRY *PFNGLDRAWARRAYSINSTANCEDBASEINSTANCEPROC)(GLenum mode, GLint first, GLsizei count, GLsizei instancecount, GLuint baseinstance);
extern PFNGLDRAWARRAYSINSTANCEDBASEINSTANCEPROC mgfe_glDrawArraysInstancedBaseInstance;
#define glDrawArraysInstancedBaseInstance mgfe_glDrawArraysInstancedBaseInstance
typedef void (GLAPIENTRY *PFNGLDRAWELEMENTSINSTANCEDBASEINSTANCEPROC)(GLenum mode, GLsizei count, GLenum type, const void *indices, GLsizei instancecount, GLuint baseinstance);
extern PFNGLDRAWELEMENTSINSTANCEDBASEINSTANCEPROC mgfe_glDrawElementsInstancedBaseInstance;
#define glDrawElementsInstancedBaseInstance mgfe_glDrawElementsInstancedBaseInstance
typedef void (GLAPIENTRY *PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXBASEINSTANCEPROC)(GLenum mode, GLsizei count, GLenum type, const void *indices, GLsizei instancecount, GLint basevertex, GLuint baseinstance);
extern PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXBASEINSTANCEPROC mgfe_glDrawElementsInstancedBaseVertexBaseInstance;
#define glDrawElementsInstancedBaseVertexBaseInstance mgfe_glDrawElementsInstancedBaseVertexBaseInstance
typedef void (GLAPIENTRY *PFNGLGETINTERNALFORMATIVPROC)(GLenum target, GLenum internalformat, GLenum pname, GLsizei count, GLint *params);
extern PFNGLGETINTERNALFORMATIVPROC mgfe_glGetInternalformativ;
#define glGetInternalformativ mgfe_glGetInternalformativ
typedef void (GLAPIENTRY *PFNGLGETACTIVEATOMICCOUNTERBUFFERIVPROC)(GLuint program, GLuint bufferIndex, GLenum pname, GLint *params);
extern PFNGLGETACTIVEATOMICCOUNTERBUFFERIVPROC mgfe_glGetActiveAtomicCounterBufferiv;
#define glGetActiveAtomicCounterBufferiv mgfe_glGetActiveAtomicCounterBufferiv
typedef void (GLAPIENTRY *PFNGLBINDIMAGETEXTUREPROC)(GLuint unit, GLuint texture, GLint level, GLboolean layered, GLint layer, GLenum access, GLenum format);
extern PFNGLBINDIMAGETEXTUREPROC mgfe_glBindImageTexture;
#define glBindImageTexture mgfe_glBindImageTexture
typedef void (GLAPIENTRY *PFNGLMEMORYBARRIERPROC)(GLbitfield barriers);
extern PFNGLMEMORYBARRIERPROC mgfe_glMemoryBarrier;
#define glMemoryBarrier mgfe_glMemoryBarrier
typedef void (GLAPIENTRY *PFNGLTEXSTORAGE1DPROC)(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width);
extern PFNGLTEXSTORAGE1DPROC mgfe_glTexStorage1D;
#define glTexStorage1D mgfe_glTexStorage1D
typedef void (GLAPIENTRY *PFNGLTEXSTORAGE2DPROC)(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height);
extern PFNGLTEXSTORAGE2DPROC mgfe_glTexStorage2D;
#define glTexStorage2D mgfe_glTexStorage2D
typedef void (GLAPIENTRY *PFNGLTEXSTORAGE3DPROC)(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height, GLsizei depth);
extern PFNGLTEXSTORAGE3DPROC mgfe_glTexStorage3D;
#define glTexStorage3D mgfe_glTexStorage3D
typedef void (GLAPIENTRY *PFNGLDRAWTRANSFORMFEEDBACKINSTANCEDPROC)(GLenum mode, GLuint id, GLsizei instancecount);
extern PFNGLDRAWTRANSFORMFEEDBACKINSTANCEDPROC mgfe_glDrawTransformFeedbackInstanced;
#define glDrawTransformFeedbackInstanced mgfe_glDrawTransformFeedbackInstanced
typedef void (GLAPIENTRY *PFNGLDRAWTRANSFORMFEEDBACKSTREAMINSTANCEDPROC)(GLenum mode, GLuint id, GLuint stream, GLsizei instancecount);
extern PFNGLDRAWTRANSFORMFEEDBACKSTREAMINSTANCEDPROC mgfe_glDrawTransformFeedbackStreamInstanced;
#define glDrawTransformFeedbackStreamInstanced mgfe_glDrawTransformFeedbackStreamInstanced

/* ---- GL 4.3 (compute, SSBO, debug output, vertex attrib binding) ---- */
typedef void (GLAPIENTRY *PFNGLCLEARBUFFERDATAPROC)(GLenum target, GLenum internalformat, GLenum format, GLenum type, const void *data);
extern PFNGLCLEARBUFFERDATAPROC mgfe_glClearBufferData;
#define glClearBufferData mgfe_glClearBufferData
typedef void (GLAPIENTRY *PFNGLCLEARBUFFERSUBDATAPROC)(GLenum target, GLenum internalformat, GLintptr offset, GLsizeiptr size, GLenum format, GLenum type, const void *data);
extern PFNGLCLEARBUFFERSUBDATAPROC mgfe_glClearBufferSubData;
#define glClearBufferSubData mgfe_glClearBufferSubData
typedef void (GLAPIENTRY *PFNGLDISPATCHCOMPUTEPROC)(GLuint num_groups_x, GLuint num_groups_y, GLuint num_groups_z);
extern PFNGLDISPATCHCOMPUTEPROC mgfe_glDispatchCompute;
#define glDispatchCompute mgfe_glDispatchCompute
typedef void (GLAPIENTRY *PFNGLDISPATCHCOMPUTEINDIRECTPROC)(GLintptr indirect);
extern PFNGLDISPATCHCOMPUTEINDIRECTPROC mgfe_glDispatchComputeIndirect;
#define glDispatchComputeIndirect mgfe_glDispatchComputeIndirect
typedef void (GLAPIENTRY *PFNGLCOPYIMAGESUBDATAPROC)(GLuint srcName, GLenum srcTarget, GLint srcLevel, GLint srcX, GLint srcY, GLint srcZ, GLuint dstName, GLenum dstTarget, GLint dstLevel, GLint dstX, GLint dstY, GLint dstZ, GLsizei srcWidth, GLsizei srcHeight, GLsizei srcDepth);
extern PFNGLCOPYIMAGESUBDATAPROC mgfe_glCopyImageSubData;
#define glCopyImageSubData mgfe_glCopyImageSubData
typedef void (GLAPIENTRY *PFNGLFRAMEBUFFERPARAMETERIPROC)(GLenum target, GLenum pname, GLint param);
extern PFNGLFRAMEBUFFERPARAMETERIPROC mgfe_glFramebufferParameteri;
#define glFramebufferParameteri mgfe_glFramebufferParameteri
typedef void (GLAPIENTRY *PFNGLGETFRAMEBUFFERPARAMETERIVPROC)(GLenum target, GLenum pname, GLint *params);
extern PFNGLGETFRAMEBUFFERPARAMETERIVPROC mgfe_glGetFramebufferParameteriv;
#define glGetFramebufferParameteriv mgfe_glGetFramebufferParameteriv
typedef void (GLAPIENTRY *PFNGLGETINTERNALFORMATI64VPROC)(GLenum target, GLenum internalformat, GLenum pname, GLsizei count, GLint64 *params);
extern PFNGLGETINTERNALFORMATI64VPROC mgfe_glGetInternalformati64v;
#define glGetInternalformati64v mgfe_glGetInternalformati64v
typedef void (GLAPIENTRY *PFNGLINVALIDATETEXSUBIMAGEPROC)(GLuint texture, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth);
extern PFNGLINVALIDATETEXSUBIMAGEPROC mgfe_glInvalidateTexSubImage;
#define glInvalidateTexSubImage mgfe_glInvalidateTexSubImage
typedef void (GLAPIENTRY *PFNGLINVALIDATETEXIMAGEPROC)(GLuint texture, GLint level);
extern PFNGLINVALIDATETEXIMAGEPROC mgfe_glInvalidateTexImage;
#define glInvalidateTexImage mgfe_glInvalidateTexImage
typedef void (GLAPIENTRY *PFNGLINVALIDATEBUFFERSUBDATAPROC)(GLuint buffer, GLintptr offset, GLsizeiptr length);
extern PFNGLINVALIDATEBUFFERSUBDATAPROC mgfe_glInvalidateBufferSubData;
#define glInvalidateBufferSubData mgfe_glInvalidateBufferSubData
typedef void (GLAPIENTRY *PFNGLINVALIDATEBUFFERDATAPROC)(GLuint buffer);
extern PFNGLINVALIDATEBUFFERDATAPROC mgfe_glInvalidateBufferData;
#define glInvalidateBufferData mgfe_glInvalidateBufferData
typedef void (GLAPIENTRY *PFNGLINVALIDATEFRAMEBUFFERPROC)(GLenum target, GLsizei numAttachments, const GLenum *attachments);
extern PFNGLINVALIDATEFRAMEBUFFERPROC mgfe_glInvalidateFramebuffer;
#define glInvalidateFramebuffer mgfe_glInvalidateFramebuffer
typedef void (GLAPIENTRY *PFNGLINVALIDATESUBFRAMEBUFFERPROC)(GLenum target, GLsizei numAttachments, const GLenum *attachments, GLint x, GLint y, GLsizei width, GLsizei height);
extern PFNGLINVALIDATESUBFRAMEBUFFERPROC mgfe_glInvalidateSubFramebuffer;
#define glInvalidateSubFramebuffer mgfe_glInvalidateSubFramebuffer
typedef void (GLAPIENTRY *PFNGLMULTIDRAWARRAYSINDIRECTPROC)(GLenum mode, const void *indirect, GLsizei drawcount, GLsizei stride);
extern PFNGLMULTIDRAWARRAYSINDIRECTPROC mgfe_glMultiDrawArraysIndirect;
#define glMultiDrawArraysIndirect mgfe_glMultiDrawArraysIndirect
typedef void (GLAPIENTRY *PFNGLMULTIDRAWELEMENTSINDIRECTPROC)(GLenum mode, GLenum type, const void *indirect, GLsizei drawcount, GLsizei stride);
extern PFNGLMULTIDRAWELEMENTSINDIRECTPROC mgfe_glMultiDrawElementsIndirect;
#define glMultiDrawElementsIndirect mgfe_glMultiDrawElementsIndirect
typedef void (GLAPIENTRY *PFNGLGETPROGRAMINTERFACEIVPROC)(GLuint program, GLenum programInterface, GLenum pname, GLint *params);
extern PFNGLGETPROGRAMINTERFACEIVPROC mgfe_glGetProgramInterfaceiv;
#define glGetProgramInterfaceiv mgfe_glGetProgramInterfaceiv
typedef GLuint (GLAPIENTRY *PFNGLGETPROGRAMRESOURCEINDEXPROC)(GLuint program, GLenum programInterface, const GLchar *name);
extern PFNGLGETPROGRAMRESOURCEINDEXPROC mgfe_glGetProgramResourceIndex;
#define glGetProgramResourceIndex mgfe_glGetProgramResourceIndex
typedef void (GLAPIENTRY *PFNGLGETPROGRAMRESOURCENAMEPROC)(GLuint program, GLenum programInterface, GLuint index, GLsizei bufSize, GLsizei *length, GLchar *name);
extern PFNGLGETPROGRAMRESOURCENAMEPROC mgfe_glGetProgramResourceName;
#define glGetProgramResourceName mgfe_glGetProgramResourceName
typedef void (GLAPIENTRY *PFNGLGETPROGRAMRESOURCEIVPROC)(GLuint program, GLenum programInterface, GLuint index, GLsizei propCount, const GLenum *props, GLsizei count, GLsizei *length, GLint *params);
extern PFNGLGETPROGRAMRESOURCEIVPROC mgfe_glGetProgramResourceiv;
#define glGetProgramResourceiv mgfe_glGetProgramResourceiv
typedef GLint (GLAPIENTRY *PFNGLGETPROGRAMRESOURCELOCATIONPROC)(GLuint program, GLenum programInterface, const GLchar *name);
extern PFNGLGETPROGRAMRESOURCELOCATIONPROC mgfe_glGetProgramResourceLocation;
#define glGetProgramResourceLocation mgfe_glGetProgramResourceLocation
typedef GLint (GLAPIENTRY *PFNGLGETPROGRAMRESOURCELOCATIONINDEXPROC)(GLuint program, GLenum programInterface, const GLchar *name);
extern PFNGLGETPROGRAMRESOURCELOCATIONINDEXPROC mgfe_glGetProgramResourceLocationIndex;
#define glGetProgramResourceLocationIndex mgfe_glGetProgramResourceLocationIndex
typedef void (GLAPIENTRY *PFNGLSHADERSTORAGEBLOCKBINDINGPROC)(GLuint program, GLuint storageBlockIndex, GLuint storageBlockBinding);
extern PFNGLSHADERSTORAGEBLOCKBINDINGPROC mgfe_glShaderStorageBlockBinding;
#define glShaderStorageBlockBinding mgfe_glShaderStorageBlockBinding
typedef void (GLAPIENTRY *PFNGLTEXBUFFERRANGEPROC)(GLenum target, GLenum internalformat, GLuint buffer, GLintptr offset, GLsizeiptr size);
extern PFNGLTEXBUFFERRANGEPROC mgfe_glTexBufferRange;
#define glTexBufferRange mgfe_glTexBufferRange
typedef void (GLAPIENTRY *PFNGLTEXSTORAGE2DMULTISAMPLEPROC)(GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height, GLboolean fixedsamplelocations);
extern PFNGLTEXSTORAGE2DMULTISAMPLEPROC mgfe_glTexStorage2DMultisample;
#define glTexStorage2DMultisample mgfe_glTexStorage2DMultisample
typedef void (GLAPIENTRY *PFNGLTEXSTORAGE3DMULTISAMPLEPROC)(GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height, GLsizei depth, GLboolean fixedsamplelocations);
extern PFNGLTEXSTORAGE3DMULTISAMPLEPROC mgfe_glTexStorage3DMultisample;
#define glTexStorage3DMultisample mgfe_glTexStorage3DMultisample
typedef void (GLAPIENTRY *PFNGLTEXTUREVIEWPROC)(GLuint texture, GLenum target, GLuint origtexture, GLenum internalformat, GLuint minlevel, GLuint numlevels, GLuint minlayer, GLuint numlayers);
extern PFNGLTEXTUREVIEWPROC mgfe_glTextureView;
#define glTextureView mgfe_glTextureView
typedef void (GLAPIENTRY *PFNGLBINDVERTEXBUFFERPROC)(GLuint bindingindex, GLuint buffer, GLintptr offset, GLsizei stride);
extern PFNGLBINDVERTEXBUFFERPROC mgfe_glBindVertexBuffer;
#define glBindVertexBuffer mgfe_glBindVertexBuffer
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBFORMATPROC)(GLuint attribindex, GLint size, GLenum type, GLboolean normalized, GLuint relativeoffset);
extern PFNGLVERTEXATTRIBFORMATPROC mgfe_glVertexAttribFormat;
#define glVertexAttribFormat mgfe_glVertexAttribFormat
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBIFORMATPROC)(GLuint attribindex, GLint size, GLenum type, GLuint relativeoffset);
extern PFNGLVERTEXATTRIBIFORMATPROC mgfe_glVertexAttribIFormat;
#define glVertexAttribIFormat mgfe_glVertexAttribIFormat
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBLFORMATPROC)(GLuint attribindex, GLint size, GLenum type, GLuint relativeoffset);
extern PFNGLVERTEXATTRIBLFORMATPROC mgfe_glVertexAttribLFormat;
#define glVertexAttribLFormat mgfe_glVertexAttribLFormat
typedef void (GLAPIENTRY *PFNGLVERTEXATTRIBBINDINGPROC)(GLuint attribindex, GLuint bindingindex);
extern PFNGLVERTEXATTRIBBINDINGPROC mgfe_glVertexAttribBinding;
#define glVertexAttribBinding mgfe_glVertexAttribBinding
typedef void (GLAPIENTRY *PFNGLVERTEXBINDINGDIVISORPROC)(GLuint bindingindex, GLuint divisor);
extern PFNGLVERTEXBINDINGDIVISORPROC mgfe_glVertexBindingDivisor;
#define glVertexBindingDivisor mgfe_glVertexBindingDivisor
typedef void (GLAPIENTRY *PFNGLDEBUGMESSAGECONTROLPROC)(GLenum source, GLenum type, GLenum severity, GLsizei count, const GLuint *ids, GLboolean enabled);
extern PFNGLDEBUGMESSAGECONTROLPROC mgfe_glDebugMessageControl;
#define glDebugMessageControl mgfe_glDebugMessageControl
typedef void (GLAPIENTRY *PFNGLDEBUGMESSAGEINSERTPROC)(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar *buf);
extern PFNGLDEBUGMESSAGEINSERTPROC mgfe_glDebugMessageInsert;
#define glDebugMessageInsert mgfe_glDebugMessageInsert
typedef void (GLAPIENTRY *PFNGLDEBUGMESSAGECALLBACKPROC)(GLDEBUGPROC callback, const void *userParam);
extern PFNGLDEBUGMESSAGECALLBACKPROC mgfe_glDebugMessageCallback;
#define glDebugMessageCallback mgfe_glDebugMessageCallback
typedef GLuint (GLAPIENTRY *PFNGLGETDEBUGMESSAGELOGPROC)(GLuint count, GLsizei bufSize, GLenum *sources, GLenum *types, GLuint *ids, GLenum *severities, GLsizei *lengths, GLchar *messageLog);
extern PFNGLGETDEBUGMESSAGELOGPROC mgfe_glGetDebugMessageLog;
#define glGetDebugMessageLog mgfe_glGetDebugMessageLog
typedef void (GLAPIENTRY *PFNGLPUSHDEBUGGROUPPROC)(GLenum source, GLuint id, GLsizei length, const GLchar *message);
extern PFNGLPUSHDEBUGGROUPPROC mgfe_glPushDebugGroup;
#define glPushDebugGroup mgfe_glPushDebugGroup
typedef void (GLAPIENTRY *PFNGLPOPDEBUGGROUPPROC)(void);
extern PFNGLPOPDEBUGGROUPPROC mgfe_glPopDebugGroup;
#define glPopDebugGroup mgfe_glPopDebugGroup
typedef void (GLAPIENTRY *PFNGLOBJECTLABELPROC)(GLenum identifier, GLuint name, GLsizei length, const GLchar *label);
extern PFNGLOBJECTLABELPROC mgfe_glObjectLabel;
#define glObjectLabel mgfe_glObjectLabel
typedef void (GLAPIENTRY *PFNGLGETOBJECTLABELPROC)(GLenum identifier, GLuint name, GLsizei bufSize, GLsizei *length, GLchar *label);
extern PFNGLGETOBJECTLABELPROC mgfe_glGetObjectLabel;
#define glGetObjectLabel mgfe_glGetObjectLabel
typedef void (GLAPIENTRY *PFNGLOBJECTPTRLABELPROC)(const void *ptr, GLsizei length, const GLchar *label);
extern PFNGLOBJECTPTRLABELPROC mgfe_glObjectPtrLabel;
#define glObjectPtrLabel mgfe_glObjectPtrLabel
typedef void (GLAPIENTRY *PFNGLGETOBJECTPTRLABELPROC)(const void *ptr, GLsizei bufSize, GLsizei *length, GLchar *label);
extern PFNGLGETOBJECTPTRLABELPROC mgfe_glGetObjectPtrLabel;
#define glGetObjectPtrLabel mgfe_glGetObjectPtrLabel

/* ---- GL 4.4 (buffer storage (persistent mapping), multi-bind) ---- */
typedef void (GLAPIENTRY *PFNGLBUFFERSTORAGEPROC)(GLenum target, GLsizeiptr size, const void *data, GLbitfield flags);
extern PFNGLBUFFERSTORAGEPROC mgfe_glBufferStorage;
#define glBufferStorage mgfe_glBufferStorage
typedef void (GLAPIENTRY *PFNGLCLEARTEXIMAGEPROC)(GLuint texture, GLint level, GLenum format, GLenum type, const void *data);
extern PFNGLCLEARTEXIMAGEPROC mgfe_glClearTexImage;
#define glClearTexImage mgfe_glClearTexImage
typedef void (GLAPIENTRY *PFNGLCLEARTEXSUBIMAGEPROC)(GLuint texture, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const void *data);
extern PFNGLCLEARTEXSUBIMAGEPROC mgfe_glClearTexSubImage;
#define glClearTexSubImage mgfe_glClearTexSubImage
typedef void (GLAPIENTRY *PFNGLBINDBUFFERSBASEPROC)(GLenum target, GLuint first, GLsizei count, const GLuint *buffers);
extern PFNGLBINDBUFFERSBASEPROC mgfe_glBindBuffersBase;
#define glBindBuffersBase mgfe_glBindBuffersBase
typedef void (GLAPIENTRY *PFNGLBINDBUFFERSRANGEPROC)(GLenum target, GLuint first, GLsizei count, const GLuint *buffers, const GLintptr *offsets, const GLsizeiptr *sizes);
extern PFNGLBINDBUFFERSRANGEPROC mgfe_glBindBuffersRange;
#define glBindBuffersRange mgfe_glBindBuffersRange
typedef void (GLAPIENTRY *PFNGLBINDTEXTURESPROC)(GLuint first, GLsizei count, const GLuint *textures);
extern PFNGLBINDTEXTURESPROC mgfe_glBindTextures;
#define glBindTextures mgfe_glBindTextures
typedef void (GLAPIENTRY *PFNGLBINDSAMPLERSPROC)(GLuint first, GLsizei count, const GLuint *samplers);
extern PFNGLBINDSAMPLERSPROC mgfe_glBindSamplers;
#define glBindSamplers mgfe_glBindSamplers
typedef void (GLAPIENTRY *PFNGLBINDIMAGETEXTURESPROC)(GLuint first, GLsizei count, const GLuint *textures);
extern PFNGLBINDIMAGETEXTURESPROC mgfe_glBindImageTextures;
#define glBindImageTextures mgfe_glBindImageTextures
typedef void (GLAPIENTRY *PFNGLBINDVERTEXBUFFERSPROC)(GLuint first, GLsizei count, const GLuint *buffers, const GLintptr *offsets, const GLsizei *strides);
extern PFNGLBINDVERTEXBUFFERSPROC mgfe_glBindVertexBuffers;
#define glBindVertexBuffers mgfe_glBindVertexBuffers

/* ---- GL 4.5 (direct state access, clip control) ---- */
typedef void (GLAPIENTRY *PFNGLCLIPCONTROLPROC)(GLenum origin, GLenum depth);
extern PFNGLCLIPCONTROLPROC mgfe_glClipControl;
#define glClipControl mgfe_glClipControl
typedef void (GLAPIENTRY *PFNGLCREATETRANSFORMFEEDBACKSPROC)(GLsizei n, GLuint *ids);
extern PFNGLCREATETRANSFORMFEEDBACKSPROC mgfe_glCreateTransformFeedbacks;
#define glCreateTransformFeedbacks mgfe_glCreateTransformFeedbacks
typedef void (GLAPIENTRY *PFNGLTRANSFORMFEEDBACKBUFFERBASEPROC)(GLuint xfb, GLuint index, GLuint buffer);
extern PFNGLTRANSFORMFEEDBACKBUFFERBASEPROC mgfe_glTransformFeedbackBufferBase;
#define glTransformFeedbackBufferBase mgfe_glTransformFeedbackBufferBase
typedef void (GLAPIENTRY *PFNGLTRANSFORMFEEDBACKBUFFERRANGEPROC)(GLuint xfb, GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size);
extern PFNGLTRANSFORMFEEDBACKBUFFERRANGEPROC mgfe_glTransformFeedbackBufferRange;
#define glTransformFeedbackBufferRange mgfe_glTransformFeedbackBufferRange
typedef void (GLAPIENTRY *PFNGLGETTRANSFORMFEEDBACKIVPROC)(GLuint xfb, GLenum pname, GLint *param);
extern PFNGLGETTRANSFORMFEEDBACKIVPROC mgfe_glGetTransformFeedbackiv;
#define glGetTransformFeedbackiv mgfe_glGetTransformFeedbackiv
typedef void (GLAPIENTRY *PFNGLGETTRANSFORMFEEDBACKI_VPROC)(GLuint xfb, GLenum pname, GLuint index, GLint *param);
extern PFNGLGETTRANSFORMFEEDBACKI_VPROC mgfe_glGetTransformFeedbacki_v;
#define glGetTransformFeedbacki_v mgfe_glGetTransformFeedbacki_v
typedef void (GLAPIENTRY *PFNGLGETTRANSFORMFEEDBACKI64_VPROC)(GLuint xfb, GLenum pname, GLuint index, GLint64 *param);
extern PFNGLGETTRANSFORMFEEDBACKI64_VPROC mgfe_glGetTransformFeedbacki64_v;
#define glGetTransformFeedbacki64_v mgfe_glGetTransformFeedbacki64_v
typedef void (GLAPIENTRY *PFNGLCREATEBUFFERSPROC)(GLsizei n, GLuint *buffers);
extern PFNGLCREATEBUFFERSPROC mgfe_glCreateBuffers;
#define glCreateBuffers mgfe_glCreateBuffers
typedef void (GLAPIENTRY *PFNGLNAMEDBUFFERSTORAGEPROC)(GLuint buffer, GLsizeiptr size, const void *data, GLbitfield flags);
extern PFNGLNAMEDBUFFERSTORAGEPROC mgfe_glNamedBufferStorage;
#define glNamedBufferStorage mgfe_glNamedBufferStorage
typedef void (GLAPIENTRY *PFNGLNAMEDBUFFERDATAPROC)(GLuint buffer, GLsizeiptr size, const void *data, GLenum usage);
extern PFNGLNAMEDBUFFERDATAPROC mgfe_glNamedBufferData;
#define glNamedBufferData mgfe_glNamedBufferData
typedef void (GLAPIENTRY *PFNGLNAMEDBUFFERSUBDATAPROC)(GLuint buffer, GLintptr offset, GLsizeiptr size, const void *data);
extern PFNGLNAMEDBUFFERSUBDATAPROC mgfe_glNamedBufferSubData;
#define glNamedBufferSubData mgfe_glNamedBufferSubData
typedef void (GLAPIENTRY *PFNGLCOPYNAMEDBUFFERSUBDATAPROC)(GLuint readBuffer, GLuint writeBuffer, GLintptr readOffset, GLintptr writeOffset, GLsizeiptr size);
extern PFNGLCOPYNAMEDBUFFERSUBDATAPROC mgfe_glCopyNamedBufferSubData;
#define glCopyNamedBufferSubData mgfe_glCopyNamedBufferSubData
typedef void (GLAPIENTRY *PFNGLCLEARNAMEDBUFFERDATAPROC)(GLuint buffer, GLenum internalformat, GLenum format, GLenum type, const void *data);
extern PFNGLCLEARNAMEDBUFFERDATAPROC mgfe_glClearNamedBufferData;
#define glClearNamedBufferData mgfe_glClearNamedBufferData
typedef void (GLAPIENTRY *PFNGLCLEARNAMEDBUFFERSUBDATAPROC)(GLuint buffer, GLenum internalformat, GLintptr offset, GLsizeiptr size, GLenum format, GLenum type, const void *data);
extern PFNGLCLEARNAMEDBUFFERSUBDATAPROC mgfe_glClearNamedBufferSubData;
#define glClearNamedBufferSubData mgfe_glClearNamedBufferSubData
typedef void* (GLAPIENTRY *PFNGLMAPNAMEDBUFFERPROC)(GLuint buffer, GLenum access);
extern PFNGLMAPNAMEDBUFFERPROC mgfe_glMapNamedBuffer;
#define glMapNamedBuffer mgfe_glMapNamedBuffer
typedef void* (GLAPIENTRY *PFNGLMAPNAMEDBUFFERRANGEPROC)(GLuint buffer, GLintptr offset, GLsizeiptr length, GLbitfield access);
extern PFNGLMAPNAMEDBUFFERRANGEPROC mgfe_glMapNamedBufferRange;
#define glMapNamedBufferRange mgfe_glMapNamedBufferRange
typedef GLboolean (GLAPIENTRY *PFNGLUNMAPNAMEDBUFFERPROC)(GLuint buffer);
extern PFNGLUNMAPNAMEDBUFFERPROC mgfe_glUnmapNamedBuffer;
#define glUnmapNamedBuffer mgfe_glUnmapNamedBuffer
typedef void (GLAPIENTRY *PFNGLFLUSHMAPPEDNAMEDBUFFERRANGEPROC)(GLuint buffer, GLintptr offset, GLsizeiptr length);
extern PFNGLFLUSHMAPPEDNAMEDBUFFERRANGEPROC mgfe_glFlushMappedNamedBufferRange;
#define glFlushMappedNamedBufferRange mgfe_glFlushMappedNamedBufferRange
typedef void (GLAPIENTRY *PFNGLGETNAMEDBUFFERPARAMETERIVPROC)(GLuint buffer, GLenum pname, GLint *params);
extern PFNGLGETNAMEDBUFFERPARAMETERIVPROC mgfe_glGetNamedBufferParameteriv;
#define glGetNamedBufferParameteriv mgfe_glGetNamedBufferParameteriv
typedef void (GLAPIENTRY *PFNGLGETNAMEDBUFFERPARAMETERI64VPROC)(GLuint buffer, GLenum pname, GLint64 *params);
extern PFNGLGETNAMEDBUFFERPARAMETERI64VPROC mgfe_glGetNamedBufferParameteri64v;
#define glGetNamedBufferParameteri64v mgfe_glGetNamedBufferParameteri64v
typedef void (GLAPIENTRY *PFNGLGETNAMEDBUFFERPOINTERVPROC)(GLuint buffer, GLenum pname, void **params);
extern PFNGLGETNAMEDBUFFERPOINTERVPROC mgfe_glGetNamedBufferPointerv;
#define glGetNamedBufferPointerv mgfe_glGetNamedBufferPointerv
typedef void (GLAPIENTRY *PFNGLGETNAMEDBUFFERSUBDATAPROC)(GLuint buffer, GLintptr offset, GLsizeiptr size, void *data);
extern PFNGLGETNAMEDBUFFERSUBDATAPROC mgfe_glGetNamedBufferSubData;
#define glGetNamedBufferSubData mgfe_glGetNamedBufferSubData
typedef void (GLAPIENTRY *PFNGLCREATEFRAMEBUFFERSPROC)(GLsizei n, GLuint *framebuffers);
extern PFNGLCREATEFRAMEBUFFERSPROC mgfe_glCreateFramebuffers;
#define glCreateFramebuffers mgfe_glCreateFramebuffers
typedef void (GLAPIENTRY *PFNGLNAMEDFRAMEBUFFERRENDERBUFFERPROC)(GLuint framebuffer, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer);
extern PFNGLNAMEDFRAMEBUFFERRENDERBUFFERPROC mgfe_glNamedFramebufferRenderbuffer;
#define glNamedFramebufferRenderbuffer mgfe_glNamedFramebufferRenderbuffer
typedef void (GLAPIENTRY *PFNGLNAMEDFRAMEBUFFERPARAMETERIPROC)(GLuint framebuffer, GLenum pname, GLint param);
extern PFNGLNAMEDFRAMEBUFFERPARAMETERIPROC mgfe_glNamedFramebufferParameteri;
#define glNamedFramebufferParameteri mgfe_glNamedFramebufferParameteri
typedef void (GLAPIENTRY *PFNGLNAMEDFRAMEBUFFERTEXTUREPROC)(GLuint framebuffer, GLenum attachment, GLuint texture, GLint level);
extern PFNGLNAMEDFRAMEBUFFERTEXTUREPROC mgfe_glNamedFramebufferTexture;
#define glNamedFramebufferTexture mgfe_glNamedFramebufferTexture
typedef void (GLAPIENTRY *PFNGLNAMEDFRAMEBUFFERTEXTURELAYERPROC)(GLuint framebuffer, GLenum attachment, GLuint texture, GLint level, GLint layer);
extern PFNGLNAMEDFRAMEBUFFERTEXTURELAYERPROC mgfe_glNamedFramebufferTextureLayer;
#define glNamedFramebufferTextureLayer mgfe_glNamedFramebufferTextureLayer
typedef void (GLAPIENTRY *PFNGLNAMEDFRAMEBUFFERDRAWBUFFERPROC)(GLuint framebuffer, GLenum buf);
extern PFNGLNAMEDFRAMEBUFFERDRAWBUFFERPROC mgfe_glNamedFramebufferDrawBuffer;
#define glNamedFramebufferDrawBuffer mgfe_glNamedFramebufferDrawBuffer
typedef void (GLAPIENTRY *PFNGLNAMEDFRAMEBUFFERDRAWBUFFERSPROC)(GLuint framebuffer, GLsizei n, const GLenum *bufs);
extern PFNGLNAMEDFRAMEBUFFERDRAWBUFFERSPROC mgfe_glNamedFramebufferDrawBuffers;
#define glNamedFramebufferDrawBuffers mgfe_glNamedFramebufferDrawBuffers
typedef void (GLAPIENTRY *PFNGLNAMEDFRAMEBUFFERREADBUFFERPROC)(GLuint framebuffer, GLenum src);
extern PFNGLNAMEDFRAMEBUFFERREADBUFFERPROC mgfe_glNamedFramebufferReadBuffer;
#define glNamedFramebufferReadBuffer mgfe_glNamedFramebufferReadBuffer
typedef void (GLAPIENTRY *PFNGLINVALIDATENAMEDFRAMEBUFFERDATAPROC)(GLuint framebuffer, GLsizei numAttachments, const GLenum *attachments);
extern PFNGLINVALIDATENAMEDFRAMEBUFFERDATAPROC mgfe_glInvalidateNamedFramebufferData;
#define glInvalidateNamedFramebufferData mgfe_glInvalidateNamedFramebufferData
typedef void (GLAPIENTRY *PFNGLINVALIDATENAMEDFRAMEBUFFERSUBDATAPROC)(GLuint framebuffer, GLsizei numAttachments, const GLenum *attachments, GLint x, GLint y, GLsizei width, GLsizei height);
extern PFNGLINVALIDATENAMEDFRAMEBUFFERSUBDATAPROC mgfe_glInvalidateNamedFramebufferSubData;
#define glInvalidateNamedFramebufferSubData mgfe_glInvalidateNamedFramebufferSubData
typedef void (GLAPIENTRY *PFNGLCLEARNAMEDFRAMEBUFFERIVPROC)(GLuint framebuffer, GLenum buffer, GLint drawbuffer, const GLint *value);
extern PFNGLCLEARNAMEDFRAMEBUFFERIVPROC mgfe_glClearNamedFramebufferiv;
#define glClearNamedFramebufferiv mgfe_glClearNamedFramebufferiv
typedef void (GLAPIENTRY *PFNGLCLEARNAMEDFRAMEBUFFERUIVPROC)(GLuint framebuffer, GLenum buffer, GLint drawbuffer, const GLuint *value);
extern PFNGLCLEARNAMEDFRAMEBUFFERUIVPROC mgfe_glClearNamedFramebufferuiv;
#define glClearNamedFramebufferuiv mgfe_glClearNamedFramebufferuiv
typedef void (GLAPIENTRY *PFNGLCLEARNAMEDFRAMEBUFFERFVPROC)(GLuint framebuffer, GLenum buffer, GLint drawbuffer, const GLfloat *value);
extern PFNGLCLEARNAMEDFRAMEBUFFERFVPROC mgfe_glClearNamedFramebufferfv;
#define glClearNamedFramebufferfv mgfe_glClearNamedFramebufferfv
typedef void (GLAPIENTRY *PFNGLCLEARNAMEDFRAMEBUFFERFIPROC)(GLuint framebuffer, GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil);
extern PFNGLCLEARNAMEDFRAMEBUFFERFIPROC mgfe_glClearNamedFramebufferfi;
#define glClearNamedFramebufferfi mgfe_glClearNamedFramebufferfi
typedef void (GLAPIENTRY *PFNGLBLITNAMEDFRAMEBUFFERPROC)(GLuint readFramebuffer, GLuint drawFramebuffer, GLint srcX0, GLint srcY0, GLint srcX1, GLint srcY1, GLint dstX0, GLint dstY0, GLint dstX1, GLint dstY1, GLbitfield mask, GLenum filter);
extern PFNGLBLITNAMEDFRAMEBUFFERPROC mgfe_glBlitNamedFramebuffer;
#define glBlitNamedFramebuffer mgfe_glBlitNamedFramebuffer
typedef GLenum (GLAPIENTRY *PFNGLCHECKNAMEDFRAMEBUFFERSTATUSPROC)(GLuint framebuffer, GLenum target);
extern PFNGLCHECKNAMEDFRAMEBUFFERSTATUSPROC mgfe_glCheckNamedFramebufferStatus;
#define glCheckNamedFramebufferStatus mgfe_glCheckNamedFramebufferStatus
typedef void (GLAPIENTRY *PFNGLGETNAMEDFRAMEBUFFERPARAMETERIVPROC)(GLuint framebuffer, GLenum pname, GLint *param);
extern PFNGLGETNAMEDFRAMEBUFFERPARAMETERIVPROC mgfe_glGetNamedFramebufferParameteriv;
#define glGetNamedFramebufferParameteriv mgfe_glGetNamedFramebufferParameteriv
typedef void (GLAPIENTRY *PFNGLGETNAMEDFRAMEBUFFERATTACHMENTPARAMETERIVPROC)(GLuint framebuffer, GLenum attachment, GLenum pname, GLint *params);
extern PFNGLGETNAMEDFRAMEBUFFERATTACHMENTPARAMETERIVPROC mgfe_glGetNamedFramebufferAttachmentParameteriv;
#define glGetNamedFramebufferAttachmentParameteriv mgfe_glGetNamedFramebufferAttachmentParameteriv
typedef void (GLAPIENTRY *PFNGLCREATERENDERBUFFERSPROC)(GLsizei n, GLuint *renderbuffers);
extern PFNGLCREATERENDERBUFFERSPROC mgfe_glCreateRenderbuffers;
#define glCreateRenderbuffers mgfe_glCreateRenderbuffers
typedef void (GLAPIENTRY *PFNGLNAMEDRENDERBUFFERSTORAGEPROC)(GLuint renderbuffer, GLenum internalformat, GLsizei width, GLsizei height);
extern PFNGLNAMEDRENDERBUFFERSTORAGEPROC mgfe_glNamedRenderbufferStorage;
#define glNamedRenderbufferStorage mgfe_glNamedRenderbufferStorage
typedef void (GLAPIENTRY *PFNGLNAMEDRENDERBUFFERSTORAGEMULTISAMPLEPROC)(GLuint renderbuffer, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height);
extern PFNGLNAMEDRENDERBUFFERSTORAGEMULTISAMPLEPROC mgfe_glNamedRenderbufferStorageMultisample;
#define glNamedRenderbufferStorageMultisample mgfe_glNamedRenderbufferStorageMultisample
typedef void (GLAPIENTRY *PFNGLGETNAMEDRENDERBUFFERPARAMETERIVPROC)(GLuint renderbuffer, GLenum pname, GLint *params);
extern PFNGLGETNAMEDRENDERBUFFERPARAMETERIVPROC mgfe_glGetNamedRenderbufferParameteriv;
#define glGetNamedRenderbufferParameteriv mgfe_glGetNamedRenderbufferParameteriv
typedef void (GLAPIENTRY *PFNGLCREATETEXTURESPROC)(GLenum target, GLsizei n, GLuint *textures);
extern PFNGLCREATETEXTURESPROC mgfe_glCreateTextures;
#define glCreateTextures mgfe_glCreateTextures
typedef void (GLAPIENTRY *PFNGLTEXTUREBUFFERPROC)(GLuint texture, GLenum internalformat, GLuint buffer);
extern PFNGLTEXTUREBUFFERPROC mgfe_glTextureBuffer;
#define glTextureBuffer mgfe_glTextureBuffer
typedef void (GLAPIENTRY *PFNGLTEXTUREBUFFERRANGEPROC)(GLuint texture, GLenum internalformat, GLuint buffer, GLintptr offset, GLsizeiptr size);
extern PFNGLTEXTUREBUFFERRANGEPROC mgfe_glTextureBufferRange;
#define glTextureBufferRange mgfe_glTextureBufferRange
typedef void (GLAPIENTRY *PFNGLTEXTURESTORAGE1DPROC)(GLuint texture, GLsizei levels, GLenum internalformat, GLsizei width);
extern PFNGLTEXTURESTORAGE1DPROC mgfe_glTextureStorage1D;
#define glTextureStorage1D mgfe_glTextureStorage1D
typedef void (GLAPIENTRY *PFNGLTEXTURESTORAGE2DPROC)(GLuint texture, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height);
extern PFNGLTEXTURESTORAGE2DPROC mgfe_glTextureStorage2D;
#define glTextureStorage2D mgfe_glTextureStorage2D
typedef void (GLAPIENTRY *PFNGLTEXTURESTORAGE3DPROC)(GLuint texture, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height, GLsizei depth);
extern PFNGLTEXTURESTORAGE3DPROC mgfe_glTextureStorage3D;
#define glTextureStorage3D mgfe_glTextureStorage3D
typedef void (GLAPIENTRY *PFNGLTEXTURESTORAGE2DMULTISAMPLEPROC)(GLuint texture, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height, GLboolean fixedsamplelocations);
extern PFNGLTEXTURESTORAGE2DMULTISAMPLEPROC mgfe_glTextureStorage2DMultisample;
#define glTextureStorage2DMultisample mgfe_glTextureStorage2DMultisample
typedef void (GLAPIENTRY *PFNGLTEXTURESTORAGE3DMULTISAMPLEPROC)(GLuint texture, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height, GLsizei depth, GLboolean fixedsamplelocations);
extern PFNGLTEXTURESTORAGE3DMULTISAMPLEPROC mgfe_glTextureStorage3DMultisample;
#define glTextureStorage3DMultisample mgfe_glTextureStorage3DMultisample
typedef void (GLAPIENTRY *PFNGLTEXTURESUBIMAGE1DPROC)(GLuint texture, GLint level, GLint xoffset, GLsizei width, GLenum format, GLenum type, const void *pixels);
extern PFNGLTEXTURESUBIMAGE1DPROC mgfe_glTextureSubImage1D;
#define glTextureSubImage1D mgfe_glTextureSubImage1D
typedef void (GLAPIENTRY *PFNGLTEXTURESUBIMAGE2DPROC)(GLuint texture, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels);
extern PFNGLTEXTURESUBIMAGE2DPROC mgfe_glTextureSubImage2D;
#define glTextureSubImage2D mgfe_glTextureSubImage2D
typedef void (GLAPIENTRY *PFNGLTEXTURESUBIMAGE3DPROC)(GLuint texture, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const void *pixels);
extern PFNGLTEXTURESUBIMAGE3DPROC mgfe_glTextureSubImage3D;
#define glTextureSubImage3D mgfe_glTextureSubImage3D
typedef void (GLAPIENTRY *PFNGLCOMPRESSEDTEXTURESUBIMAGE1DPROC)(GLuint texture, GLint level, GLint xoffset, GLsizei width, GLenum format, GLsizei imageSize, const void *data);
extern PFNGLCOMPRESSEDTEXTURESUBIMAGE1DPROC mgfe_glCompressedTextureSubImage1D;
#define glCompressedTextureSubImage1D mgfe_glCompressedTextureSubImage1D
typedef void (GLAPIENTRY *PFNGLCOMPRESSEDTEXTURESUBIMAGE2DPROC)(GLuint texture, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLsizei imageSize, const void *data);
extern PFNGLCOMPRESSEDTEXTURESUBIMAGE2DPROC mgfe_glCompressedTextureSubImage2D;
#define glCompressedTextureSubImage2D mgfe_glCompressedTextureSubImage2D
typedef void (GLAPIENTRY *PFNGLCOMPRESSEDTEXTURESUBIMAGE3DPROC)(GLuint texture, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLsizei imageSize, const void *data);
extern PFNGLCOMPRESSEDTEXTURESUBIMAGE3DPROC mgfe_glCompressedTextureSubImage3D;
#define glCompressedTextureSubImage3D mgfe_glCompressedTextureSubImage3D
typedef void (GLAPIENTRY *PFNGLCOPYTEXTURESUBIMAGE1DPROC)(GLuint texture, GLint level, GLint xoffset, GLint x, GLint y, GLsizei width);
extern PFNGLCOPYTEXTURESUBIMAGE1DPROC mgfe_glCopyTextureSubImage1D;
#define glCopyTextureSubImage1D mgfe_glCopyTextureSubImage1D
typedef void (GLAPIENTRY *PFNGLCOPYTEXTURESUBIMAGE2DPROC)(GLuint texture, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height);
extern PFNGLCOPYTEXTURESUBIMAGE2DPROC mgfe_glCopyTextureSubImage2D;
#define glCopyTextureSubImage2D mgfe_glCopyTextureSubImage2D
typedef void (GLAPIENTRY *PFNGLCOPYTEXTURESUBIMAGE3DPROC)(GLuint texture, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLint x, GLint y, GLsizei width, GLsizei height);
extern PFNGLCOPYTEXTURESUBIMAGE3DPROC mgfe_glCopyTextureSubImage3D;
#define glCopyTextureSubImage3D mgfe_glCopyTextureSubImage3D
typedef void (GLAPIENTRY *PFNGLTEXTUREPARAMETERFPROC)(GLuint texture, GLenum pname, GLfloat param);
extern PFNGLTEXTUREPARAMETERFPROC mgfe_glTextureParameterf;
#define glTextureParameterf mgfe_glTextureParameterf
typedef void (GLAPIENTRY *PFNGLTEXTUREPARAMETERFVPROC)(GLuint texture, GLenum pname, const GLfloat *param);
extern PFNGLTEXTUREPARAMETERFVPROC mgfe_glTextureParameterfv;
#define glTextureParameterfv mgfe_glTextureParameterfv
typedef void (GLAPIENTRY *PFNGLTEXTUREPARAMETERIPROC)(GLuint texture, GLenum pname, GLint param);
extern PFNGLTEXTUREPARAMETERIPROC mgfe_glTextureParameteri;
#define glTextureParameteri mgfe_glTextureParameteri
typedef void (GLAPIENTRY *PFNGLTEXTUREPARAMETERIIVPROC)(GLuint texture, GLenum pname, const GLint *params);
extern PFNGLTEXTUREPARAMETERIIVPROC mgfe_glTextureParameterIiv;
#define glTextureParameterIiv mgfe_glTextureParameterIiv
typedef void (GLAPIENTRY *PFNGLTEXTUREPARAMETERIUIVPROC)(GLuint texture, GLenum pname, const GLuint *params);
extern PFNGLTEXTUREPARAMETERIUIVPROC mgfe_glTextureParameterIuiv;
#define glTextureParameterIuiv mgfe_glTextureParameterIuiv
typedef void (GLAPIENTRY *PFNGLTEXTUREPARAMETERIVPROC)(GLuint texture, GLenum pname, const GLint *param);
extern PFNGLTEXTUREPARAMETERIVPROC mgfe_glTextureParameteriv;
#define glTextureParameteriv mgfe_glTextureParameteriv
typedef void (GLAPIENTRY *PFNGLGENERATETEXTUREMIPMAPPROC)(GLuint texture);
extern PFNGLGENERATETEXTUREMIPMAPPROC mgfe_glGenerateTextureMipmap;
#define glGenerateTextureMipmap mgfe_glGenerateTextureMipmap
typedef void (GLAPIENTRY *PFNGLBINDTEXTUREUNITPROC)(GLuint unit, GLuint texture);
extern PFNGLBINDTEXTUREUNITPROC mgfe_glBindTextureUnit;
#define glBindTextureUnit mgfe_glBindTextureUnit
typedef void (GLAPIENTRY *PFNGLGETTEXTUREIMAGEPROC)(GLuint texture, GLint level, GLenum format, GLenum type, GLsizei bufSize, void *pixels);
extern PFNGLGETTEXTUREIMAGEPROC mgfe_glGetTextureImage;
#define glGetTextureImage mgfe_glGetTextureImage
typedef void (GLAPIENTRY *PFNGLGETCOMPRESSEDTEXTUREIMAGEPROC)(GLuint texture, GLint level, GLsizei bufSize, void *pixels);
extern PFNGLGETCOMPRESSEDTEXTUREIMAGEPROC mgfe_glGetCompressedTextureImage;
#define glGetCompressedTextureImage mgfe_glGetCompressedTextureImage
typedef void (GLAPIENTRY *PFNGLGETTEXTURELEVELPARAMETERFVPROC)(GLuint texture, GLint level, GLenum pname, GLfloat *params);
extern PFNGLGETTEXTURELEVELPARAMETERFVPROC mgfe_glGetTextureLevelParameterfv;
#define glGetTextureLevelParameterfv mgfe_glGetTextureLevelParameterfv
typedef void (GLAPIENTRY *PFNGLGETTEXTURELEVELPARAMETERIVPROC)(GLuint texture, GLint level, GLenum pname, GLint *params);
extern PFNGLGETTEXTURELEVELPARAMETERIVPROC mgfe_glGetTextureLevelParameteriv;
#define glGetTextureLevelParameteriv mgfe_glGetTextureLevelParameteriv
typedef void (GLAPIENTRY *PFNGLGETTEXTUREPARAMETERFVPROC)(GLuint texture, GLenum pname, GLfloat *params);
extern PFNGLGETTEXTUREPARAMETERFVPROC mgfe_glGetTextureParameterfv;
#define glGetTextureParameterfv mgfe_glGetTextureParameterfv
typedef void (GLAPIENTRY *PFNGLGETTEXTUREPARAMETERIIVPROC)(GLuint texture, GLenum pname, GLint *params);
extern PFNGLGETTEXTUREPARAMETERIIVPROC mgfe_glGetTextureParameterIiv;
#define glGetTextureParameterIiv mgfe_glGetTextureParameterIiv
typedef void (GLAPIENTRY *PFNGLGETTEXTUREPARAMETERIUIVPROC)(GLuint texture, GLenum pname, GLuint *params);
extern PFNGLGETTEXTUREPARAMETERIUIVPROC mgfe_glGetTextureParameterIuiv;
#define glGetTextureParameterIuiv mgfe_glGetTextureParameterIuiv
typedef void (GLAPIENTRY *PFNGLGETTEXTUREPARAMETERIVPROC)(GLuint texture, GLenum pname, GLint *params);
extern PFNGLGETTEXTUREPARAMETERIVPROC mgfe_glGetTextureParameteriv;
#define glGetTextureParameteriv mgfe_glGetTextureParameteriv
typedef void (GLAPIENTRY *PFNGLCREATEVERTEXARRAYSPROC)(GLsizei n, GLuint *arrays);
extern PFNGLCREATEVERTEXARRAYSPROC mgfe_glCreateVertexArrays;
#define glCreateVertexArrays mgfe_glCreateVertexArrays
typedef void (GLAPIENTRY *PFNGLDISABLEVERTEXARRAYATTRIBPROC)(GLuint vaobj, GLuint index);
extern PFNGLDISABLEVERTEXARRAYATTRIBPROC mgfe_glDisableVertexArrayAttrib;
#define glDisableVertexArrayAttrib mgfe_glDisableVertexArrayAttrib
typedef void (GLAPIENTRY *PFNGLENABLEVERTEXARRAYATTRIBPROC)(GLuint vaobj, GLuint index);
extern PFNGLENABLEVERTEXARRAYATTRIBPROC mgfe_glEnableVertexArrayAttrib;
#define glEnableVertexArrayAttrib mgfe_glEnableVertexArrayAttrib
typedef void (GLAPIENTRY *PFNGLVERTEXARRAYELEMENTBUFFERPROC)(GLuint vaobj, GLuint buffer);
extern PFNGLVERTEXARRAYELEMENTBUFFERPROC mgfe_glVertexArrayElementBuffer;
#define glVertexArrayElementBuffer mgfe_glVertexArrayElementBuffer
typedef void (GLAPIENTRY *PFNGLVERTEXARRAYVERTEXBUFFERPROC)(GLuint vaobj, GLuint bindingindex, GLuint buffer, GLintptr offset, GLsizei stride);
extern PFNGLVERTEXARRAYVERTEXBUFFERPROC mgfe_glVertexArrayVertexBuffer;
#define glVertexArrayVertexBuffer mgfe_glVertexArrayVertexBuffer
typedef void (GLAPIENTRY *PFNGLVERTEXARRAYVERTEXBUFFERSPROC)(GLuint vaobj, GLuint first, GLsizei count, const GLuint *buffers, const GLintptr *offsets, const GLsizei *strides);
extern PFNGLVERTEXARRAYVERTEXBUFFERSPROC mgfe_glVertexArrayVertexBuffers;
#define glVertexArrayVertexBuffers mgfe_glVertexArrayVertexBuffers
typedef void (GLAPIENTRY *PFNGLVERTEXARRAYATTRIBBINDINGPROC)(GLuint vaobj, GLuint attribindex, GLuint bindingindex);
extern PFNGLVERTEXARRAYATTRIBBINDINGPROC mgfe_glVertexArrayAttribBinding;
#define glVertexArrayAttribBinding mgfe_glVertexArrayAttribBinding
typedef void (GLAPIENTRY *PFNGLVERTEXARRAYATTRIBFORMATPROC)(GLuint vaobj, GLuint attribindex, GLint size, GLenum type, GLboolean normalized, GLuint relativeoffset);
extern PFNGLVERTEXARRAYATTRIBFORMATPROC mgfe_glVertexArrayAttribFormat;
#define glVertexArrayAttribFormat mgfe_glVertexArrayAttribFormat
typedef void (GLAPIENTRY *PFNGLVERTEXARRAYATTRIBIFORMATPROC)(GLuint vaobj, GLuint attribindex, GLint size, GLenum type, GLuint relativeoffset);
extern PFNGLVERTEXARRAYATTRIBIFORMATPROC mgfe_glVertexArrayAttribIFormat;
#define glVertexArrayAttribIFormat mgfe_glVertexArrayAttribIFormat
typedef void (GLAPIENTRY *PFNGLVERTEXARRAYATTRIBLFORMATPROC)(GLuint vaobj, GLuint attribindex, GLint size, GLenum type, GLuint relativeoffset);
extern PFNGLVERTEXARRAYATTRIBLFORMATPROC mgfe_glVertexArrayAttribLFormat;
#define glVertexArrayAttribLFormat mgfe_glVertexArrayAttribLFormat
typedef void (GLAPIENTRY *PFNGLVERTEXARRAYBINDINGDIVISORPROC)(GLuint vaobj, GLuint bindingindex, GLuint divisor);
extern PFNGLVERTEXARRAYBINDINGDIVISORPROC mgfe_glVertexArrayBindingDivisor;
#define glVertexArrayBindingDivisor mgfe_glVertexArrayBindingDivisor
typedef void (GLAPIENTRY *PFNGLGETVERTEXARRAYIVPROC)(GLuint vaobj, GLenum pname, GLint *param);
extern PFNGLGETVERTEXARRAYIVPROC mgfe_glGetVertexArrayiv;
#define glGetVertexArrayiv mgfe_glGetVertexArrayiv
typedef void (GLAPIENTRY *PFNGLGETVERTEXARRAYINDEXEDIVPROC)(GLuint vaobj, GLuint index, GLenum pname, GLint *param);
extern PFNGLGETVERTEXARRAYINDEXEDIVPROC mgfe_glGetVertexArrayIndexediv;
#define glGetVertexArrayIndexediv mgfe_glGetVertexArrayIndexediv
typedef void (GLAPIENTRY *PFNGLGETVERTEXARRAYINDEXED64IVPROC)(GLuint vaobj, GLuint index, GLenum pname, GLint64 *param);
extern PFNGLGETVERTEXARRAYINDEXED64IVPROC mgfe_glGetVertexArrayIndexed64iv;
#define glGetVertexArrayIndexed64iv mgfe_glGetVertexArrayIndexed64iv
typedef void (GLAPIENTRY *PFNGLCREATESAMPLERSPROC)(GLsizei n, GLuint *samplers);
extern PFNGLCREATESAMPLERSPROC mgfe_glCreateSamplers;
#define glCreateSamplers mgfe_glCreateSamplers
typedef void (GLAPIENTRY *PFNGLCREATEPROGRAMPIPELINESPROC)(GLsizei n, GLuint *pipelines);
extern PFNGLCREATEPROGRAMPIPELINESPROC mgfe_glCreateProgramPipelines;
#define glCreateProgramPipelines mgfe_glCreateProgramPipelines
typedef void (GLAPIENTRY *PFNGLCREATEQUERIESPROC)(GLenum target, GLsizei n, GLuint *ids);
extern PFNGLCREATEQUERIESPROC mgfe_glCreateQueries;
#define glCreateQueries mgfe_glCreateQueries
typedef void (GLAPIENTRY *PFNGLGETQUERYBUFFEROBJECTI64VPROC)(GLuint id, GLuint buffer, GLenum pname, GLintptr offset);
extern PFNGLGETQUERYBUFFEROBJECTI64VPROC mgfe_glGetQueryBufferObjecti64v;
#define glGetQueryBufferObjecti64v mgfe_glGetQueryBufferObjecti64v
typedef void (GLAPIENTRY *PFNGLGETQUERYBUFFEROBJECTIVPROC)(GLuint id, GLuint buffer, GLenum pname, GLintptr offset);
extern PFNGLGETQUERYBUFFEROBJECTIVPROC mgfe_glGetQueryBufferObjectiv;
#define glGetQueryBufferObjectiv mgfe_glGetQueryBufferObjectiv
typedef void (GLAPIENTRY *PFNGLGETQUERYBUFFEROBJECTUI64VPROC)(GLuint id, GLuint buffer, GLenum pname, GLintptr offset);
extern PFNGLGETQUERYBUFFEROBJECTUI64VPROC mgfe_glGetQueryBufferObjectui64v;
#define glGetQueryBufferObjectui64v mgfe_glGetQueryBufferObjectui64v
typedef void (GLAPIENTRY *PFNGLGETQUERYBUFFEROBJECTUIVPROC)(GLuint id, GLuint buffer, GLenum pname, GLintptr offset);
extern PFNGLGETQUERYBUFFEROBJECTUIVPROC mgfe_glGetQueryBufferObjectuiv;
#define glGetQueryBufferObjectuiv mgfe_glGetQueryBufferObjectuiv
typedef void (GLAPIENTRY *PFNGLMEMORYBARRIERBYREGIONPROC)(GLbitfield barriers);
extern PFNGLMEMORYBARRIERBYREGIONPROC mgfe_glMemoryBarrierByRegion;
#define glMemoryBarrierByRegion mgfe_glMemoryBarrierByRegion
typedef void (GLAPIENTRY *PFNGLGETTEXTURESUBIMAGEPROC)(GLuint texture, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, GLsizei bufSize, void *pixels);
extern PFNGLGETTEXTURESUBIMAGEPROC mgfe_glGetTextureSubImage;
#define glGetTextureSubImage mgfe_glGetTextureSubImage
typedef void (GLAPIENTRY *PFNGLGETCOMPRESSEDTEXTURESUBIMAGEPROC)(GLuint texture, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLsizei bufSize, void *pixels);
extern PFNGLGETCOMPRESSEDTEXTURESUBIMAGEPROC mgfe_glGetCompressedTextureSubImage;
#define glGetCompressedTextureSubImage mgfe_glGetCompressedTextureSubImage
typedef GLenum (GLAPIENTRY *PFNGLGETGRAPHICSRESETSTATUSPROC)(void);
extern PFNGLGETGRAPHICSRESETSTATUSPROC mgfe_glGetGraphicsResetStatus;
#define glGetGraphicsResetStatus mgfe_glGetGraphicsResetStatus
typedef void (GLAPIENTRY *PFNGLGETNCOMPRESSEDTEXIMAGEPROC)(GLenum target, GLint lod, GLsizei bufSize, void *pixels);
extern PFNGLGETNCOMPRESSEDTEXIMAGEPROC mgfe_glGetnCompressedTexImage;
#define glGetnCompressedTexImage mgfe_glGetnCompressedTexImage
typedef void (GLAPIENTRY *PFNGLGETNTEXIMAGEPROC)(GLenum target, GLint level, GLenum format, GLenum type, GLsizei bufSize, void *pixels);
extern PFNGLGETNTEXIMAGEPROC mgfe_glGetnTexImage;
#define glGetnTexImage mgfe_glGetnTexImage
typedef void (GLAPIENTRY *PFNGLGETNUNIFORMDVPROC)(GLuint program, GLint location, GLsizei bufSize, GLdouble *params);
extern PFNGLGETNUNIFORMDVPROC mgfe_glGetnUniformdv;
#define glGetnUniformdv mgfe_glGetnUniformdv
typedef void (GLAPIENTRY *PFNGLGETNUNIFORMFVPROC)(GLuint program, GLint location, GLsizei bufSize, GLfloat *params);
extern PFNGLGETNUNIFORMFVPROC mgfe_glGetnUniformfv;
#define glGetnUniformfv mgfe_glGetnUniformfv
typedef void (GLAPIENTRY *PFNGLGETNUNIFORMIVPROC)(GLuint program, GLint location, GLsizei bufSize, GLint *params);
extern PFNGLGETNUNIFORMIVPROC mgfe_glGetnUniformiv;
#define glGetnUniformiv mgfe_glGetnUniformiv
typedef void (GLAPIENTRY *PFNGLGETNUNIFORMUIVPROC)(GLuint program, GLint location, GLsizei bufSize, GLuint *params);
extern PFNGLGETNUNIFORMUIVPROC mgfe_glGetnUniformuiv;
#define glGetnUniformuiv mgfe_glGetnUniformuiv
typedef void (GLAPIENTRY *PFNGLREADNPIXELSPROC)(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, GLsizei bufSize, void *data);
extern PFNGLREADNPIXELSPROC mgfe_glReadnPixels;
#define glReadnPixels mgfe_glReadnPixels
typedef void (GLAPIENTRY *PFNGLTEXTUREBARRIERPROC)(void);
extern PFNGLTEXTUREBARRIERPROC mgfe_glTextureBarrier;
#define glTextureBarrier mgfe_glTextureBarrier

/* ---- GL 4.6 (SPIR-V, indirect count, polygon offset clamp, anisotropic filtering) ---- */
typedef void (GLAPIENTRY *PFNGLSPECIALIZESHADERPROC)(GLuint shader, const GLchar *pEntryPoint, GLuint numSpecializationConstants, const GLuint *pConstantIndex, const GLuint *pConstantValue);
extern PFNGLSPECIALIZESHADERPROC mgfe_glSpecializeShader;
#define glSpecializeShader mgfe_glSpecializeShader
typedef void (GLAPIENTRY *PFNGLMULTIDRAWARRAYSINDIRECTCOUNTPROC)(GLenum mode, const void *indirect, GLintptr drawcount, GLsizei maxdrawcount, GLsizei stride);
extern PFNGLMULTIDRAWARRAYSINDIRECTCOUNTPROC mgfe_glMultiDrawArraysIndirectCount;
#define glMultiDrawArraysIndirectCount mgfe_glMultiDrawArraysIndirectCount
typedef void (GLAPIENTRY *PFNGLMULTIDRAWELEMENTSINDIRECTCOUNTPROC)(GLenum mode, GLenum type, const void *indirect, GLintptr drawcount, GLsizei maxdrawcount, GLsizei stride);
extern PFNGLMULTIDRAWELEMENTSINDIRECTCOUNTPROC mgfe_glMultiDrawElementsIndirectCount;
#define glMultiDrawElementsIndirectCount mgfe_glMultiDrawElementsIndirectCount
typedef void (GLAPIENTRY *PFNGLPOLYGONOFFSETCLAMPPROC)(GLfloat factor, GLfloat units, GLfloat clamp);
extern PFNGLPOLYGONOFFSETCLAMPPROC mgfe_glPolygonOffsetClamp;
#define glPolygonOffsetClamp mgfe_glPolygonOffsetClamp

/* ============================================================================================== loader === */
/* Load every entry point. Call once with the context current (platform_win32.c does this in plat_init).
 * Returns true when all functions up to GL 4.3 were found. Safe to call again (e.g. after re-creating the context). */
bool gl_load(void);
/* Space-separated list of the functions that failed to load, each with its GL version, e.g.
 * "glSpecializeShader(4.6)"; "" when everything loaded, or the reason gl_load failed early. */
const char *gl_missing(void);
/* Number of entry points gl_load resolved, and the total in the table. */
int gl_loaded_count(void);
int gl_total_count(void);
/* Version of the current context as reported by GL_VERSION (valid after gl_load). */
bool gl_version_at_least(int major, int minor);
/* true if the driver advertises the extension (glGetStringi(GL_EXTENSIONS, i)); not cached, call at start-up. */
bool gl_has_extension(const char *name);

#ifdef __cplusplus
}
#endif

#endif /* MGFE_GL_H */
