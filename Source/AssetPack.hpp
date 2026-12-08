/*
 * Open Fodder
 * Copyright (C) 2008-2026 Open Fodder
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "SharedBuffer.hpp"

// Selectable asset packs (OpenFodder/openfodder#138).
//
// A pack is a folder under <data root>/Packs/ containing a pack.json
// manifest plus replacement asset files (sprite sheets and terrain tile
// banks). The engine resolves each asset pack-first and falls back to the
// base asset per-file when a replacement is missing or fails structural
// validation, so a broken or partial pack degrades to stock art instead
// of breaking the game.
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

struct sAssetPackContent {
    std::string mKind;          // "sprite_sheet" or "tile_bank"
    std::string mReplaces;      // base asset filename, normalized (lowercase, .dat)
    std::string mFile;          // 1x replacement file in the pack folder
    std::vector<sAssetPackVariant> mVariants;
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

struct sAssetPackIo {
    // Bare subdirectory names of pDir (not full paths); empty if none.
    std::function<std::vector<std::string>(const std::string& pDir)> mListSubdirectories;
    // File contents; nullptr or empty buffer when unreadable.
    std::function<tSharedBuffer(const std::string& pPath)> mReadFile;
    std::function<void(const std::string& pMessage)> mLog;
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

// Lowercase asset-name normalization used for replaces matching: trims
// padding, drops any directory part, and appends ".dat" when the name
// has no extension (engine sheet names are extensionless stems).
std::string AssetPack_NormalizeAssetName(const std::string& pName);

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

    // Single active pack for now; the ordered id list underneath leaves
    // room for stacked packs later without changing callers.
    void SetActivePack(const std::string& pId);
    std::string ActivePack() const { return mActivePackIds.empty() ? std::string() : mActivePackIds.front(); }

    // Resolve a base asset through the active pack(s). Returns a
    // validated replacement buffer, or nullptr to fall back to the base
    // asset. At desired scale S the candidate order is the variant with
    // the largest scale <= S (exact match first), then smaller variants,
    // then the 1x file; the first candidate that exists and validates
    // wins, and pOutScale receives its scale. A pack that does not
    // target pRelease/pPlatform resolves nothing.
    tSharedBuffer Resolve(const std::string& pReplaces, eAssetPackAsset pAsset, int pDesiredScale,
                          const std::string& pRelease, const std::string& pPlatform, int* pOutScale = nullptr);

private:
    void EnsureRefreshed();
    void LogOnce(const std::string& pKey, const std::string& pMessage);
    tSharedBuffer ResolveFromPack(const sAssetPack& pPack, const std::string& pNormalizedReplaces,
                                  eAssetPackAsset pAsset, int pDesiredScale, int* pOutScale);

    sAssetPackIo mIo;
    std::vector<std::string> mRoots;
    std::vector<sAssetPack> mPacks;
    std::vector<std::string> mActivePackIds;
    std::set<std::string> mLoggedKeys;
    bool mRefreshed = false;
};
