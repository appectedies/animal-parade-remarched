#include <algorithm>
#include "runtime/gx/tev_shader_gen.h"
#include "runtime/gx/mesh_cache.h"
#include <sstream>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <string>

bool nwii_interp_on();  // renderer_gl.cpp

int nwii_msaa_samples();  // renderer_gl.cpp: the EFB's samples (0 = no anti-aliasing)

namespace nwii::runtime::gx {

GeneratedShader GenerateTEVShader(const GXState& state, uint8_t prim_type) {
    GeneratedShader shader;

    

    

    
    std::stringstream vs;
    vs << "#version 330 core\n";
    // Frame interpolation: every draw is instanced twice into a 2-layer EFB; instance 1 draws
    // the in-between frame from aMidPos (renderer_gl.cpp)
    const bool interp = nwii_interp_on();
    if (interp) vs << "#extension GL_ARB_shader_viewport_layer_array : require\n";

    
    
    vs << "layout(location = 0) in vec3 vertexPosition;\n";
    vs << "layout(location = 1) in vec4 vertexColor;\n";
    vs << "layout(location = 3) in vec3 vertexNormal;\n";
    // generated texture coordinates (s, t, q), computed per vertex on the CPU
    for (int i = 0; i < 8; ++i)
        vs << "layout(location = " << (4 + i) << ") in vec3 aTex" << i << ";\n";
    if (interp) {
        vs << "layout(location = 12) in vec3 aMidPos;\n";
        // in-between texcoords 0-3 (renderer_gl.cpp, SetVertexLayout)
        const int loc[4] = {2, 13, 14, 15};
        for (int i = 0; i < 4; ++i) vs << "layout(location = " << loc[i] << ") in vec3 aMidTex" << i << ";\n";
    }

    // models kept on the card (mesh_cache.h): the draw's record of matrices, 0 for vertices the CPU
    // has transformed. A record is kMeshRecRows rows: position, normal, then each coordinate's
    const bool mesh = !interp && MeshOn();
    if (mesh) vs << "layout(location = 2) in int aRec;\n"
                    "uniform samplerBuffer uRec;\n"
                    "invariant gl_Position;\n"
                    "vec3 xf(int row, vec4 v) {\n"
                    "    return vec3(dot(texelFetch(uRec, row), v), dot(texelFetch(uRec, row + 1), v), dot(texelFetch(uRec, row + 2), v));\n"
                    "}\n";

    vs << "out vec4 vColor0;\n";
    if (interp) vs << "flat out int vLayer;\n";
    vs << "out vec4 vColor1;\n";
    for (int i = 0; i < 8; ++i)
        vs << "out vec3 vTex" << i << ";\n";

    vs << "uniform mat4 uTexMtx[8];\n";
    // guided in-between pictures: how far back each texture coordinate lies in the in-between
    // layer (a sliding texture: the sea's surf; renderer_gl.cpp s_batch_tcoff)
    if (interp) vs << "uniform vec3 uTcMidOff[8];\n";
    vs << "uniform mat4 mvp;\n";
    // XF colour-channel state (0x100a-0x1011) and the 8 lights (0x600).
    vs << "uniform vec4 uMatColor[2];\n";
    vs << "uniform vec4 uAmbColor[2];\n";
    vs << "uniform int uChanCtrl[4];\n"; // 0,1 = colour chans; 2,3 = alpha chans
    vs << "uniform vec4 uLightCol[8];\n";
    vs << "uniform vec4 uLightPos[8];\n";
    vs << "uniform vec4 uLightDir[8];\n";
    vs << "uniform vec4 uLightCosAtt[8];\n";
    vs << "uniform vec4 uLightDistAtt[8];\n";

    // GX colour channel: the rasterised colour is NOT the vertex colour —
    // it is material (register or vertex) modulated by ambient + lights,
    // per XF channel control. Games animate the material register (fades,
    // the WARNING "press" blink); ignoring it makes those effects vanish.
    vs << R"(
vec4 dolphin_chan(int chan, vec3 pos, vec3 nrm, vec4 vcol) {
    int ctrl = uChanCtrl[chan];
    int actrl = uChanCtrl[chan + 2];
    bool matsrc_vtx  = (ctrl & 1) != 0;
    bool lit         = (ctrl & 2) != 0;
    bool ambsrc_vtx  = (ctrl & 0x40) != 0;
    int  diffusefunc = (ctrl >> 7) & 3;
    int  attnfunc    = (ctrl >> 9) & 3;
    int  lightmask   = ((ctrl >> 2) & 0xF) | (((ctrl >> 11) & 0xF) << 4);
    bool amatsrc_vtx = (actrl & 1) != 0;
    bool alit        = (actrl & 2) != 0;
    bool aambsrc_vtx = (actrl & 0x40) != 0;

    vec4 mat = vec4(matsrc_vtx ? vcol.rgb : uMatColor[chan].rgb,
                    amatsrc_vtx ? vcol.a : uMatColor[chan].a);
    vec4 lacc = vec4(lit  ? (ambsrc_vtx  ? vcol.rgb : uAmbColor[chan].rgb) : vec3(1.0),
                     alit ? (aambsrc_vtx ? vcol.a   : uAmbColor[chan].a)   : 1.0);

    if (lit) {
        vec3 _normal = normalize(nrm);
        for (int i = 0; i < 8; ++i) {
            if ((lightmask & (1 << i)) == 0) continue;
            vec3 ldir; float attn;
            if (attnfunc == 3) { // spot
                ldir = uLightPos[i].xyz - pos;
                float dist2 = dot(ldir, ldir);
                float dist = sqrt(dist2);
                ldir = ldir / dist;
                attn = max(0.0, dot(ldir, uLightDir[i].xyz));
                attn = max(0.0, uLightCosAtt[i].x + uLightCosAtt[i].y * attn +
                                uLightCosAtt[i].z * attn * attn) /
                       dot(uLightDistAtt[i].xyz, vec3(1.0, dist, dist2));
            } else if (attnfunc == 1) { // specular
                ldir = normalize(uLightPos[i].xyz - pos);
                attn = (dot(_normal, ldir) >= 0.0)
                           ? max(0.0, dot(_normal, uLightDir[i].xyz)) : 0.0;
                vec3 cosAttn = uLightCosAtt[i].xyz;
                vec3 distAttn = (diffusefunc == 0) ? uLightDistAtt[i].xyz
                                                   : normalize(uLightDistAtt[i].xyz);
                attn = max(0.0, dot(cosAttn, vec3(1.0, attn, attn * attn))) /
                       dot(distAttn, vec3(1.0, attn, attn * attn));
            } else { // none / directional
                ldir = uLightPos[i].xyz - pos;
                ldir = (length(ldir) == 0.0) ? _normal : normalize(ldir);
                attn = 1.0;
            }
            float ndl = (diffusefunc == 0) ? 1.0
                      : ((diffusefunc == 1) ? dot(ldir, _normal)
                                            : max(0.0, dot(ldir, _normal)));
            lacc.rgb += attn * ndl * uLightCol[i].rgb;
            lacc.a   += attn * ndl * uLightCol[i].a;
        }
    }
    return clamp(mat * clamp(lacc, 0.0, 1.0), 0.0, 1.0);
}
)";

