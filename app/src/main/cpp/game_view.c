#include "game_view.h"

#include <GLES2/gl2.h>
#include <android/log.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define LOG_TAG "KnightForge"
#define PI_F 3.14159265358979323846f
#define MESH_VERTEX_CAPACITY 4096u
#define UI_VERTEX_CAPACITY 32768u
#define BOARD_SURFACE 0.10f

#if defined(__GNUC__)
#define UNUSED_PARAMETER __attribute__((unused))
#else
#define UNUSED_PARAMETER
#endif

typedef struct {
    GLfloat position[3];
    GLfloat normal[3];
    GLfloat color[4];
} Vertex;

typedef struct {
    Vertex vertices[MESH_VERTEX_CAPACITY];
    size_t count;
} Mesh;

typedef struct {
    float x;
    float y;
    float z;
} Vec3;

typedef float Mat4[16];

typedef struct {
    GLuint program;
    GLint position_attribute;
    GLint normal_attribute;
    GLint color_attribute;
    GLint model_uniform;
    GLint view_projection_uniform;
    GLint color_uniform;
    GLint lighting_uniform;
    GLint vertex_colors_uniform;
} ShaderProgram;

typedef struct {
    int board_x;
    int board_y;
    int board_size;
    float short_side;
    float margin;
    float button_y;
    float button_height;
    float second_row_y;
    float second_row_height;
    float gap;
    float button_width;
    float half_gap;
    float half_width;
    float promo_y;
} UiLayout;

static ShaderProgram g_shader;
static Mesh g_cube_mesh;
static Mesh g_cylinder_mesh;
static Mesh g_taper_mesh;
static Mesh g_cone_mesh;
static Mesh g_sphere_mesh;
static Mesh g_ring_mesh;
static Vertex g_ui_vertices[UI_VERTEX_CAPACITY];
static size_t g_ui_vertex_count;
static bool g_view_ready;

static const char *VERTEX_SHADER_SOURCE =
    "attribute vec3 aPosition;\n"
    "attribute vec3 aNormal;\n"
    "attribute vec4 aVertexColor;\n"
    "uniform mat4 uModel;\n"
    "uniform mat4 uViewProjection;\n"
    "uniform vec4 uColor;\n"
    "uniform float uLighting;\n"
    "uniform float uVertexColors;\n"
    "varying vec3 vNormal;\n"
    "varying vec4 vColor;\n"
    "varying float vLighting;\n"
    "void main() {\n"
    "  vec4 worldPosition = uModel * vec4(aPosition, 1.0);\n"
    "  gl_Position = uViewProjection * worldPosition;\n"
    "  vNormal = normalize(mat3(uModel) * aNormal);\n"
    "  vColor = mix(uColor, aVertexColor, uVertexColors);\n"
    "  vLighting = uLighting;\n"
    "}\n";

static const char *FRAGMENT_SHADER_SOURCE =
    "precision mediump float;\n"
    "uniform vec3 uLightDirection;\n"
    "varying vec3 vNormal;\n"
    "varying vec4 vColor;\n"
    "varying float vLighting;\n"
    "void main() {\n"
    "  float diffuse = max(dot(normalize(vNormal), normalize(uLightDirection)), 0.0);\n"
    "  float shade = mix(1.0, 0.48 + 0.66 * diffuse, vLighting);\n"
    "  gl_FragColor = vec4(vColor.rgb * shade, vColor.a);\n"
    "}\n";

static const GLfloat LIGHT_DIRECTION[3] = {-0.42f, 0.83f, 0.47f};

static Vec3 vec3_subtract(Vec3 a, Vec3 b) {
    Vec3 result = {a.x - b.x, a.y - b.y, a.z - b.z};
    return result;
}

static Vec3 vec3_cross(Vec3 a, Vec3 b) {
    Vec3 result = {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
    return result;
}

static float vec3_dot(Vec3 a, Vec3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

static Vec3 vec3_normalize(Vec3 value) {
    const float length = sqrtf(vec3_dot(value, value));
    if (length <= 0.000001f) {
        Vec3 zero = {0.0f, 0.0f, 0.0f};
        return zero;
    }
    const float reciprocal = 1.0f / length;
    Vec3 result = {value.x * reciprocal, value.y * reciprocal, value.z * reciprocal};
    return result;
}

static void mat4_identity(Mat4 result) {
    memset(result, 0, sizeof(Mat4));
    result[0] = 1.0f;
    result[5] = 1.0f;
    result[10] = 1.0f;
    result[15] = 1.0f;
}

static void mat4_multiply(Mat4 result, const Mat4 a, const Mat4 b) {
    Mat4 temporary;
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            temporary[column * 4 + row] =
                a[0 * 4 + row] * b[column * 4 + 0] +
                a[1 * 4 + row] * b[column * 4 + 1] +
                a[2 * 4 + row] * b[column * 4 + 2] +
                a[3 * 4 + row] * b[column * 4 + 3];
        }
    }
    memcpy(result, temporary, sizeof(temporary));
}

static void mat4_translation(Mat4 result, float x, float y, float z) {
    mat4_identity(result);
    result[12] = x;
    result[13] = y;
    result[14] = z;
}

static void mat4_scale(Mat4 result, float x, float y, float z) {
    mat4_identity(result);
    result[0] = x;
    result[5] = y;
    result[10] = z;
}

static void mat4_perspective(Mat4 result, float vertical_fov_degrees,
                             float aspect, float near_plane, float far_plane) {
    memset(result, 0, sizeof(Mat4));
    const float radians = vertical_fov_degrees * (PI_F / 180.0f);
    const float focal_length = 1.0f / tanf(radians * 0.5f);
    result[0] = focal_length / aspect;
    result[5] = focal_length;
    result[10] = (far_plane + near_plane) / (near_plane - far_plane);
    result[11] = -1.0f;
    result[14] = (2.0f * far_plane * near_plane) / (near_plane - far_plane);
}

static void mat4_look_at(Mat4 result, Vec3 eye, Vec3 center, Vec3 up) {
    const Vec3 forward = vec3_normalize(vec3_subtract(center, eye));
    const Vec3 side = vec3_normalize(vec3_cross(forward, up));
    const Vec3 corrected_up = vec3_cross(side, forward);
    mat4_identity(result);

    result[0] = side.x;
    result[4] = side.y;
    result[8] = side.z;
    result[1] = corrected_up.x;
    result[5] = corrected_up.y;
    result[9] = corrected_up.z;
    result[2] = -forward.x;
    result[6] = -forward.y;
    result[10] = -forward.z;
    result[12] = -vec3_dot(side, eye);
    result[13] = -vec3_dot(corrected_up, eye);
    result[14] = vec3_dot(forward, eye);
}

static bool mat4_invert(Mat4 result, const Mat4 matrix) {
    float augmented[4][8];
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            augmented[row][column] = matrix[column * 4 + row];
            augmented[row][column + 4] = row == column ? 1.0f : 0.0f;
        }
    }

    for (int pivot_column = 0; pivot_column < 4; ++pivot_column) {
        int pivot_row = pivot_column;
        float pivot_magnitude = fabsf(augmented[pivot_row][pivot_column]);
        for (int row = pivot_column + 1; row < 4; ++row) {
            const float magnitude = fabsf(augmented[row][pivot_column]);
            if (magnitude > pivot_magnitude) {
                pivot_magnitude = magnitude;
                pivot_row = row;
            }
        }
        if (pivot_magnitude < 0.000001f) {
            return false;
        }
        if (pivot_row != pivot_column) {
            for (int column = 0; column < 8; ++column) {
                const float swap = augmented[pivot_column][column];
                augmented[pivot_column][column] = augmented[pivot_row][column];
                augmented[pivot_row][column] = swap;
            }
        }

        const float divisor = augmented[pivot_column][pivot_column];
        for (int column = 0; column < 8; ++column) {
            augmented[pivot_column][column] /= divisor;
        }
        for (int row = 0; row < 4; ++row) {
            if (row == pivot_column) {
                continue;
            }
            const float factor = augmented[row][pivot_column];
            for (int column = 0; column < 8; ++column) {
                augmented[row][column] -= factor * augmented[pivot_column][column];
            }
        }
    }

    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            result[column * 4 + row] = augmented[row][column + 4];
        }
    }
    return true;
}

static void mat4_transform_vec4(const Mat4 matrix, const float input[4],
                                float output[4]) {
    for (int row = 0; row < 4; ++row) {
        output[row] = matrix[0 * 4 + row] * input[0] +
                      matrix[1 * 4 + row] * input[1] +
                      matrix[2 * 4 + row] * input[2] +
                      matrix[3 * 4 + row] * input[3];
    }
}

static void make_camera_matrices(bool flipped, Mat4 view_projection) {
    Mat4 projection;
    Mat4 view;
    const Vec3 eye = {0.0f, 9.4f, flipped ? 10.0f : -10.0f};
    const Vec3 center = {0.0f, 0.34f, 0.0f};
    const Vec3 up = {0.0f, 1.0f, 0.0f};
    mat4_perspective(projection, 48.0f, 1.0f, 0.1f, 40.0f);
    mat4_look_at(view, eye, center, up);
    mat4_multiply(view_projection, projection, view);
}

static void board_viewport(int width, int height, int *x, int *y, int *size) {
    if (width <= 0 || height <= 0) {
        if (x != NULL) {
            *x = 0;
        }
        if (y != NULL) {
            *y = 0;
        }
        if (size != NULL) {
            *size = 0;
        }
        return;
    }
    const int view_size = width < height ? width : height;
    const int vertical_space = height - view_size;
    const int upward_bias = (int)lroundf((float)vertical_space * 0.20f);
    if (x != NULL) {
        *x = (width - view_size) / 2;
    }
    if (y != NULL) {
        *y = vertical_space / 2 + upward_bias;
    }
    if (size != NULL) {
        *size = view_size;
    }
}

