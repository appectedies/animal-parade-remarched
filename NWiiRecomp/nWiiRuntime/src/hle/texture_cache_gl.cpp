#include "runtime/gx/fifo_parser.h"
#include <set>
#include <cstring>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include "runtime/texture_cache_gl.h"
#include "runtime/hires_textures.h"
#include "runtime/looks.h"
#include "runtime/prompts.h"
#include "runtime/cpu_context.h"
namespace nwii::runtime { extern MMU* g_mmu; }
void nwii_forget_tex_mode(GLuint tex);  // gx/renderer_gl.cpp
#include <iostream>
#include <cstring>

// GX texture decoding, kept bit-exact with Dolphin's TextureDecoder:




namespace nwii::runtime::hle {

// Texel reads go through the batch's parse-time copy of the texture when there
// is one (fifo_parser.h, FindTextureSnap), else live RAM.
static const uint8_t* s_win_ptr = nullptr;
static uint32_t s_win_addr = 0, s_win_len = 0;
static inline uint8_t tr8(CPUContext& ctx, uint32_t a) {
    const uint32_t o = a - s_win_addr;
    return o < s_win_len ? s_win_ptr[o] : ctx.mmu.read8(a);
}
static inline uint16_t tr16(CPUContext& ctx, uint32_t a) {
    const uint32_t o = a - s_win_addr;
    return o + 1 < s_win_len ? (uint16_t)(s_win_ptr[o] << 8 | s_win_ptr[o + 1]) : ctx.mmu.read16(a);
}
static inline uint32_t tr32(CPUContext& ctx, uint32_t a) {
    const uint32_t o = a - s_win_addr;
    return o + 3 < s_win_len ? (uint32_t)s_win_ptr[o] << 24 | s_win_ptr[o + 1] << 16 |
                                   s_win_ptr[o + 2] << 8 | s_win_ptr[o + 3]
                             : ctx.mmu.read32(a);
}

using gx::g_state;

// Counts texture creations and deletions here, so the renderer knows its record of which
// texture each unit holds may be stale (renderer_gl.cpp GlsBindTex).
uint64_t nwii_tex_objects_gen = 0;

TextureCache& TextureCache::get() {
    static TextureCache instance;
    return instance;
}

void TextureCache::clear() {
    for (auto& pair : cache) {
        ++nwii_tex_objects_gen, glDeleteTextures(1, &pair.second.tex);
    }
    cache.clear();
    last_use.clear();
    // efb_textures deliberately survive: their GL objects are owned by the
    // renderer's copy path and re-filled every EFB copy.
}

void TextureCache::begin_batch() {
    ++batch_gen;
    hires::Pump();
    looks::CurrentLook();  // (notices a save loaded with another look)
}

namespace {
// the sizes of the textures that show the player or their children (looks.h): only these are looked up by name
bool LookSize(uint32_t w, uint32_t h) {
    return (w == 512 && h == 512) || (w == 256 && h == 256) || (w == 48 && h == 48) || (w == 256 && h == 96) ||
           (w == 256 && h == 512) || (w == 288 && h == 88);
}
}  // namespace

// a texture that shows the player, painted again for the current colours (in the same GL texture:
// another stage of the draw being set up may hold it)
void TextureCache::refresh_look(CPUContext& ctx, const gx::TexStage& stage, Entry& e, bool right_eye) {
    if (e.look == -2 && looks::IsLook("") < 0) return;  // (still unknown)
    const int64_t gen = looks::Generation();
    const std::string name = dolphin_name(ctx, stage);
    if (e.look == -2 && looks::IsLook(name) != 1) {
        e.look = -1;
        return;
    }
    e.look = gen;
    e.baby = looks::IsOtherBaby(name);
    e.eye = looks::HasRightEye(name);
    const uint32_t size = texture_data_size(stage.width, stage.height, stage.format);
    s_win_ptr = gx::FindTextureSnap(stage.base_addr, size);
    s_win_addr = stage.base_addr;
    s_win_len = s_win_ptr ? size : 0;
    Image img = decode_texture(ctx, stage);
    s_win_len = 0;
    looks::Paint(right_eye ? name + looks::kRightEye : name, (int)stage.width, (int)stage.height, (uint8_t*)img.data);
    glBindTexture(GL_TEXTURE_2D, e.tex);
    ++nwii_tex_objects_gen;
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, stage.width, stage.height, GL_RGBA, GL_UNSIGNED_BYTE, img.data);
    UnloadImage(img);
    if (e.hd >= 0 || hires::Any()) {  // (whether the HD replacement is used can change: hires::Find)
        const uint8_t* data = gx::FindTextureSnap(stage.base_addr, size);
        if (!data) data = ctx.mmu.get_ptr(stage.base_addr);
        uint32_t entries = stage.format == 8 ? 16 : stage.format == 9 ? 256 : stage.format == 10 ? 16384 : 0;
        const uint32_t tl_off = stage.tlut_offset;
        if (entries && tl_off + entries * 2 > sizeof(gx::g_state.tlutMem))
            entries = tl_off < sizeof(gx::g_state.tlutMem) ? ((uint32_t)sizeof(gx::g_state.tlutMem) - tl_off) / 2 : 0;
        e.hd = hires::Find(stage.width, stage.height, stage.format, data, size, gx::g_state.tlutMem + tl_off, entries);
        if (right_eye) e.hd = hires::RightEye(e.hd);
    }
}

