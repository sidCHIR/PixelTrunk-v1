#include <new>
#include "core/model_loader.hpp"
#include "core/blend_loader.hpp"
#include "platform/windows_platform.hpp"

#include <QByteArray>
#include <QFile>
#include <QString>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

#define CGLTF_IMPLEMENTATION
#include "cgltf.h"
#include "ufbx.h"

namespace iao {

namespace {

constexpr qint64 kMaxModelBytes = 768LL * 1024 * 1024;

bool readWholeFile(const std::wstring& path, QByteArray& out, std::string* err) {
    QFile f(QString::fromStdWString(platform::toExtendedPath(path)));
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = "Cannot open the model file.";
        return false;
    }
    if (f.size() > kMaxModelBytes) {
        if (err) *err = "Model file is larger than 768 MB.";
        return false;
    }
    out = f.readAll();
    return true;
}

std::uint32_t packRgb(float r, float g, float b) {
    auto c = [](float v) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return (c(r) << 16) | (c(g) << 8) | c(b);
}

// Clay grey used when a material is textured or has no colour: reads well on dark and light backgrounds.
constexpr std::uint32_t kClay = 0xC9C2B8;

void finishInfo(ModelInfo* info, const ModelGeometry& g) {
    if (!info || g.positions.empty()) return;
    float mn[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    float mx[3] = {-mn[0], -mn[1], -mn[2]};
    for (std::size_t i = 0; i + 2 < g.positions.size(); i += 3) {
        for (int k = 0; k < 3; ++k) {
            mn[k] = std::min(mn[k], g.positions[i + k]);
            mx[k] = std::max(mx[k], g.positions[i + k]);
        }
    }
    for (int k = 0; k < 3; ++k) info->size[static_cast<std::size_t>(k)] = mx[k] - mn[k];
}

void sampleTriangles(ModelGeometry& g, std::size_t max_tris) {
    const std::size_t n = g.indices.size() / 3;
    if (n <= max_tris || max_tris == 0) return;
    const double step = static_cast<double>(n) / static_cast<double>(max_tris);
    std::vector<std::uint32_t> idx;
    std::vector<std::uint32_t> col;
    idx.reserve(max_tris * 3);
    col.reserve(max_tris);
    for (std::size_t k = 0; k < max_tris; ++k) {
        const std::size_t t = std::min(n - 1, static_cast<std::size_t>(k * step));
        idx.insert(idx.end(), g.indices.begin() + static_cast<std::ptrdiff_t>(t * 3), g.indices.begin() + static_cast<std::ptrdiff_t>(t * 3 + 3));
        col.push_back(g.tri_rgb[t]);
    }
    g.indices.swap(idx);
    g.tri_rgb.swap(col);
    g.tri_uv.clear();  // UV layout is only drawn for models small enough to keep every triangle
}

// ---------------------------------------------------------------- glTF / GLB
cgltf_result gltfRead(const cgltf_memory_options*, const cgltf_file_options*, const char* path, cgltf_size* size, void** data) {
    QFile f(QString::fromStdWString(platform::toExtendedPath(QString::fromUtf8(path).toStdWString())));
    if (!f.open(QIODevice::ReadOnly) || f.size() > kMaxModelBytes) return cgltf_result_file_not_found;
    const QByteArray bytes = f.readAll();
    void* mem = std::malloc(static_cast<std::size_t>(bytes.size()) + 1);
    if (!mem) return cgltf_result_out_of_memory;
    std::memcpy(mem, bytes.constData(), static_cast<std::size_t>(bytes.size()));
    *size = static_cast<cgltf_size>(bytes.size());
    *data = mem;
    return cgltf_result_success;
}

void gltfRelease(const cgltf_memory_options*, const cgltf_file_options*, void* data, cgltf_size) { std::free(data); }

void gltfAppendPrimitive(const cgltf_primitive& prim, const float* world, ModelInfo* info, ModelGeometry* g) {
    if (prim.type != cgltf_primitive_type_triangles) return;
    const cgltf_accessor* pos = nullptr;
    const cgltf_accessor* uv = nullptr;
    for (cgltf_size a = 0; a < prim.attributes_count; ++a) {
        if (prim.attributes[a].type == cgltf_attribute_type_position) pos = prim.attributes[a].data;
        if (prim.attributes[a].type == cgltf_attribute_type_texcoord && prim.attributes[a].index == 0) uv = prim.attributes[a].data;
    }
    if (!pos) return;
    const std::size_t vcount = pos->count;
    const std::size_t icount = prim.indices ? prim.indices->count : vcount;
    if (info) {
        info->vertices += static_cast<std::uint32_t>(vcount);
        info->triangles += static_cast<std::uint32_t>(icount / 3);
    }
    if (!g) return;
    std::uint32_t rgb = kClay;
    if (prim.material && prim.material->has_pbr_metallic_roughness) {
        const auto& pbr = prim.material->pbr_metallic_roughness;
        const float* f = pbr.base_color_factor;
        const bool white = f[0] > 0.98f && f[1] > 0.98f && f[2] > 0.98f;
        rgb = (white && pbr.base_color_texture.texture) ? kClay : packRgb(f[0], f[1], f[2]);
    }
    const std::uint32_t base = static_cast<std::uint32_t>(g->positions.size() / 3);
    for (std::size_t v = 0; v < vcount; ++v) {
        float p[3] = {0, 0, 0};
        cgltf_accessor_read_float(pos, v, p, 3);
        const float x = world[0] * p[0] + world[4] * p[1] + world[8] * p[2] + world[12];
        const float y = world[1] * p[0] + world[5] * p[1] + world[9] * p[2] + world[13];
        const float z = world[2] * p[0] + world[6] * p[1] + world[10] * p[2] + world[14];
        g->positions.insert(g->positions.end(), {x, y, z});
    }
    for (std::size_t i = 0; i + 2 < icount; i += 3) {
        for (std::size_t k = 0; k < 3; ++k) {
            const std::size_t vi = prim.indices ? cgltf_accessor_read_index(prim.indices, i + k) : i + k;
            g->indices.push_back(base + static_cast<std::uint32_t>(std::min(vi, vcount - 1)));
            if (uv) {
                float t[2] = {0, 0};
                cgltf_accessor_read_float(uv, std::min(vi, vcount - 1), t, 2);
                g->tri_uv.insert(g->tri_uv.end(), {t[0], t[1]});
            }
        }
        g->tri_rgb.push_back(rgb);
    }
}

void gltfWalk(const cgltf_node* node, ModelInfo* info, ModelGeometry* g, int depth = 0) {
    if (depth > 128) return;  // a damaged file can make the node tree loop; real scenes are far shallower
    if (node->mesh) {
        float world[16];
        cgltf_node_transform_world(node, world);
        for (cgltf_size p = 0; p < node->mesh->primitives_count; ++p) gltfAppendPrimitive(node->mesh->primitives[p], world, info, g);
    }
    for (cgltf_size c = 0; c < node->children_count; ++c) gltfWalk(node->children[c], info, g, depth + 1);
}

bool loadGltf(const std::wstring& path, bool binary, ModelInfo* info, ModelGeometry* g, std::string* err) {
    QByteArray bytes;
    if (!readWholeFile(path, bytes, err)) return false;
    cgltf_options opts{};
    opts.file.read = &gltfRead;
    opts.file.release = &gltfRelease;
    cgltf_data* data = nullptr;
    if (cgltf_parse(&opts, bytes.constData(), static_cast<cgltf_size>(bytes.size()), &data) != cgltf_result_success) {
        if (err) *err = "Not a valid glTF file.";
        return false;
    }
    struct Guard { cgltf_data* d; ~Guard() { cgltf_free(d); } } guard{data};
    const std::string path_u8 = QString::fromStdWString(path).toUtf8().toStdString();
    const bool buffers_ok = cgltf_load_buffers(&opts, data, path_u8.c_str()) == cgltf_result_success;

    if (info) {
        info->format = binary ? "glTF binary (GLB)" : "glTF";
        info->meshes = static_cast<std::uint32_t>(data->meshes_count);
        info->materials = static_cast<std::uint32_t>(data->materials_count);
        info->textures = static_cast<std::uint32_t>(data->images_count);
        info->animations = static_cast<std::uint32_t>(data->animations_count);
        for (cgltf_size a = 0; a < data->animations_count; ++a) {
            info->animation_names.push_back(data->animations[a].name ? data->animations[a].name : "Animation " + std::to_string(a + 1));
        }
        info->has_skin = data->skins_count > 0;
        for (cgltf_size s = 0; s < data->skins_count; ++s) info->bones += static_cast<std::uint32_t>(data->skins[s].joints_count);
        for (cgltf_size m = 0; m < data->materials_count; ++m) {
            if (data->materials[m].has_pbr_metallic_roughness) info->pbr = true;
        }
    }
    if (!buffers_ok) {
        if (err) *err = "The model's .bin buffer file is missing.";
        return info != nullptr && g == nullptr;  // facts are still useful
    }
    // The glTF spec requires every accessor to start on a multiple of its component size; a file that breaks this is
    // damaged, and reading it would mean unaligned loads.
    for (cgltf_size i = 0; i < data->accessors_count; ++i) {
        const cgltf_accessor& acc = data->accessors[i];
        const cgltf_size comp = cgltf_component_size(acc.component_type);
        if (!acc.buffer_view || comp == 0) continue;
        const auto base = reinterpret_cast<std::uintptr_t>(acc.buffer_view->buffer ? acc.buffer_view->buffer->data : nullptr);
        if ((base + acc.offset + acc.buffer_view->offset) % comp != 0 || (acc.buffer_view->stride % comp) != 0) {
            if (err) *err = "The model file is damaged (its data is misaligned).";
            return info != nullptr && g == nullptr;
        }
    }
    // Every accessor must fit inside its buffer before anything is read from it: a damaged or hostile file can point
    // past the end of its data (cgltf only checks this in cgltf_validate).
    if (cgltf_validate(data) != cgltf_result_success) {
        if (err) *err = "The model file is damaged (its data points outside its buffers).";
        return info != nullptr && g == nullptr;
    }
    {
        std::uint64_t total = 0;
        for (cgltf_size m = 0; m < data->meshes_count; ++m)
            for (cgltf_size p = 0; p < data->meshes[m].primitives_count; ++p)
                for (cgltf_size a = 0; a < data->meshes[m].primitives[p].attributes_count; ++a)
                    if (const cgltf_accessor* acc = data->meshes[m].primitives[p].attributes[a].data) total += acc->count;
        if (total > 60'000'000ull) {  // far beyond a game asset; would need gigabytes to preview
            if (err) *err = "The model is too large to preview.";
            return info != nullptr && g == nullptr;
        }
    }
    const cgltf_scene* scene = data->scene ? data->scene : (data->scenes_count ? &data->scenes[0] : nullptr);
    if (scene) {
        for (cgltf_size n = 0; n < scene->nodes_count; ++n) gltfWalk(scene->nodes[n], info, g);
    } else {
        const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        for (cgltf_size m = 0; m < data->meshes_count; ++m)
            for (cgltf_size p = 0; p < data->meshes[m].primitives_count; ++p) gltfAppendPrimitive(data->meshes[m].primitives[p], identity, info, g);
    }
    return true;
}

// ---------------------------------------------------------------- FBX / OBJ
bool loadUfbx(const std::wstring& path, bool obj, ModelInfo* info, ModelGeometry* g, std::string* err) {
    QByteArray bytes;
    if (!readWholeFile(path, bytes, err)) return false;
    ufbx_load_opts opts{};
    opts.target_axes = ufbx_axes_right_handed_y_up;
    opts.target_unit_meters = 1.0f;
    opts.file_format = obj ? UFBX_FILE_FORMAT_OBJ : UFBX_FILE_FORMAT_FBX;
    // A damaged file can declare absurd array sizes: cap what the loader may allocate instead of trying to.
    opts.temp_allocator.memory_limit = 768ull << 20;
    opts.result_allocator.memory_limit = 768ull << 20;
    ufbx_error error{};
    ufbx_scene* scene = ufbx_load_memory(bytes.constData(), static_cast<size_t>(bytes.size()), &opts, &error);
    if (!scene) {
        if (err) {
            char buf[512];
            ufbx_format_error(buf, sizeof(buf), &error);
            *err = std::string("Could not read the model: ") + buf;
        }
        return false;
    }
    struct Guard { ufbx_scene* s; ~Guard() { ufbx_free_scene(s); } } guard{scene};

    if (info) {
        if (obj) {
            info->format = "Wavefront OBJ";
        } else {
            info->format = "FBX " + std::to_string(scene->metadata.version / 1000) + "." +
                           std::to_string((scene->metadata.version % 1000) / 100) + (scene->metadata.ascii ? " ASCII" : " binary");
        }
        info->meshes = static_cast<std::uint32_t>(scene->meshes.count);
        info->materials = static_cast<std::uint32_t>(scene->materials.count);
        info->textures = static_cast<std::uint32_t>(scene->textures.count);
        info->animations = static_cast<std::uint32_t>(scene->anim_stacks.count);
        for (size_t a = 0; a < scene->anim_stacks.count; ++a) {
            const ufbx_string& nm = scene->anim_stacks.data[a]->name;
            info->animation_names.push_back(nm.length ? std::string(nm.data, nm.length) : "Animation " + std::to_string(a + 1));
        }
        info->has_skin = scene->skin_deformers.count > 0;
        info->bones = static_cast<std::uint32_t>(scene->bones.count);
        for (size_t m = 0; m < scene->materials.count; ++m) {
            if (scene->materials.data[m]->pbr.base_color.has_value) info->pbr = true;
        }
    }

    std::vector<uint32_t> tri_idx;
    for (size_t ni = 0; ni < scene->nodes.count; ++ni) {
        const ufbx_node* node = scene->nodes.data[ni];
        const ufbx_mesh* mesh = node->mesh;
        if (!mesh) continue;
        if (info) {
            info->triangles += static_cast<std::uint32_t>(mesh->num_triangles);
            info->vertices += static_cast<std::uint32_t>(mesh->num_vertices);
        }
        if (!g) continue;
        tri_idx.resize(mesh->max_face_triangles * 3);
        for (size_t fi = 0; fi < mesh->faces.count; ++fi) {
            const ufbx_face face = mesh->faces.data[fi];
            if (face.num_indices < 3) continue;
            std::uint32_t rgb = kClay;
            if (mesh->face_material.count > fi && mesh->materials.count > 0) {
                const uint32_t mi = mesh->face_material.data[fi];
                if (mi < mesh->materials.count) {
                    const ufbx_material* mat = mesh->materials.data[mi];
                    const ufbx_material_map& bc = mat->pbr.base_color;
                    if (bc.has_value && !bc.texture) {
                        rgb = packRgb(static_cast<float>(bc.value_vec4.x), static_cast<float>(bc.value_vec4.y), static_cast<float>(bc.value_vec4.z));
                    } else if (mat->fbx.diffuse_color.has_value && !mat->fbx.diffuse_color.texture) {
                        const auto& d = mat->fbx.diffuse_color.value_vec3;
                        rgb = packRgb(static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z));
                    }
                }
            }
            const uint32_t nt = ufbx_triangulate_face(tri_idx.data(), tri_idx.size(), mesh, face);
            for (uint32_t t = 0; t < nt; ++t) {
                const std::uint32_t base = static_cast<std::uint32_t>(g->positions.size() / 3);
                for (int k = 0; k < 3; ++k) {
                    const ufbx_vec3 p = ufbx_transform_position(&node->geometry_to_world,
                                                                ufbx_get_vertex_vec3(&mesh->vertex_position, tri_idx[t * 3 + static_cast<uint32_t>(k)]));
                    g->positions.insert(g->positions.end(), {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)});
                    g->indices.push_back(base + static_cast<std::uint32_t>(k));
                    if (mesh->vertex_uv.exists) {
                        const ufbx_vec2 uvv = ufbx_get_vertex_vec2(&mesh->vertex_uv, tri_idx[t * 3 + static_cast<uint32_t>(k)]);
                        g->tri_uv.insert(g->tri_uv.end(), {static_cast<float>(uvv.x), 1.0f - static_cast<float>(uvv.y)});
                    }
                }
                g->tri_rgb.push_back(rgb);
            }
        }
    }
    return true;
}

}  // namespace