static bool make_ui_layout(int width, int height, UiLayout *layout) {
    if (layout == NULL || width <= 0 || height <= 0) {
        return false;
    }
    memset(layout, 0, sizeof(*layout));
    board_viewport(width, height, &layout->board_x, &layout->board_y,
                   &layout->board_size);
    layout->short_side = (float)(width < height ? width : height);
    layout->margin = fmaxf(14.0f, layout->short_side * 0.045f);
    layout->button_y = fmaxf(38.0f, layout->short_side * 0.075f);
    layout->button_height = 47.0f;
    layout->second_row_height = 36.0f;
    layout->gap = 8.0f;
    layout->second_row_y = layout->button_y + layout->button_height + layout->gap;
    layout->button_width = ((float)width - 2.0f * layout->margin -
                            2.0f * layout->gap) / 3.0f;
    layout->half_gap = 8.0f;
    layout->half_width = ((float)width - 2.0f * layout->margin -
                          layout->half_gap) / 2.0f;
    layout->promo_y = (float)layout->board_y +
        fmaxf(20.0f, layout->short_side * 0.028f);
    return layout->button_width > 0.0f && layout->half_width > 0.0f;
}

static void mesh_add_vertex(Mesh *mesh, float x, float y, float z,
                            float nx, float ny, float nz) {
    if (mesh == NULL || mesh->count >= MESH_VERTEX_CAPACITY) {
        return;
    }
    Vertex *vertex = &mesh->vertices[mesh->count++];
    vertex->position[0] = x;
    vertex->position[1] = y;
    vertex->position[2] = z;
    vertex->normal[0] = nx;
    vertex->normal[1] = ny;
    vertex->normal[2] = nz;
    vertex->color[0] = 1.0f;
    vertex->color[1] = 1.0f;
    vertex->color[2] = 1.0f;
    vertex->color[3] = 1.0f;
}

static void mesh_add_triangle(Mesh *mesh,
                              const float a[3], const float normal_a[3],
                              const float b[3], const float normal_b[3],
                              const float c[3], const float normal_c[3]) {
    if (mesh == NULL || mesh->count + 3u > MESH_VERTEX_CAPACITY) {
        return;
    }
    mesh_add_vertex(mesh, a[0], a[1], a[2], normal_a[0], normal_a[1], normal_a[2]);
    mesh_add_vertex(mesh, b[0], b[1], b[2], normal_b[0], normal_b[1], normal_b[2]);
    mesh_add_vertex(mesh, c[0], c[1], c[2], normal_c[0], normal_c[1], normal_c[2]);
}

static void mesh_add_flat_quad(Mesh *mesh, const float corners[4][3],
                               const float normal[3]) {
    mesh_add_triangle(mesh, corners[0], normal, corners[1], normal,
                      corners[2], normal);
    mesh_add_triangle(mesh, corners[0], normal, corners[2], normal,
                      corners[3], normal);
}

static void build_cube_mesh(Mesh *mesh) {
    static const float faces[6][4][3] = {
        {{-0.5f,  0.5f,  0.5f}, { 0.5f,  0.5f,  0.5f},
         { 0.5f,  0.5f, -0.5f}, {-0.5f,  0.5f, -0.5f}},
        {{-0.5f, -0.5f, -0.5f}, { 0.5f, -0.5f, -0.5f},
         { 0.5f, -0.5f,  0.5f}, {-0.5f, -0.5f,  0.5f}},
        {{ 0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f, -0.5f},
         { 0.5f,  0.5f, -0.5f}, { 0.5f,  0.5f,  0.5f}},
        {{-0.5f, -0.5f, -0.5f}, {-0.5f, -0.5f,  0.5f},
         {-0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f, -0.5f}},
        {{-0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f,  0.5f},
         { 0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f,  0.5f}},
        {{ 0.5f, -0.5f, -0.5f}, {-0.5f, -0.5f, -0.5f},
         {-0.5f,  0.5f, -0.5f}, { 0.5f,  0.5f, -0.5f}}
    };
    static const float normals[6][3] = {
        {0.0f, 1.0f, 0.0f}, {0.0f, -1.0f, 0.0f},
        {1.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, -1.0f}
    };
    memset(mesh, 0, sizeof(*mesh));
    for (size_t face = 0; face < 6u; ++face) {
        mesh_add_flat_quad(mesh, faces[face], normals[face]);
    }
}

static void build_lathe_mesh(Mesh *mesh, float bottom_radius,
                             float top_radius, int segments) {
    memset(mesh, 0, sizeof(*mesh));
    if (segments < 3) {
        return;
    }
    const float slope = bottom_radius - top_radius;
    const float normal_scale = 1.0f / sqrtf(1.0f + slope * slope);
    for (int segment = 0; segment < segments; ++segment) {
        const float angle_a = 2.0f * PI_F * (float)segment / (float)segments;
        const float angle_b = 2.0f * PI_F * (float)(segment + 1) / (float)segments;
        const float cosine_a = cosf(angle_a);
        const float sine_a = sinf(angle_a);
        const float cosine_b = cosf(angle_b);
        const float sine_b = sinf(angle_b);
        const float bottom_a[3] = {bottom_radius * cosine_a, 0.0f,
                                   bottom_radius * sine_a};
        const float bottom_b[3] = {bottom_radius * cosine_b, 0.0f,
                                   bottom_radius * sine_b};
        const float top_a[3] = {top_radius * cosine_a, 1.0f,
                                top_radius * sine_a};
        const float top_b[3] = {top_radius * cosine_b, 1.0f,
                                top_radius * sine_b};
        const float normal_a[3] = {cosine_a * normal_scale,
                                   slope * normal_scale,
                                   sine_a * normal_scale};
        const float normal_b[3] = {cosine_b * normal_scale,
                                   slope * normal_scale,
                                   sine_b * normal_scale};
        mesh_add_triangle(mesh, bottom_a, normal_a, bottom_b, normal_b,
                          top_b, normal_b);
        mesh_add_triangle(mesh, bottom_a, normal_a, top_b, normal_b,
                          top_a, normal_a);

        const float bottom_center[3] = {0.0f, 0.0f, 0.0f};
        const float bottom_normal[3] = {0.0f, -1.0f, 0.0f};
        mesh_add_triangle(mesh, bottom_center, bottom_normal, bottom_b,
                          bottom_normal, bottom_a, bottom_normal);
        const float top_center[3] = {0.0f, 1.0f, 0.0f};
        const float top_normal[3] = {0.0f, 1.0f, 0.0f};
        mesh_add_triangle(mesh, top_center, top_normal, top_a, top_normal,
                          top_b, top_normal);
    }
}

static void build_sphere_mesh(Mesh *mesh) {
    const int latitude_segments = 14;
    const int longitude_segments = 22;
    memset(mesh, 0, sizeof(*mesh));
    for (int latitude = 0; latitude < latitude_segments; ++latitude) {
        const float phi_a = -0.5f * PI_F + PI_F *
            (float)latitude / (float)latitude_segments;
        const float phi_b = -0.5f * PI_F + PI_F *
            (float)(latitude + 1) / (float)latitude_segments;
        for (int longitude = 0; longitude < longitude_segments; ++longitude) {
            const float theta_a = 2.0f * PI_F *
                (float)longitude / (float)longitude_segments;
            const float theta_b = 2.0f * PI_F *
                (float)(longitude + 1) / (float)longitude_segments;
            const float points[4][3] = {
                {0.5f * cosf(phi_a) * cosf(theta_a), 0.5f * sinf(phi_a),
                 0.5f * cosf(phi_a) * sinf(theta_a)},
                {0.5f * cosf(phi_a) * cosf(theta_b), 0.5f * sinf(phi_a),
                 0.5f * cosf(phi_a) * sinf(theta_b)},
                {0.5f * cosf(phi_b) * cosf(theta_b), 0.5f * sinf(phi_b),
                 0.5f * cosf(phi_b) * sinf(theta_b)},
                {0.5f * cosf(phi_b) * cosf(theta_a), 0.5f * sinf(phi_b),
                 0.5f * cosf(phi_b) * sinf(theta_a)}
            };
            float normals[4][3];
            for (int point = 0; point < 4; ++point) {
                normals[point][0] = points[point][0] * 2.0f;
                normals[point][1] = points[point][1] * 2.0f;
                normals[point][2] = points[point][2] * 2.0f;
            }
            mesh_add_triangle(mesh, points[0], normals[0], points[1], normals[1],
                              points[2], normals[2]);
            mesh_add_triangle(mesh, points[0], normals[0], points[2], normals[2],
                              points[3], normals[3]);
        }
    }
}

static void build_ring_mesh(Mesh *mesh) {
    const int segments = 32;
    const float inner_radius = 0.36f;
    const float outer_radius = 0.50f;
    const float normal[3] = {0.0f, 1.0f, 0.0f};
    memset(mesh, 0, sizeof(*mesh));
    for (int segment = 0; segment < segments; ++segment) {
        const float a = 2.0f * PI_F * (float)segment / (float)segments;
        const float b = 2.0f * PI_F * (float)(segment + 1) / (float)segments;
        const float points[4][3] = {
            {inner_radius * cosf(a), 0.0f, inner_radius * sinf(a)},
            {outer_radius * cosf(a), 0.0f, outer_radius * sinf(a)},
            {outer_radius * cosf(b), 0.0f, outer_radius * sinf(b)},
            {inner_radius * cosf(b), 0.0f, inner_radius * sinf(b)}
        };
        mesh_add_triangle(mesh, points[0], normal, points[1], normal,
                          points[2], normal);
        mesh_add_triangle(mesh, points[0], normal, points[2], normal,
                          points[3], normal);
    }
}

static GLuint compile_shader(GLenum type, const char *source) {
    const GLuint shader = glCreateShader(type);
    if (shader == 0u) {
        return 0u;
    }
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled != GL_TRUE) {
        char log[1024];
        GLsizei length = 0;
        glGetShaderInfoLog(shader, (GLsizei)sizeof(log), &length, log);
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Shader compilation failed: %.*s", (int)length, log);
        glDeleteShader(shader);
        return 0u;
    }
    return shader;
}