uint32_t TextureCache::ram_signature(uint32_t addr, uint32_t bytes) {
    uint32_t hash = 2166136261u;
    if (!g_mmu) return hash;
    const uint32_t step = bytes > 32 * 1024 ? (bytes / 1024) & ~3u : 32;
    const uint8_t* p = bytes ? g_mmu->get_ptr(addr) : nullptr;
    if (p && g_mmu->get_ptr(addr + bytes - 1) == p + bytes - 1) {
        for (uint32_t off = 0; off + 4 <= bytes; off += step) {
            uint32_t w;
            std::memcpy(&w, p + off, 4);
            hash = (hash ^ w) * 16777619u;
        }
        return hash;
    }
    for (uint32_t off = 0; off + 4 <= bytes; off += step)
        hash = (hash ^ g_mmu->read32(addr + off)) * 16777619u;
    return hash;
}

void TextureCache::register_efb_texture(uint32_t addr, GLuint tex, uint32_t bytes) {
    efb_textures[addr & 0x01FFFFFF] = {tex, bytes, ram_signature(addr, bytes)};
}

GLuint TextureCache::efb_gl_object(uint32_t addr) const {
    auto it = efb_textures.find(addr & 0x01FFFFFF);
    return it == efb_textures.end() ? 0 : it->second.tex;
}

GLuint TextureCache::find_efb_texture(uint32_t addr) {
    auto it = efb_textures.find(addr & 0x01FFFFFF);
    if (it == efb_textures.end()) return 0;
    static const bool no_check = std::getenv("NWII_EFBNOCHECK") != nullptr;
    if (!no_check && it->second.checked_gen != batch_gen &&
        ram_signature(addr, it->second.bytes) != it->second.sig) {
        static int n = 0;
        if ((NWII_ENV_FLAG("NWII_BLACKLOG") || NWII_ENV_FLAG("NWII_EFBDROPLOG")) && n++ < 300)
            std::printf("[EFBTEX] RAM at %08X changed since its copy; dropping it\n", addr);
        // the game has put new data at this address since the copy
        ++nwii_tex_objects_gen, glDeleteTextures(1, &it->second.tex);
        efb_textures.erase(it);
        return 0;
    }
    it->second.checked_gen = batch_gen;
    return it->second.tex;
}

// 5/6/4/3-bit channel expansion, matching Dolphin's ConvertNTo8 tables.
static inline uint8_t c5to8(uint32_t v) { return (uint8_t)((v << 3) | (v >> 2)); }
static inline uint8_t c6to8(uint32_t v) { return (uint8_t)((v << 2) | (v >> 4)); }
static inline uint8_t c4to8(uint32_t v) { return (uint8_t)((v << 4) | v); }
static inline uint8_t c3to8(uint32_t v) { return (uint8_t)((v << 5) | (v << 2) | (v >> 1)); }

