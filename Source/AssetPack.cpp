/*
 * Open Fodder
 * Copyright (C) 2008-2026 Open Fodder
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "AssetPack.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

#include "Utils/json.hpp"

using Json = nlohmann::json;

namespace {

// PC sprite-sheet layout. The pixel area ends where the first palette
// load starts; palette loads are (offset, colour count) pairs at 1x.
// A scale-S sheet shifts the tail by pixelArea * (S*S - 1).
struct sSheetLayout {
    size_t mPixelArea;
    std::pair<size_t, size_t> mPalettes[2];
    size_t mPaletteCount;
};

const sSheetLayout& SheetLayout(eAssetPackAsset pAsset) {
    static const sSheetLayout army = { 0xD200, { { 0xD200, 0x10 }, { 0, 0 } }, 1 };
    static const sSheetLayout copt = { 0xD2A0, { { 0xD360, 0x10 }, { 0xD2A0, 0x40 } }, 2 };
    return pAsset == eAssetPackAsset::CoptSheet ? copt : army;
}

// Palette banks the PC loader installs per sheet (bank start index in
// the 256-colour palette, colour count): army 0xA0/16 from 0xD200;
// copt 0x90/16 from 0xD360 and 0xB0/64 from 0xD2A0.
struct sPaletteBank {
    eAssetPackAsset mAsset;
    int mBankStart;
    int mColourCount;
};

const sPaletteBank kPaletteBanks[] = {
    { eAssetPackAsset::ArmySheet, 160, 16 },
    { eAssetPackAsset::CoptSheet, 144, 16 },
    { eAssetPackAsset::CoptSheet, 176, 64 },
};

// Colour count for a bank on any PC sheet, or 0 when no sheet uses
// that bank. Manifest parsing validates against this; resolution
// additionally requires the bank to belong to the requested sheet.
int KnownPaletteBankColourCount(int pBankStart) {
    for (const auto& bank : kPaletteBanks) {
        if (bank.mBankStart == pBankStart)
            return bank.mColourCount;
    }
    return 0;
}

// PC tile banks hold 20x12 tiles of 16x16 pixels at a 320-byte row
// stride (see PrepareMapTiles), so the tile area ends at 0xF000. The
// base bank also carries the 128-colour terrain palette at 0xFA00.
constexpr size_t kTileAreaBytes = 12 * 16 * 320;    // 12 tile rows * 16 pixel rows * 320-byte stride = 0xF000
constexpr size_t kTilePaletteOffset = 0xFA00;
constexpr size_t kTilePaletteBytes = 0x80 * 3;

std::string ToLower(const std::string& pText) {
    std::string lowered = pText;
    std::transform(lowered.begin(), lowered.end(), lowered.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lowered;
}

std::string Trim(const std::string& pText) {
    const auto first = pText.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return "";
    const auto last = pText.find_last_not_of(" \t\r\n");
    return pText.substr(first, last - first + 1);
}

// Pack files are plain filenames inside the pack folder. Anything with
// a path separator, drive colon or parent reference could escape the
// folder and is rejected.
bool IsPlainFilename(const std::string& pName) {
    if (pName.empty() || pName == "." || pName == "..")
        return false;
    return pName.find_first_of("/\\:") == std::string::npos;
}

bool ReadString(const Json& pObject, const char* pKey, bool pRequired, std::string& pOut, std::string& pError) {
    const auto it = pObject.find(pKey);
    if (it == pObject.end()) {
        if (pRequired)
            pError = std::string("missing \"") + pKey + "\"";
        return !pRequired;
    }
    if (!it->is_string()) {
        pError = std::string("\"") + pKey + "\" is not a string";
        return false;
    }
    pOut = it->get<std::string>();
    return true;
}

// Strict decimal bank key: digits only, value 0-255.
bool ParseBankKey(const std::string& pKey, int& pOut) {
    if (pKey.empty() || pKey.size() > 3)
        return false;
    int value = 0;
    for (const char c : pKey) {
        if (c < '0' || c > '9')
            return false;
        value = value * 10 + (c - '0');
    }
    if (value > 255)
        return false;
    pOut = value;
    return true;
}

// "#RRGGBB" (8-bit hex) to a 6-bit VGA colour (>>2 per channel).
bool ParseHexColour(const std::string& pText, sAssetPackPaletteColor& pOut) {
    if (pText.size() != 7 || pText[0] != '#')
        return false;
    const auto hexDigit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    int channels[3] = { 0, 0, 0 };
    for (int i = 0; i < 3; ++i) {
        const int hi = hexDigit(pText[1 + i * 2]);
        const int lo = hexDigit(pText[2 + i * 2]);
        if (hi < 0 || lo < 0)
            return false;
        channels[i] = (hi * 16 + lo) >> 2;
    }
    pOut.mRed = static_cast<std::uint8_t>(channels[0]);
    pOut.mGreen = static_cast<std::uint8_t>(channels[1]);
    pOut.mBlue = static_cast<std::uint8_t>(channels[2]);
    return true;
}

// "palettes": { "<bankStart>": ["#RRGGBB", ...], ... } on a
// sprite_sheet entry. Every bank must be a known PC sheet bank with
// exactly the engine's colour count for it; anything else rejects
// the manifest, consistent with the parser's strictness elsewhere.
bool ParsePaletteBanks(const Json& pPalettes,
                       std::map<int, std::vector<sAssetPackPaletteColor>>& pOut,
                       std::string& pError);

bool ParsePalettes(const Json& pEntry, sAssetPackContent& pOut, std::string& pError) {
    const auto palettes = pEntry.find("palettes");
    if (palettes == pEntry.end())
        return true;
    if (pOut.mKind != "sprite_sheet") {
        pError = "\"palettes\" is only valid on sprite_sheet entries";
        return false;
    }
    return ParsePaletteBanks(*palettes, pOut.mPalettes, pError);
}

bool ParseReleasePalettes(const Json& pEntry, sAssetPackContent& pOut, std::string& pError) {
    const auto releasePalettes = pEntry.find("release_palettes");
    if (releasePalettes == pEntry.end())
        return true;
    if (pOut.mKind != "sprite_sheet") {
        pError = "\"release_palettes\" is only valid on sprite_sheet entries";
        return false;
    }
    if (!releasePalettes->is_object() || releasePalettes->empty()) {
        pError = "\"release_palettes\" is not a non-empty object";
        return false;
    }
    for (const auto& item : releasePalettes->items()) {
        const std::string release = ToLower(Trim(item.key()));
        if (release != "cf1" && release != "cf2") {
            pError = "\"release_palettes\" key \"" + item.key() + "\" is not a release (cf1/cf2)";
            return false;
        }
        if (!ParsePaletteBanks(item.value(), pOut.mReleasePalettes[release], pError))
            return false;
    }
    return true;
}

bool ParseContentReleases(const Json& pEntry, sAssetPackContent& pOut, std::string& pError) {
    const auto releases = pEntry.find("releases");
    if (releases == pEntry.end())
        return true;
    if (!releases->is_array() || releases->empty()) {
        pError = "content \"releases\" is not a non-empty array";
        return false;
    }
    for (const auto& release : *releases) {
        if (!release.is_string()) {
            pError = "content \"releases\" entry is not a string";
            return false;
        }
        const std::string normalized = ToLower(Trim(release.get<std::string>()));
        if (normalized != "cf1" && normalized != "cf2") {
            pError = "unknown content release \"" + release.get<std::string>() + "\"";
            return false;
        }
        if (std::find(pOut.mReleases.begin(), pOut.mReleases.end(), normalized) == pOut.mReleases.end())
            pOut.mReleases.push_back(normalized);
    }
    return true;
}

bool ContentReleasesOverlap(const sAssetPackContent& pA, const sAssetPackContent& pB) {
    // An empty release set means "every release the pack targets",
    // which overlaps any other set.
    if (pA.mReleases.empty() || pB.mReleases.empty())
        return true;
    for (const auto& release : pA.mReleases) {
        if (std::find(pB.mReleases.begin(), pB.mReleases.end(), release) != pB.mReleases.end())
            return true;
    }
    return false;
}

bool ContentAppliesToRelease(const sAssetPackContent& pContent, const std::string& pRelease) {
    if (pContent.mReleases.empty())
        return true;
    const std::string release = ToLower(pRelease);
    return std::find(pContent.mReleases.begin(), pContent.mReleases.end(), release) != pContent.mReleases.end();
}

bool ParsePaletteBanks(const Json& pPalettes,
                       std::map<int, std::vector<sAssetPackPaletteColor>>& pOut,
                       std::string& pError) {
    if (!pPalettes.is_object() || pPalettes.empty()) {
        pError = "\"palettes\" is not a non-empty object";
        return false;
    }
    for (const auto& item : pPalettes.items()) {
        const std::string& key = item.key();
        const Json& colours = item.value();
        int bankStart = 0;
        if (!ParseBankKey(key, bankStart)) {
            pError = "palette bank key \"" + key + "\" is not a number 0-255";
            return false;
        }
        const int expected = KnownPaletteBankColourCount(bankStart);
        if (expected == 0) {
            pError = "unknown palette bank " + key + " (known banks: 144, 160, 176)";
            return false;
        }
        if (!colours.is_array() || static_cast<int>(colours.size()) != expected) {
            pError = "palette bank " + key + " must list exactly " +
                std::to_string(expected) + " colours";
            return false;
        }
        std::vector<sAssetPackPaletteColor> parsed;
        for (const auto& colour : colours) {
            sAssetPackPaletteColor value;
            if (!colour.is_string() || !ParseHexColour(colour.get<std::string>(), value)) {
                pError = "palette bank " + key + " has a colour that is not \"#RRGGBB\"";
                return false;
            }
            parsed.push_back(value);
        }
        pOut[bankStart] = std::move(parsed);
    }
    return true;
}

bool ParseContentSprites(const Json& pEntry, sAssetPackContent& pOut, std::string& pError) {
    const auto sprites = pEntry.find("sprites");
    if (sprites == pEntry.end())
        return true;
    if (pOut.mKind != "sprite_sheet") {
        pError = "\"sprites\" is only valid on sprite_sheet entries";
        return false;
    }
    if (!sprites->is_array() || sprites->empty()) {
        pError = "\"sprites\" is not a non-empty array";
        return false;
    }
    for (const auto& sprite : *sprites) {
        if (!sprite.is_number_integer()) {
            pError = "\"sprites\" entry is not an integer sprite index";
            return false;
        }
        const int index = sprite.get<int>();
        if (index < 0) {
            pError = "\"sprites\" entry " + std::to_string(index) + " is negative";
            return false;
        }
        if (std::find(pOut.mSprites.begin(), pOut.mSprites.end(), index) != pOut.mSprites.end()) {
            pError = "duplicate \"sprites\" entry " + std::to_string(index);
            return false;
        }
        pOut.mSprites.push_back(index);
    }
    return true;
}

bool ParseContentPaletteMode(const Json& pEntry, sAssetPackContent& pOut, std::string& pError) {
    // Default: partial entries keep the base tail, whole-sheet
    // entries take the pack tail (the pre-partial behaviour).
    pOut.mPaletteMode = pOut.IsPartial() ? eAssetPackPaletteMode::Base
                                         : eAssetPackPaletteMode::Pack;
    const auto palette = pEntry.find("palette");
    if (palette == pEntry.end())
        return true;
    if (pOut.mKind != "sprite_sheet") {
        pError = "\"palette\" is only valid on sprite_sheet entries";
        return false;
    }
    if (!palette->is_string()) {
        pError = "\"palette\" is not a string";
        return false;
    }
    const std::string mode = ToLower(Trim(palette->get<std::string>()));
    if (mode == "base") {
        pOut.mPaletteMode = eAssetPackPaletteMode::Base;
    } else if (mode == "pack") {
        pOut.mPaletteMode = eAssetPackPaletteMode::Pack;
    } else {
        pError = "\"palette\" value \"" + palette->get<std::string>() + "\" is not \"base\" or \"pack\"";
        return false;
    }
    return true;
}

bool ParseContent(const Json& pEntry, sAssetPackContent& pOut, std::string& pError) {
    if (!pEntry.is_object()) {
        pError = "contents entry is not an object";
        return false;
    }
    if (!ReadString(pEntry, "kind", true, pOut.mKind, pError))
        return false;
    if (pOut.mKind != "sprite_sheet" && pOut.mKind != "tile_bank") {
        pError = "unknown content kind \"" + pOut.mKind + "\"";
        return false;
    }

    std::string replaces;
    if (!ReadString(pEntry, "replaces", true, replaces, pError))
        return false;
    if (!IsPlainFilename(Trim(replaces))) {
        pError = "\"replaces\" is not a plain filename: \"" + replaces + "\"";
        return false;
    }
    pOut.mReplaces = AssetPack_NormalizeAssetName(replaces);

    if (!ParsePalettes(pEntry, pOut, pError))
        return false;
    if (!ParseReleasePalettes(pEntry, pOut, pError))
        return false;
    if (!ParseContentReleases(pEntry, pOut, pError))
        return false;
    if (!ParseContentSprites(pEntry, pOut, pError))
        return false;
    if (!ParseContentPaletteMode(pEntry, pOut, pError))
        return false;

    // "file" is required unless the entry is palette-only (palettes
    // with no sheet file recolor whatever sheet resolution supplies).
    const bool hasFile = pEntry.find("file") != pEntry.end();
    if (pOut.IsPartial() && !hasFile) {
        pError = "\"sprites\" require a \"file\" (palette-only entries provide no sprites)";
        return false;
    }
    if (hasFile) {
        if (!ReadString(pEntry, "file", true, pOut.mFile, pError))
            return false;
        if (!IsPlainFilename(pOut.mFile)) {
            pError = "\"file\" is not a plain filename: \"" + pOut.mFile + "\"";
            return false;
        }
    } else if (pOut.mPalettes.empty() && pOut.mReleasePalettes.empty()) {
        pError = "missing \"file\" (only palette-only entries may omit it)";
        return false;
    }

    const auto variants = pEntry.find("variants");
    if (variants == pEntry.end())
        return true;
    if (!hasFile) {
        pError = "\"variants\" require a \"file\" (palette-only entries have no sheet variants)";
        return false;
    }
    if (!variants->is_array()) {
        pError = "\"variants\" is not an array";
        return false;
    }
    for (const auto& variant : *variants) {
        if (!variant.is_object()) {
            pError = "variant entry is not an object";
            return false;
        }
        sAssetPackVariant parsed;
        const auto scale = variant.find("scale");
        if (scale == variant.end() || !scale->is_number_integer()) {
            pError = "variant \"scale\" missing or not an integer";
            return false;
        }
        parsed.mScale = scale->get<int>();
        if (parsed.mScale != 2 && parsed.mScale != 4) {
            pError = "variant scale " + std::to_string(parsed.mScale) + " is not 2 or 4";
            return false;
        }
        if (!ReadString(variant, "file", true, parsed.mFile, pError))
            return false;
        if (!IsPlainFilename(parsed.mFile)) {
            pError = "variant \"file\" is not a plain filename: \"" + parsed.mFile + "\"";
            return false;
        }
        for (const auto& existing : pOut.mVariants) {
            if (existing.mScale == parsed.mScale) {
                pError = "duplicate variant scale " + std::to_string(parsed.mScale);
                return false;
            }
        }
        pOut.mVariants.push_back(std::move(parsed));
    }
    return true;
}

bool ParseTarget(const Json& pRoot, sAssetPackManifest& pOut, std::string& pError) {
    const auto target = pRoot.find("target");
    if (target == pRoot.end() || !target->is_object()) {
        pError = "missing \"target\" object";
        return false;
    }

    std::string platform;
    if (!ReadString(*target, "platform", true, platform, pError))
        return false;
    pOut.mPlatform = ToLower(Trim(platform));
    if (pOut.mPlatform.empty()) {
        pError = "\"platform\" is empty";
        return false;
    }

    std::vector<std::string> releases;
    const auto releasesIt = target->find("releases");
    if (releasesIt != target->end()) {
        if (!releasesIt->is_array()) {
            pError = "\"releases\" is not an array";
            return false;
        }
        for (const auto& release : *releasesIt) {
            if (!release.is_string()) {
                pError = "\"releases\" entry is not a string";
                return false;
            }
            releases.push_back(release.get<std::string>());
        }
    } else {
        std::string release;
        if (!ReadString(*target, "release", true, release, pError))
            return false;
        releases.push_back(release);
    }

    for (const auto& release : releases) {
        const std::string normalized = ToLower(Trim(release));
        if (normalized != "cf1" && normalized != "cf2") {
            pError = "unknown target release \"" + release + "\"";
            return false;
        }
        if (std::find(pOut.mReleases.begin(), pOut.mReleases.end(), normalized) == pOut.mReleases.end())
            pOut.mReleases.push_back(normalized);
    }
    if (pOut.mReleases.empty()) {
        pError = "\"releases\" is empty";
        return false;
    }
    return true;
}

bool IsSheetAsset(eAssetPackAsset pAsset) {
    return pAsset == eAssetPackAsset::ArmySheet || pAsset == eAssetPackAsset::CoptSheet;
}

} // namespace

std::string AssetPack_NormalizeAssetName(const std::string& pName) {
    std::string name = Trim(pName);
    const auto separator = name.find_last_of("/\\");
    if (separator != std::string::npos)
        name = name.substr(separator + 1);
    name = ToLower(Trim(name));
    if (!name.empty() && name.find('.') == std::string::npos)
        name += ".dat";
    return name;
}

bool AssetPack_ParseManifest(const std::string& pJsonText, sAssetPackManifest& pOut, std::string& pError) {
    pOut = sAssetPackManifest();
    pError.clear();

    Json root;
    try {
        root = Json::parse(pJsonText);
    } catch (const std::exception& Exception) {
        pError = std::string("JSON parse error: ") + Exception.what();
        return false;
    }

    if (!root.is_object()) {
        pError = "manifest root is not an object";
        return false;
    }

    const auto format = root.find("pack_format");
    if (format == root.end() || !format->is_number_integer()) {
        pError = "\"pack_format\" missing or not an integer";
        return false;
    }
    pOut.mPackFormat = format->get<int>();
    if (pOut.mPackFormat != 1) {
        pError = "unsupported pack_format " + std::to_string(pOut.mPackFormat);
        return false;
    }

    if (!ReadString(root, "name", true, pOut.mName, pError))
        return false;
    if (Trim(pOut.mName).empty()) {
        pError = "\"name\" is empty";
        return false;
    }
    if (!ReadString(root, "version", false, pOut.mVersion, pError))
        return false;
    if (!ReadString(root, "description", false, pOut.mDescription, pError))
        return false;

    if (!ParseTarget(root, pOut, pError))
        return false;

    const auto contents = root.find("contents");
    if (contents == root.end() || !contents->is_array()) {
        pError = "missing \"contents\" array";
        return false;
    }
    for (const auto& entry : *contents) {
        sAssetPackContent parsed;
        if (!ParseContent(entry, parsed, pError))
            return false;
        for (const auto& release : parsed.mReleases) {
            if (std::find(pOut.mReleases.begin(), pOut.mReleases.end(), release) == pOut.mReleases.end()) {
                pError = "content entry for \"" + parsed.mReplaces + "\" targets release \"" + release +
                    "\" which the pack target does not include";
                return false;
            }
        }
        for (const auto& releasePalette : parsed.mReleasePalettes) {
            if (std::find(pOut.mReleases.begin(), pOut.mReleases.end(), releasePalette.first) == pOut.mReleases.end()) {
                pError = "\"release_palettes\" for \"" + parsed.mReplaces + "\" targets release \"" +
                    releasePalette.first + "\" which the pack target does not include";
                return false;
            }
        }
        for (const auto& existing : pOut.mContents) {
            if (existing.mReplaces == parsed.mReplaces && ContentReleasesOverlap(existing, parsed)) {
                pError = "duplicate \"replaces\" entry for \"" + parsed.mReplaces +
                    "\" (per-release entries must have disjoint \"releases\")";
                return false;
            }
        }
        pOut.mContents.push_back(std::move(parsed));
    }
    return true;
}

bool AssetPack_TargetMatches(const sAssetPackManifest& pManifest, const std::string& pRelease, const std::string& pPlatform) {
    if (pRelease.empty() || pPlatform.empty())
        return false;
    if (pManifest.mPlatform != ToLower(pPlatform))
        return false;
    const std::string release = ToLower(pRelease);
    return std::find(pManifest.mReleases.begin(), pManifest.mReleases.end(), release) != pManifest.mReleases.end();
}

int AssetPack_PaletteBankColourCount(eAssetPackAsset pAsset, int pBankStart) {
    for (const auto& bank : kPaletteBanks) {
        if (bank.mAsset == pAsset && bank.mBankStart == pBankStart)
            return bank.mColourCount;
    }
    return 0;
}

bool AssetPack_ValidateSheet(const std::uint8_t* pData, size_t pSize, eAssetPackAsset pAsset, int pScale, std::string* pReason) {
    const auto fail = [&](const std::string& pMessage) {
        if (pReason)
            *pReason = pMessage;
        return false;
    };

    if (pScale != 1 && pScale != 2 && pScale != 4)
        return fail("unsupported sheet scale " + std::to_string(pScale));
    if (!pData || pSize == 0)
        return fail("empty sheet file");

    const sSheetLayout& layout = SheetLayout(pAsset);
    const size_t scaleSquared = static_cast<size_t>(pScale) * static_cast<size_t>(pScale);
    const size_t pixelArea = layout.mPixelArea * scaleSquared;

    // Size bands for scales 1/2/4 never overlap: the tail after the
    // pixel area is smaller than one 1x pixel area.
    if (!(pSize > pixelArea && pSize < pixelArea + layout.mPixelArea))
        return fail("sheet size " + std::to_string(pSize) + " does not fit scale " + std::to_string(pScale));

    const size_t shift = layout.mPixelArea * (scaleSquared - 1);
    for (size_t i = 0; i < layout.mPaletteCount; ++i) {
        const size_t start = layout.mPalettes[i].first + shift;
        const size_t bytes = layout.mPalettes[i].second * 3;
        if (start + bytes > pSize)
            return fail("sheet palette extends past end of file");
        for (size_t b = 0; b < bytes; ++b) {
            if (pData[start + b] > 0x3F)
                return fail("sheet palette byte exceeds 6-bit range");
        }
    }
    return true;
}

bool AssetPack_ValidateTileBank(const std::uint8_t* pData, size_t pSize, eAssetPackAsset pAsset, std::string* pReason) {
    const auto fail = [&](const std::string& pMessage) {
        if (pReason)
            *pReason = pMessage;
        return false;
    };

    if (!pData || pSize == 0)
        return fail("empty tile bank file");

    // Reject only what would break loading: a short base bank loses the
    // terrain palette, a short sub bank leaves tiles blank.
    if (pAsset == eAssetPackAsset::BaseTiles) {
        if (pSize < kTilePaletteOffset + kTilePaletteBytes)
            return fail("base tile bank too small for tile area + terrain palette");
    } else {
        if (pSize < kTileAreaBytes)
            return fail("sub tile bank too small for tile area");
    }
    return true;
}

namespace {

// PC sprite sheets are packed 4bpp at a 160-byte row stride (320
// pixels) at 1x; a scale-S sheet strides 160*S bytes.
constexpr int kSheetStrideBytes = 160;
constexpr int kSheetWidthPixels = 320;

size_t SheetPixelArea(eAssetPackAsset pAsset, int pScale) {
    return SheetLayout(pAsset).mPixelArea * static_cast<size_t>(pScale) * static_cast<size_t>(pScale);
}

int SheetRows(eAssetPackAsset pAsset, int pScale) {
    return static_cast<int>(SheetPixelArea(pAsset, pScale) / (kSheetStrideBytes * pScale));
}

int ReadNibble(const std::uint8_t* pData, size_t pSize, int pStrideBytes, int pX, int pY) {
    const size_t offset = static_cast<size_t>(pY) * static_cast<size_t>(pStrideBytes) + static_cast<size_t>(pX / 2);
    if (offset >= pSize)
        return -1;
    const std::uint8_t byte = pData[offset];
    return (pX % 2 == 0) ? (byte >> 4) : (byte & 0xF);
}

void WriteNibble(std::vector<std::uint8_t>& pData, int pStrideBytes, int pX, int pY, int pValue) {
    const size_t offset = static_cast<size_t>(pY) * static_cast<size_t>(pStrideBytes) + static_cast<size_t>(pX / 2);
    if (offset >= pData.size())
        return;
    std::uint8_t& byte = pData[offset];
    if (pX % 2 == 0)
        byte = static_cast<std::uint8_t>((byte & 0x0F) | (pValue << 4));
    else
        byte = static_cast<std::uint8_t>((byte & 0xF0) | pValue);
}

// Block-replicate a whole pixel area from pSrcScale to pDstScale
// (destination >= source, both in {1,2,4}).
void UpscalePixels(std::vector<std::uint8_t>& pDst, int pDstScale,
                   const std::uint8_t* pSrc, size_t pSrcSize, int pSrcScale,
                   eAssetPackAsset pAsset) {
    const int dstStride = kSheetStrideBytes * pDstScale;
    const int srcStride = kSheetStrideBytes * pSrcScale;
    const int dstWidth = kSheetWidthPixels * pDstScale;
    const int dstRows = SheetRows(pAsset, pDstScale);
    for (int y = 0; y < dstRows; ++y) {
        const int srcY = y * pSrcScale / pDstScale;
        for (int x = 0; x < dstWidth; ++x) {
            const int value = ReadNibble(pSrc, pSrcSize, srcStride, x * pSrcScale / pDstScale, srcY);
            if (value >= 0)
                WriteNibble(pDst, dstStride, x, y, value);
        }
    }
}

// Copy the palette regions of a sheet tail (the byte ranges the PC
// loader reads palettes from) from a source sheet into the canvas.
// Region offsets shift with scale; copying region-by-region keeps
// this correct when sheet tails differ in length.
void CopyPaletteTail(std::vector<std::uint8_t>& pDst, int pDstScale,
                     const std::uint8_t* pSrc, size_t pSrcSize, int pSrcScale,
                     eAssetPackAsset pAsset) {
    const sSheetLayout& layout = SheetLayout(pAsset);
    const size_t dstShift = layout.mPixelArea * (static_cast<size_t>(pDstScale) * pDstScale - 1);
    const size_t srcShift = layout.mPixelArea * (static_cast<size_t>(pSrcScale) * pSrcScale - 1);
    for (size_t i = 0; i < layout.mPaletteCount; ++i) {
        const size_t bytes = layout.mPalettes[i].second * 3;
        const size_t srcStart = layout.mPalettes[i].first + srcShift;
        const size_t dstStart = layout.mPalettes[i].first + dstShift;
        if (srcStart + bytes > pSrcSize || dstStart + bytes > pDst.size())
            continue;
        std::copy(pSrc + srcStart, pSrc + srcStart + bytes, pDst.begin() + dstStart);
    }
}

} // namespace

bool AssetPack_CopySpriteRect(std::vector<std::uint8_t>& pDst, int pDstScale,
                              const std::uint8_t* pSrc, size_t pSrcSize, int pSrcScale,
                              eAssetPackAsset pAsset, const sAssetPackSpriteRect& pRect) {
    if (!pSrc || pRect.mWidth <= 0 || pRect.mHeight <= 0)
        return false;
    if (pDstScale < pSrcScale)
        return false;
    const int dstStride = kSheetStrideBytes * pDstScale;
    const int srcStride = kSheetStrideBytes * pSrcScale;
    const int dstWidth = kSheetWidthPixels * pDstScale;
    const int dstRows = SheetRows(pAsset, pDstScale);
    const int srcRows = SheetRows(pAsset, pSrcScale);

    bool copied = false;
    const int dstX0 = pRect.mX * pDstScale;
    const int dstY0 = pRect.mY * pDstScale;
    const int dstX1 = (pRect.mX + pRect.mWidth) * pDstScale;
    const int dstY1 = (pRect.mY + pRect.mHeight) * pDstScale;
    for (int y = dstY0; y < dstY1; ++y) {
        if (y < 0 || y >= dstRows)
            continue;
        const int srcY = y * pSrcScale / pDstScale;
        if (srcY < 0 || srcY >= srcRows)
            continue;
        for (int x = dstX0; x < dstX1; ++x) {
            if (x < 0 || x >= dstWidth)
                continue;
            const int value = ReadNibble(pSrc, pSrcSize, srcStride, x * pSrcScale / pDstScale, srcY);
            if (value < 0)
                continue;
            WriteNibble(pDst, dstStride, x, y, value);
            copied = true;
        }
    }
    return copied;
}

void cAssetPackManager::SetIo(sAssetPackIo pIo) {
    mIo = std::move(pIo);
}

void cAssetPackManager::SetRoots(std::vector<std::string> pRoots) {
    mRoots = std::move(pRoots);
    mRefreshed = false;
}

void cAssetPackManager::EnsureRefreshed() {
    if (!mRefreshed)
        Refresh();
}

// Sheet asset kind from a normalized replaces name, by the same
// stem convention the map loader uses ("...army.dat" / "...copt.dat").
// Returns false for names the PC loader never asks packs for.
bool SheetAssetForName(const std::string& pNormalizedReplaces, eAssetPackAsset& pOut) {
    const auto endsWith = [&pNormalizedReplaces](const char* pSuffix) {
        const size_t length = std::string(pSuffix).size();
        return pNormalizedReplaces.size() >= length &&
            pNormalizedReplaces.compare(pNormalizedReplaces.size() - length, length, pSuffix) == 0;
    };
    if (endsWith("army.dat")) {
        pOut = eAssetPackAsset::ArmySheet;
        return true;
    }
    if (endsWith("copt.dat")) {
        pOut = eAssetPackAsset::CoptSheet;
        return true;
    }
    return false;
}

bool cAssetPackManager::ValidateSpriteIndices(const sAssetPackManifest& pManifest, std::string& pError) {
    if (!mIo.mSpriteCount)
        return true;
    for (const auto& entry : pManifest.mContents) {
        if (!entry.IsPartial())
            continue;
        eAssetPackAsset asset;
        if (!SheetAssetForName(entry.mReplaces, asset))
            continue;
        const int count = mIo.mSpriteCount(asset);
        if (count < 0)
            continue;   // table not available yet; composition re-checks
        for (const int spriteIndex : entry.mSprites) {
            if (spriteIndex >= count) {
                pError = "\"sprites\" entry " + std::to_string(spriteIndex) + " for \"" +
                    entry.mReplaces + "\" is outside the sprite table (0-" +
                    std::to_string(count - 1) + ")";
                return false;
            }
        }
    }
    return true;
}

void cAssetPackManager::LogOnce(const std::string& pKey, const std::string& pMessage) {
    if (!mIo.mLog)
        return;
    if (mLoggedKeys.insert(pKey).second)
        mIo.mLog(pMessage);
}

void cAssetPackManager::Refresh() {
    mRefreshed = true;
    mPacks.clear();
    mLoggedKeys.clear();

    if (!mIo.mListSubdirectories || !mIo.mReadFile)
        return;

    for (const auto& root : mRoots) {
        const std::string packsDir = root + "Packs/";
        for (const auto& folder : mIo.mListSubdirectories(packsDir)) {
            if (folder.empty() || folder == "." || folder == "..")
                continue;
            if (FindPack(folder))
                continue;   // an earlier root already provided this pack

            const std::string packFolder = packsDir + folder + "/";
            const auto manifestBuffer = mIo.mReadFile(packFolder + "pack.json");
            if (!manifestBuffer || manifestBuffer->empty())
                continue;   // not a pack folder

            sAssetPack pack;
            pack.mId = folder;
            pack.mFolder = packFolder;
            std::string error;
            const std::string manifestText(manifestBuffer->begin(), manifestBuffer->end());
            if (!AssetPack_ParseManifest(manifestText, pack.mManifest, error)) {
                LogOnce("manifest:" + folder,
                    "Asset pack \"" + folder + "\" ignored: " + error);
                continue;
            }
            if (!ValidateSpriteIndices(pack.mManifest, error)) {
                LogOnce("manifest:" + folder,
                    "Asset pack \"" + folder + "\" ignored: " + error);
                continue;
            }
            mPacks.push_back(std::move(pack));
        }
    }

    std::sort(mPacks.begin(), mPacks.end(), [](const sAssetPack& a, const sAssetPack& b) {
        return ToLower(a.mId) < ToLower(b.mId);
    });
}

const sAssetPack* cAssetPackManager::FindPack(const std::string& pId) const {
    for (const auto& pack : mPacks) {
        if (pack.mId == pId)
            return &pack;
    }
    return nullptr;
}

std::vector<const sAssetPack*> cAssetPackManager::CompatiblePacks(const std::string& pRelease, const std::string& pPlatform) const {
    std::vector<const sAssetPack*> compatible;
    for (const auto& pack : mPacks) {
        if (AssetPack_TargetMatches(pack.mManifest, pRelease, pPlatform))
            compatible.push_back(&pack);
    }
    return compatible;
}

std::vector<std::string> AssetPack_ParseStackList(const std::string& pList) {
    std::vector<std::string> stack;
    size_t start = 0;
    while (start <= pList.size()) {
        const auto comma = pList.find(',', start);
        const std::string entry = Trim(pList.substr(start,
            comma == std::string::npos ? std::string::npos : comma - start));
        if (!entry.empty() &&
            std::find(stack.begin(), stack.end(), entry) == stack.end())
            stack.push_back(entry);
        if (comma == std::string::npos)
            break;
        start = comma + 1;
    }
    return stack;
}

std::string AssetPack_JoinStackList(const std::vector<std::string>& pStack) {
    std::string joined;
    for (const auto& id : pStack) {
        if (!joined.empty())
            joined += ",";
        joined += id;
    }
    return joined;
}

void cAssetPackManager::SetActivePacks(std::vector<std::string> pIds) {
    mActivePackIds = std::move(pIds);
    mLoggedKeys.clear();
}

tSharedBuffer cAssetPackManager::Resolve(const std::string& pReplaces, eAssetPackAsset pAsset, int pDesiredScale,
                                         const std::string& pRelease, const std::string& pPlatform, int* pOutScale) {
    if (pOutScale)
        *pOutScale = 1;
    if (mActivePackIds.empty())
        return nullptr;

    EnsureRefreshed();
    const std::string normalized = AssetPack_NormalizeAssetName(pReplaces);

    for (size_t index = 0; index < mActivePackIds.size(); ++index) {
        const std::string& id = mActivePackIds[index];
        const sAssetPack* pack = FindPack(id);
        if (!pack) {
            LogOnce("missing-pack:" + id,
                "Selected asset pack \"" + id + "\" was not found; skipping it");
            continue;
        }
        if (!AssetPack_TargetMatches(pack->mManifest, pRelease, pPlatform)) {
            LogOnce("target:" + id + ":" + pRelease + ":" + pPlatform,
                "Asset pack \"" + pack->mManifest.mName + "\" does not target " +
                pRelease + "/" + pPlatform + "; skipping it");
            continue;
        }
        if (auto buffer = ResolveFromPack(*pack, normalized, pAsset, pDesiredScale, pRelease, pOutScale)) {
            NoteShadowedEntries(index, normalized, pRelease, pPlatform);
            return buffer;
        }
    }
    return nullptr;
}

bool cAssetPackManager::ResolvePalette(const std::string& pReplaces, eAssetPackAsset pAsset, int pBankStart,
                                       const std::string& pRelease, const std::string& pPlatform,
                                       sAssetPackPaletteColor* pOut, size_t& pOutCount) {
    pOutCount = 0;
    const int expected = AssetPack_PaletteBankColourCount(pAsset, pBankStart);
    if (expected == 0 || !pOut || mActivePackIds.empty())
        return false;

    EnsureRefreshed();
    const std::string normalized = AssetPack_NormalizeAssetName(pReplaces);

    for (const std::string& id : mActivePackIds) {
        const sAssetPack* pack = FindPack(id);
        if (!pack) {
            LogOnce("missing-pack:" + id,
                "Selected asset pack \"" + id + "\" was not found; skipping it");
            continue;
        }
        if (!AssetPack_TargetMatches(pack->mManifest, pRelease, pPlatform))
            continue;
        for (const auto& entry : pack->mManifest.mContents) {
            if (entry.mReplaces != normalized || entry.mKind != "sprite_sheet")
                continue;
            if (!ContentAppliesToRelease(entry, pRelease))
                continue;
            // A per-release palette override wins over the entry's
            // shared palette for the running release.
            const std::vector<sAssetPackPaletteColor>* colours = nullptr;
            const auto releaseBanks = entry.mReleasePalettes.find(ToLower(pRelease));
            if (releaseBanks != entry.mReleasePalettes.end()) {
                const auto bank = releaseBanks->second.find(pBankStart);
                if (bank != releaseBanks->second.end())
                    colours = &bank->second;
            }
            if (!colours) {
                const auto bank = entry.mPalettes.find(pBankStart);
                if (bank != entry.mPalettes.end())
                    colours = &bank->second;
            }
            if (!colours)
                continue;
            // Parse validation guarantees the count; re-check so a
            // hand-built manifest can never overrun the caller's bank.
            if (static_cast<int>(colours->size()) != expected)
                continue;
            for (int i = 0; i < expected; ++i)
                pOut[i] = (*colours)[static_cast<size_t>(i)];
            pOutCount = static_cast<size_t>(expected);
            LogOnce("palette:" + pack->mId + ":" + normalized + ":" + std::to_string(pBankStart),
                "Asset pack \"" + pack->mManifest.mName + "\" provides palette bank " +
                std::to_string(pBankStart) + " for " + normalized);
            return true;
        }
    }
    return false;
}

void cAssetPackManager::NoteShadowedEntries(size_t pWinnerIndex, const std::string& pNormalizedReplaces,
                                            const std::string& pRelease, const std::string& pPlatform) {
    for (size_t index = pWinnerIndex + 1; index < mActivePackIds.size(); ++index) {
        const sAssetPack* pack = FindPack(mActivePackIds[index]);
        if (!pack || !AssetPack_TargetMatches(pack->mManifest, pRelease, pPlatform))
            continue;
        for (const auto& entry : pack->mManifest.mContents) {
            if (entry.mReplaces == pNormalizedReplaces && ContentAppliesToRelease(entry, pRelease)) {
                LogOnce("shadowed:" + pack->mId + ":" + pNormalizedReplaces,
                    "Asset pack \"" + pack->mManifest.mName + "\" also replaces " +
                    pNormalizedReplaces + " but a higher-priority pack supplies it");
                break;
            }
        }
    }
}

void cAssetPackManager::LogMapSummary(const std::vector<std::string>& pSupplied, const std::string& pArmySheet) {
    if (mActivePackIds.empty() || !mIo.mLog)
        return;
    if (pSupplied.empty()) {
        mIo.mLog("Asset packs are active but supplied no assets for this map (army sheet " +
            pArmySheet + "); the active packs may not cover this terrain or release");
        return;
    }
    std::string list;
    for (size_t i = 0; i < pSupplied.size(); ++i) {
        if (i)
            list += ", ";
        list += pSupplied[i];
    }
    mIo.mLog("Asset packs supplied for this map: " + list);
}

tSharedBuffer cAssetPackManager::ResolveFromPack(const sAssetPack& pPack, const std::string& pNormalizedReplaces,
                                                 eAssetPackAsset pAsset, int pDesiredScale,
                                                 const std::string& pRelease, int* pOutScale) {
    const sAssetPackContent* content = FindEntry(pPack, pNormalizedReplaces, pRelease);
    if (!content) {
        return nullptr;
    }

    if (content->mFile.empty()) {
        // Palette-only entry: supplies colours via ResolvePalette,
        // never sheet bytes.
        return nullptr;
    }

    const bool sheetAsset = IsSheetAsset(pAsset);
    if ((content->mKind == "sprite_sheet") != sheetAsset) {
        LogOnce("kind:" + pPack.mId + ":" + pNormalizedReplaces,
            "Asset pack \"" + pPack.mManifest.mName + "\" lists " + pNormalizedReplaces +
            " as " + content->mKind + " but the engine needs a " +
            (sheetAsset ? "sprite_sheet" : "tile_bank") + "; skipping it");
        return nullptr;
    }

    int scale = 1;
    std::string file;
    auto buffer = LoadEntrySheet(pPack, *content, pNormalizedReplaces, pAsset, pDesiredScale, &scale, &file);
    if (!buffer)
        return nullptr;
    LogOnce("applied:" + pPack.mId + ":" + pNormalizedReplaces + ":" + file,
        "Asset pack \"" + pPack.mManifest.mName + "\" provides " + pNormalizedReplaces +
        " from " + file + " (scale " + std::to_string(scale) + ")");
    if (pOutScale)
        *pOutScale = scale;
    return buffer;
}

const sAssetPackContent* cAssetPackManager::FindEntry(const sAssetPack& pPack, const std::string& pNormalizedReplaces,
                                                      const std::string& pRelease) {
    bool listedForOtherRelease = false;
    for (const auto& entry : pPack.mManifest.mContents) {
        if (entry.mReplaces != pNormalizedReplaces)
            continue;
        if (ContentAppliesToRelease(entry, pRelease))
            return &entry;
        listedForOtherRelease = true;
    }
    if (listedForOtherRelease) {
        // The pack replaces this asset, but only for another
        // release (e.g. a CF1-only sheet while CF2 runs). Say so
        // once: silent fall-through here looks like a broken pack.
        LogOnce("release:" + pPack.mId + ":" + pNormalizedReplaces + ":" + pRelease,
            "Asset pack \"" + pPack.mManifest.mName + "\" replaces " + pNormalizedReplaces +
            " only for another release; using stock assets for " + pRelease);
    }
    // Partial packs are the normal case (e.g. a soldier pack with no
    // tile banks): not listing a target is not a problem, so stay
    // silent and let resolution fall through to the next pack/base.
    return nullptr;
}

tSharedBuffer cAssetPackManager::LoadEntrySheet(const sAssetPack& pPack, const sAssetPackContent& pContent,
                                                const std::string& pNormalizedReplaces, eAssetPackAsset pAsset,
                                                int pDesiredScale, int* pOutScale, std::string* pOutFile) {
    const bool sheetAsset = IsSheetAsset(pAsset);

    // Candidates in preference order: largest variant scale <= desired,
    // then smaller variants, then the 1x file. The first candidate that
    // exists and validates wins; if none does, the layer is skipped.
    std::vector<sAssetPackVariant> candidates;
    for (const auto& variant : pContent.mVariants) {
        if (variant.mScale <= pDesiredScale)
            candidates.push_back(variant);
    }
    std::sort(candidates.begin(), candidates.end(),
        [](const sAssetPackVariant& a, const sAssetPackVariant& b) { return a.mScale > b.mScale; });
    candidates.push_back({ 1, pContent.mFile });

    for (const auto& candidate : candidates) {
        const std::string path = pPack.mFolder + candidate.mFile;
        const auto buffer = mIo.mReadFile ? mIo.mReadFile(path) : nullptr;
        const std::string keyBase = pPack.mId + ":" + pNormalizedReplaces + ":" + candidate.mFile;
        if (!buffer || buffer->empty()) {
            LogOnce("missing:" + keyBase,
                "Asset pack \"" + pPack.mManifest.mName + "\" file " + candidate.mFile +
                " is missing or unreadable");
            continue;
        }

        std::string reason;
        const bool valid = sheetAsset
            ? AssetPack_ValidateSheet(buffer->data(), buffer->size(), pAsset, candidate.mScale, &reason)
            : AssetPack_ValidateTileBank(buffer->data(), buffer->size(), pAsset, &reason);
        if (!valid) {
            LogOnce("invalid:" + keyBase,
                "Asset pack \"" + pPack.mManifest.mName + "\" file " + candidate.mFile +
                " rejected: " + reason);
            continue;
        }

        if (pOutScale)
            *pOutScale = candidate.mScale;
        if (pOutFile)
            *pOutFile = candidate.mFile;
        return buffer;
    }
    return nullptr;
}

tSharedBuffer cAssetPackManager::ResolveComposed(const std::string& pReplaces, eAssetPackAsset pAsset, int pDesiredScale,
                                                 const std::string& pRelease, const std::string& pPlatform,
                                                 const tSharedBuffer& pBaseSheet, int* pOutScale) {
    if (pOutScale)
        *pOutScale = 1;
    if (mActivePackIds.empty() || !IsSheetAsset(pAsset))
        return nullptr;
    if (pDesiredScale != 1 && pDesiredScale != 2 && pDesiredScale != 4)
        return nullptr;
    if (!pBaseSheet || !AssetPack_ValidateSheet(pBaseSheet->data(), pBaseSheet->size(), pAsset, 1))
        return nullptr;

    EnsureRefreshed();
    const std::string normalized = AssetPack_NormalizeAssetName(pReplaces);

    // Canvas: the stock sheet at the desired scale. The tail keeps
    // the stock tail's length; palette regions move within it.
    const size_t basePixelArea = SheetPixelArea(pAsset, 1);
    const size_t baseTailBytes = pBaseSheet->size() - basePixelArea;
    auto canvas = std::make_shared<std::vector<std::uint8_t>>(
        SheetPixelArea(pAsset, pDesiredScale) + baseTailBytes, 0);
    UpscalePixels(*canvas, pDesiredScale, pBaseSheet->data(), pBaseSheet->size(), 1, pAsset);
    CopyPaletteTail(*canvas, pDesiredScale, pBaseSheet->data(), pBaseSheet->size(), 1, pAsset);
    // Preserve any non-palette tail bytes of the stock sheet.
    if (pDesiredScale == 1) {
        std::copy(pBaseSheet->begin() + basePixelArea, pBaseSheet->end(),
                  canvas->begin() + basePixelArea);
    }

    bool supplied = false;
    // Lowest priority first: higher packs overwrite per-sprite.
    for (size_t index = mActivePackIds.size(); index-- > 0;) {
        const std::string& id = mActivePackIds[index];
        const sAssetPack* pack = FindPack(id);
        if (!pack) {
            LogOnce("missing-pack:" + id,
                "Selected asset pack \"" + id + "\" was not found; skipping it");
            continue;
        }
        if (!AssetPack_TargetMatches(pack->mManifest, pRelease, pPlatform)) {
            LogOnce("target:" + id + ":" + pRelease + ":" + pPlatform,
                "Asset pack \"" + pack->mManifest.mName + "\" does not target " +
                pRelease + "/" + pPlatform + "; skipping it");
            continue;
        }
        const sAssetPackContent* content = FindEntry(*pack, normalized, pRelease);
        if (!content || content->mFile.empty())
            continue;
        if (content->mKind != "sprite_sheet") {
            LogOnce("kind:" + pack->mId + ":" + normalized,
                "Asset pack \"" + pack->mManifest.mName + "\" lists " + normalized +
                " as " + content->mKind + " but the engine needs a sprite_sheet; skipping it");
            continue;
        }

        int layerScale = 1;
        std::string layerFile;
        const auto sheet = LoadEntrySheet(*pack, *content, normalized, pAsset, pDesiredScale, &layerScale, &layerFile);
        if (!sheet)
            continue;

        if (!content->IsPartial()) {
            UpscalePixels(*canvas, pDesiredScale, sheet->data(), sheet->size(), layerScale, pAsset);
            if (content->mPaletteMode == eAssetPackPaletteMode::Pack)
                CopyPaletteTail(*canvas, pDesiredScale, sheet->data(), sheet->size(), layerScale, pAsset);
            LogOnce("applied:" + pack->mId + ":" + normalized + ":" + layerFile,
                "Asset pack \"" + pack->mManifest.mName + "\" provides " + normalized +
                " from " + layerFile + " (scale " + std::to_string(layerScale) + ")");
            supplied = true;
            continue;
        }

        int copiedSprites = 0;
        for (const int spriteIndex : content->mSprites) {
            std::vector<sAssetPackSpriteRect> rects;
            if (!mIo.mSpriteRects || !mIo.mSpriteRects(pAsset, spriteIndex, rects) || rects.empty()) {
                LogOnce("sprite:" + pack->mId + ":" + normalized + ":" + std::to_string(spriteIndex),
                    "Asset pack \"" + pack->mManifest.mName + "\" lists sprite " +
                    std::to_string(spriteIndex) + " for " + normalized +
                    " but the sprite table has no such sprite on this sheet; skipping it");
                continue;
            }
            bool copied = false;
            for (const auto& rect : rects)
                copied = AssetPack_CopySpriteRect(*canvas, pDesiredScale, sheet->data(), sheet->size(),
                                                  layerScale, pAsset, rect) || copied;
            if (copied)
                ++copiedSprites;
        }
        if (copiedSprites == 0)
            continue;
        if (content->mPaletteMode == eAssetPackPaletteMode::Pack)
            CopyPaletteTail(*canvas, pDesiredScale, sheet->data(), sheet->size(), layerScale, pAsset);
        LogOnce("applied-partial:" + pack->mId + ":" + normalized + ":" + layerFile,
            "Asset pack \"" + pack->mManifest.mName + "\" provides " +
            std::to_string(copiedSprites) + " sprites of " + normalized +
            " from " + layerFile + " (scale " + std::to_string(layerScale) + ")");
        supplied = true;
    }

    if (!supplied)
        return nullptr;
    if (pOutScale)
        *pOutScale = pDesiredScale;
    return canvas;
}