bool view_initialize(void) {
    const GLuint vertex_shader = compile_shader(GL_VERTEX_SHADER,
                                               VERTEX_SHADER_SOURCE);
    const GLuint fragment_shader = compile_shader(GL_FRAGMENT_SHADER,
                                                  FRAGMENT_SHADER_SOURCE);
    if (vertex_shader == 0u || fragment_shader == 0u) {
        if (vertex_shader != 0u) {
            glDeleteShader(vertex_shader);
        }
        if (fragment_shader != 0u) {
            glDeleteShader(fragment_shader);
        }
        return false;
    }

    const GLuint program = glCreateProgram();
    if (program == 0u) {
        glDeleteShader(vertex_shader);
        glDeleteShader(fragment_shader);
        return false;
    }
    glAttachShader(program, vertex_shader);
    glAttachShader(program, fragment_shader);
    glBindAttribLocation(program, 0u, "aPosition");
    glBindAttribLocation(program, 1u, "aNormal");
    glBindAttribLocation(program, 2u, "aVertexColor");
    glLinkProgram(program);
    glDeleteShader(vertex_shader);
    glDeleteShader(fragment_shader);

    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE) {
        char log[1024];
        GLsizei length = 0;
        glGetProgramInfoLog(program, (GLsizei)sizeof(log), &length, log);
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Shader program link failed: %.*s", (int)length, log);
        glDeleteProgram(program);
        return false;
    }

    g_shader.program = program;
    g_shader.position_attribute = glGetAttribLocation(program, "aPosition");
    g_shader.normal_attribute = glGetAttribLocation(program, "aNormal");
    g_shader.color_attribute = glGetAttribLocation(program, "aVertexColor");
    g_shader.model_uniform = glGetUniformLocation(program, "uModel");
    g_shader.view_projection_uniform = glGetUniformLocation(program,
                                                             "uViewProjection");
    g_shader.color_uniform = glGetUniformLocation(program, "uColor");
    g_shader.lighting_uniform = glGetUniformLocation(program, "uLighting");
    g_shader.vertex_colors_uniform = glGetUniformLocation(program, "uVertexColors");
    const GLint light_uniform = glGetUniformLocation(program, "uLightDirection");
    if (g_shader.position_attribute < 0 || g_shader.normal_attribute < 0 ||
        g_shader.color_attribute < 0 || g_shader.model_uniform < 0 ||
        g_shader.view_projection_uniform < 0 || g_shader.color_uniform < 0 ||
        g_shader.lighting_uniform < 0 || g_shader.vertex_colors_uniform < 0 ||
        light_uniform < 0) {
        glDeleteProgram(program);
        memset(&g_shader, 0, sizeof(g_shader));
        return false;
    }

    glUseProgram(program);
    glUniform3fv(light_uniform, 1, LIGHT_DIRECTION);
    build_cube_mesh(&g_cube_mesh);
    build_lathe_mesh(&g_cylinder_mesh, 0.5f, 0.5f, 24);
    build_lathe_mesh(&g_taper_mesh, 0.5f, 0.30f, 24);
    build_lathe_mesh(&g_cone_mesh, 0.5f, 0.08f, 24);
    build_sphere_mesh(&g_sphere_mesh);
    build_ring_mesh(&g_ring_mesh);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    g_view_ready = true;
    return true;
}

void view_destroy(void) {
    if (g_shader.program != 0u) {
        glDeleteProgram(g_shader.program);
    }
    memset(&g_shader, 0, sizeof(g_shader));
    g_view_ready = false;
}

static void set_model_matrix(const Mat4 model) {
    glUniformMatrix4fv(g_shader.model_uniform, 1, GL_FALSE, model);
}

static void set_color(const GLfloat color[4]) {
    glUniform4fv(g_shader.color_uniform, 1, color);
}

static void draw_mesh(const Mesh *mesh, const Mat4 model,
                      const GLfloat color[4], bool lit) {
    if (mesh == NULL || mesh->count == 0u) {
        return;
    }
    set_model_matrix(model);
    set_color(color);
    glUniform1f(g_shader.lighting_uniform, lit ? 1.0f : 0.0f);
    glUniform1f(g_shader.vertex_colors_uniform, 0.0f);
    glVertexAttribPointer((GLuint)g_shader.position_attribute, 3, GL_FLOAT,
                          GL_FALSE, (GLsizei)sizeof(Vertex),
                          mesh->vertices[0].position);
    glVertexAttribPointer((GLuint)g_shader.normal_attribute, 3, GL_FLOAT,
                          GL_FALSE, (GLsizei)sizeof(Vertex),
                          mesh->vertices[0].normal);
    glVertexAttribPointer((GLuint)g_shader.color_attribute, 4, GL_FLOAT,
                          GL_FALSE, (GLsizei)sizeof(Vertex),
                          mesh->vertices[0].color);
    glEnableVertexAttribArray((GLuint)g_shader.position_attribute);
    glEnableVertexAttribArray((GLuint)g_shader.normal_attribute);
    glEnableVertexAttribArray((GLuint)g_shader.color_attribute);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)mesh->count);
}

static void make_model_matrix(Mat4 model, float x, float y, float z,
                              float sx, float sy, float sz) {
    Mat4 translation;
    Mat4 scale;
    mat4_translation(translation, x, y, z);
    mat4_scale(scale, sx, sy, sz);
    mat4_multiply(model, translation, scale);
}

static void draw_cube(float x, float y, float z,
                      float sx, float sy, float sz,
                      const GLfloat color[4]) {
    Mat4 model;
    make_model_matrix(model, x, y, z, sx, sy, sz);
    draw_mesh(&g_cube_mesh, model, color, true);
}

static void draw_cylinder(float x, float y, float z,
                          float diameter, float height,
                          const GLfloat color[4]) {
    Mat4 translation;
    Mat4 scale;
    Mat4 model;
    mat4_translation(translation, x, y, z);
    mat4_scale(scale, diameter, height, diameter);
    mat4_multiply(model, translation, scale);
    draw_mesh(&g_cylinder_mesh, model, color, true);
}

static void draw_taper(float x, float y, float z,
                       float diameter, float height,
                       const GLfloat color[4]) {
    Mat4 translation;
    Mat4 scale;
    Mat4 model;
    mat4_translation(translation, x, y, z);
    mat4_scale(scale, diameter, height, diameter);
    mat4_multiply(model, translation, scale);
    draw_mesh(&g_taper_mesh, model, color, true);
}

static void draw_cone(float x, float y, float z,
                      float diameter, float height,
                      const GLfloat color[4]) {
    Mat4 translation;
    Mat4 scale;
    Mat4 model;
    mat4_translation(translation, x, y, z);
    mat4_scale(scale, diameter, height, diameter);
    mat4_multiply(model, translation, scale);
    draw_mesh(&g_cone_mesh, model, color, true);
}

static void draw_sphere(float x, float y, float z,
                        float sx, float sy, float sz,
                        const GLfloat color[4]) {
    Mat4 model;
    make_model_matrix(model, x, y, z, sx, sy, sz);
    draw_mesh(&g_sphere_mesh, model, color, true);
}

static void draw_ring(float x, float y, float z, float diameter,
                      const GLfloat color[4]) {
    Mat4 translation;
    Mat4 scale;
    Mat4 model;
    mat4_translation(translation, x, y, z);
    mat4_scale(scale, diameter, 1.0f, diameter);
    mat4_multiply(model, translation, scale);
    draw_mesh(&g_ring_mesh, model, color, true);
}

static void board_world_position(int square, float *x, float *z) {
    const int file = square & 7;
    const int rank = square >> 3;
    *x = 3.5f - (float)file;
    *z = (float)rank - 3.5f;
}

static int king_square_for_side(const ChessPosition *position, int side) {
    if (position == NULL) {
        return -1;
    }
    const int8_t king = (int8_t)(side * CHESS_KING);
    for (int square = 0; square < CHESS_BOARD_SQUARES; ++square) {
        if (position->board[square] == king) {
            return square;
        }
    }
    return -1;
}

static bool move_targets_square(const GameViewState *state, int square,
                                bool *is_capture) {
    if (state == NULL || state->position == NULL || state->legal_moves == NULL) {
        return false;
    }
    for (size_t i = 0; i < state->legal_move_count; ++i) {
        const ChessMove *move = &state->legal_moves[i];
        if ((int)move->to == square) {
            const int target_piece = state->position->board[square];
            *is_capture = target_piece != CHESS_EMPTY ||
                          (move->flags & CHESS_MOVE_EN_PASSANT) != 0u;
            return true;
        }
    }
    return false;
}