    vs << "void main() {\n";
    if (interp)
        vs << "    vec3 P = gl_InstanceID == 1 ? aMidPos : vertexPosition;\n"
              "    gl_Layer = gl_InstanceID;\n"
              "    vLayer = gl_InstanceID;\n";
    else
        vs << "    vec3 P = vertexPosition;\n";
    vs << "    vec3 N = vertexNormal;\n";
    if (mesh) vs << "    int R = aRec * " << kMeshRecRows << ";\n"
                    "    if (R != 0) { P = xf(R, vec4(vertexPosition, 1.0)); N = xf(R + 3, vec4(vertexNormal, 0.0)); }\n";
    vs << "    gl_Position = mvp * vec4(P, 1.0);\n";
    vs << "    vColor0 = dolphin_chan(0, P, N, vertexColor);\n";
    vs << "    vColor1 = dolphin_chan(1, P, N, vertexColor);\n";
    for (int i = 0; i < 8; ++i) {
        if (interp)
            vs << "    vTex" << i << " = gl_InstanceID == 1 ? " << (i < 4 ? "aMidTex" : "aTex") << i << " + uTcMidOff[" << i << "] : aTex" << i << ";\n";
        else
            vs << "    vTex" << i << " = aTex" << i << ";\n";
        if (mesh && i < kMeshMaxTc)
            vs << "    if (R != 0) vTex" << i << " = xf(R + " << 6 + 3 * i << ", vec4(aTex" << i << ", 1.0));\n";
    }
    vs << "}\n";
    shader.vertex_source = vs.str();

    std::stringstream fs;
    const int msaa = nwii_msaa_samples();
    fs << "#version 330 core\n";
    if (msaa > 1) fs << "#extension GL_ARB_sample_shading : require\n";
    fs << "in vec4 vColor0;\n";
    // the in-between frame samples the in-between twins of render-to-texture copies (uTexM*)
    if (interp) fs << "flat in int vLayer;\n";
    fs << "in vec4 vColor1;\n";
    for (int i = 0; i < 8; ++i)
        fs << "in vec3 vTex" << i << ";\n";
    // projective divide per fragment (q is 1 for ST texgens)
    fs << "int i8(float v) { return int(round(v * 255.0)); }\n";
    fs << "int i8(vec3 v) { return int(round(v.r * 255.0)); }\n";
    fs << "int i16(vec3 v) { ivec3 c = ivec3(round(v * 255.0)); return (c.g << 8) | c.r; }\n";
    fs << "int i24(vec3 v) { ivec3 c = ivec3(round(v * 255.0)); return (c.b << 16) | (c.g << 8) | c.r; }\n";
    fs << "vec2 tc(vec3 t) { return abs(t.z) > 1e-6 ? t.xy / t.z : t.xy; }\n";
    fs << "out vec4 FragColor;\n";
    