uint32_t texture_data_size(uint32_t width, uint32_t height, uint32_t format) {
    uint32_t tw, th, bpp;
    switch ((TextureFormat)format) {
        case TextureFormat::I4:     tw = 8; th = 8; bpp = 4;  break;
        case TextureFormat::I8:     tw = 8; th = 4; bpp = 8;  break;
        case TextureFormat::IA4:    tw = 8; th = 4; bpp = 8;  break;
        case TextureFormat::IA8:    tw = 4; th = 4; bpp = 16; break;
        case TextureFormat::RGB565: tw = 4; th = 4; bpp = 16; break;
        case TextureFormat::RGB5A3: tw = 4; th = 4; bpp = 16; break;
        case TextureFormat::RGBA8:  tw = 4; th = 4; bpp = 32; break;
        case TextureFormat::C4:     tw = 8; th = 8; bpp = 4;  break;
        case TextureFormat::C8:     tw = 8; th = 4; bpp = 8;  break;
        case TextureFormat::C14X2:  tw = 4; th = 4; bpp = 16; break;
        case TextureFormat::CMPR:   tw = 8; th = 8; bpp = 4;  break;
        default:                    tw = 4; th = 4; bpp = 16; break;
    }
    uint32_t wt = (width + tw - 1) / tw;
    uint32_t ht = (height + th - 1) / th;
    return wt * ht * tw * th * bpp / 8;
}

std::string TextureCache::dolphin_name(CPUContext& ctx, const gx::TexStage& stage) {
    if (!stage.base_addr || !stage.width || !stage.height) return "";
    const uint32_t size = texture_data_size(stage.width, stage.height, stage.format);
    const uint8_t* data = gx::FindTextureSnap(stage.base_addr, size);
    if (!data) data = ctx.mmu.get_ptr(stage.base_addr);
    if (!data) return "";
    uint32_t entries = stage.format == 8 ? 16 : stage.format == 9 ? 256 : stage.format == 10 ? 16384 : 0;
    const uint32_t tl_off = stage.tlut_offset;
    if (entries && tl_off + entries * 2 > sizeof(gx::g_state.tlutMem))
        entries = tl_off < sizeof(gx::g_state.tlutMem) ? ((uint32_t)sizeof(gx::g_state.tlutMem) - tl_off) / 2 : 0;
    return hires::Name(stage.width, stage.height, stage.format, data, size, gx::g_state.tlutMem + tl_off, entries);
}

