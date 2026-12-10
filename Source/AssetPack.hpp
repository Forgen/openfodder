/*
 * Open Fodder
 * Copyright (C) 2008-2026 Open Fodder
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "SharedBuffer.hpp"

// Selectable asset packs (OpenFodder/openfodder#138).
//
// A pack is a folder under <data root>/Packs/ containing a pack.json
// manifest plus replacement asset files (sprite sheets and terrain tile
// banks). Packs layer: the active selection is an ordered stack, and
// each asset resolves through the stack in priority order (first pack
// with a present, structurally valid file wins), falling back to the
// base asset per-file when no pack supplies it. Partial packs compose
// (one pack's tiles with another's sprites), and a broken pack degrades
// to the next pack or stock art instead of breaking the game.
//
// This module is deliberately engine-light: it depends only on the
// standard library, SharedBuffer and the vendored JSON parser, and all
// file access and logging go through sAssetPackIo. That keeps it usable
// from the editor build and testable standalone (Tools/AssetPackTest.cpp).
// The manifest is JSON for now (nlohmann/json is already vendored);
// parsing is isolated in AssetPack_ParseManifest so an INI manifest
// variant could be added later without touching resolution. Whether the
// manifest stays JSON is an open question with the maintainer on #138.

struct sAssetPackVariant {
    int         mScale = 1;     // 2 or 4
    std::string mFile;          // plain filename inside the pack folder
};

// One palette colour in 6-bit VGA range (0-63 per channel), matching
// the values stored in sheet tails. Manifest colours are written as
// 8-bit "#RRGGBB" hex and converted with >>2 at parse time.
struct sAssetPackPaletteColor {
    std::uint8_t mRed = 0;
    std::uint8_t mGreen = 0;
    std::uint8_t mBlue = 0;
};

// Which sheet tail (palette bytes) a composed sheet keeps. Pixels
// are 4-bit indices into a bank stored in the tail, shared by every
// sprite in the sheet, so a partial pack cannot bring its own
// colours without re-tinting fall-through sprites: Base keeps the
// tail already in the composed sheet (pack art renders through the
// stock bank), Pack takes the pack sheet's tail.
enum class eAssetPackPaletteMode {
    Base,
    Pack
};

struct sAssetPackContent {
    std::string mKind;          // "sprite_sheet" or "tile_bank"
    std::string mReplaces;      // base asset filename, normalized (lowercase, .dat)
    std::string mFile;          // 1x replacement file in the pack folder (empty = palette-only entry)
    std::vector<sAssetPackVariant> mVariants;
    // Sprite indices this entry provides (partial entry). Empty =
    // whole-sheet entry, the original behaviour. A partial entry
    // copies only these sprites' rects over the sheet composed so
    // far; every other sprite falls through to lower packs / stock.
    std::vector<int> mSprites;
    // Resolved at parse time: "palette": "base"|"pack" when declared,
    // else Base for partial entries and Pack for whole-sheet entries.
    eAssetPackPaletteMode mPaletteMode = eAssetPackPaletteMode::Pack;

    bool IsPartial() const { return !mSprites.empty(); }
    // Releases this entry applies to ("cf1"/"cf2"); empty = every
    // release the pack targets. Two entries may share a "replaces"
    // target when their release sets are disjoint, so one pack folder
    // can carry per-release sheets (CF1 and CF2 share sheet geometry
    // and sprite tables but not art or palettes).
    std::vector<std::string> mReleases;
    // Exact palettes by bank start index (e.g. 160 for the army sheet),
    // sprite_sheet entries only. A palette-only entry (no mFile)
    // recolors whatever sheet resolution supplies for mReplaces.
    std::map<int, std::vector<sAssetPackPaletteColor>> mPalettes;
    // Per-release palette overrides, keyed by release then bank start;
    // an override wins over mPalettes for that release.
    std::map<std::string, std::map<int, std::vector<sAssetPackPaletteColor>>> mReleasePalettes;
};

struct sAssetPackManifest {
    int         mPackFormat = 0;
    std::string mName;
    std::string mVersion;
    std::string mDescription;
    std::vector<std::string> mReleases;     // "cf1" and/or "cf2"
    std::string mPlatform;                  // e.g. "pc-dos"
    std::vector<sAssetPackContent> mContents;
};

struct sAssetPack {
    std::string mId;            // folder name; the selection identity
    std::string mFolder;        // full path to the pack folder, trailing '/'
    sAssetPackManifest mManifest;
};

// The assets the PC map loader can take from a pack. The kind decides
// which structural validation a replacement file must pass.
enum class eAssetPackAsset {
    ArmySheet,
    CoptSheet,
    BaseTiles,
    SubTiles
};

// One sprite frame rectangle in 1x sheet pixels. The core does not
// own the sprite tables; the engine supplies rects through
// sAssetPackIo::mSpriteRects.
struct sAssetPackSpriteRect {
    int mX = 0;
    int mY = 0;
    int mWidth = 0;
    int mHeight = 0;
};

struct sAssetPackIo {
    // Bare subdirectory names of pDir (not full paths); empty if none.
    std::function<std::vector<std::string>(const std::string& pDir)> mListSubdirectories;
    // File contents; nullptr or empty buffer when unreadable.
    std::function<tSharedBuffer(const std::string& pPath)> mReadFile;
    std::function<void(const std::string& pMessage)> mLog;
    // Sprite count of the engine's table for a sheet asset, or -1
    // when the table is not available yet (packs are scanned before
    // a version/graphics exist; the range check is then deferred to
    // composition time).
    std::function<int(eAssetPackAsset pAsset)> mSpriteCount;
    // Frame rects of one sprite on one sheet asset. Returns false
    // when the sprite index is out of range or the sprite has no
    // frames on that sheet (the PC table mixes army and copt
    // sprites in one index space).
    std::function<bool(eAssetPackAsset pAsset, int pSpriteIndex,
                       std::vector<sAssetPackSpriteRect>& pOutRects)> mSpriteRects;
};

// Parse and validate a pack.json manifest. Malformed manifests are
// rejected wholly (returns false with a reason in pError); a pack with a
// bad manifest is ignored, never partially applied.
bool AssetPack_ParseManifest(const std::string& pJsonText, sAssetPackManifest& pOut, std::string& pError);

// True when the pack targets the given release ("cf1"/"cf2") and platform
// ("pc-dos"). An empty release or platform matches nothing.
bool AssetPack_TargetMatches(const sAssetPackManifest& pManifest, const std::string& pRelease, const std::string& pPlatform);

// Structural validation for PC sprite sheets, mirroring the sheet format:
// a scale-S sheet is pixelArea*S*S bytes of packed pixels plus a tail
// smaller than one 1x pixel area, with 6-bit palette bytes (<= 0x3F) at
// the tail offsets shifted by pixelArea*(S*S-1). pAsset selects the army
// or helicopter sheet layout; pScale must be 1, 2 or 4.
bool AssetPack_ValidateSheet(const std::uint8_t* pData, size_t pSize, eAssetPackAsset pAsset, int pScale, std::string* pReason = nullptr);

// Structural validation for PC terrain tile banks. The base bank must
// cover the tile area plus the terrain palette the loader reads at
// 0xFA00; the sub bank must cover the full tile area.
bool AssetPack_ValidateTileBank(const std::uint8_t* pData, size_t pSize, eAssetPackAsset pAsset, std::string* pReason = nullptr);

// Colour count of a palette bank the engine loads for a PC sheet:
// army bank 160 -> 16; copt banks 144 -> 16 and 176 -> 64. Returns 0
// when the bank is not one the sheet uses (manifests declaring such a
// bank for any sheet are rejected; resolution also checks per-asset).
int AssetPack_PaletteBankColourCount(eAssetPackAsset pAsset, int pBankStart);

// Copy one sprite rect (1x pixels) from a packed 4bpp sheet into a
// composed sheet buffer, nibble by nibble. Source and destination
// scales are 1, 2 or 4 with destination >= source; lower-scale
// source pixels are block-replicated. Rects partly outside either
// sheet are clipped; a rect with no overlap copies nothing and
// returns false. Row stride is 160*scale bytes on both PC sheets.
bool AssetPack_CopySpriteRect(std::vector<std::uint8_t>& pDst, int pDstScale,
                              const std::uint8_t* pSrc, size_t pSrcSize, int pSrcScale,
                              eAssetPackAsset pAsset, const sAssetPackSpriteRect& pRect);

// Lowercase asset-name normalization used for replaces matching: trims
// padding, drops any directory part, and appends ".dat" when the name
// has no extension (engine sheet names are extensionless stems).
std::string AssetPack_NormalizeAssetName(const std::string& pName);

// The active stack persists as a comma-separated list of pack folder
// names in priority order (INI [engine] assetpacks, --asset-pack).
// Parsing trims whitespace, drops empty entries and duplicates (first
// occurrence wins); unknown names are kept here and skipped at
// resolution time with a one-time log.
std::vector<std::string> AssetPack_ParseStackList(const std::string& pList);
std::string AssetPack_JoinStackList(const std::vector<std::string>& pStack);

class cAssetPackManager {
public:
    void SetIo(sAssetPackIo pIo);
    // Data roots in priority order; packs are scanned under <root>Packs/.
    // Earlier roots win when two contain the same pack folder.
    void SetRoots(std::vector<std::string> pRoots);

    // Rescan the Packs folders. Called lazily on first use; the engine
    // calls it again when the pack picker opens so newly added packs
    // appear without a restart.
    void Refresh();

    const std::vector<sAssetPack>& Packs() const { return mPacks; }
    std::vector<const sAssetPack*> CompatiblePacks(const std::string& pRelease, const std::string& pPlatform) const;
    const sAssetPack* FindPack(const std::string& pId) const;

    // The active stack in priority order (first = highest priority).
    void SetActivePacks(std::vector<std::string> pIds);
    const std::vector<std::string>& ActivePacks() const { return mActivePackIds; }

    // Resolve a base asset through the active stack. Packs are tried in
    // priority order; the first pack with a present, structurally valid
    // file for the target wins, and pOutScale receives its scale.
    // Within a pack, at desired scale S the candidate order is the
    // variant with the largest scale <= S (exact match first), then
    // smaller variants, then the 1x file. Missing or invalid files fall
    // through to the next pack; when no pack supplies the asset the
    // result is nullptr and the caller uses the base asset. A pack that
    // does not target pRelease/pPlatform supplies nothing.
    tSharedBuffer Resolve(const std::string& pReplaces, eAssetPackAsset pAsset, int pDesiredScale,
                          const std::string& pRelease, const std::string& pPlatform, int* pOutScale = nullptr);

    // Compose a sprite sheet from the stock sheet plus the active
    // stack. Layers apply lowest-priority first over a canvas built
    // from pBaseSheet (the 1x stock sheet) at pDesiredScale:
    // a whole-sheet entry replaces the canvas pixels, a partial
    // entry copies only its listed sprites' rects, and each entry's
    // palette mode decides whether its sheet tail replaces the
    // canvas tail. Each layer contributes its best variant at or
    // below pDesiredScale, block-replicated up to the canvas scale.
    // A layer whose sheet is missing or invalid is skipped (logged
    // once) and composition continues. Returns nullptr when no pack
    // supplies anything, so the caller uses the stock sheet
    // untouched; pOutScale receives pDesiredScale on success.
    tSharedBuffer ResolveComposed(const std::string& pReplaces, eAssetPackAsset pAsset, int pDesiredScale,
                                  const std::string& pRelease, const std::string& pPlatform,
                                  const tSharedBuffer& pBaseSheet, int* pOutScale = nullptr);

    // Resolve an exact palette for one bank of a sheet target.
    // Palette resolution is independent of sheet resolution: the
    // highest-priority active pack whose sprite_sheet entry for
    // pReplaces declares pBankStart supplies the colours, whether the
    // sheet itself came from that pack, another pack, or stock. This
    // is what makes palette-only packs (recolor packs with no sheet
    // file) work. On success pOut receives pOutCount 6-bit colours
    // (bank size per AssetPack_PaletteBankColourCount) and the supply
    // is logged once per selection. POC semantics: per-sprite
    // composition, when it lands, would refine which pack's palette
    // applies per sprite; bank-level priority is the simple rule here.
    bool ResolvePalette(const std::string& pReplaces, eAssetPackAsset pAsset, int pBankStart,
                        const std::string& pRelease, const std::string& pPlatform,
                        sAssetPackPaletteColor* pOut, size_t& pOutCount);

    // One diagnostic line per map load when packs are active: what
    // the stack supplied for this map, or that it supplied nothing
    // (usually a terrain or release the active packs do not cover).
    // Without it, a pack that simply does not cover the current
    // terrain looks identical to a broken pack: stock art, no log.
    void LogMapSummary(const std::vector<std::string>& pSupplied, const std::string& pArmySheet);

private:
    void EnsureRefreshed();
    // Range-check partial entries' sprite indices against the
    // engine's sprite table when the table is available. A manifest
    // naming a sprite the table does not have is rejected wholly,
    // like other malformed manifests.
    bool ValidateSpriteIndices(const sAssetPackManifest& pManifest, std::string& pError);
    void LogOnce(const std::string& pKey, const std::string& pMessage);
    // Debug note when packs below the winning one also carry an entry
    // for the same target (shadowed by priority order).
    void NoteShadowedEntries(size_t pWinnerIndex, const std::string& pNormalizedReplaces,
                             const std::string& pRelease, const std::string& pPlatform);

    tSharedBuffer ResolveFromPack(const sAssetPack& pPack, const std::string& pNormalizedReplaces,
                                  eAssetPackAsset pAsset, int pDesiredScale,
                                  const std::string& pRelease, int* pOutScale);
    // The entry of pPack applying to pNormalizedReplaces under
    // pRelease, or nullptr (logging once when the pack lists the
    // target only for another release).
    const sAssetPackContent* FindEntry(const sAssetPack& pPack, const std::string& pNormalizedReplaces,
                                       const std::string& pRelease);
    // Load an entry's best sheet variant at or below pDesiredScale,
    // validating it; missing/invalid candidates log once and fall
    // through to the next candidate. nullptr when none loads.
    tSharedBuffer LoadEntrySheet(const sAssetPack& pPack, const sAssetPackContent& pContent,
                                 const std::string& pNormalizedReplaces, eAssetPackAsset pAsset,
                                 int pDesiredScale, int* pOutScale, std::string* pOutFile);

    sAssetPackIo mIo;
    std::vector<std::string> mRoots;
    std::vector<sAssetPack> mPacks;
    std::vector<std::string> mActivePackIds;
    std::set<std::string> mLoggedKeys;
    bool mRefreshed = false;
};