    for (int i = 0; i < 8; ++i) {
        fs << "uniform sampler2D uTex" << i << ";\n";
        if (interp) fs << "uniform sampler2D uTexM" << i << ";\n";
    }
    fs << "uniform vec4 uTevColor[4];\n";
    fs << "uniform vec4 uTevKColor[4];\n";
    fs << "uniform vec4 uFog;\n";        // A, C, B magnitude, B shift
    fs << "uniform vec3 uFogColor;\n";
    fs << "uniform float uDepthCut;\n";  // the grass fix's depth pass (renderer_gl.cpp FlushBatch)
    
    fs << "vec4 tevReg[4];\n"; 
    fs << "vec4 texColor;\n";
    fs << "vec4 rasColor;\n";
    
    fs << "void main() {\n";
    fs << "    tevReg[0] = uTevColor[0];\n";
    fs << "    tevReg[1] = uTevColor[1];\n";
    fs << "    tevReg[2] = uTevColor[2];\n";
    fs << "    tevReg[3] = uTevColor[3];\n";
    
    uint8_t numTevs = state.numTevStages;
    if (numTevs == 0) numTevs = 1;
    
    // A cut-out (an alpha test that can fail): each texture's alpha comes from its full-size level,
    // its colour from the mipmaps as usual. Replacement textures have mipmaps (the game's own do not
    // here), and in their smaller levels a texture's thin parts - a sign's hooks, a headband's
    // strands, specks an upscaler left - average into partly visible texels that "alpha > 0" let
    // through: thin lines along cut-out edges, worse with distance, none with the full size alone
    // (user's screenshots, 2026-11-20). From the full size the shapes are the original's at any
    // distance. NWII_MIPALPHA=1: the mipmaps' alpha as before (tests).
    const auto& at0 = state.alphaTest;
    static const bool mip_alpha = std::getenv("NWII_MIPALPHA") != nullptr;
    const bool cutout = !mip_alpha && !((at0.comp0 == 7 && at0.comp1 == 7 && at0.logic == 0) ||
                                        (at0.logic == 1 && (at0.comp0 == 7 || at0.comp1 == 7)));
    auto sample = [&](const std::string &tex, const std::string &coord) {
        return cutout ? "vec4(texture(" + tex + ", " + coord + ").rgb, textureLod(" + tex + ", " + coord + ", 0.0).a)"
                      : "texture(" + tex + ", " + coord + ")";
    };

    // Indirect texturing (water, heat haze...): an indirect stage reads a texture (BP 0x27 picks its
    // map and coordinate, 0x25-0x26 shrink the coordinate by 2^n); a TEV stage's indirect command
    // (BP 0x10 + stage) turns those texels into an offset - through one of three 2x3 matrices (BP
    // 0x06-0x0E) or scaled by its own coordinate - that moves where the stage samples its texture,
    // after wrapping the coordinate and optionally adding the previous stage's. All in texels, as
    // the hardware does: a coordinate's texel size is its SU scale (BP 0x30 + 2 x coord), a map's is
    // its image size. (The rules: Dolphin's PixelShaderGen. Not done: alpha bump and LOD flag.)
    const int numInd = (int)((state.bp[0x00] >> 16) & 7);
    // NWII_NOINDIRECT=1: no indirect texturing, as before (comparisons)
    static const bool no_ind = std::getenv("NWII_NOINDIRECT") != nullptr;
    bool anyInd = false;
    for (int i = 0; i < numTevs && !no_ind; ++i)
        if (state.bp[0x10 + i] & 0x1FFFFF) anyInd = true;
    auto flt = [](double v) { std::ostringstream o; o.precision(9); o << std::showpoint << v; return o.str(); };
    auto mapSize = [&](int m, bool h) { const auto &t = state.texStages[m & 7]; return (double)std::max<uint32_t>(1, h ? t.height : t.width); };
    auto coordSize = [&](int c, int m, bool h) {
        const uint32_t su = state.bp[0x30 + 2 * c + (h ? 1 : 0)] & 0xFFFF;
        return (state.bp[0x30 + 2 * c] & 0xFFFF) || (state.bp[0x31 + 2 * c] & 0xFFFF) ? (double)(su + 1) : mapSize(m, h);
    };
    if (anyInd) {
        const uint32_t iref = state.bp[0x27];
        for (int j = 0; j < numInd && j < 4; ++j) {
            const int map = (iref >> (6 * j)) & 7, coord = (iref >> (6 * j + 3)) & 7;
            const uint32_t ss = state.bp[0x25 + j / 2] >> ((j & 1) * 8);
            const double ks = coordSize(coord, map, false) / (mapSize(map, false) * (double)(1 << (ss & 0xF)));
            const double kt = coordSize(coord, map, true) / (mapSize(map, true) * (double)(1 << ((ss >> 4) & 0xF)));
            fs << "    ivec3 ind" << j << " = ivec3(round(texture(uTex" << map << ", tc(vTex" << coord << ") * vec2(" << flt(ks)
               << ", " << flt(kt) << ")).abg * 255.0));\n";
        }
        fs << "    vec2 tevCoord = vec2(0.0);\n";
    }