GLuint TextureCache::get_texture(CPUContext& ctx, const gx::TexStage& stage, bool right_eye, bool* has_right_eye) {
    if (GLuint efb = find_efb_texture(stage.base_addr))
        return efb;
    uint32_t size = texture_data_size(stage.width, stage.height, stage.format);
    uint32_t stride = size > 32 * 4096 ? size / 4096 : 32;
    uint32_t hash = 2166136261u;

    // texel hash: once per texture per batch (the TLUT part below can change
    // between draws, so it is always recomputed)
    const uint64_t memo_key = (uint64_t)stage.base_addr << 32 ^ (uint64_t)stage.width << 20 ^
                              (uint64_t)stage.height << 8 ^ stage.format;
    TexelHash& memo = texel_hash_memo[memo_key];
    if (memo.gen == batch_gen) {
        hash = memo.hash;
    } else {
        const auto* copy = gx::FindTextureCopy(stage.base_addr, size);
        if (copy && memo.gen && !memo.of.owner_before(*copy) && !copy->owner_before(memo.of)) {
            hash = memo.hash, memo.gen = batch_gen;
        } else {
            if (const uint8_t* p = copy ? (*copy)->data() : ctx.mmu.get_ptr(stage.base_addr)) {
                for (uint32_t off = 0; off + 4 <= size; off += stride) {
                    uint32_t w;
                    std::memcpy(&w, p + off, 4);
                    hash = (hash ^ w) * 16777619u;
                }
            }
            memo.gen = batch_gen, memo.hash = hash;
            if (copy) memo.of = *copy; else memo.of.reset();
        }
        if (texel_hash_memo.size() > 8192) texel_hash_memo.clear();
    }

    // hash exactly like the texel data (Dolphin XORs a TLUT hash into its

    
    
    uint32_t palette_entries = 0;
    if (stage.format == 8)        
        palette_entries = 16;
    else if (stage.format == 9)   
        palette_entries = 256;
    else if (stage.format == 10)  
        palette_entries = 16384;

    {
        uint32_t tl_bytes = palette_entries * 2;
        uint32_t tl_off = stage.tlut_offset;
        if (tl_off < sizeof(gx::g_state.tlutMem)) {
            uint32_t avail = (uint32_t)sizeof(gx::g_state.tlutMem) - tl_off;
            if (tl_bytes > avail) tl_bytes = avail;
            const uint8_t* tp = gx::g_state.tlutMem + tl_off;
            uint32_t i = 0;
            for (; i + 4 <= tl_bytes; i += 4) {
                uint32_t w;
                std::memcpy(&w, tp + i, 4);
                hash = (hash ^ w) * 16777619u;
            }
            for (; i < tl_bytes; ++i)
                hash = (hash ^ tp[i]) * 16777619u;
        }
    }

    TextureKey key = {stage.base_addr, stage.width, stage.height,
                      stage.format, stage.tlut_offset, stage.tlut_format, hash, right_eye};
    auto it = cache.find(key);
    if (it != cache.end()) {
        if (it->second.look != -1 && it->second.look != (int64_t)looks::Generation()) refresh_look(ctx, stage, it->second, right_eye);
        if (it->second.eye && has_right_eye) *has_right_eye = true;
        if (it->second.baby) looks::SawOtherBaby();
        last_use[it->second.tex] = ++use_clock;
        if (it->second.prompt >= 0)
            if (GLuint t = prompts::Get(it->second.prompt, it->second.hd)) return t;
        if (it->second.hd >= 0)
            if (GLuint hd = hires::Get(it->second.hd)) return hd;
        return it->second.tex;
    }

    // Was clear(): deleting every texture mid-batch also deleted ones already
    // bound to other stages for the draw being set up, so that draw sampled
    // nothing - textures flashed whenever the cache filled.
    if (cache.size() > 512)
        evict_oldest_half();

    s_win_ptr = gx::FindTextureSnap(stage.base_addr, size);
    s_win_addr = stage.base_addr;
    s_win_len = s_win_ptr ? size : 0;
    Image img = decode_texture(ctx, stage);
    s_win_len = 0;
    // the player's textures: painted with the chosen colours (looks.h)
    int64_t look = -1;
    bool baby = false, eye = false;
    if (LookSize(stage.width, stage.height)) {
        const int64_t gen = looks::Generation();
        const std::string name = dolphin_name(ctx, stage);
        const int known = looks::IsLook(name);
        if (known < 0) look = -2;
        else if (known) look = gen, baby = looks::IsOtherBaby(name), eye = looks::HasRightEye(name),
                        looks::Paint(right_eye ? name + looks::kRightEye : name, (int)stage.width, (int)stage.height, (uint8_t*)img.data);
    }
    // the game's button pictures: drawn as the player's own (prompts.h)
    int prompt = -1;
    if (prompts::SheetSize(stage.width, stage.height))
        if ((prompt = prompts::SheetOf(dolphin_name(ctx, stage))) >= 0) prompts::Keep(prompt, (const uint8_t*)img.data);
    // NWII_TEXDUMP=<hex addr>: save that texture (decoded RGBA) as a PAM next to the run
    if (const char* td = std::getenv("NWII_TEXDUMP")) {
        // comma-separated list allowed; each address is dumped once
        static std::set<uint32_t> dumped;
        bool want = false;
        for (const char* q = td; q && *q; q = std::strchr(q, ',') ? std::strchr(q, ',') + 1 : nullptr)
            if ((uint32_t)std::strtoul(q, nullptr, 16) == stage.base_addr) want = true;
        if (want && dumped.insert(stage.base_addr).second) {
            char path[96];
            std::snprintf(path, sizeof path, "texdump_%08X_f%u_t%u.pam", stage.base_addr,
                          stage.format, stage.tlut_format);
            if (FILE* f = std::fopen(path, "wb")) {
                std::fprintf(f, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n",
                             stage.width, stage.height);
                std::fwrite(img.data, 4, (size_t)stage.width * stage.height, f);
                std::fclose(f);
            }
        }
    }
    GLuint tex;
    glGenTextures(1, &tex);
    ++nwii_tex_objects_gen;  // (binds it to the active unit)
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, stage.width, stage.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.data);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    nwii_forget_tex_mode(tex);  // a new texture (possibly a recycled id): no mode set yet
    UnloadImage(img);

    // a replacement texture (texture packs, mods): looked up by a hash of all the texture's data
    int hd = -1;
    if (hires::Any()) {
        const uint8_t* data = gx::FindTextureSnap(stage.base_addr, size);
        if (!data) data = ctx.mmu.get_ptr(stage.base_addr);
        const uint32_t tl_off = stage.tlut_offset;
        uint32_t entries = palette_entries;
        if (entries && tl_off + entries * 2 > sizeof(gx::g_state.tlutMem))
            entries = tl_off < sizeof(gx::g_state.tlutMem) ? ((uint32_t)sizeof(gx::g_state.tlutMem) - tl_off) / 2 : 0;
        if (palette_entries && !entries) data = nullptr;
        hd = hires::Find(stage.width, stage.height, stage.format, data, size, gx::g_state.tlutMem + tl_off, entries);
        if (right_eye) hd = hires::RightEye(hd);
    }
    cache[key] = {tex, hd, look, baby, eye, prompt};
    if (eye && has_right_eye) *has_right_eye = true;
    last_use[tex] = ++use_clock;
    if (prompt >= 0)
        if (GLuint t = prompts::Get(prompt, hd)) return t;
    if (hd >= 0)
        if (GLuint t = hires::Get(hd)) return t;
    return tex;
}

