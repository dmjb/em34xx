// SPDX-License-Identifier: GPL-3.0-or-later
#include "frontend/motif/motif_printer_fonts.hpp"

#include "tray/host_fonts.hpp"

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H

#include <cmath>
#include <cstdio>
#include <cstring>
#include <strings.h>

namespace em34xx::motif {

namespace {

// fontconfig's default configuration is shared by the whole process; the
// tray's preview thread and a print job's thread may ask at once: one at a
// time.
std::mutex& fontconfig_mutex() {
    static std::mutex mu;
    return mu;
}

// One face at one size. FreeType's objects are not thread-safe, so each
// font has its own library; the printer uses a font on one thread only.
class MotifPrinterFont : public pcl::Font {
public:
    MotifPrinterFont(FT_Library lib, FT_Face face) : lib_(lib), face_(face) {}
    ~MotifPrinterFont() override {
        FT_Done_Face(face_);
        FT_Done_FreeType(lib_);
    }
    MotifPrinterFont(const MotifPrinterFont&) = delete;
    MotifPrinterFont& operator=(const MotifPrinterFont&) = delete;

    // The em size in dots; a fixed-pitch face wider than the pitch (Line
    // Printer's 16.67 characters an inch) is narrowed to it, never widened.
    bool size(double pixels, double target_advance) {
        if (FT_Set_Char_Size(face_, 0, FT_F26Dot6(std::lround(pixels * 64)), 72, 72) != 0) return false;
        if (target_advance > 0) {
            const FT_UInt m = FT_Get_Char_Index(face_, 'M');
            if (m && FT_Load_Glyph(face_, m, FT_LOAD_NO_HINTING) == 0) {
                const double natural = double(face_->glyph->advance.x) / 64.0;
                if (natural > target_advance * 1.01) sx_ = target_advance / natural;
            }
        }
        if (sx_ != 1) {
            FT_Matrix m;
            m.xx = FT_Fixed(std::lround(sx_ * 65536.0));
            m.xy = 0;
            m.yx = 0;
            m.yy = 0x10000;
            FT_Set_Transform(face_, &m, nullptr);
        }
        return true;
    }

    bool glyph(char32_t cp, pcl::Glyph& out) override {
        const FT_UInt index = FT_Get_Char_Index(face_, FT_ULong(cp));
        if (index == 0) return false;
        // No hinting: the outlines as drawn, as em34xx-qt draws its paths.
        if (FT_Load_Glyph(face_, index, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0) return false;
        FT_GlyphSlot slot = face_->glyph;
        out.advance = double(slot->advance.x) / 64.0;   // narrowed by the transform
        if (FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) != 0) return false;
        const FT_Bitmap& bm = slot->bitmap;
        if (bm.width == 0 || bm.rows == 0 || bm.pixel_mode != FT_PIXEL_MODE_GRAY) {   // a space
            out.left = out.top = out.width = out.height = 0;
            out.coverage.clear();
            return true;
        }
        out.left = slot->bitmap_left;
        out.top = slot->bitmap_top;
        out.width = int(bm.width);
        out.height = int(bm.rows);
        out.coverage.resize(size_t(out.width) * size_t(out.height));
        const int pitch = bm.pitch;
        for (int y = 0; y < out.height; ++y) {
            const unsigned char* row = pitch >= 0 ? bm.buffer + size_t(y) * size_t(pitch)
                                                  : bm.buffer + size_t(out.height - 1 - y) * size_t(-pitch);
            std::memcpy(out.coverage.data() + size_t(y) * size_t(out.width), row, size_t(out.width));
        }
        return true;
    }

private:
    FT_Library lib_;
    FT_Face face_;
    double sx_ = 1;
};

const char* generic_family(uint16_t typeface) {
    return typeface == pcl::kCgTimes ? "serif" : typeface == pcl::kUnivers ? "sans-serif" : "monospace";
}

} // namespace

std::unique_ptr<pcl::Font> MotifPrinterFonts::open(const pcl::FontRequest& r) {
    const std::string family = families_.family(r.typeface, this_font_platform());
    std::string file, got;
    int face_index = 0;
    {
        std::lock_guard<std::mutex> g(fontconfig_mutex());
        FcPattern* pat = FcPatternCreate();
        FcPatternAddString(pat, FC_FAMILY, reinterpret_cast<const FcChar8*>(family.c_str()));
        // The generic family after it: what the system would use instead.
        FcPatternAddString(pat, FC_FAMILY, reinterpret_cast<const FcChar8*>(generic_family(r.typeface)));
        FcPatternAddInteger(pat, FC_SLANT, r.italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
        FcPatternAddInteger(pat, FC_WEIGHT,
                            r.weight >= 3 ? FC_WEIGHT_BOLD : r.weight <= -3 ? FC_WEIGHT_LIGHT : FC_WEIGHT_REGULAR);
        FcPatternAddBool(pat, FC_SCALABLE, FcTrue);
        FcConfigSubstitute(nullptr, pat, FcMatchPattern);
        FcDefaultSubstitute(pat);
        FcResult result = FcResultNoMatch;
        FcPattern* match = FcFontMatch(nullptr, pat, &result);
        if (match) {
            FcChar8* s = nullptr;
            if (FcPatternGetString(match, FC_FILE, 0, &s) == FcResultMatch && s)
                file = reinterpret_cast<const char*>(s);
            if (FcPatternGetString(match, FC_FAMILY, 0, &s) == FcResultMatch && s)
                got = reinterpret_cast<const char*>(s);
            int index = 0;
            if (FcPatternGetInteger(match, FC_INDEX, 0, &index) == FcResultMatch) face_index = index;
            FcPatternDestroy(match);
        }
        FcPatternDestroy(pat);
    }
    static const char* const kFallback = "the printer's built-in fallback";
    if (file.empty()) {
        warn_once(family, kFallback, r.typeface);
        return nullptr;
    }
    FT_Library lib = nullptr;
    if (FT_Init_FreeType(&lib) != 0) {
        warn_once(family, kFallback, r.typeface);
        return nullptr;
    }
    FT_Face face = nullptr;
    if (FT_New_Face(lib, file.c_str(), FT_Long(face_index), &face) != 0 || !FT_IS_SCALABLE(face)) {
        if (face) FT_Done_Face(face);
        FT_Done_FreeType(lib);
        warn_once(family, kFallback, r.typeface);
        return nullptr;
    }
    if (strcasecmp(got.c_str(), family.c_str()) != 0) warn_once(family, got, r.typeface);
    auto font = std::make_unique<MotifPrinterFont>(lib, face);   // owns lib and face from here
    const double pixels = r.height * r.dpi / 72.0;
    const double advance = r.proportional || r.pitch <= 0 ? 0 : r.dpi / r.pitch;
    if (!font->size(pixels, advance)) return nullptr;
    return font;
}

void MotifPrinterFonts::warn_once(const std::string& wanted, const std::string& got, uint16_t typeface) {
    std::lock_guard<std::mutex> g(mu_);
    if (!warned_.insert(wanted).second) return;
    std::fprintf(stderr,
                 "em34xx-motif: the printer's %s font is drawn with \"%s\", which is not installed; using \"%s\" "
                 "instead. Install %s for the intended look.\n",
                 laserjet_font_name(typeface), wanted.c_str(), got.c_str(), linux_font_package(typeface));
}

} // namespace em34xx::motif