    for (int i = 0; i < numTevs; ++i) {
        const auto& stage = state.tevStages[i];
        // Each stage in its own block: the per-stage cIn/aIn/... locals would
        // otherwise be redeclared, and every multi-stage shader failed to compile.
        fs << "    { // TEV Stage " << i << "\n";

        // Swap tables (BP 0xF6-0xFD, low four bits of each pair) reorder the
        // rasterised and texture colour components per stage; the alpha
        // combiner register picks the table (bits 0-1 ras, 2-3 tex).
        auto swizzle = [&](int table) {
            static const char comp[4] = {'r', 'g', 'b', 'a'};
            uint32_t lo = state.bp[0xF6 + table * 2], hi = state.bp[0xF7 + table * 2];
            std::string sw = ".";
            sw += comp[lo & 3]; sw += comp[(lo >> 2) & 3];
            sw += comp[hi & 3]; sw += comp[(hi >> 2) & 3];
            return sw;
        };
        const uint32_t aenv = state.bp[0xC1 + i * 2];
        const std::string ras_sw = swizzle(aenv & 3), tex_sw = swizzle((aenv >> 2) & 3);

        if (stage.colorChan == 0) fs << "    rasColor = vColor0" << ras_sw << ";\n";
        else if (stage.colorChan == 1) fs << "    rasColor = vColor1" << ras_sw << ";\n";
        else fs << "    rasColor = vec4(0.0, 0.0, 0.0, 0.0);\n";

        if (stage.texMap != 0xFF) {
            std::string coord = "tc(vTex" + std::to_string((int)stage.texCoord) + ")";
            const std::string map = std::to_string((int)stage.texMap);
            if (anyInd) {
                const uint32_t cmd = state.bp[0x10 + i];
                const int bt = cmd & 3, fmt = (cmd >> 2) & 3, bias = (cmd >> 4) & 7, mid = (cmd >> 9) & 0xF;
                const int sw = (cmd >> 13) & 7, tw = (cmd >> 16) & 7;
                const bool addPrev = (cmd >> 20) & 1;
                const int c = stage.texCoord, m = stage.texMap;
                const double cw = coordSize(c, m, false), ch = coordSize(c, m, true);
                fs << "    {\n      vec2 uv = " << coord << " * vec2(" << flt(cw) << ", " << flt(ch) << ");\n";
                auto wrap = [&](int w, const char *axis) {
                    if (w >= 1 && w <= 5) fs << "      uv." << axis << " = mod(uv." << axis << ", " << (256 >> (w - 1)) << ".0);\n";
                    else if (w == 6) fs << "      uv." << axis << " = 0.0;\n";
                };
                wrap(sw, "x"), wrap(tw, "y");
                fs << "      vec2 off = vec2(0.0);\n";
                if (bt < numInd && mid != 0 && (mid & 3) != 0) {
                    static const char *mask[4] = {"255", "31", "15", "7"};
                    const int bv = fmt == 0 ? -128 : 1;
                    fs << "      ivec3 crd = ind" << bt << " & " << mask[fmt] << ";\n";
                    if (bias & 1) fs << "      crd.x += " << bv << ";\n";
                    if (bias & 2) fs << "      crd.y += " << bv << ";\n";
                    if (bias & 4) fs << "      crd.z += " << bv << ";\n";
                    const int k = (mid & 3) - 1;
                    const uint32_t A = state.bp[0x06 + 3 * k], B = state.bp[0x07 + 3 * k], C = state.bp[0x08 + 3 * k];
                    auto s11 = [](uint32_t v) { return (int)((v & 0x7FF) ^ 0x400) - 0x400; };
                    const int scale = (int)((A >> 22) & 3) | (int)((B >> 22) & 3) << 2 | (int)((C >> 22) & 3) << 4;
                    const double f = std::ldexp(1.0, scale - 17);
                    if (mid <= 3)  // a matrix: rows (ma, mc, me) and (mb, md, mf), 10 fraction bits
                        fs << "      off = vec2(dot(vec3(" << s11(A) << ", " << s11(B) << ", " << s11(C) << "), vec3(crd)), dot(vec3("
                           << s11(A >> 11) << ", " << s11(B >> 11) << ", " << s11(C >> 11) << "), vec3(crd))) * " << flt(f / 1024.0) << ";\n";
                    else if (mid <= 7)  // the coordinate scaled by s
                        fs << "      off = " << coord << " * vec2(" << flt(cw) << ", " << flt(ch) << ") * float(crd.x) * " << flt(f / 256.0) << ";\n";
                    else  // ... by t
                        fs << "      off = " << coord << " * vec2(" << flt(cw) << ", " << flt(ch) << ") * float(crd.y) * " << flt(f / 256.0) << ";\n";
                }
                fs << "      tevCoord = " << (addPrev ? "tevCoord + " : "") << "uv + off;\n    }\n";
                coord = "(tevCoord / vec2(" + flt(mapSize(m, false)) + ", " + flt(mapSize(m, true)) + "))";
            }
            if (interp)
                fs << "    texColor = (vLayer == 0 ? " << sample("uTex" + map, coord) << " : " << sample("uTexM" + map, coord) << ")" << tex_sw << ";\n";
            else
                fs << "    texColor = " << sample("uTex" + map, coord) << tex_sw << ";\n";
        } else {
            fs << "    texColor = vec4(1.0);\n";
        }
        
        uint32_t ksel_reg = state.bp[0xF6 + (i / 2)];
        int kcsel = 0, kasel = 0;
        if ((i % 2) == 0) {
            kcsel = (ksel_reg >> 4) & 0x1F;
            kasel = (ksel_reg >> 9) & 0x1F;
        } else {
            kcsel = (ksel_reg >> 14) & 0x1F;
            kasel = (ksel_reg >> 19) & 0x1F;
        }
        
        auto get_konst_color = [&](int kc) -> std::string {
            if (kc <= 0x07) {
                
                char buf[32];
                std::snprintf(buf, sizeof(buf), "vec3(%.6f)", (8 - kc) / 8.0f);
                return std::string(buf);
            } else if (kc >= 0x0C && kc <= 0x0F) {
                return "uTevKColor[" + std::to_string(kc - 0x0C) + "].rgb";
            } else if (kc >= 0x10 && kc <= 0x1F) {
                int idx = (kc - 0x10) % 4;
                int comp = (kc - 0x10) / 4;
                const char* comps[] = {"r", "g", "b", "a"};
                return "vec3(uTevKColor[" + std::to_string(idx) + "]." + comps[comp] + ")";
            }
            return "vec3(0.0)";
        };

        auto get_konst_alpha = [&](int ka) -> std::string {
            if (ka <= 0x07) {
                
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%.6f", (8 - ka) / 8.0f);
                return std::string(buf);
            } else if (ka >= 0x10 && ka <= 0x1F) {
                int idx = (ka - 0x10) % 4;
                int comp = (ka - 0x10) / 4;
                const char* comps[] = {"r", "g", "b", "a"};
                return "uTevKColor[" + std::to_string(idx) + "]." + comps[comp];
            }
            return "0.0";
        };
        std::string kc_str = get_konst_color(kcsel);
        std::string ka_str = get_konst_alpha(kasel);
        
        fs << "    vec3 cIn[4];\n";
        auto map_color_input = [&](int in_idx, int arg) {
            switch(arg) {
                case 0: fs << "    cIn[" << in_idx << "] = tevReg[0].rgb;\n"; break;
                case 1: fs << "    cIn[" << in_idx << "] = vec3(tevReg[0].a);\n"; break;
                case 2: fs << "    cIn[" << in_idx << "] = tevReg[1].rgb;\n"; break;
                case 3: fs << "    cIn[" << in_idx << "] = vec3(tevReg[1].a);\n"; break;
                case 4: fs << "    cIn[" << in_idx << "] = tevReg[2].rgb;\n"; break;
                case 5: fs << "    cIn[" << in_idx << "] = vec3(tevReg[2].a);\n"; break;
                case 6: fs << "    cIn[" << in_idx << "] = tevReg[3].rgb;\n"; break;
                case 7: fs << "    cIn[" << in_idx << "] = vec3(tevReg[3].a);\n"; break;
                case 8: fs << "    cIn[" << in_idx << "] = texColor.rgb;\n"; break;
                case 9: fs << "    cIn[" << in_idx << "] = vec3(texColor.a);\n"; break;
                case 10: fs << "    cIn[" << in_idx << "] = rasColor.rgb;\n"; break;
                case 11: fs << "    cIn[" << in_idx << "] = vec3(rasColor.a);\n"; break;
                case 12: fs << "    cIn[" << in_idx << "] = vec3(1.0);\n"; break;
                case 13: fs << "    cIn[" << in_idx << "] = vec3(0.5);\n"; break;
                case 14: fs << "    cIn[" << in_idx << "] = " << kc_str << ";\n"; break; 
                case 15: fs << "    cIn[" << in_idx << "] = vec3(0.0);\n"; break;
                default: fs << "    cIn[" << in_idx << "] = vec3(0.0);\n"; break;
            }
        };
        map_color_input(0, stage.colorInA);
        map_color_input(1, stage.colorInB);
        map_color_input(2, stage.colorInC);
        map_color_input(3, stage.colorInD);
        
        fs << "    vec3 cBias;\n";
        if (stage.colorBias == 1) fs << "    cBias = vec3(0.5);\n";
        else if (stage.colorBias == 2) fs << "    cBias = vec3(-0.5);\n";
        else fs << "    cBias = vec3(0.0);\n";

        fs << "    vec3 cOut;\n";
        // Compare mode (bias 3): D + (compare(A, B) ? C : 0), on 8-bit values.
        // op bit + scale pick the test: R8, GR16, BGR24 (one test for all three
        // channels) or RGB8 per channel; odd = equal, even = greater.
        auto cmp_expr = [](int mode, const std::string& a, const std::string& b) {
            const bool eq = mode & 1;
            const char* op = eq ? " == " : " > ";
            switch (mode >> 1) {
            case 0: return "(i8(" + a + ".r)" + op + "i8(" + b + ".r))";
            case 1: return "(i16(" + a + ")" + op + "i16(" + b + "))";
            case 2: return "(i24(" + a + ")" + op + "i24(" + b + "))";
            default: return std::string("");
            }
        };
        if (stage.colorBias == 3) {
            const int mode = (stage.colorScale << 1) | stage.colorOp;
            if ((mode >> 1) == 3) {
                const char* f = (mode & 1) ? "equal" : "greaterThan";
                fs << "    cOut = cIn[3] + mix(vec3(0.0), cIn[2], vec3(" << f
                   << "(ivec3(round(cIn[0] * 255.0)), ivec3(round(cIn[1] * 255.0)))));\n";
            } else {
                fs << "    cOut = cIn[3] + (" << cmp_expr(mode, "cIn[0]", "cIn[1]")
                   << " ? cIn[2] : vec3(0.0));\n";
            }
        } else
        if (stage.colorOp == 0) { 
            fs << "    cOut = cIn[3] + mix(cIn[0], cIn[1], cIn[2]) + cBias;\n";
        } else if (stage.colorOp == 1) { 
            fs << "    cOut = cIn[3] - mix(cIn[0], cIn[1], cIn[2]) + cBias;\n";
        } else {
            fs << "    cOut = cIn[3] + mix(cIn[0], cIn[1], cIn[2]) + cBias;\n";
        }
        
        if (stage.colorBias != 3) {
        if (stage.colorScale == 1) fs << "    cOut *= 2.0;\n";
        else if (stage.colorScale == 2) fs << "    cOut *= 4.0;\n";
        else if (stage.colorScale == 3) fs << "    cOut *= 0.5;\n";
        }

        if (stage.colorClamp == 1) fs << "    cOut = clamp(cOut, 0.0, 1.0);\n";

        fs << "    tevReg[" << (int)stage.colorRegId << "].rgb = cOut;\n";
        
        fs << "    float aIn[4];\n";
        auto map_alpha_input = [&](int in_idx, int arg) {
            switch(arg) {
                case 0: fs << "    aIn[" << in_idx << "] = tevReg[0].a;\n"; break;
                case 1: fs << "    aIn[" << in_idx << "] = tevReg[1].a;\n"; break;
                case 2: fs << "    aIn[" << in_idx << "] = tevReg[2].a;\n"; break;
                case 3: fs << "    aIn[" << in_idx << "] = tevReg[3].a;\n"; break;
                case 4: fs << "    aIn[" << in_idx << "] = texColor.a;\n"; break;
                case 5: fs << "    aIn[" << in_idx << "] = rasColor.a;\n"; break;
                case 6: fs << "    aIn[" << in_idx << "] = " << ka_str << ";\n"; break; 
                case 7: fs << "    aIn[" << in_idx << "] = 0.0;\n"; break;
                default: fs << "    aIn[" << in_idx << "] = 0.0;\n"; break;
            }
        };
        map_alpha_input(0, stage.alphaInA);
        map_alpha_input(1, stage.alphaInB);
        map_alpha_input(2, stage.alphaInC);
        map_alpha_input(3, stage.alphaInD);
        
        fs << "    float aBias;\n";
        if (stage.alphaBias == 1) fs << "    aBias = 0.5;\n";
        else if (stage.alphaBias == 2) fs << "    aBias = -0.5;\n";
        else fs << "    aBias = 0.0;\n";

        fs << "    float aOut;\n";
        if (stage.alphaBias == 3) {
            // Alpha compare: modes 0-5 test the colour inputs A and B, mode 6/7
            // their alphas.
            const int mode = (stage.alphaScale << 1) | stage.alphaOp;
            std::string cond;
            if ((mode >> 1) == 3)
                cond = std::string("(i8(aIn[0])") + ((mode & 1) ? " == " : " > ") + "i8(aIn[1]))";
            else
                cond = cmp_expr(mode, "cIn[0]", "cIn[1]");
            fs << "    aOut = aIn[3] + (" << cond << " ? aIn[2] : 0.0);\n";
        } else
        if (stage.alphaOp == 0) { 
            fs << "    aOut = aIn[3] + mix(aIn[0], aIn[1], aIn[2]) + aBias;\n";
        } else if (stage.alphaOp == 1) { 
            fs << "    aOut = aIn[3] - mix(aIn[0], aIn[1], aIn[2]) + aBias;\n";
        } else {
            fs << "    aOut = aIn[3] + mix(aIn[0], aIn[1], aIn[2]) + aBias;\n";
        }
        
        if (stage.alphaBias != 3) {
        if (stage.alphaScale == 1) fs << "    aOut *= 2.0;\n";
        else if (stage.alphaScale == 2) fs << "    aOut *= 4.0;\n";
        else if (stage.alphaScale == 3) fs << "    aOut *= 0.5;\n";
        }

        if (stage.alphaClamp == 1) fs << "    aOut = clamp(aOut, 0.0, 1.0);\n";

        fs << "    tevReg[" << (int)stage.alphaRegId << "].a = aOut;\n";
        fs << "    }\n";
    }
    