void TextureCache::evict_oldest_half() {
    std::vector<uint64_t> stamps;
    stamps.reserve(cache.size());
    for (auto& pair : cache) stamps.push_back(last_use[pair.second.tex]);
    std::nth_element(stamps.begin(), stamps.begin() + stamps.size() / 2, stamps.end());
    const uint64_t cutoff = stamps[stamps.size() / 2];
    for (auto it = cache.begin(); it != cache.end();) {
        if (last_use[it->second.tex] < cutoff) {
            last_use.erase(it->second.tex);
            ++nwii_tex_objects_gen, glDeleteTextures(1, &it->second.tex);
            it = cache.erase(it);
        } else {
            ++it;
        }
    }
}

Image TextureCache::decode_texture(CPUContext& ctx, const gx::TexStage& stage) {
    uint32_t width = stage.width, height = stage.height;
    Image img = GenImageColor(width, height, BLANK);
    Color* pixels = (Color*)img.data;
    uint32_t addr = stage.base_addr;

    switch ((TextureFormat)stage.format) {
        case TextureFormat::I4:     decode_i4(ctx, addr, width, height, pixels); break;
        case TextureFormat::I8:     decode_i8(ctx, addr, width, height, pixels); break;
        case TextureFormat::IA4:    decode_ia4(ctx, addr, width, height, pixels); break;
        case TextureFormat::IA8:    decode_ia8(ctx, addr, width, height, pixels); break;
        case TextureFormat::RGB565: decode_rgb565(ctx, addr, width, height, pixels); break;
        case TextureFormat::RGB5A3: decode_rgb5a3(ctx, addr, width, height, pixels); break;
        case TextureFormat::RGBA8:  decode_rgba8(ctx, addr, width, height, pixels); break;
        case TextureFormat::C4:
        case TextureFormat::C8:
        case TextureFormat::C14X2:  decode_paletted(ctx, stage, pixels); break;
        case TextureFormat::CMPR:   decode_cmpr(ctx, addr, width, height, pixels); break;
        default:
            std::cout << "[TextureCache] Unknown texture format: "
                      << (int)stage.format << std::endl;
            for (uint32_t i = 0; i < width * height; i++) pixels[i] = MAGENTA;
            break;
    }

    return img;
}