static void draw_board(const GameViewState *state) {
    static const GLfloat board_base[4] = {0.075f, 0.105f, 0.13f, 1.0f};
    static const GLfloat frame_gold[4] = {0.66f, 0.45f, 0.21f, 1.0f};
    static const GLfloat light_square[4] = {0.84f, 0.77f, 0.64f, 1.0f};
    static const GLfloat dark_square[4] = {0.25f, 0.37f, 0.36f, 1.0f};
    static const GLfloat selected_square[4] = {0.28f, 0.66f, 0.55f, 1.0f};
    static const GLfloat recent_light[4] = {0.77f, 0.68f, 0.43f, 1.0f};
    static const GLfloat recent_dark[4] = {0.44f, 0.51f, 0.34f, 1.0f};
    static const GLfloat check_light[4] = {0.79f, 0.30f, 0.27f, 1.0f};
    static const GLfloat check_dark[4] = {0.58f, 0.20f, 0.20f, 1.0f};
    static const GLfloat legal_dot[4] = {0.19f, 0.35f, 0.29f, 1.0f};
    static const GLfloat capture_ring[4] = {0.80f, 0.45f, 0.28f, 1.0f};

    draw_cube(0.0f, -0.085f, 0.0f, 8.42f, 0.20f, 8.42f, board_base);
    draw_cube(0.0f, 0.005f, -4.10f, 8.30f, 0.045f, 0.12f, frame_gold);
    draw_cube(0.0f, 0.005f, 4.10f, 8.30f, 0.045f, 0.12f, frame_gold);
    draw_cube(-4.10f, 0.005f, 0.0f, 0.12f, 0.045f, 8.30f, frame_gold);
    draw_cube(4.10f, 0.005f, 0.0f, 0.12f, 0.045f, 8.30f, frame_gold);

    int checked_king = -1;
    if (state != NULL && state->position != NULL &&
        (state->status == CHESS_STATUS_CHECK ||
         state->status == CHESS_STATUS_CHECKMATE)) {
        checked_king = king_square_for_side(state->position,
                                            state->position->side_to_move);
    }

    for (int rank = 0; rank < 8; ++rank) {
        for (int file = 0; file < 8; ++file) {
            const int square = rank * 8 + file;
            const float x = 3.5f - (float)file;
            const float z = (float)rank - 3.5f;
            const bool light = ((file + rank) & 1) != 0;
            const GLfloat *color = light ? light_square : dark_square;
            if (state != NULL) {
                if (square == checked_king) {
                    color = light ? check_light : check_dark;
                } else if (square == state->selected_square) {
                    color = selected_square;
                } else if (square == state->last_from || square == state->last_to) {
                    color = light ? recent_light : recent_dark;
                }
            }
            draw_cube(x, 0.05f, z, 0.99f, 0.10f, 0.99f, color);
        }
    }

    if (state != NULL && state->selected_square >= 0) {
        bool drawn[CHESS_BOARD_SQUARES] = {false};
        for (size_t i = 0; i < state->legal_move_count; ++i) {
            const int target = state->legal_moves[i].to;
            if (target < 0 || target >= CHESS_BOARD_SQUARES || drawn[target]) {
                continue;
            }
            drawn[target] = true;
            bool capture = false;
            (void)move_targets_square(state, target, &capture);
            float x;
            float z;
            board_world_position(target, &x, &z);
            if (capture) {
                draw_ring(x, BOARD_SURFACE + 0.055f, z, 0.86f, capture_ring);
            } else {
                draw_cylinder(x, BOARD_SURFACE + 0.052f, z,
                              0.21f, 0.025f, legal_dot);
            }
        }
    }
}

static void draw_piece(int piece, int square) {
    static const GLfloat light_body[4] = {0.91f, 0.86f, 0.74f, 1.0f};
    static const GLfloat dark_body[4] = {0.15f, 0.21f, 0.28f, 1.0f};
    static const GLfloat light_accent[4] = {0.61f, 0.42f, 0.20f, 1.0f};
    static const GLfloat dark_accent[4] = {0.72f, 0.54f, 0.30f, 1.0f};
    const int side = piece > 0 ? CHESS_WHITE : CHESS_BLACK;
    const int type = piece < 0 ? -piece : piece;
    const float x = 3.5f - (float)(square & 7);
    const float z = (float)(square >> 3) - 3.5f;
    const float base = BOARD_SURFACE;
    const GLfloat *body = side == CHESS_WHITE ? light_body : dark_body;
    const GLfloat *accent = side == CHESS_WHITE ? light_accent : dark_accent;

    draw_cylinder(x, base, z, 0.76f, 0.12f, accent);
    draw_cylinder(x, base + 0.12f, z, 0.62f, 0.09f, body);
    draw_cylinder(x, base + 0.21f, z, 0.48f, 0.065f, accent);
    const float stem = base + 0.275f;

    switch (type) {
        case CHESS_PAWN:
            draw_taper(x, stem, z, 0.45f, 0.34f, body);
            draw_cylinder(x, stem + 0.34f, z, 0.39f, 0.065f, accent);
            draw_sphere(x, stem + 0.49f, z, 0.31f, 0.31f, 0.31f, body);
            break;

        case CHESS_KNIGHT: {
            const float direction = side == CHESS_WHITE ? 1.0f : -1.0f;
            draw_taper(x, stem, z, 0.47f, 0.38f, body);
            draw_sphere(x, stem + 0.52f, z, 0.44f, 0.38f, 0.40f, body);
            draw_sphere(x, stem + 0.73f, z + direction * 0.08f,
                        0.31f, 0.38f, 0.30f, body);
            draw_sphere(x, stem + 0.70f, z + direction * 0.22f,
                        0.22f, 0.16f, 0.27f, body);
            draw_cone(x - 0.10f, stem + 0.90f, z + direction * 0.04f,
                      0.11f, 0.20f, accent);
            draw_cone(x + 0.10f, stem + 0.90f, z + direction * 0.04f,
                      0.11f, 0.20f, accent);
            draw_sphere(x - 0.105f, stem + 0.70f, z + direction * 0.218f,
                        0.055f, 0.055f, 0.045f, accent);
            draw_sphere(x + 0.105f, stem + 0.70f, z + direction * 0.218f,
                        0.055f, 0.055f, 0.045f, accent);
            break;
        }

        case CHESS_BISHOP:
            draw_taper(x, stem, z, 0.46f, 0.46f, body);
            draw_sphere(x, stem + 0.49f, z, 0.27f, 0.27f, 0.27f, accent);
            draw_cone(x, stem + 0.62f, z, 0.38f, 0.43f, body);
            draw_sphere(x, stem + 1.02f, z, 0.12f, 0.12f, 0.12f, accent);
            break;

        case CHESS_ROOK:
            draw_cylinder(x, stem, z, 0.42f, 0.40f, body);
            draw_cylinder(x, stem + 0.40f, z, 0.59f, 0.15f, accent);
            draw_cylinder(x, stem + 0.55f, z, 0.48f, 0.10f, body);
            for (int crenel = 0; crenel < 4; ++crenel) {
                const float angle = 0.25f * PI_F +
                    (0.5f * PI_F * (float)crenel);
                draw_cube(x + 0.22f * cosf(angle), stem + 0.69f,
                          z + 0.22f * sinf(angle), 0.16f, 0.17f, 0.16f,
                          accent);
            }
            break;

        case CHESS_QUEEN:
            draw_taper(x, stem, z, 0.47f, 0.48f, body);
            draw_cylinder(x, stem + 0.48f, z, 0.45f, 0.085f, accent);
            draw_sphere(x, stem + 0.66f, z, 0.34f, 0.23f, 0.34f, body);
            draw_cone(x, stem + 0.76f, z, 0.42f, 0.32f, accent);
            for (int point = 0; point < 5; ++point) {
                const float angle = 2.0f * PI_F * (float)point / 5.0f;
                draw_sphere(x + 0.19f * cosf(angle), stem + 1.08f,
                            z + 0.19f * sinf(angle), 0.105f, 0.105f,
                            0.105f, body);
            }
            break;

        case CHESS_KING:
            draw_taper(x, stem, z, 0.48f, 0.49f, body);
            draw_cylinder(x, stem + 0.49f, z, 0.45f, 0.09f, accent);
            draw_sphere(x, stem + 0.68f, z, 0.31f, 0.25f, 0.31f, body);
            draw_cylinder(x, stem + 0.81f, z, 0.105f, 0.30f, accent);
            draw_cylinder(x, stem + 0.91f, z, 0.30f, 0.09f, accent);
            break;

        default:
            break;
    }
}

static void draw_pieces(const GameViewState *state) {
    if (state == NULL || state->position == NULL) {
        return;
    }
    for (int square = 0; square < CHESS_BOARD_SQUARES; ++square) {
        const int piece = state->position->board[square];
        if (piece != CHESS_EMPTY) {
            draw_piece(piece, square);
        }
    }
}

static void ui_begin(void) {
    g_ui_vertex_count = 0u;
}

static void ui_add_rect(float x, float y, float width, float height,
                        const GLfloat color[4]) {
    if (g_ui_vertex_count + 6u > UI_VERTEX_CAPACITY || width <= 0.0f ||
        height <= 0.0f) {
        return;
    }
    const float left = x;
    const float right = x + width;
    const float bottom = y;
    const float top = y + height;
    const float corners[6][3] = {
        {left, bottom, 0.0f}, {right, bottom, 0.0f}, {right, top, 0.0f},
        {left, bottom, 0.0f}, {right, top, 0.0f}, {left, top, 0.0f}
    };
    for (int vertex_index = 0; vertex_index < 6; ++vertex_index) {
        Vertex *vertex = &g_ui_vertices[g_ui_vertex_count++];
        memcpy(vertex->position, corners[vertex_index], sizeof(vertex->position));
        vertex->normal[0] = 0.0f;
        vertex->normal[1] = 0.0f;
        vertex->normal[2] = 1.0f;
        vertex->color[0] = color[0];
        vertex->color[1] = color[1];
        vertex->color[2] = color[2];
        vertex->color[3] = color[3];
    }
}

static void ui_text(const char *text, float x, float y, float unit,
                    const GLfloat color[4]);