    fs << "    FragColor = tevReg[0];\n";

    
    // Fog (BP 0xEE-0xF2). Type and projection are baked in; A, C, B and the
    // colour arrive as uniforms. Formulas follow the hardware (as documented by
    // Dolphin): eye depth from the 24-bit screen depth, minus C, clamped, through
    // the selected curve, then a blend toward the fog colour in 1/256 steps.
    {
        const uint32_t f1 = state.bp[0xF1];
        const int fsel = (f1 >> 21) & 7;
        const bool ortho = (f1 >> 20) & 1;
        static const bool nofog = std::getenv("NWII_NOFOG") != nullptr;
        if (fsel != 0 && !nofog) {
            fs << "    {\n";
            fs << "    int zc = int(gl_FragCoord.z * 16777215.0);\n";
            if (ortho)
                fs << "    float ze = uFog.x * float(zc) / 16777216.0;\n";
            else
                fs << "    float ze = (uFog.x * 16777216.0) / (uFog.z - float(zc >> int(uFog.w)));\n";
            fs << "    float fog = clamp(ze - uFog.y, 0.0, 1.0);\n";
            switch (fsel) {
            case 4: fs << "    fog = 1.0 - exp2(-8.0 * fog);\n"; break;
            case 5: fs << "    fog = 1.0 - exp2(-8.0 * fog * fog);\n"; break;
            case 6: fs << "    fog = exp2(-8.0 * (1.0 - fog));\n"; break;
            case 7: fs << "    fog = exp2(-8.0 * (1.0 - fog) * (1.0 - fog));\n"; break;
            default: break; // 2, 3: linear
            }
            fs << "    float ifog = floor(fog * 256.0 + 0.5) / 256.0;\n";
            fs << "    FragColor.rgb = mix(FragColor.rgb, uFogColor, ifog);\n";
            fs << "    }\n";
        }
    }