static uint32_t get_tile_address(uint32_t x, uint32_t y, uint32_t bw, uint32_t bh, uint32_t bpp, uint32_t width) {
    uint32_t tiles_x = (width + bw - 1) / bw;
    uint32_t tx = x / bw;
    uint32_t ty = y / bh;
    uint32_t in_tile_x = x % bw;
    uint32_t in_tile_y = y % bh;

    uint32_t tile_idx = ty * tiles_x + tx;
    uint32_t tile_offset = tile_idx * bw * bh * bpp / 8;
    uint32_t in_tile_offset = (in_tile_y * bw + in_tile_x) * bpp / 8;

    return tile_offset + in_tile_offset;
}

void TextureCache::decode_i4(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {

    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x+=2) {
            uint32_t offset = get_tile_address(x, y, 8, 8, 4, width);
            uint8_t b = tr8(ctx, addr + offset);
            uint8_t i1 = c4to8(b >> 4);
            uint8_t i2 = c4to8(b & 0x0F);
            out[y * width + x] = {i1, i1, i1, i1};
            if (x+1 < width) out[y * width + x + 1] = {i2, i2, i2, i2};
        }
    }
}

void TextureCache::decode_i8(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {
    
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t offset = get_tile_address(x, y, 8, 4, 8, width);
            uint8_t i = tr8(ctx, addr + offset);
            out[y * width + x] = {i, i, i, i};
        }
    }
}

void TextureCache::decode_ia4(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {
    
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t offset = get_tile_address(x, y, 8, 4, 8, width);
            uint8_t b = tr8(ctx, addr + offset);
            uint8_t a = c4to8(b >> 4);
            uint8_t i = c4to8(b & 0x0F);
            out[y * width + x] = {i, i, i, a};
        }
    }
}

void TextureCache::decode_ia8(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {
    
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t offset = get_tile_address(x, y, 4, 4, 16, width);
            uint8_t a = tr8(ctx, addr + offset);
            uint8_t i = tr8(ctx, addr + offset + 1);
            out[y * width + x] = {i, i, i, a};
        }
    }
}

static inline Color unpack_rgb565(uint16_t c) {
    return { c5to8((c >> 11) & 0x1F), c6to8((c >> 5) & 0x3F), c5to8(c & 0x1F), 255 };
}

static inline Color unpack_rgb5a3(uint16_t c) {
    if (c & 0x8000) { 
        return { c5to8((c >> 10) & 0x1F), c5to8((c >> 5) & 0x1F), c5to8(c & 0x1F), 255 };
    }
    return { c4to8((c >> 8) & 0xF), c4to8((c >> 4) & 0xF), c4to8(c & 0xF),
             c3to8((c >> 12) & 0x7) };
}

void TextureCache::decode_rgb565(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {
    
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t offset = get_tile_address(x, y, 4, 4, 16, width);
            out[y * width + x] = unpack_rgb565(tr16(ctx, addr + offset));
        }
    }
}

void TextureCache::decode_rgb5a3(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {
    
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t offset = get_tile_address(x, y, 4, 4, 16, width);
            out[y * width + x] = unpack_rgb5a3(tr16(ctx, addr + offset));
        }
    }
}

void TextureCache::decode_rgba8(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {
    
    uint32_t tiles_x = (width + 3) / 4;
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t tx = x / 4;
            uint32_t ty = y / 4;
            uint32_t tile_idx = ty * tiles_x + tx;
            uint32_t tile_offset = tile_idx * 64; 

            uint32_t in_tile_x = x % 4;
            uint32_t in_tile_y = y % 4;
            uint32_t in_tile_offset = (in_tile_y * 4 + in_tile_x) * 2;

            uint16_t ar = tr16(ctx, addr + tile_offset + in_tile_offset);
            uint16_t gb = tr16(ctx, addr + tile_offset + 32 + in_tile_offset);

            out[y * width + x] = {
                (uint8_t)(ar & 0xFF),
                (uint8_t)(gb >> 8),
                (uint8_t)(gb & 0xFF),
                (uint8_t)(ar >> 8)
            };
        }
    }
}

