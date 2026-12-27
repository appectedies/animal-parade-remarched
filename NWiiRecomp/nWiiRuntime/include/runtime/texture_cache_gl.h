#pragma once
#include <memory>
#include <vector>

#include <glad/glad.h>
#include "runtime/cpu_context.h"
#include "runtime/gx_state.h"

#include <unordered_map>
#include <cstdint>
#include <cstdlib>

struct Color {
    uint8_t r, g, b, a;
};

struct Image {
    void *data;
    int width;
    int height;
    int mipmaps;
    int format;
};

inline Image GenImageColor(int width, int height, Color color) {
    Image img;
    img.width = width;
    img.height = height;
    img.data = malloc(width * height * sizeof(Color));
    for (int i=0; i<width*height; i++) ((Color*)img.data)[i] = color;
    return img;
}
inline void UnloadImage(Image img) { free(img.data); }

#define BLANK Color{0,0,0,0}
#define MAGENTA Color{255,0,255,255}

namespace nwii::runtime::hle {

enum class TextureFormat {
    I4 = 0, I8 = 1, IA4 = 2, IA8 = 3, RGB565 = 4, RGB5A3 = 5,
    RGBA8 = 6, C4 = 8, C8 = 9, C14X2 = 10, CMPR = 14
};

struct TextureKey {
    uint32_t addr;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t tlut_offset;
    uint32_t tlut_format;
    uint32_t data_hash;
    bool right_eye = false;  // (looks.h: a face sheet painted for the right eye)

    bool operator==(const TextureKey& other) const {
        return addr == other.addr && width == other.width &&
               height == other.height && format == other.format &&
               tlut_offset == other.tlut_offset &&
               tlut_format == other.tlut_format &&
               data_hash == other.data_hash && right_eye == other.right_eye;
    }
};

struct TextureKeyHash {
    std::size_t operator()(const TextureKey& k) const {
        std::size_t h = k.addr;
        h = h * 31 + k.width;
        h = h * 31 + k.height;
        h = h * 31 + k.format;
        h = h * 31 + k.tlut_offset;
        h = h * 31 + k.tlut_format;
        h = h * 31 + k.data_hash;
        h = h * 31 + k.right_eye;
        return h;
    }
};

class TextureCache {
public:
    static TextureCache& get();

    // right_eye: a face sheet's second painting, for the right eye (looks.h HasRightEye); has_right_eye is
    // set when the texture has one (else left alone)
    GLuint get_texture(CPUContext& ctx, const gx::TexStage& stage, bool right_eye = false, bool* has_right_eye = nullptr);

    // the Dolphin-style name of a stage's texture as it is in memory now (dumps; not cached)
    std::string dolphin_name(CPUContext& ctx, const gx::TexStage& stage);

    // EFB copy-to-texture: the renderer registers the GL texture holding an
    // EFB copy under the guest RAM address the game targeted; a texture stage
    // whose base_addr matches samples that copy directly (guest RAM was never
    // written, decoding it would show garbage).
    // The copy is only trusted while that RAM still holds what it held at
    // copy time (a sampled signature of `bytes` bytes): once the game writes
    // new data there - a movie frame, a texture loaded into reused memory -
    // the stale copy is dropped and the RAM is decoded as usual.
    void register_efb_texture(uint32_t addr, GLuint tex, uint32_t bytes);
    GLuint find_efb_texture(uint32_t addr);
    // the GL object of a registered copy, to reuse for the next copy there
    GLuint efb_gl_object(uint32_t addr) const;

    void clear();

    // Called at the start of each render batch: texel hashes and EFB-copy
    // checks are computed once per texture per batch, not once per draw.
    void begin_batch();

private:
    TextureCache() = default;

    uint64_t batch_gen = 1;
    struct TexelHash {
        uint64_t gen = 0;
        uint32_t hash = 0;
        std::weak_ptr<const std::vector<uint8_t>> of;  // the copy it was made from: the same one again, the same hash
    };
    std::unordered_map<uint64_t, TexelHash> texel_hash_memo;

    // tex: the decoded game texture; hd: its replacement (hires_textures.h), or -1
    // look: -1 not the player's, -2 a size the player's textures have but not known yet (the game's
    // texture list is still read), else the looks.h generation it was painted for (painted again when that changes)
    struct Entry { GLuint tex; int hd; int64_t look = -1; bool baby = false; bool eye = false; int prompt = -1; };  // (baby: looks::IsOtherBaby; eye: HasRightEye; prompt: prompts::SheetOf)
    void refresh_look(CPUContext& ctx, const gx::TexStage& stage, Entry& e, bool right_eye);
    std::unordered_map<TextureKey, Entry, TextureKeyHash> cache;
    struct EfbTexture { GLuint tex; uint32_t bytes; uint32_t sig; uint64_t checked_gen = 0; };
    std::unordered_map<uint32_t, EfbTexture> efb_textures;
    static uint32_t ram_signature(uint32_t addr, uint32_t bytes);
    // Use stamps for eviction: when the cache is full, the least recently
    // used half goes, never a texture just bound for the current draw.
    std::unordered_map<GLuint, uint64_t> last_use;
    uint64_t use_clock = 0;
    void evict_oldest_half();

    Image decode_texture(CPUContext& ctx, const gx::TexStage& stage);

    void decode_i4(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_i8(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_ia4(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_ia8(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_rgb565(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_rgb5a3(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_rgba8(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_cmpr(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out);
    void decode_paletted(CPUContext& ctx, const gx::TexStage& stage, Color* out);
};

uint32_t texture_data_size(uint32_t width, uint32_t height, uint32_t format);

} 