    // NWII_FLATCOLOR=1 paints every draw red; =<hash>[,<hash>] only those shaders (the hashes
    // [DUMP] prints; with NWII_OLDSHADERKEY=1, or draws sharing a program keep its colour).
    if (const char* flat = std::getenv("NWII_FLATCOLOR")) {
        char hb[24];
        std::snprintf(hb, sizeof hb, "%llx",
                      (unsigned long long)state.GetShaderHash(prim_type));
        // (several hashes: each its own colour, in this order - red, green, blue, yellow,
        // magenta, cyan, orange, white, purple, black; the alpha is kept so cut-outs stay cut)
        static const char* kFlat[] = {"1,0,0", "0,1,0", "0,0,1", "1,1,0", "1,0,1",
                                      "0,1,1", "1,0.5,0", "1,1,1", "0.5,0,1", "0,0,0"};
        const std::string fl(flat);
        const size_t at_pos = fl.find(hb);
        if (fl == "1")
            fs << "    FragColor = vec4(1.0, 0.0, 0.0, 1.0);\n";
        else if (at_pos != std::string::npos) {
            const size_t k = std::count(fl.begin(), fl.begin() + at_pos, ',');
            fs << "    FragColor = vec4(" << kFlat[k % 10] << ", FragColor.a);\n";
        }
    }

    