bool isModelExtension(std::wstring_view ext) noexcept {
    std::wstring e(ext);
    std::transform(e.begin(), e.end(), e.begin(), ::towlower);
    return e == L".glb" || e == L".gltf" || e == L".fbx" || e == L".obj" || e == L".blend";
}

static bool loadModelUnguarded(const std::wstring& path, ModelInfo* info, ModelGeometry* g, std::string* err, std::size_t max_triangles);
// Entry point used from worker threads: an exception escaping a thread ends the whole app, so a damaged or enormous
// file must turn into an ordinary failure here.
bool loadModel(const std::wstring& path, ModelInfo* info, ModelGeometry* g, std::string* err, std::size_t max_triangles) {
    try {
        return loadModelUnguarded(path, info, g, err, max_triangles);
    } catch (const std::bad_alloc&) {
        if (err) *err = "Not enough memory to open this file (it may be damaged or extremely large).";
        return false;
    } catch (const std::exception& ex) {
        if (err) *err = std::string("Could not read this file: ") + ex.what();
        return false;
    } catch (...) {
        if (err) *err = "Could not read this file.";
        return false;
    }
}
static bool loadModelUnguarded(const std::wstring& path, ModelInfo* info, ModelGeometry* g, std::string* err, std::size_t max_triangles) {
    std::wstring ext;
    if (const auto dot = path.find_last_of(L'.'); dot != std::wstring::npos) ext = path.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
    bool ok = false;
    if (ext == L".glb" || ext == L".gltf") {
        ok = loadGltf(path, ext == L".glb", info, g, err);
    } else if (ext == L".fbx" || ext == L".obj") {
        ok = loadUfbx(path, ext == L".obj", info, g, err);
    } else if (ext == L".blend") {
        ok = loadBlend(path, info, g, err);
    } else {
        if (err) *err = "Not a supported 3D model format.";
        return false;
    }
    if (ok && g) {
        sampleTriangles(*g, max_triangles);
        finishInfo(info, *g);
    }
    return ok;
}

}  // namespace iao
