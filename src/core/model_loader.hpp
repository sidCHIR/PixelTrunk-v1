#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace iao {

// Facts shown in the Inspector for a 3D model.
struct ModelInfo {
    std::string format;              // "glTF binary", "glTF", "FBX 7.4 binary", "Wavefront OBJ"
    std::uint32_t triangles = 0;
    std::uint32_t vertices = 0;
    std::uint32_t meshes = 0;
    std::uint32_t materials = 0;
    std::uint32_t textures = 0;
    std::uint32_t animations = 0;
    std::uint32_t bones = 0;
    bool has_skin = false;
    bool pbr = false;                 // metallic-roughness or other physically based materials
    std::array<float, 3> size{0, 0, 0};  // bounding-box extent in model units
    std::vector<std::string> animation_names;
};

// Triangles flattened into world space with one colour per triangle, enough to draw a thumbnail.
struct ModelGeometry {
    std::vector<float> positions;          // x,y,z per vertex
    std::vector<std::uint32_t> indices;    // 3 per triangle
    std::vector<std::uint32_t> tri_rgb;    // 0xRRGGBB per triangle (material base colour)
    std::vector<float> tri_uv;             // u,v for each triangle corner (6 floats per triangle), empty if none
};

bool isModelExtension(std::wstring_view ext_lower_with_dot) noexcept;

// Loads a .glb / .gltf / .fbx / .obj / .blend file.  `geometry` may be null when only the facts are wanted.
// At most `max_triangles` triangles are kept in `geometry` (evenly sampled) so huge scenes stay fast.
bool loadModel(const std::wstring& path, ModelInfo* info, ModelGeometry* geometry, std::string* error_out = nullptr,
               std::size_t max_triangles = 300000);

}  // namespace iao