    {
        const auto& at = state.alphaTest;
        auto cmp = [&](uint8_t comp, uint8_t ref) -> std::string {
            char rb[32];
            std::snprintf(rb, sizeof(rb), "%.6f", ref / 255.0f);
            std::string r(rb);
            switch (comp) {
                case 0: return "false";
                case 1: return "FragColor.a < " + r;
                case 2: return "FragColor.a == " + r;
                case 3: return "FragColor.a <= " + r;
                case 4: return "FragColor.a > " + r;
                case 5: return "FragColor.a != " + r;
                case 6: return "FragColor.a >= " + r;
                default: return "true";
            }
        };
        bool disabled = (at.comp0 == 7 && at.comp1 == 7 && at.logic == 0) ||
                        std::getenv("NWII_NOALPHATEST") != nullptr;
        if (!disabled) {
            std::string a = cmp(at.comp0, at.ref0);
            std::string b = cmp(at.comp1, at.ref1);
            std::string test;
            switch (at.logic) {
                case 0: test = "(" + a + ") && (" + b + ")"; break;
                case 1: test = "(" + a + ") || (" + b + ")"; break;
                case 2: test = "((" + a + ") != (" + b + "))"; break;
                default: test = "((" + a + ") == (" + b + "))"; break;
            }
            // Anti-aliasing (alpha-to-coverage): a single comparison - the cut-outs' (leaves, hair,
            // fences) - keeps as many of the pixel's samples as its alpha is past the reference,
            // across about a pixel (the alpha's own slope), instead of the whole pixel or none: the
            // edge is smooth. The colour's alpha is left as the game made it.
            int one = -1, dir = 0;  // (the comparison that matters; +1 alpha above passes, -1 below)
            uint8_t oref = 0;
            auto other_free = [&](uint8_t c) { return at.logic == 0 ? c == 7 : at.logic == 1 ? c == 0 : false; };
            auto sense = [](uint8_t c) { return c == 4 || c == 6 ? 1 : c == 1 || c == 3 ? -1 : 0; };
            if (sense(at.comp0) && other_free(at.comp1)) one = 0, dir = sense(at.comp0), oref = at.ref0;
            else if (sense(at.comp1) && other_free(at.comp0)) one = 1, dir = sense(at.comp1), oref = at.ref1;
            static const bool no_a2c = std::getenv("NWII_NOA2C") != nullptr;  // (tests: the plain alpha test)
            // (only cut-outs drawn without blending: a blended pass - foliage's soft second pass - is
            // soft already, and coverage on top of its blend left a faded double fringe)
            const bool blended = state.bp[0x41] & 1;
            if (msaa > 1 && one >= 0 && !no_a2c && !blended) {
                char rb[32];
                std::snprintf(rb, sizeof(rb), "%.6f", oref / 255.0f);
                fs << "    {\n";
                fs << "        float d = " << (dir > 0 ? "FragColor.a - " + std::string(rb) : std::string(rb) + " - FragColor.a") << ";\n";
                fs << "        float c = clamp(d / max(fwidth(FragColor.a), 1.0 / 255.0) + 0.5, 0.0, 1.0);\n";
                fs << "        int n = int(c * " << msaa << ".0 + 0.5);\n";
                fs << "        if (n <= 0) discard;\n";
                fs << "        int full = " << ((1 << msaa) - 1) << ", m = (1 << n) - 1;\n";
                fs << "        int r = int(gl_FragCoord.x + gl_FragCoord.y) % " << msaa << ";\n";
                fs << "        gl_SampleMask[0] = ((m << r) | (m >> (" << msaa << " - r))) & full;\n";
                fs << "    }\n";
            } else {
                fs << "    if (!(" << test << ")) discard;\n";
            }
            // The grass fix: a blended draw kept by a low "alpha above" test (fuzzy grass's
            // shells: alpha > 0) also writes depth on the Wii, so even its faint edge hides what
            // is drawn behind it later (the sky shows through instead). The renderer draws it
            // twice: colour without depth, then depth only where this cut-off passes.
            // (only see-through blending - source alpha over the rest: the scenery also has
            // "blended" draws with opaque factors, whose texture alpha isn't coverage)
            const uint32_t cm = state.bp[0x41];
            const bool see_through = blended && ((cm >> 8) & 7) == 4 && ((cm >> 5) & 7) == 5;
            // (and only fuzzy grass: its shells' texture is 8-bit intensity (I8), unlike the
            // ground and foliage drawn the same way - the ground's blend layers are 1/2-3/4
            // opaque, and without their depth the game's depth-based haze painted it white)
            const bool grass_tex = state.texStages[0].format == 1;
            // (and only one-sided: the grass's shells are drawn with culling, a bride's wedding veil -
            // the same kind of draw otherwise: its stage 0 is the characters' I8 shading ramp - from
            // both sides; drawn this way all of the veil but its edge vanished)
            const bool one_sided = ((state.bp[0x00] >> 14) & 3) != 0;
            if (see_through && grass_tex && one_sided && one >= 0 && dir > 0 && oref < 128)
                fs << "    if (FragColor.a < uDepthCut) discard;\n";
        }
    }

    // NWII_ALPHAVIS=<hash>[,<hash>]: those shaders, after the alpha test, show what made their
    // alpha (red = final alpha x 8, green = vertex alpha, blue = C0 alpha), opaque - read back
    // with NWII_PROBE (hashes as [DUMP] prints them; with NWII_OLDSHADERKEY=1).
    if (const char* av = std::getenv("NWII_ALPHAVIS")) {
        char hb[24];
        std::snprintf(hb, sizeof hb, "%llx", (unsigned long long)state.GetShaderHash(prim_type));
        if (std::string(av).find(hb) != std::string::npos)
            fs << "    FragColor = vec4(clamp(FragColor.a * 8.0, 0.0, 1.0), vColor0.a, tevReg[1].a, 1.0);\n";
    }

    fs << "}\n";
    shader.fragment_source = fs.str();
    
    return shader;
}

} 