void TextureCache::decode_paletted(CPUContext& ctx, const gx::TexStage& stage, Color* out) {

    uint32_t width = stage.width, height = stage.height, addr = stage.base_addr;
    auto lookup = [&](uint32_t index) -> Color {
        uint32_t off = stage.tlut_offset + index * 2;
        if (off + 1 >= sizeof(g_state.tlutMem)) return MAGENTA;
        uint16_t entry = (g_state.tlutMem[off] << 8) | g_state.tlutMem[off + 1];
        switch (stage.tlut_format) {
            case 0: { 
                uint8_t a = entry >> 8, i = entry & 0xFF;
                return {i, i, i, a};
            }
            case 1: return unpack_rgb565(entry);
            default: return unpack_rgb5a3(entry);
        }
    };

    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t index;
            switch ((TextureFormat)stage.format) {
                case TextureFormat::C4: {
                    uint32_t offset = get_tile_address(x & ~1u, y, 8, 8, 4, width);
                    uint8_t b = tr8(ctx, addr + offset);
                    index = (x & 1) ? (b & 0x0F) : (b >> 4);
                    break;
                }
                case TextureFormat::C8: {
                    uint32_t offset = get_tile_address(x, y, 8, 4, 8, width);
                    index = tr8(ctx, addr + offset);
                    break;
                }
                default: { 
                    uint32_t offset = get_tile_address(x, y, 4, 4, 16, width);
                    index = tr16(ctx, addr + offset) & 0x3FFF;
                    break;
                }
            }
            out[y * width + x] = lookup(index);
        }
    }
}

void TextureCache::decode_cmpr(CPUContext& ctx, uint32_t addr, uint32_t width, uint32_t height, Color* out) {

    
    uint32_t tiles_x = (width + 7) / 8;
    for (uint32_t y = 0; y < height; y+=8) {
        for (uint32_t x = 0; x < width; x+=8) {
            uint32_t tx = x / 8;
            uint32_t ty = y / 8;
            uint32_t tile_offset = (ty * tiles_x + tx) * 32;

            for (int by = 0; by < 2; by++) {
                for (int bx = 0; bx < 2; bx++) {
                    uint32_t block_offset = tile_offset + (by * 2 + bx) * 8;
                    uint16_t c0 = tr16(ctx, addr + block_offset);
                    uint16_t c1 = tr16(ctx, addr + block_offset + 2);
                    uint32_t indices = tr32(ctx, addr + block_offset + 4);

                    Color pal[4];
                    pal[0] = unpack_rgb565(c0);
                    pal[1] = unpack_rgb565(c1);
                    if (c0 > c1) {
                        pal[2] = { (uint8_t)((2*pal[0].r + pal[1].r)/3), (uint8_t)((2*pal[0].g + pal[1].g)/3), (uint8_t)((2*pal[0].b + pal[1].b)/3), 255 };
                        pal[3] = { (uint8_t)((pal[0].r + 2*pal[1].r)/3), (uint8_t)((pal[0].g + 2*pal[1].g)/3), (uint8_t)((pal[0].b + 2*pal[1].b)/3), 255 };
                    } else {

                        pal[2] = { (uint8_t)((pal[0].r + pal[1].r)/2), (uint8_t)((pal[0].g + pal[1].g)/2), (uint8_t)((pal[0].b + pal[1].b)/2), 255 };
                        pal[3] = { pal[2].r, pal[2].g, pal[2].b, 0 };
                    }

                    for (int py = 0; py < 4; py++) {
                        for (int px = 0; px < 4; px++) {
                            int shift = 30 - 2 * (py * 4 + px); 
                            int idx = (indices >> shift) & 3;
                            uint32_t out_x = x + bx * 4 + px;
                            uint32_t out_y = y + by * 4 + py;
                            if (out_x < width && out_y < height) {
                                out[out_y * width + out_x] = pal[idx];
                            }
                        }
                    }
                }
            }
        }
    }
}

} 