static const uint8_t *font_glyph(char character) {
    static const uint8_t glyphs[42][7] = {
        {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30},
        {15,16,16,16,16,16,15}, {30,17,17,17,17,17,30},
        {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
        {15,16,16,23,17,17,15}, {17,17,17,31,17,17,17},
        {14,4,4,4,4,4,14}, {7,2,2,2,18,18,12},
        {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
        {17,27,21,21,17,17,17}, {17,25,21,19,17,17,17},
        {14,17,17,17,17,17,14}, {30,17,17,30,16,16,16},
        {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
        {15,16,16,14,1,1,30}, {31,4,4,4,4,4,4},
        {17,17,17,17,17,17,14}, {17,17,17,17,17,10,4},
        {17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
        {17,17,10,4,4,4,4}, {31,1,2,4,8,16,31},
        {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14},
        {14,17,1,2,4,8,31}, {30,1,1,14,1,1,30},
        {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
        {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8},
        {14,17,17,14,17,17,14}, {14,17,17,15,1,1,14},
        {0,0,0,31,0,0,0}, {0,4,4,0,4,4,0},
        {0,0,0,0,0,12,12}, {1,2,2,4,8,8,16},
        {14,17,1,2,4,0,4}, {4,4,31,4,31,4,4}
    };
    if (character >= 'a' && character <= 'z') {
        character = (char)(character - 'a' + 'A');
    }
    if (character >= 'A' && character <= 'Z') {
        return glyphs[(unsigned)(character - 'A')];
    }
    if (character >= '0' && character <= '9') {
        return glyphs[26u + (unsigned)(character - '0')];
    }
    switch (character) {
        case '-': return glyphs[36];
        case ':': return glyphs[37];
        case '.': return glyphs[38];
        case '/': return glyphs[39];
        case '?': return glyphs[40];
        case '+': return glyphs[41];
        default: return NULL;
    }
}

static float ui_text_width(const char *text, float unit) {
    if (text == NULL || *text == '\0') {
        return 0.0f;
    }
    const size_t length = strlen(text);
    return (float)length * 6.0f * unit - unit;
}

static void ui_text(const char *text, float x, float y, float unit,
                    const GLfloat color[4]) {
    if (text == NULL || unit <= 0.0f) {
        return;
    }
    const size_t length = strlen(text);
    for (size_t character_index = 0; character_index < length; ++character_index) {
        const uint8_t *glyph = font_glyph(text[character_index]);
        if (glyph != NULL) {
            for (int row = 0; row < 7; ++row) {
                for (int column = 0; column < 5; ++column) {
                    const unsigned shift = (unsigned)(4 - column);
                    if ((glyph[row] & (uint8_t)(1u << shift)) != 0u) {
                        ui_add_rect(x + ((float)character_index * 6.0f +
                                         (float)column) * unit,
                                    y + (float)(6 - row) * unit,
                                    unit * 0.78f, unit * 0.78f, color);
                    }
                }
            }
        }
    }
}

static void ui_centered_text(const char *text, float center_x, float y,
                             float unit, const GLfloat color[4]) {
    ui_text(text, center_x - ui_text_width(text, unit) * 0.5f,
            y, unit, color);
}

static void ui_button(float x, float y, float width, float height,
                      const char *label, bool primary, float unit) {
    static const GLfloat button_border[4] = {0.43f, 0.34f, 0.22f, 1.0f};
    static const GLfloat button_fill[4] = {0.095f, 0.14f, 0.18f, 1.0f};
    static const GLfloat button_primary_fill[4] = {0.27f, 0.20f, 0.10f, 1.0f};
    static const GLfloat button_label[4] = {0.90f, 0.84f, 0.72f, 1.0f};
    static const GLfloat button_accent[4] = {0.83f, 0.62f, 0.30f, 1.0f};
    ui_add_rect(x, y, width, height, button_border);
    ui_add_rect(x + 1.0f, y + 1.0f, width - 2.0f, height - 2.0f,
                primary ? button_primary_fill : button_fill);
    ui_add_rect(x + 1.0f, y + height - 3.0f, width - 2.0f, 2.0f,
                button_accent);
    const float text_width = fmaxf(1.0f, width - 12.0f);
    const float label_unit = fminf(unit, text_width /
        fmaxf(1.0f, ui_text_width(label, 1.0f)));
    const float label_height = 6.78f * label_unit;
    ui_centered_text(label, x + width * 0.5f,
                     y + (height - label_height) * 0.5f,
                     label_unit, button_label);
}

static void get_status_text(const GameViewState *state,
                            char *headline, size_t headline_capacity,
                            char *detail, size_t detail_capacity) {
    if (state == NULL || state->position == NULL) {
        (void)snprintf(headline, headline_capacity, "%s", "CHOOSE YOUR GAME");
        (void)snprintf(detail, detail_capacity, "%s", "LOCAL BOTS / ONLINE CHESS");
        return;
    }
    const int side_to_move = state->position->side_to_move;
    if (state->menu_screen == VIEW_SCREEN_MAIN) {
        (void)snprintf(headline, headline_capacity, "%s", "CHOOSE YOUR GAME");
        if (state->account_username[0] != '\0') {
            (void)snprintf(detail, detail_capacity, "SIGNED IN: %.24s",
                           state->account_username);
        } else {
            (void)snprintf(detail, detail_capacity, "%s",
                           "LOCAL BOTS / DAILY PUZZLES");
        }
        return;
    }
    if (state->menu_screen == VIEW_SCREEN_BOT_LEVELS && !state->bot_game) {
        (void)snprintf(headline, headline_capacity, "%s", "STOCKFISH BOT LEVELS");
        (void)snprintf(detail, detail_capacity, "%s",
                       state->bot_ready ? "UCI ELO: 1320 TO 3190"
                           : (state->bot_failed ? "STOCKFISH UNAVAILABLE"
                                                : "ENGINE PREPARING"));
        return;
    }
    if (state->menu_screen == VIEW_SCREEN_PUZZLES && !state->puzzle_game) {
        if (state->online_state == ONLINE_CONNECTING) {
            (void)snprintf(headline, headline_capacity, "%s", "LOADING PUZZLES");
        } else {
            (void)snprintf(headline, headline_capacity, "%s", "DAILY PUZZLES");
        }
        if (state->account_username[0] != '\0') {
            (void)snprintf(detail, detail_capacity, "SOLVES TODAY: %d / %d",
                           state->puzzles_used, state->puzzles_limit);
        } else {
            (void)snprintf(detail, detail_capacity, "%s",
                           state->message[0] != '\0'
                               ? state->message : "SIGN IN REQUIRED");
        }
        return;
    }
    switch (state->online_state) {
        case ONLINE_LOBBY:
            if (state->menu_screen == VIEW_SCREEN_ONLINE) {
                (void)snprintf(headline, headline_capacity, "%s", "ONLINE CHESS");
                (void)snprintf(detail, detail_capacity, "%s",
                               state->server_url[0] == '\0'
                                   ? "SET HTTPS SERVER URL" : "CREATE OR JOIN A GAME");
            } else {
                (void)snprintf(headline, headline_capacity, "%s", "KNIGHT FORGE");
                (void)snprintf(detail, detail_capacity, "%s", "CHOOSE A GAME MODE");
            }
            return;
        case ONLINE_CONNECTING:
            (void)snprintf(headline, headline_capacity, "%s",
                           state->menu_screen == VIEW_SCREEN_PUZZLES
                               ? "LOADING DAILY PUZZLE" : "CONNECTING TO SERVER");
            (void)snprintf(detail, detail_capacity, "%s",
                           state->message[0] != '\0'
                               ? state->message : "PLEASE WAIT");
            return;
        case ONLINE_WAITING:
            (void)snprintf(headline, headline_capacity, "%s", "WAITING FOR OPPONENT");
            (void)snprintf(detail, detail_capacity, "ROOM CODE: %.8s",
                           state->room_code[0] != '\0' ? state->room_code : "--------");
            return;
        case ONLINE_ERROR:
            (void)snprintf(headline, headline_capacity, "%s",
                           state->menu_screen == VIEW_SCREEN_PUZZLES
                               ? "PUZZLE ACCOUNT" : "SERVER CONNECTION");
            (void)snprintf(detail, detail_capacity, "%s",
                           state->message[0] != '\0'
                               ? state->message : "CHECK SERVER SETTINGS");
            return;
        case ONLINE_ACTIVE:
            if (state->bot_game) {
                if (state->status == CHESS_STATUS_CHECKMATE ||
                    state->status == CHESS_STATUS_STALEMATE ||
                    state->status == CHESS_STATUS_DRAW_FIFTY_MOVE ||
                    state->status == CHESS_STATUS_DRAW_MATERIAL) {
                    if (state->result == 2) {
                        (void)snprintf(headline, headline_capacity, "%s", "DRAW");
                    } else {
                        (void)snprintf(headline, headline_capacity, "%s",
                                       state->result == state->local_side
                                           ? "YOU WIN" : "YOU LOSE");
                    }
                } else if (state->bot_thinking) {
                    (void)snprintf(headline, headline_capacity, "%s", "STOCKFISH THINKING");
                } else if (state->status == CHESS_STATUS_CHECK) {
                    (void)snprintf(headline, headline_capacity, "%s",
                                   side_to_move == state->local_side
                                       ? "YOUR KING IN CHECK" : "BOT KING IN CHECK");
                } else {
                    (void)snprintf(headline, headline_capacity, "%s",
                                   side_to_move == state->local_side
                                       ? "YOUR TURN" : "STOCKFISH TURN");
                }
                (void)snprintf(detail, detail_capacity, "STOCKFISH %d UCI ELO",
                               state->bot_elo);
                return;
            }
            if (state->puzzle_game) {
                if (state->puzzle_solved) {
                    (void)snprintf(headline, headline_capacity, "%s", "PUZZLE SOLVED");
                } else if (state->move_pending) {
                    (void)snprintf(headline, headline_capacity, "%s", "CHECKING MOVE");
                } else if (state->status == CHESS_STATUS_CHECK) {
                    (void)snprintf(headline, headline_capacity, "%s", "FIND THE TACTIC");
                } else {
                    (void)snprintf(headline, headline_capacity, "PUZZLE RATING %d",
                                   state->puzzle_rating);
                }
                (void)snprintf(detail, detail_capacity, "SOLVES TODAY: %d / %d",
                               state->puzzles_used, state->puzzles_limit);
                return;
            }
            if (state->repetition_draw) {
                (void)snprintf(headline, headline_capacity, "%s", "DRAW BY REPETITION");
                (void)snprintf(detail, detail_capacity, "ROOM: %.8s", state->room_code);
            } else if (state->status == CHESS_STATUS_CHECKMATE ||
                       state->status == CHESS_STATUS_STALEMATE ||
                       state->status == CHESS_STATUS_DRAW_FIFTY_MOVE ||
                       state->status == CHESS_STATUS_DRAW_MATERIAL) {
                if (state->result == 2 || state->status != CHESS_STATUS_CHECKMATE) {
                    (void)snprintf(headline, headline_capacity, "%s", "DRAW");
                } else {
                    (void)snprintf(headline, headline_capacity, "%s",
                                   state->result == state->local_side
                                       ? "YOU WIN" : "YOU LOSE");
                }
                (void)snprintf(detail, detail_capacity, "ROOM: %.8s", state->room_code);
            } else if (state->status == CHESS_STATUS_CHECK) {
                (void)snprintf(headline, headline_capacity, "%s",
                               side_to_move == state->local_side
                                   ? "YOUR KING IN CHECK" : "OPPONENT IN CHECK");
                (void)snprintf(detail, detail_capacity, "%s",
                               state->message[0] != '\0'
                                   ? state->message : "YOUR KING IS CHECKED");
            } else if (state->move_pending) {
                (void)snprintf(headline, headline_capacity, "%s", "MOVE PENDING");
                (void)snprintf(detail, detail_capacity, "%s",
                               state->message[0] != '\0'
                                   ? state->message : "WAIT FOR SERVER");
            } else {
                (void)snprintf(headline, headline_capacity, "%s",
                               side_to_move == state->local_side
                                   ? "YOUR TURN" : "OPPONENTS TURN");
                if (state->message[0] != '\0') {
                    (void)snprintf(detail, detail_capacity, "%s", state->message);
                } else {
                    (void)snprintf(detail, detail_capacity, "ROOM: %.8s",
                                   state->room_code);
                }
            }
            return;
        case ONLINE_FINISHED:
            if (state->result == 2) {
                (void)snprintf(headline, headline_capacity, "%s", "DRAW");
            } else if (state->result == state->local_side) {
                (void)snprintf(headline, headline_capacity, "%s", "YOU WIN");
            } else if (state->result == -state->local_side) {
                (void)snprintf(headline, headline_capacity, "%s", "YOU LOSE");
            } else {
                (void)snprintf(headline, headline_capacity, "%s", "GAME FINISHED");
            }
            if (state->bot_game) {
                (void)snprintf(detail, detail_capacity, "STOCKFISH %d UCI ELO",
                               state->bot_elo);
            } else if (state->puzzle_game) {
                (void)snprintf(detail, detail_capacity, "SOLVES TODAY: %d / %d",
                               state->puzzles_used, state->puzzles_limit);
            } else {
                (void)snprintf(detail, detail_capacity, "ROOM: %.8s", state->room_code);
            }
            return;
        default:
            break;
    }
}

static void draw_ui(const GameViewState *state, int width, int height,
                    const UiLayout *layout) {
    static const GLfloat panel_fill[4] = {0.075f, 0.105f, 0.135f, 1.0f};
    static const GLfloat panel_border[4] = {0.27f, 0.32f, 0.34f, 1.0f};
    static const GLfloat gold[4] = {0.88f, 0.67f, 0.34f, 1.0f};
    static const GLfloat title_white[4] = {0.94f, 0.90f, 0.82f, 1.0f};
    static const GLfloat subtitle_color[4] = {0.57f, 0.68f, 0.69f, 1.0f};
    static const GLfloat hint_color[4] = {0.65f, 0.72f, 0.72f, 1.0f};
    static const GLfloat promo_background[4] = {0.07f, 0.10f, 0.13f, 1.0f};
    const float short_side = layout->short_side;
    const float center_x = (float)width * 0.5f;
    const float margin = layout->margin;
    const float content_width = (float)width - 2.0f * margin;
    const float title_unit = fminf(fmaxf(2.3f, short_side * 0.0075f),
        content_width / fmaxf(1.0f, (float)strlen("KNIGHT FORGE") * 6.0f));
    const float subtitle_unit = fminf(fmaxf(1.7f, short_side * 0.0044f),
        content_width / fmaxf(1.0f, (float)strlen("PRIVATE ROOMS / QUICK MATCH") * 6.0f));
    const float status_unit = fmaxf(1.8f, short_side * 0.0064f);
    const float small_unit = fmaxf(1.5f, short_side * 0.0045f);
    const float button_unit = fmaxf(1.8f, short_side * 0.0063f);
    const int screen = state != NULL ? state->menu_screen : VIEW_SCREEN_MAIN;
    char headline[48];
    char detail[48];
    get_status_text(state, headline, sizeof(headline), detail, sizeof(detail));

    const char *subtitle = "LOCAL BOTS / ONLINE CHESS";
    if (state != NULL && state->bot_game) {
        subtitle = "STOCKFISH ON DEVICE";
    } else if (state != NULL && state->puzzle_game) {
        subtitle = "TACTICS / DAILY PUZZLES";
    } else if (screen == VIEW_SCREEN_ONLINE) {
        subtitle = "PRIVATE ROOMS / QUICK MATCH";
    }
    const float title_height = 6.78f * title_unit;
    const float subtitle_height = 6.78f * subtitle_unit;
    const float header_top = fmaxf(14.0f, short_side * 0.024f);
    const float title_subtitle_gap = fmaxf(8.0f, short_side * 0.014f);
    const float subtitle_card_gap = fmaxf(10.0f, short_side * 0.018f);
    const float subtitle_top = header_top + title_height + title_subtitle_gap;
    const float card_top = subtitle_top + subtitle_height + subtitle_card_gap;
    const float card_width = content_width;
    const float card_text_width = fmaxf(1.0f, card_width - 26.0f);
    const float headline_unit = fminf(status_unit,
        card_text_width / fmaxf(1.0f, (float)strlen(headline) * 6.0f));
    const float detail_unit = fminf(small_unit,
        card_text_width / fmaxf(1.0f, (float)strlen(detail) * 6.0f));
    const float headline_height = 6.78f * headline_unit;
    const float detail_height = 6.78f * detail_unit;
    const float card_padding_top = 8.0f;
    const float card_padding_bottom = 8.0f;
    const float card_line_gap = 6.0f;
    const float card_height = card_padding_top + headline_height + card_line_gap +
                              detail_height + card_padding_bottom;
    const float card_x = margin;
    const float card_y = (float)height - card_top - card_height;

    ui_begin();
    ui_text("KNIGHT FORGE", margin, (float)height - header_top - title_height,
            title_unit, title_white);
    ui_text(subtitle, margin,
            (float)height - subtitle_top - subtitle_height,
            subtitle_unit, subtitle_color);
    ui_add_rect(margin,
                (float)height - (subtitle_top + subtitle_height + 7.0f),
                32.0f, 2.0f, gold);
    ui_add_rect(card_x, card_y, card_width, card_height, panel_border);
    ui_add_rect(card_x + 1.0f, card_y + 1.0f,
                card_width - 2.0f, card_height - 2.0f, panel_fill);
    ui_add_rect(card_x + 1.0f, card_y + 1.0f, 3.0f,
                card_height - 2.0f, gold);
    ui_centered_text(headline, center_x,
                     card_y + card_height - card_padding_top - headline_height,
                     headline_unit, title_white);
    ui_centered_text(detail, center_x, card_y + card_padding_bottom,
                     detail_unit, subtitle_color);

    const char *hint = "CHOOSE A GAME MODE ABOVE";
    if (state != NULL) {
        if (state->bot_game) {
            hint = state->bot_thinking
                ? "STOCKFISH SEARCHES LOCALLY ON DEVICE"
                : (state->bot_ready ? "TAP A PIECE THEN A LEGAL SQUARE"
                                    : "WAITING FOR ENGINE SETUP");
        } else if (state->puzzle_game) {
            hint = state->puzzle_solved
                ? "TAP NEXT FOR ANOTHER DAILY PUZZLE"
                : (state->move_pending ? "SERVER IS CHECKING YOUR MOVE"
                                       : "FIND THE BEST TACTICAL MOVE");
        } else if (screen == VIEW_SCREEN_BOT_LEVELS) {
            hint = state->bot_failed
                ? "STOCKFISH UNAVAILABLE - RESTART APP"
                : "STOCKFISH UCI ELO SETTINGS - DEVICE SPEED VARIES";
        } else if (screen == VIEW_SCREEN_PUZZLES) {
            if (state->message[0] != '\0' &&
                strcmp(state->message, "SIGN IN REQUIRED") != 0) {
                hint = state->message;
            } else if (state->account_username[0] != '\0') {
                hint = "TAP NEXT TO LOAD A DAILY PUZZLE";
            } else {
                hint = "SIGN IN BELOW TO START DAILY PUZZLES";
            }
        } else if (screen == VIEW_SCREEN_ONLINE) {
            switch (state->online_state) {
                case ONLINE_CONNECTING: hint = "CONTACTING THE ONLINE SERVER"; break;
                case ONLINE_WAITING: hint = "SHARE THE ROOM CODE WITH A FRIEND"; break;
                case ONLINE_ACTIVE:
                    hint = state->move_pending
                        ? "WAIT FOR SERVER CONFIRMATION"
                        : (state->position != NULL &&
                           state->position->side_to_move == state->local_side
                            ? "TAP PIECE THEN A LEGAL SQUARE"
                            : "WAIT FOR THE OTHER PLAYER");
                    break;
                case ONLINE_FINISHED: hint = "LEAVE TO RETURN TO THE MENU"; break;
                case ONLINE_ERROR: hint = "CHECK HTTPS URL OR TRY AGAIN"; break;
                case ONLINE_LOBBY:
                default:
                    hint = state->server_url[0] == '\0'
                        ? "SET HTTPS SERVER BEFORE PLAYING"
                        : "CREATE A ROOM OR FIND AN OPPONENT";
                    break;
            }
        }
        if (state->pending_promotion) {
            hint = "CHOOSE YOUR PROMOTION PIECE";
        } else if (state->selected_square >= 0) {
            hint = "CHOOSE A GLOWING SQUARE";
        }
    }
    const float hint_unit = fminf(small_unit,
        content_width / fmaxf(1.0f, (float)strlen(hint) * 6.0f));
    const float hint_height = 6.78f * hint_unit;
    const float board_front_y = (float)layout->board_y + short_side * 0.16f;
    const float controls_top_y = layout->second_row_y + layout->second_row_height;
    const float hint_space = board_front_y - controls_top_y;
    if (hint_space >= hint_height + 20.0f) {
        const float hint_center_y = (board_front_y + controls_top_y) * 0.5f;
        ui_centered_text(hint, center_x, hint_center_y - hint_height * 0.5f,
                         hint_unit, hint_color);
    }

    const float button_y = layout->button_y;
    const float button_height = layout->button_height;
    const float second_row_y = layout->second_row_y;
    const float second_row_height = layout->second_row_height;
    const float gap = layout->gap;
    const float button_width = layout->button_width;
    const float half_gap = layout->half_gap;
    const float half_width = layout->half_width;
    const bool online_lobby = state != NULL && screen == VIEW_SCREEN_ONLINE &&
        (state->online_state == ONLINE_LOBBY || state->online_state == ONLINE_ERROR);
    const bool waiting = state != NULL && screen == VIEW_SCREEN_ONLINE &&
        (state->online_state == ONLINE_CONNECTING ||
         state->online_state == ONLINE_WAITING);

    if (screen == VIEW_SCREEN_MAIN) {
        ui_button(margin, button_y, button_width, button_height,
                  "BOT", true, button_unit);
        ui_button(margin + button_width + gap, button_y, button_width,
                  button_height, "PUZZLES", false, button_unit);
        ui_button(margin + 2.0f * (button_width + gap), button_y,
                  button_width, button_height, "ONLINE", false, button_unit);
        ui_button(margin, second_row_y, half_width, second_row_height,
                  "SERVER", false, small_unit);
        ui_button(margin + half_width + half_gap, second_row_y,
                  half_width, second_row_height,
                  state != NULL && state->account_username[0] != '\0'
                      ? "ACCOUNT" : "SIGN IN", false, small_unit);
    } else if (screen == VIEW_SCREEN_BOT_LEVELS &&
               (state == NULL || !state->bot_game)) {
        const char *bottom_row[3] = {"1700", "1320", "BACK"};
        const char *top_row[3] = {"3190 MAX", "2700", "2200"};
        for (int index = 0; index < 3; ++index) {
            const float x = margin + (float)index * (button_width + gap);
            ui_button(x, button_y, button_width, button_height,
                      bottom_row[index], index == 0, button_unit);
            ui_button(x, second_row_y, button_width, second_row_height,
                      top_row[index], index == 0, small_unit);
        }
    } else if (screen == VIEW_SCREEN_PUZZLES) {
        if (state != NULL && state->puzzle_game) {
            ui_button(margin, button_y, button_width, button_height,
                      "BACK", false, button_unit);
            ui_button(margin + button_width + gap, button_y, button_width,
                      button_height, "FLIP", false, button_unit);
            ui_button(margin + 2.0f * (button_width + gap), button_y,
                      button_width, button_height, "NEXT", true, button_unit);
            const float account_width = fminf(220.0f, (float)width - 2.0f * margin);
            ui_button(center_x - account_width * 0.5f, second_row_y,
                      account_width, second_row_height, "ACCOUNT", false, small_unit);
        } else {
            ui_button(margin, button_y, button_width, button_height,
                      "BACK", false, button_unit);
            ui_button(margin + button_width + gap, button_y, button_width,
                      button_height, "NEXT", true, button_unit);
            ui_button(margin + 2.0f * (button_width + gap), button_y,
                      button_width, button_height, "ACCOUNT", false, button_unit);
            const float settings_width = fminf(220.0f, (float)width - 2.0f * margin);
            ui_button(center_x - settings_width * 0.5f, second_row_y,
                      settings_width, second_row_height, "SERVER SETTINGS", false,
                      small_unit);
        }
    } else if (screen == VIEW_SCREEN_ONLINE) {
        const char *button_one = online_lobby ? "CREATE" : (waiting ? "CANCEL" : "LEAVE");
        const char *button_two = online_lobby ? "JOIN" : "FLIP";
        const char *button_three = online_lobby ? "QUICK" : "SYNC";
        ui_button(margin, button_y, button_width, button_height,
                  button_one, true, button_unit);
        ui_button(margin + button_width + gap, button_y, button_width,
                  button_height, button_two, false, button_unit);
        ui_button(margin + 2.0f * (button_width + gap), button_y,
                  button_width, button_height, button_three, false, button_unit);
        if (online_lobby) {
            ui_button(margin, second_row_y, half_width, second_row_height,
                      "BACK", false, small_unit);
            ui_button(margin + half_width + half_gap, second_row_y,
                      half_width, second_row_height, "SERVER SETTINGS", false,
                      small_unit);
        } else if (state != NULL && state->online_state == ONLINE_ACTIVE) {
            const float voice_width = fminf(180.0f, (float)width - 2.0f * margin);
            const char *voice_label = "MUTED / CONNECTING";
            if (state->voice_unavailable) {
                voice_label = "VOICE OFF";
            } else if (state->voice_mic_unavailable) {
                voice_label = "MIC UNAVAILABLE";
            } else if (state->voice_permission_denied) {
                voice_label = state->voice_connected ? "READY / ALLOW MIC" : "ALLOW MIC";
            } else if (state->voice_connected) {
                voice_label = state->voice_muted ? "CONNECTED / MUTED" : "LIVE / CONNECTED";
            } else if (state->voice_reconnecting) {
                voice_label = "RECONNECTING";
            } else if (state->voice_disconnected) {
                voice_label = "DISCONNECTED";
            } else if (!state->voice_muted) {
                voice_label = "LIVE / WAITING";
            }
            ui_button(center_x - voice_width * 0.5f, second_row_y,
                      voice_width, second_row_height, voice_label,
                      state->voice_connected, small_unit);
        }
    } else if (state != NULL && state->bot_game) {
        ui_button(margin, button_y, button_width, button_height,
                  "MENU", true, button_unit);
        ui_button(margin + button_width + gap, button_y, button_width,
                  button_height, "FLIP", false, button_unit);
        ui_button(margin + 2.0f * (button_width + gap), button_y,
                  button_width, button_height, "NEW BOT", false, button_unit);
    }

    if (state != NULL && state->pending_promotion) {
        const float panel_x = margin;
        const float panel_y = layout->promo_y;
        const float panel_width = (float)width - 2.0f * margin;
        const float panel_height = 100.0f;
        ui_add_rect(panel_x, panel_y, panel_width, panel_height, gold);
        ui_add_rect(panel_x + 1.0f, panel_y + 1.0f,
                    panel_width - 2.0f, panel_height - 2.0f,
                    promo_background);
        ui_centered_text("PROMOTE TO", center_x, panel_y + 75.0f,
                         small_unit, gold);
        const char *labels[4] = {"Q", "R", "B", "N"};
        const float promo_gap = 6.0f;
        const float promo_width = (panel_width - 18.0f -
                                   3.0f * promo_gap) / 4.0f;
        for (int item = 0; item < 4; ++item) {
            const float x = panel_x + 9.0f +
                (float)item * (promo_width + promo_gap);
            ui_button(x, panel_y + 12.0f, promo_width, 46.0f,
                      labels[item], item == 0, button_unit);
        }
    }

    glUseProgram(g_shader.program);
    Mat4 ui_projection;
    Mat4 identity;
    memset(ui_projection, 0, sizeof(ui_projection));
    ui_projection[0] = 2.0f / (float)width;
    ui_projection[5] = 2.0f / (float)height;
    ui_projection[10] = -1.0f;
    ui_projection[12] = -1.0f;
    ui_projection[13] = -1.0f;
    ui_projection[15] = 1.0f;
    mat4_identity(identity);
    glUniformMatrix4fv(g_shader.view_projection_uniform, 1, GL_FALSE,
                       ui_projection);
    set_model_matrix(identity);
    static const GLfloat white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    set_color(white);
    glUniform1f(g_shader.lighting_uniform, 0.0f);
    glUniform1f(g_shader.vertex_colors_uniform, 1.0f);
    glVertexAttribPointer((GLuint)g_shader.position_attribute, 3, GL_FLOAT,
                          GL_FALSE, (GLsizei)sizeof(Vertex),
                          g_ui_vertices[0].position);
    glVertexAttribPointer((GLuint)g_shader.normal_attribute, 3, GL_FLOAT,
                          GL_FALSE, (GLsizei)sizeof(Vertex),
                          g_ui_vertices[0].normal);
    glVertexAttribPointer((GLuint)g_shader.color_attribute, 4, GL_FLOAT,
                          GL_FALSE, (GLsizei)sizeof(Vertex),
                          g_ui_vertices[0].color);
    glEnableVertexAttribArray((GLuint)g_shader.position_attribute);
    glEnableVertexAttribArray((GLuint)g_shader.normal_attribute);
    glEnableVertexAttribArray((GLuint)g_shader.color_attribute);
    if (g_ui_vertex_count > 0u) {
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)g_ui_vertex_count);
    }
}

void view_render(const GameViewState *state, int width, int height) {
    UiLayout layout;
    if (!g_view_ready || !make_ui_layout(width, height, &layout)) {
        return;
    }
    glClearColor(0.035f, 0.055f, 0.075f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glViewport(layout.board_x, layout.board_y,
               layout.board_size, layout.board_size);
    glEnable(GL_DEPTH_TEST);
    glUseProgram(g_shader.program);

    Mat4 view_projection;
    make_camera_matrices(state != NULL && state->flipped, view_projection);
    glUniformMatrix4fv(g_shader.view_projection_uniform, 1, GL_FALSE,
                       view_projection);
    Mat4 identity;
    mat4_identity(identity);
    set_model_matrix(identity);
    static const GLfloat background[4] = {0.035f, 0.055f, 0.075f, 1.0f};
    set_color(background);
    glUniform1f(g_shader.lighting_uniform, 0.0f);

    draw_board(state);
    draw_pieces(state);

    glDisable(GL_DEPTH_TEST);
    glViewport(0, 0, width, height);
    draw_ui(state, width, height, &layout);
}

ViewTap view_hit_test(float x, float y_from_top, int width, int height,
                      bool promotion_visible, const GameViewState *state) {
    UiLayout layout;
    if (!make_ui_layout(width, height, &layout)) {
        return VIEW_TAP_NONE;
    }
    const float y = (float)height - y_from_top;
    const float margin = layout.margin;
    const float button_y = layout.button_y;
    const float button_height = layout.button_height;
    const float second_row_y = layout.second_row_y;
    const float second_row_height = layout.second_row_height;
    const float gap = layout.gap;
    const float button_width = layout.button_width;
    const float half_gap = layout.half_gap;
    const float half_width = layout.half_width;
    const int screen = state != NULL ? state->menu_screen : VIEW_SCREEN_MAIN;
    const int online_state = state != NULL ? state->online_state : ONLINE_LOBBY;
    const bool bot_game = state != NULL && state->bot_game;
    const bool puzzle_game = state != NULL && state->puzzle_game;
    const bool online_lobby = screen == VIEW_SCREEN_ONLINE &&
        (online_state == ONLINE_LOBBY || online_state == ONLINE_ERROR);
    const bool waiting = online_state == ONLINE_CONNECTING ||
                         online_state == ONLINE_WAITING;

    if (y >= button_y && y <= button_y + button_height) {
        int index = -1;
        for (int item = 0; item < 3; ++item) {
            const float left = margin + (float)item * (button_width + gap);
            if (x >= left && x <= left + button_width) {
                index = item;
                break;
            }
        }
        if (index >= 0) {
            if (screen == VIEW_SCREEN_MAIN) {
                static const ViewTap taps[3] = {
                    VIEW_TAP_BOT_MENU, VIEW_TAP_PUZZLES, VIEW_TAP_ONLINE
                };
                return taps[index];
            }
            if (screen == VIEW_SCREEN_BOT_LEVELS && !bot_game) {
                static const ViewTap bottom_row[3] = {
                    VIEW_TAP_BOT_1700, VIEW_TAP_BOT_1320, VIEW_TAP_BACK
                };
                return bottom_row[index];
            }
            if (screen == VIEW_SCREEN_BOT_LEVELS && bot_game) {
                static const ViewTap taps[3] = {
                    VIEW_TAP_BACK, VIEW_TAP_FLIP, VIEW_TAP_BOT_MENU
                };
                return taps[index];
            }
            if (screen == VIEW_SCREEN_PUZZLES) {
                if (puzzle_game) {
                    static const ViewTap taps[3] = {
                        VIEW_TAP_BACK, VIEW_TAP_FLIP, VIEW_TAP_PUZZLE_NEXT
                    };
                    return taps[index];
                }
                static const ViewTap taps[3] = {
                    VIEW_TAP_BACK, VIEW_TAP_PUZZLE_NEXT, VIEW_TAP_ACCOUNT
                };
                return taps[index];
            }
            if (screen == VIEW_SCREEN_ONLINE) {
                if (online_lobby) {
                    static const ViewTap taps[3] = {
                        VIEW_TAP_CREATE_ROOM, VIEW_TAP_JOIN_ROOM,
                        VIEW_TAP_QUICK_MATCH
                    };
                    return taps[index];
                }
                if (index == 0) {
                    return waiting ? VIEW_TAP_CANCEL_SESSION : VIEW_TAP_LEAVE_SESSION;
                }
                return index == 1 ? VIEW_TAP_FLIP : VIEW_TAP_SYNC;
            }
        }
    }

    if (y >= second_row_y && y <= second_row_y + second_row_height) {
        if (screen == VIEW_SCREEN_MAIN) {
            if (x >= margin && x <= margin + half_width) {
                return VIEW_TAP_SERVER_SETTINGS;
            }
            if (x >= margin + half_width + half_gap &&
                x <= margin + 2.0f * half_width + half_gap) {
                return VIEW_TAP_ACCOUNT;
            }
        } else if (screen == VIEW_SCREEN_BOT_LEVELS && !bot_game) {
            for (int item = 0; item < 3; ++item) {
                const float left = margin + (float)item * (button_width + gap);
                if (x >= left && x <= left + button_width) {
                    static const ViewTap taps[3] = {
                        VIEW_TAP_BOT_3190, VIEW_TAP_BOT_2700, VIEW_TAP_BOT_2200
                    };
                    return taps[item];
                }
            }
        } else if (screen == VIEW_SCREEN_PUZZLES) {
            if (puzzle_game) {
                const float account_width = fminf(220.0f,
                                                   (float)width - 2.0f * margin);
                const float left = ((float)width - account_width) * 0.5f;
                if (x >= left && x <= left + account_width) {
                    return VIEW_TAP_ACCOUNT;
                }
            } else {
                const float settings_width = fminf(220.0f,
                                                   (float)width - 2.0f * margin);
                const float left = ((float)width - settings_width) * 0.5f;
                if (x >= left && x <= left + settings_width) {
                    return VIEW_TAP_SERVER_SETTINGS;
                }
            }
        } else if (screen == VIEW_SCREEN_ONLINE && online_lobby) {
            if (x >= margin && x <= margin + half_width) {
                return VIEW_TAP_BACK;
            }
            if (x >= margin + half_width + half_gap &&
                x <= margin + 2.0f * half_width + half_gap) {
                return VIEW_TAP_SERVER_SETTINGS;
            }
        } else if (screen == VIEW_SCREEN_ONLINE &&
                   online_state == ONLINE_ACTIVE && !bot_game && !puzzle_game) {
            const float voice_width = fminf(180.0f,
                                             (float)width - 2.0f * margin);
            const float left = ((float)width - voice_width) * 0.5f;
            if (x >= left && x <= left + voice_width) {
                return VIEW_TAP_VOICE;
            }
        }
    }

    if (promotion_visible) {
        const float panel_x = margin;
        const float panel_y = layout.promo_y;
        const float panel_width = (float)width - 2.0f * margin;
        const float promo_gap = 6.0f;
        const float promo_width = (panel_width - 18.0f - 3.0f * promo_gap) / 4.0f;
        const float promo_y = panel_y + 12.0f;
        if (y >= promo_y && y <= promo_y + 46.0f) {
            for (int item = 0; item < 4; ++item) {
                const float item_x = panel_x + 9.0f +
                    (float)item * (promo_width + promo_gap);
                if (x >= item_x && x <= item_x + promo_width) {
                    static const ViewTap promotion_taps[4] = {
                        VIEW_TAP_PROMOTE_QUEEN, VIEW_TAP_PROMOTE_ROOK,
                        VIEW_TAP_PROMOTE_BISHOP, VIEW_TAP_PROMOTE_KNIGHT
                    };
                    return promotion_taps[item];
                }
            }
        }
    }
    return VIEW_TAP_NONE;
}

int view_pick_square(float x, float y_from_top, int width, int height,
                     bool flipped) {
    if (!g_view_ready || width <= 0 || height <= 0) {
        return -1;
    }
    int square_view_x = 0;
    int square_view_y = 0;
    int square_view_size = 0;
    board_viewport(width, height, &square_view_x, &square_view_y,
                   &square_view_size);
    const float y_bottom = (float)height - y_from_top;
    if (x < (float)square_view_x || x > (float)(square_view_x + square_view_size) ||
        y_bottom < (float)square_view_y ||
        y_bottom > (float)(square_view_y + square_view_size)) {
        return -1;
    }

    Mat4 view_projection;
    Mat4 inverse;
    make_camera_matrices(flipped, view_projection);
    if (!mat4_invert(inverse, view_projection)) {
        return -1;
    }
    const float normalized_x =
        2.0f * (x - (float)square_view_x) / (float)square_view_size - 1.0f;
    const float normalized_y =
        2.0f * (y_bottom - (float)square_view_y) / (float)square_view_size - 1.0f;
    const float clip_near[4] = {normalized_x, normalized_y, -1.0f, 1.0f};
    const float clip_far[4] = {normalized_x, normalized_y, 1.0f, 1.0f};
    float near_point[4];
    float far_point[4];
    mat4_transform_vec4(inverse, clip_near, near_point);
    mat4_transform_vec4(inverse, clip_far, far_point);
    if (fabsf(near_point[3]) < 0.000001f ||
        fabsf(far_point[3]) < 0.000001f) {
        return -1;
    }
    for (int i = 0; i < 3; ++i) {
        near_point[i] /= near_point[3];
        far_point[i] /= far_point[3];
    }
    const float ray_x = far_point[0] - near_point[0];
    const float ray_y = far_point[1] - near_point[1];
    const float ray_z = far_point[2] - near_point[2];
    if (fabsf(ray_y) < 0.000001f) {
        return -1;
    }
    const float distance = (BOARD_SURFACE - near_point[1]) / ray_y;
    if (distance < 0.0f) {
        return -1;
    }
    const float hit_x = near_point[0] + distance * ray_x;
    const float hit_z = near_point[2] + distance * ray_z;
    if (hit_x < -4.0f || hit_x >= 4.0f || hit_z < -4.0f || hit_z >= 4.0f) {
        return -1;
    }
    const int file = 7 - (int)floorf(hit_x + 4.0f);
    const int rank = (int)floorf(hit_z + 4.0f);
    if (file < 0 || file > 7 || rank < 0 || rank > 7) {
        return -1;
    }
    return rank * 8 + file;
}
