/*
 * Open Fodder
 * Copyright (C) 2008-2026 Open Fodder
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// Standalone test harness for the asset-pack core (Source/AssetPack.cpp).
// Builds without SDL or the rest of the engine:
//
//   g++ -std=c++14 -I Source Tools/AssetPackTest.cpp Source/AssetPack.cpp -o /tmp/assetpack-test
//   /tmp/assetpack-test <junarmy.dat> [junarmy_highres_4x.dat] [test-root]
//
// The harness builds synthetic pack folders under the test root using
// the real junarmy.dat (plus corrupted and synthesized variants) and
// exercises manifest parsing, target matching, structural validation,
// variant selection and per-file fallback. Exit code 0 means all cases
// passed.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "AssetPack.hpp"

namespace {

int gChecks = 0;
int gFailures = 0;

void Check(bool pCondition, const char* pName) {
    ++gChecks;
    if (!pCondition) {
        ++gFailures;
        std::printf("FAIL: %s\n", pName);
    }
}

std::string gRoot;
std::vector<std::string> gLog;

std::vector<std::uint8_t> ReadWholeFile(const std::string& pPath) {
    std::ifstream stream(pPath, std::ios::binary);
    if (!stream)
        return {};
    stream.seekg(0, std::ios::end);
    const std::streamoff size = stream.tellg();
    stream.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> data(static_cast<size_t>(size));
    if (size > 0)
        stream.read(reinterpret_cast<char*>(data.data()), size);
    return data;
}

void MakeDirs(const std::string& pPath) {
    std::string current;
    for (size_t i = 0; i < pPath.size(); ++i) {
        current += pPath[i];
        if (pPath[i] == '/' && current.size() > 1)
            mkdir(current.c_str(), 0755);
    }
    mkdir(pPath.c_str(), 0755);
}

void WriteFile(const std::string& pPath, const std::vector<std::uint8_t>& pData) {
    const auto slash = pPath.find_last_of('/');
    if (slash != std::string::npos)
        MakeDirs(pPath.substr(0, slash));
    std::ofstream stream(pPath, std::ios::binary);
    if (!pData.empty())
        stream.write(reinterpret_cast<const char*>(pData.data()), static_cast<std::streamsize>(pData.size()));
}

void WriteText(const std::string& pPath, const std::string& pText) {
    WriteFile(pPath, std::vector<std::uint8_t>(pText.begin(), pText.end()));
}

std::vector<std::string> ListSubdirectories(const std::string& pDir) {
    std::vector<std::string> names;
    DIR* dir = opendir(pDir.c_str());
    if (!dir)
        return names;
    while (const dirent* entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name == "." || name == "..")
            continue;
        struct stat info;
        if (stat((pDir + name).c_str(), &info) == 0 && S_ISDIR(info.st_mode))
            names.push_back(name);
    }
    closedir(dir);
    return names;
}

tSharedBuffer ReadFile(const std::string& pPath) {
    auto data = ReadWholeFile(pPath);
    if (data.empty())
        return nullptr;
    return std::make_shared<std::vector<std::uint8_t>>(std::move(data));
}

bool LogContains(const std::string& pNeedle) {
    for (const auto& line : gLog) {
        if (line.find(pNeedle) != std::string::npos)
            return true;
    }
    return false;
}

cAssetPackManager MakeManager(const std::vector<std::string>& pRoots) {
    cAssetPackManager manager;
    sAssetPackIo io;
    io.mListSubdirectories = ListSubdirectories;
    io.mReadFile = ReadFile;
    io.mLog = [](const std::string& pMessage) { gLog.push_back(pMessage); };
    manager.SetIo(io);
    manager.SetRoots(pRoots);
    return manager;
}

// Fake sprite table for composition tests: three 16x14 army sprites
// side by side at the top of the sheet.
cAssetPackManager MakeManagerWithSprites(const std::vector<std::string>& pRoots) {
    cAssetPackManager manager;
    sAssetPackIo io;
    io.mListSubdirectories = ListSubdirectories;
    io.mReadFile = ReadFile;
    io.mLog = [](const std::string& pMessage) { gLog.push_back(pMessage); };
    io.mSpriteCount = [](eAssetPackAsset pAsset) {
        return pAsset == eAssetPackAsset::ArmySheet ? 3 : -1;
    };
    io.mSpriteRects = [](eAssetPackAsset pAsset, int pSpriteIndex,
                         std::vector<sAssetPackSpriteRect>& pOutRects) {
        if (pAsset != eAssetPackAsset::ArmySheet || pSpriteIndex < 0 || pSpriteIndex > 2)
            return false;
        pOutRects.push_back({ pSpriteIndex * 16, 0, 16, 14 });
        return true;
    };
    manager.SetIo(io);
    manager.SetRoots(pRoots);
    return manager;
}

void FillRect(std::vector<std::uint8_t>& pSheet, int pX, int pY, int pWidth, int pHeight,
              std::uint8_t pByte, int pScale = 1) {
    const int stride = 160 * pScale;
    for (int y = pY * pScale; y < (pY + pHeight) * pScale; ++y)
        for (int x = pX * pScale / 2; x < (pX + pWidth) * pScale / 2; ++x)
            pSheet[static_cast<size_t>(y) * stride + x] = pByte;
}

bool RectEquals(const std::vector<std::uint8_t>& pA, const std::vector<std::uint8_t>& pB,
                int pX, int pY, int pWidth, int pHeight, int pScale = 1) {
    const int stride = 160 * pScale;
    for (int y = pY * pScale; y < (pY + pHeight) * pScale; ++y)
        for (int x = pX * pScale / 2; x < (pX + pWidth) * pScale / 2; ++x) {
            const size_t offset = static_cast<size_t>(y) * stride + x;
            if (pA[offset] != pB[offset])
                return false;
        }
    return true;
}

// A structurally valid scale-S army sheet: S*S pixel areas of filler
// plus the real sheet's tail (palette bytes stay in 6-bit range).
std::vector<std::uint8_t> SynthesizeSheet(const std::vector<std::uint8_t>& pRealSheet, int pScale) {
    const size_t pixelArea = 0xD200;
    const size_t tailSize = pRealSheet.size() - pixelArea;
    std::vector<std::uint8_t> sheet(pixelArea * static_cast<size_t>(pScale) * static_cast<size_t>(pScale) + tailSize, 0x11);
    std::memcpy(sheet.data() + sheet.size() - tailSize, pRealSheet.data() + pixelArea, tailSize);
    return sheet;
}

std::vector<std::uint8_t> SynthesizeCoptSheet() {
    // Pixel area 0xD2A0; palettes at 0xD2A0 (64 colours) and 0xD360 (16).
    std::vector<std::uint8_t> sheet(0xD390, 0x22);
    for (size_t i = 0xD2A0; i < sheet.size(); ++i)
        sheet[i] = 0x20;
    return sheet;
}

std::string ManifestJson(const std::string& pName, const std::string& pTarget, const std::string& pContents) {
    return "{ \"pack_format\": 1, \"name\": \"" + pName + "\", \"version\": \"0.1.0\", "
           "\"description\": \"test pack\", \"target\": " + pTarget + ", \"contents\": " + pContents + " }";
}

const char* kArmyEntry = R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat",
    "variants": [ { "scale": 2, "file": "junarmy_highres_2x.dat" }, { "scale": 4, "file": "junarmy_highres_4x.dat" } ] }])";

void TestManifestParsing() {
    sAssetPackManifest manifest;
    std::string error;

    Check(AssetPack_ParseManifest(ManifestJson("multi", R"({ "releases": ["cf1", "cf2"], "platform": "pc-dos" })", kArmyEntry), manifest, error),
        "valid multi-release manifest parses");
    Check(manifest.mReleases.size() == 2 && manifest.mPlatform == "pc-dos", "multi-release target recorded");
    Check(manifest.mContents.size() == 1 && manifest.mContents[0].mVariants.size() == 2, "variants recorded");
    Check(manifest.mContents[0].mReplaces == "junarmy.dat", "replaces normalized");

    Check(AssetPack_ParseManifest(ManifestJson("single", R"({ "release": "cf1", "platform": "pc-dos" })", "[]"), manifest, error),
        "singular release accepted");
    Check(manifest.mReleases.size() == 1 && manifest.mReleases[0] == "cf1", "singular release normalized to list");

    Check(!AssetPack_ParseManifest("{ not json", manifest, error), "malformed JSON rejected");
    Check(!AssetPack_ParseManifest(R"({ "pack_format": 2, "name": "x", "target": { "release": "cf1", "platform": "pc-dos" }, "contents": [] })", manifest, error),
        "unknown pack_format rejected");
    Check(!AssetPack_ParseManifest(R"({ "name": "x", "target": { "release": "cf1", "platform": "pc-dos" }, "contents": [] })", manifest, error),
        "missing pack_format rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("x", R"({ "release": "cf3", "platform": "pc-dos" })", "[]"), manifest, error),
        "unknown release rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("x", R"({ "release": "cf1", "platform": "pc-dos" })",
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "../evil.dat" }])"), manifest, error),
        "path traversal in file rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("x", R"({ "release": "cf1", "platform": "pc-dos" })",
        R"([{ "kind": "sprite_sheet", "replaces": "sub/junarmy.dat", "file": "junarmy.dat" }])"), manifest, error),
        "path separator in replaces rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("x", R"({ "release": "cf1", "platform": "pc-dos" })",
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "a.dat" },
            { "kind": "sprite_sheet", "replaces": "JUNARMY", "file": "b.dat" }])"), manifest, error),
        "duplicate replaces rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("x", R"({ "release": "cf1", "platform": "pc-dos" })",
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "a.dat", "variants": [{ "scale": 3, "file": "b.dat" }] }])"), manifest, error),
        "variant scale 3 rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("x", R"({ "release": "cf1", "platform": "pc-dos" })",
        R"([{ "kind": "sound", "replaces": "junarmy.dat", "file": "a.dat" }])"), manifest, error),
        "unknown kind rejected");
}

void TestTargetMatching() {
    sAssetPackManifest manifest;
    std::string error;
    AssetPack_ParseManifest(ManifestJson("cf1only", R"({ "release": "cf1", "platform": "pc-dos" })", "[]"), manifest, error);
    Check(AssetPack_TargetMatches(manifest, "cf1", "pc-dos"), "cf1 pack matches cf1 pc-dos");
    Check(!AssetPack_TargetMatches(manifest, "cf2", "pc-dos"), "cf1 pack hidden for cf2");
    Check(!AssetPack_TargetMatches(manifest, "cf1", "amiga"), "pc-dos pack hidden for amiga");
    Check(!AssetPack_TargetMatches(manifest, "", "pc-dos"), "empty release matches nothing");

    AssetPack_ParseManifest(ManifestJson("both", R"({ "releases": ["cf1", "cf2"], "platform": "pc-dos" })", "[]"), manifest, error);
    Check(AssetPack_TargetMatches(manifest, "cf1", "pc-dos"), "multi-release pack matches cf1");
    Check(AssetPack_TargetMatches(manifest, "cf2", "pc-dos"), "multi-release pack matches cf2");
}

void TestSheetValidation(const std::vector<std::uint8_t>& pArmy, const std::vector<std::uint8_t>& pArmy4x) {
    Check(AssetPack_ValidateSheet(pArmy.data(), pArmy.size(), eAssetPackAsset::ArmySheet, 1), "real junarmy.dat valid at scale 1");
    Check(!AssetPack_ValidateSheet(pArmy.data(), pArmy.size(), eAssetPackAsset::ArmySheet, 2), "real junarmy.dat invalid at scale 2");
    Check(AssetPack_ValidateSheet(pArmy4x.data(), pArmy4x.size(), eAssetPackAsset::ArmySheet, 4), "4x sheet valid at scale 4");
    Check(!AssetPack_ValidateSheet(pArmy4x.data(), pArmy4x.size(), eAssetPackAsset::ArmySheet, 1), "4x sheet invalid at scale 1");

    auto corrupted = pArmy;
    corrupted[0xD200] = 0xFF;
    Check(!AssetPack_ValidateSheet(corrupted.data(), corrupted.size(), eAssetPackAsset::ArmySheet, 1), "palette byte > 0x3F rejected");

    Check(!AssetPack_ValidateSheet(pArmy.data(), 1000, eAssetPackAsset::ArmySheet, 1), "truncated sheet rejected");
    Check(!AssetPack_ValidateSheet(pArmy.data(), pArmy.size(), eAssetPackAsset::CoptSheet, 1), "army sheet rejected as copt sheet");

    auto copt = SynthesizeCoptSheet();
    Check(AssetPack_ValidateSheet(copt.data(), copt.size(), eAssetPackAsset::CoptSheet, 1), "synthetic copt sheet valid");
    copt[0xD360] = 0x7F;
    Check(!AssetPack_ValidateSheet(copt.data(), copt.size(), eAssetPackAsset::CoptSheet, 1), "copt palette byte > 0x3F rejected");
}

void TestTileValidation() {
    std::vector<std::uint8_t> base(0xFB80, 0x33);
    std::vector<std::uint8_t> sub(0xF000, 0x44);
    Check(AssetPack_ValidateTileBank(base.data(), base.size(), eAssetPackAsset::BaseTiles), "full base bank valid");
    Check(AssetPack_ValidateTileBank(sub.data(), sub.size(), eAssetPackAsset::SubTiles), "full sub bank valid");
    Check(!AssetPack_ValidateTileBank(base.data(), 0xF000, eAssetPackAsset::BaseTiles), "base bank without palette rejected");
    Check(!AssetPack_ValidateTileBank(sub.data(), 0x8000, eAssetPackAsset::SubTiles), "truncated sub bank rejected");
    Check(!AssetPack_ValidateTileBank(nullptr, 0, eAssetPackAsset::BaseTiles), "empty tile bank rejected");
}

void BuildPacks(const std::vector<std::uint8_t>& pArmy, const std::vector<std::uint8_t>& pArmy4x) {
    const std::string packs = gRoot + "/Packs/";

    // Full pack: army sheet with 2x/4x variants plus both tile banks.
    WriteText(packs + "full/pack.json", ManifestJson("full",
        R"({ "releases": ["cf1", "cf2"], "platform": "pc-dos" })",
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat",
             "variants": [ { "scale": 2, "file": "junarmy_highres_2x.dat" }, { "scale": 4, "file": "junarmy_highres_4x.dat" } ] },
            { "kind": "tile_bank", "replaces": "junbase.dat", "file": "junbase.dat" },
            { "kind": "tile_bank", "replaces": "junsub.dat", "file": "junsub.dat" }])"));
    WriteFile(packs + "full/junarmy.dat", pArmy);
    WriteFile(packs + "full/junarmy_highres_2x.dat", SynthesizeSheet(pArmy, 2));
    WriteFile(packs + "full/junarmy_highres_4x.dat", pArmy4x);
    WriteFile(packs + "full/junbase.dat", std::vector<std::uint8_t>(0xFB80, 0x33));
    WriteFile(packs + "full/junsub.dat", std::vector<std::uint8_t>(0xF000, 0x44));

    // Broken pack: corrupted 4x variant, wrong-size 1x sheet, missing
    // tile file, truncated sub bank.
    auto corrupted4x = pArmy4x;
    corrupted4x[0xD200 * 16] = 0xFF;
    WriteText(packs + "broken/pack.json", ManifestJson("broken",
        R"({ "release": "cf1", "platform": "pc-dos" })",
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat",
             "variants": [ { "scale": 2, "file": "junarmy_highres_2x.dat" }, { "scale": 4, "file": "junarmy_highres_4x.dat" } ] },
            { "kind": "tile_bank", "replaces": "junbase.dat", "file": "junbase.dat" },
            { "kind": "tile_bank", "replaces": "junsub.dat", "file": "junsub.dat" }])"));
    WriteFile(packs + "broken/junarmy.dat", std::vector<std::uint8_t>(1000, 0x55));
    WriteFile(packs + "broken/junarmy_highres_2x.dat", SynthesizeSheet(pArmy, 2));
    WriteFile(packs + "broken/junarmy_highres_4x.dat", corrupted4x);
    WriteFile(packs + "broken/junsub.dat", std::vector<std::uint8_t>(0x8000, 0x44));
    // junbase.dat deliberately absent.

    // Partial pack: only the army sheet, no variants, CF2 only.
    WriteText(packs + "partial/pack.json", ManifestJson("partial",
        R"({ "release": "cf2", "platform": "pc-dos" })",
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat" }])"));
    WriteFile(packs + "partial/junarmy.dat", pArmy);

    // Kind-mismatch pack: army sheet declared as a tile bank.
    WriteText(packs + "wrongkind/pack.json", ManifestJson("wrongkind",
        R"({ "release": "cf1", "platform": "pc-dos" })",
        R"([{ "kind": "tile_bank", "replaces": "junarmy.dat", "file": "junarmy.dat" }])"));
    WriteFile(packs + "wrongkind/junarmy.dat", pArmy);

    // Tiles-only pack for layering tests.
    WriteText(packs + "tilesonly/pack.json", ManifestJson("tilesonly",
        R"({ "release": "cf1", "platform": "pc-dos" })",
        R"([{ "kind": "tile_bank", "replaces": "junbase.dat", "file": "junbase.dat" },
            { "kind": "tile_bank", "replaces": "junsub.dat", "file": "junsub.dat" }])"));
    WriteFile(packs + "tilesonly/junbase.dat", std::vector<std::uint8_t>(0xFB80, 0x66));
    WriteFile(packs + "tilesonly/junsub.dat", std::vector<std::uint8_t>(0xF000, 0x77));

    // Second soldier pack with distinguishable (still valid) sheet
    // bytes, for overlap/priority tests.
    auto armyAlt = pArmy;
    armyAlt[100] = static_cast<std::uint8_t>(armyAlt[100] ^ 0xFF);
    WriteText(packs + "soldier2/pack.json", ManifestJson("soldier2",
        R"({ "release": "cf1", "platform": "pc-dos" })",
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat" }])"));
    WriteFile(packs + "soldier2/junarmy.dat", armyAlt);

    // Invalid manifest and a non-pack folder.
    WriteText(packs + "badmanifest/pack.json", "{ broken json");
    WriteText(packs + "notapack/readme.txt", "hello");
}

void TestDiscoveryAndResolution(const std::vector<std::uint8_t>& pArmy) {
    auto manager = MakeManager({ gRoot + "/" });
    manager.Refresh();

    Check(manager.Packs().size() == 6, "discovery finds 6 valid packs");
    Check(manager.FindPack("badmanifest") == nullptr, "invalid manifest pack ignored");
    Check(manager.FindPack("notapack") == nullptr, "folder without pack.json ignored");
    Check(manager.CompatiblePacks("cf1", "pc-dos").size() == 5, "cf1 compatible list excludes cf2-only pack");
    Check(manager.CompatiblePacks("cf2", "pc-dos").size() == 2, "cf2 compatible list has multi + cf2 packs");

    int scale = 0;
    Check(manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos") == nullptr,
        "no active pack resolves nothing");

    manager.SetActivePacks({ "full" });
    auto buffer = manager.Resolve("junarmy", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", &scale);
    Check(buffer && *buffer == pArmy && scale == 1, "scale 1 returns real 1x sheet (extensionless query)");
    buffer = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 2, "cf1", "pc-dos", &scale);
    Check(buffer && scale == 2 && buffer->size() == 0xD200 * 4 + (pArmy.size() - 0xD200), "scale 2 returns 2x variant");
    buffer = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 4, "cf2", "pc-dos", &scale);
    Check(buffer && scale == 4, "scale 4 returns 4x variant for cf2 (multi-release pack)");
    buffer = manager.Resolve("junbase.dat", eAssetPackAsset::BaseTiles, 1, "cf1", "pc-dos", &scale);
    Check(buffer && buffer->size() == 0xFB80, "base tiles resolve from pack");
    buffer = manager.Resolve("junsub.dat", eAssetPackAsset::SubTiles, 1, "cf1", "pc-dos", &scale);
    Check(buffer && buffer->size() == 0xF000, "sub tiles resolve from pack");
    Check(manager.Resolve("desarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos") == nullptr,
        "unreplaced sheet falls back (partial coverage)");

    manager.SetActivePacks({ "broken" });
    buffer = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 4, "cf1", "pc-dos", &scale);
    Check(buffer && scale == 2, "corrupt 4x variant degrades to valid 2x variant");
    Check(manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos") == nullptr,
        "wrong-size 1x sheet falls back to stock");
    Check(manager.Resolve("junbase.dat", eAssetPackAsset::BaseTiles, 1, "cf1", "pc-dos") == nullptr,
        "missing tile file falls back to stock");
    Check(manager.Resolve("junsub.dat", eAssetPackAsset::SubTiles, 1, "cf1", "pc-dos") == nullptr,
        "truncated sub bank falls back to stock");
    Check(manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 4, "cf2", "pc-dos") == nullptr,
        "cf1-only pack resolves nothing under cf2");

    manager.SetActivePacks({ "partial" });
    buffer = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 4, "cf2", "pc-dos", &scale);
    Check(buffer && scale == 1, "1x-only pack serves 1x sheet at scale 4 (block-scale fallback)");
    Check(manager.Resolve("junbase.dat", eAssetPackAsset::BaseTiles, 1, "cf2", "pc-dos") == nullptr,
        "partial pack leaves tiles to stock");

    manager.SetActivePacks({ "wrongkind" });
    Check(manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos") == nullptr,
        "kind mismatch falls back to stock");

    manager.SetActivePacks({ "does-not-exist" });
    Check(manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos") == nullptr,
        "unknown active pack falls back to stock");

    // Log-once: repeated resolves of the same rejection log once.
    gLog.clear();
    manager.SetActivePacks({ "broken" });
    manager.Resolve("junbase.dat", eAssetPackAsset::BaseTiles, 1, "cf1", "pc-dos");
    manager.Resolve("junbase.dat", eAssetPackAsset::BaseTiles, 1, "cf1", "pc-dos");
    int missingLogs = 0;
    for (const auto& line : gLog) {
        if (line.find("junbase.dat") != std::string::npos)
            ++missingLogs;
    }
    Check(missingLogs == 1, "fallback reason logged once");
}

void TestLayering(const std::vector<std::uint8_t>& pArmy) {
    auto manager = MakeManager({ gRoot + "/" });
    manager.Refresh();
    int scale = 0;

    // Compose: soldier pack supplies the sheet, tile pack the banks,
    // everything else stays stock.
    manager.SetActivePacks({ "soldier2", "tilesonly" });
    auto buffer = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", &scale);
    Check(buffer && buffer->size() == pArmy.size() && (*buffer)[100] != pArmy[100],
        "layered stack: sheet comes from soldier pack");
    buffer = manager.Resolve("junbase.dat", eAssetPackAsset::BaseTiles, 1, "cf1", "pc-dos", &scale);
    Check(buffer && (*buffer)[0] == 0x66, "layered stack: base tiles come from tile pack");
    buffer = manager.Resolve("junsub.dat", eAssetPackAsset::SubTiles, 1, "cf1", "pc-dos", &scale);
    Check(buffer && (*buffer)[0] == 0x77, "layered stack: sub tiles come from tile pack");
    Check(manager.Resolve("juncopt.dat", eAssetPackAsset::CoptSheet, 1, "cf1", "pc-dos") == nullptr,
        "layered stack: unreplaced copt sheet stays stock");

    // Overlap: higher priority wins; reversing the stack flips it.
    manager.SetActivePacks({ "soldier2", "full" });
    buffer = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", &scale);
    Check(buffer && (*buffer)[100] != pArmy[100], "overlap: first pack in stack wins");
    manager.SetActivePacks({ "full", "soldier2" });
    buffer = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", &scale);
    Check(buffer && *buffer == pArmy, "overlap: reversed stack flips the winner");

    // Shadowed entries are noted in the log.
    gLog.clear();
    manager.SetActivePacks({ "full", "soldier2" });
    manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos");
    bool shadowLogged = false;
    for (const auto& line : gLog) {
        if (line.find("higher-priority") != std::string::npos)
            shadowLogged = true;
    }
    Check(shadowLogged, "shadowed lower-pack entry logged");

    // Invalid file in the top pack falls through to the lower pack.
    manager.SetActivePacks({ "broken", "full" });
    buffer = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", &scale);
    Check(buffer && *buffer == pArmy, "invalid top-pack sheet falls through to lower pack");
    buffer = manager.Resolve("junbase.dat", eAssetPackAsset::BaseTiles, 1, "cf1", "pc-dos", &scale);
    Check(buffer && (*buffer)[0] == 0x33, "missing top-pack tile file falls through to lower pack");

    // Invalid in every pack falls to base assets.
    manager.SetActivePacks({ "broken", "wrongkind" });
    Check(manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos") == nullptr,
        "invalid in all packs falls back to stock");

    // Empty stack is stock; unknown names are skipped, not errors.
    manager.SetActivePacks({});
    Check(manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos") == nullptr,
        "empty stack resolves nothing");
    manager.SetActivePacks({ "no-such-pack", "full" });
    buffer = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", &scale);
    Check(buffer && *buffer == pArmy, "unknown pack name skipped, valid pack still resolves");
}

// A palette colour list of pCount entries; entry 0 is pFirst, the
// rest are a grey ramp so packs are distinguishable by colour 0.
std::string PaletteListJson(int pCount, const char* pFirst) {
    std::string json = "[";
    for (int i = 0; i < pCount; ++i) {
        if (i > 0)
            json += ", ";
        if (i == 0) {
            json += "\"";
            json += pFirst;
            json += "\"";
        } else {
            char colour[32];
            std::snprintf(colour, sizeof(colour), "\"#%02X%02X%02X\"", i * 4, i * 4, i * 4);
            json += colour;
        }
    }
    json += "]";
    return json;
}

std::string PaletteEntryJson(const std::string& pPalettes, bool pWithFile) {
    return "[{ \"kind\": \"sprite_sheet\", \"replaces\": \"junarmy.dat\"" +
        std::string(pWithFile ? ", \"file\": \"junarmy.dat\"" : "") +
        ", \"palettes\": " + pPalettes + " }]";
}

void TestPaletteParsing() {
    sAssetPackManifest manifest;
    std::string error;
    const std::string target = R"({ "releases": ["cf1", "cf2"], "platform": "pc-dos" })";

    Check(AssetPack_ParseManifest(ManifestJson("pal", target,
        PaletteEntryJson("{ \"160\": " + PaletteListJson(16, "#FF8040") + " }", true)), manifest, error),
        "army bank 160 palette parses");
    Check(manifest.mContents.size() == 1 && manifest.mContents[0].mPalettes.count(160) == 1 &&
        manifest.mContents[0].mPalettes.at(160).size() == 16, "palette bank recorded with 16 colours");
    const auto& first = manifest.mContents[0].mPalettes.at(160)[0];
    Check(first.mRed == 63 && first.mGreen == 32 && first.mBlue == 16,
        "hex colour converted to 6-bit (#FF8040 -> 63,32,16)");

    Check(AssetPack_ParseManifest(ManifestJson("pal", target,
        PaletteEntryJson("{ \"176\": " + PaletteListJson(64, "#0000FF") + " }", true)), manifest, error),
        "copt bank 176 palette (64 colours) parses");
    Check(AssetPack_ParseManifest(ManifestJson("pal", target,
        PaletteEntryJson("{ \"144\": " + PaletteListJson(16, "#00FF00") + " }", false)), manifest, error),
        "palette-only entry (no file) parses");
    Check(manifest.mContents[0].mFile.empty(), "palette-only entry has no file");

    Check(!AssetPack_ParseManifest(ManifestJson("pal", target,
        PaletteEntryJson("{ \"160\": " + PaletteListJson(15, "#FF0000") + " }", true)), manifest, error),
        "wrong colour count rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("pal", target,
        PaletteEntryJson("{ \"176\": " + PaletteListJson(16, "#FF0000") + " }", true)), manifest, error),
        "64-colour bank with 16 colours rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("pal", target,
        PaletteEntryJson("{ \"160\": " + PaletteListJson(16, "#GGGGGG") + " }", true)), manifest, error),
        "non-hex colour rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("pal", target,
        PaletteEntryJson("{ \"160\": " + PaletteListJson(16, "FF0000") + " }", true)), manifest, error),
        "colour without # rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("pal", target,
        PaletteEntryJson("{ \"200\": " + PaletteListJson(16, "#FF0000") + " }", true)), manifest, error),
        "unknown palette bank rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("pal", target,
        PaletteEntryJson("{ \"abc\": " + PaletteListJson(16, "#FF0000") + " }", true)), manifest, error),
        "non-numeric palette bank key rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("pal", target,
        "[{ \"kind\": \"sprite_sheet\", \"replaces\": \"junarmy.dat\" }]"), manifest, error),
        "entry with neither file nor palettes rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("pal", target,
        "[{ \"kind\": \"tile_bank\", \"replaces\": \"junbase.dat\", \"file\": \"junbase.dat\", \"palettes\": { \"160\": " +
        PaletteListJson(16, "#FF0000") + " } }]"), manifest, error),
        "palettes on a tile_bank entry rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("pal", target,
        "[{ \"kind\": \"sprite_sheet\", \"replaces\": \"junarmy.dat\", \"variants\": [ { \"scale\": 2, \"file\": \"junarmy_highres_2x.dat\" } ], \"palettes\": { \"160\": " +
        PaletteListJson(16, "#FF0000") + " } }]"), manifest, error),
        "variants on a palette-only entry rejected");

    Check(AssetPack_PaletteBankColourCount(eAssetPackAsset::ArmySheet, 160) == 16, "army bank 160 has 16 colours");
    Check(AssetPack_PaletteBankColourCount(eAssetPackAsset::CoptSheet, 144) == 16, "copt bank 144 has 16 colours");
    Check(AssetPack_PaletteBankColourCount(eAssetPackAsset::CoptSheet, 176) == 64, "copt bank 176 has 64 colours");
    Check(AssetPack_PaletteBankColourCount(eAssetPackAsset::ArmySheet, 176) == 0, "bank 176 is not an army bank");
    Check(AssetPack_PaletteBankColourCount(eAssetPackAsset::BaseTiles, 160) == 0, "tile banks have no palette banks");
}

void TestPaletteResolution(const std::vector<std::uint8_t>& pArmy) {
    const std::string root = gRoot + "-palette";
    const std::string packs = root + "/Packs/";
    const std::string target = R"({ "releases": ["cf1", "cf2"], "platform": "pc-dos" })";

    // Top pack: palette-only, army bank 160 (red first) + copt 176.
    WriteText(packs + "paltop/pack.json", ManifestJson("paltop", target,
        "[{ \"kind\": \"sprite_sheet\", \"replaces\": \"junarmy.dat\", \"palettes\": { \"160\": " +
        PaletteListJson(16, "#FF0000") + " } },"
        " { \"kind\": \"sprite_sheet\", \"replaces\": \"juncopt.dat\", \"palettes\": { \"176\": " +
        PaletteListJson(64, "#0000FF") + " } }]"));
    // Low pack: sheet file + army bank 160 (green first) + copt 144.
    WriteText(packs + "pallow/pack.json", ManifestJson("pallow", target,
        "[{ \"kind\": \"sprite_sheet\", \"replaces\": \"junarmy.dat\", \"file\": \"junarmy.dat\", \"palettes\": { \"160\": " +
        PaletteListJson(16, "#00FF00") + " } },"
        " { \"kind\": \"sprite_sheet\", \"replaces\": \"juncopt.dat\", \"palettes\": { \"144\": " +
        PaletteListJson(16, "#FFFF00") + " } }]"));
    WriteFile(packs + "pallow/junarmy.dat", pArmy);
    // Sheet-only pack: no palettes anywhere.
    WriteText(packs + "sheetonly/pack.json", ManifestJson("sheetonly", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat" }])"));
    WriteFile(packs + "sheetonly/junarmy.dat", pArmy);

    auto manager = MakeManager({ root + "/" });
    manager.Refresh();
    Check(manager.Packs().size() == 3, "palette test packs discovered");

    sAssetPackPaletteColor colours[64];
    size_t count = 0;

    manager.SetActivePacks({ "paltop", "pallow" });
    Check(manager.ResolvePalette("junarmy.dat", eAssetPackAsset::ArmySheet, 160, "cf1", "pc-dos", colours, count) &&
        count == 16 && colours[0].mRed == 63 && colours[0].mGreen == 0,
        "stack priority: top pack supplies army bank 160");
    Check(manager.ResolvePalette("juncopt.dat", eAssetPackAsset::CoptSheet, 176, "cf1", "pc-dos", colours, count) &&
        count == 64 && colours[0].mBlue == 63,
        "bank independence: copt bank 176 from top pack");
    Check(manager.ResolvePalette("juncopt.dat", eAssetPackAsset::CoptSheet, 144, "cf1", "pc-dos", colours, count) &&
        count == 16 && colours[0].mRed == 63 && colours[0].mGreen == 63,
        "bank independence: copt bank 144 falls through to low pack");

    manager.SetActivePacks({ "pallow", "paltop" });
    Check(manager.ResolvePalette("junarmy.dat", eAssetPackAsset::ArmySheet, 160, "cf1", "pc-dos", colours, count) &&
        colours[0].mGreen == 63 && colours[0].mRed == 0,
        "reversed stack flips palette winner");

    // Palette-only pack recolors without supplying sheet bytes.
    manager.SetActivePacks({ "paltop" });
    Check(manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos") == nullptr,
        "palette-only pack supplies no sheet");
    Check(manager.ResolvePalette("junarmy.dat", eAssetPackAsset::ArmySheet, 160, "cf2", "pc-dos", colours, count),
        "palette-only pack still supplies palette (cf2)");

    // File+palette pack supplies both.
    manager.SetActivePacks({ "pallow" });
    int scale = 0;
    auto buffer = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", &scale);
    Check(buffer && *buffer == pArmy, "file+palette pack supplies sheet");
    Check(manager.ResolvePalette("junarmy.dat", eAssetPackAsset::ArmySheet, 160, "cf1", "pc-dos", colours, count) &&
        colours[0].mGreen == 63, "file+palette pack supplies palette");

    // Palette independence: sheet from one pack, palette from another.
    manager.SetActivePacks({ "sheetonly", "paltop" });
    buffer = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", &scale);
    Check(buffer && *buffer == pArmy, "sheet resolves from sheet pack above palette pack");
    Check(manager.ResolvePalette("junarmy.dat", eAssetPackAsset::ArmySheet, 160, "cf1", "pc-dos", colours, count) &&
        colours[0].mRed == 63, "palette resolves independently from palette pack");

    // No palette anywhere: stock palette stands.
    manager.SetActivePacks({ "sheetonly" });
    Check(!manager.ResolvePalette("junarmy.dat", eAssetPackAsset::ArmySheet, 160, "cf1", "pc-dos", colours, count),
        "pack without palettes resolves no palette");
    manager.SetActivePacks({});
    Check(!manager.ResolvePalette("junarmy.dat", eAssetPackAsset::ArmySheet, 160, "cf1", "pc-dos", colours, count),
        "empty stack resolves no palette");
    manager.SetActivePacks({ "paltop" });
    Check(!manager.ResolvePalette("junarmy.dat", eAssetPackAsset::ArmySheet, 176, "cf1", "pc-dos", colours, count),
        "bank not belonging to the sheet resolves nothing");
    Check(!manager.ResolvePalette("junarmy.dat", eAssetPackAsset::ArmySheet, 160, "cf1", "amiga", colours, count),
        "palette resolution respects target platform");

    // Supply is logged once per selection.
    gLog.clear();
    manager.SetActivePacks({ "paltop" });
    manager.ResolvePalette("junarmy.dat", eAssetPackAsset::ArmySheet, 160, "cf1", "pc-dos", colours, count);
    manager.ResolvePalette("junarmy.dat", eAssetPackAsset::ArmySheet, 160, "cf1", "pc-dos", colours, count);
    int paletteLogs = 0;
    for (const auto& line : gLog) {
        if (line.find("palette bank 160") != std::string::npos)
            ++paletteLogs;
    }
    Check(paletteLogs == 1, "palette supply logged once");
}

void TestPerReleaseEntries(const std::vector<std::uint8_t>& pArmy) {
    sAssetPackManifest manifest;
    std::string error;
    const std::string target = R"({ "releases": ["cf1", "cf2"], "platform": "pc-dos" })";
    const std::string targetCf1 = R"({ "releases": ["cf1"], "platform": "pc-dos" })";

    Check(AssetPack_ParseManifest(ManifestJson("shared", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy_cf1.dat", "releases": ["cf1"] },)"
        R"( { "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy_cf2.dat", "releases": ["cf2"] }])"),
        manifest, error), "disjoint per-release entries parse");
    Check(manifest.mContents.size() == 2 && manifest.mContents[0].mReleases.size() == 1 &&
        manifest.mContents[0].mReleases[0] == "cf1", "per-release entry records its release");
    Check(!AssetPack_ParseManifest(ManifestJson("shared", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "a.dat", "releases": ["cf1", "cf2"] },)"
        R"( { "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "b.dat", "releases": ["cf2"] }])"),
        manifest, error), "overlapping per-release entries rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("shared", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "a.dat" },)"
        R"( { "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "b.dat", "releases": ["cf2"] }])"),
        manifest, error), "unscoped entry overlapping a per-release entry rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("shared", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "a.dat", "releases": ["cf3"] }])"),
        manifest, error), "unknown content release rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("shared", targetCf1,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "a.dat", "releases": ["cf2"] }])"),
        manifest, error), "content release outside pack target rejected");
    Check(AssetPack_ParseManifest(ManifestJson("shared", target,
        "[{ \"kind\": \"sprite_sheet\", \"replaces\": \"junarmy.dat\", \"palettes\": { \"160\": " +
        PaletteListJson(16, "#FF0000") + " }, \"release_palettes\": { \"cf2\": { \"160\": " +
        PaletteListJson(16, "#0000FF") + " } } }]"), manifest, error),
        "release_palettes parse");
    Check(manifest.mContents[0].mReleasePalettes.count("cf2") == 1, "release palette override recorded");
    Check(!AssetPack_ParseManifest(ManifestJson("shared", target,
        "[{ \"kind\": \"sprite_sheet\", \"replaces\": \"junarmy.dat\", \"release_palettes\": { \"cf3\": { \"160\": " +
        PaletteListJson(16, "#0000FF") + " } } }]"), manifest, error),
        "release_palettes with unknown release rejected");

    // Resolution: one pack, different sheet per release; CF2 sheet is
    // distinguishable by a flipped pixel byte (still structurally valid).
    const std::string root = gRoot + "-shared";
    const std::string packs = root + "/Packs/";
    std::vector<std::uint8_t> armyCf2 = pArmy;
    armyCf2[0] ^= 0x11;
    WriteText(packs + "shared/pack.json", ManifestJson("shared", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy_cf1.dat", "releases": ["cf1"] },)"
        R"( { "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy_cf2.dat", "releases": ["cf2"],)"
        " \"palettes\": { \"160\": " + PaletteListJson(16, "#FF0000") + " },"
        " \"release_palettes\": { \"cf2\": { \"160\": " + PaletteListJson(16, "#0000FF") + " } } },"
        R"( { "kind": "sprite_sheet", "replaces": "desarmy.dat", "file": "desarmy.dat", "releases": ["cf1"] }])"));
    WriteFile(packs + "shared/junarmy_cf1.dat", pArmy);
    WriteFile(packs + "shared/junarmy_cf2.dat", armyCf2);
    WriteFile(packs + "shared/desarmy.dat", pArmy);

    auto manager = MakeManager({ root + "/" });
    manager.Refresh();
    manager.SetActivePacks({ "shared" });
    const auto cf1Sheet = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos");
    Check(cf1Sheet && (*cf1Sheet)[0] == pArmy[0], "cf1 resolves the cf1 entry sheet");
    const auto cf2Sheet = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf2", "pc-dos");
    Check(cf2Sheet && (*cf2Sheet)[0] == armyCf2[0], "cf2 resolves the cf2 entry sheet");
    Check(!manager.Resolve("desarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf2", "pc-dos"),
        "cf1-only entry falls through under cf2");
    Check(LogContains("only for another release"), "release mismatch is logged once, not silent");

    sAssetPackPaletteColor colours[64];
    size_t count = 0;
    Check(manager.ResolvePalette("junarmy.dat", eAssetPackAsset::ArmySheet, 160, "cf2", "pc-dos", colours, count) &&
        colours[0].mBlue == 63 && colours[0].mRed == 0,
        "cf2 palette override wins under cf2");
    Check(!manager.ResolvePalette("junarmy.dat", eAssetPackAsset::ArmySheet, 160, "cf1", "pc-dos", colours, count),
        "cf2-scoped entry supplies no palette under cf1");
}

void TestPartialParsing() {
    sAssetPackManifest manifest;
    std::string error;
    const std::string target = R"({ "releases": ["cf1", "cf2"], "platform": "pc-dos" })";

    Check(AssetPack_ParseManifest(ManifestJson("part", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat", "sprites": [0, 2] }])"),
        manifest, error), "partial entry parses");
    Check(manifest.mContents[0].IsPartial() && manifest.mContents[0].mSprites.size() == 2,
        "partial entry records sprites");
    Check(manifest.mContents[0].mPaletteMode == eAssetPackPaletteMode::Base,
        "partial entry defaults to base palette");
    Check(AssetPack_ParseManifest(ManifestJson("part", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat" }])"),
        manifest, error) && manifest.mContents[0].mPaletteMode == eAssetPackPaletteMode::Pack,
        "whole-sheet entry defaults to pack palette");
    Check(AssetPack_ParseManifest(ManifestJson("part", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat", "sprites": [1], "palette": "pack" }])"),
        manifest, error) && manifest.mContents[0].mPaletteMode == eAssetPackPaletteMode::Pack,
        "explicit pack palette on partial entry");
    Check(!AssetPack_ParseManifest(ManifestJson("part", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat", "sprites": [] }])"),
        manifest, error), "empty sprites rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("part", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat", "sprites": [1, 1] }])"),
        manifest, error), "duplicate sprite index rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("part", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat", "sprites": [-1] }])"),
        manifest, error), "negative sprite index rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("part", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat", "sprites": ["0"] }])"),
        manifest, error), "non-integer sprite index rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("part", target,
        R"([{ "kind": "tile_bank", "replaces": "junbase.dat", "file": "junbase.dat", "sprites": [0] }])"),
        manifest, error), "sprites on tile_bank rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("part", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "sprites": [0] }])"),
        manifest, error), "sprites without file rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("part", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat", "palette": "stock" }])"),
        manifest, error), "unknown palette mode rejected");
    Check(!AssetPack_ParseManifest(ManifestJson("part", target,
        R"([{ "kind": "tile_bank", "replaces": "junbase.dat", "file": "junbase.dat", "palette": "base" }])"),
        manifest, error), "palette mode on tile_bank rejected");
}

void TestPartialComposition(const std::vector<std::uint8_t>& pArmy) {
    const std::string root = gRoot + "-partial";
    const std::string packs = root + "/Packs/";
    const std::string target = R"({ "releases": ["cf1", "cf2"], "platform": "pc-dos" })";
    const size_t pixelArea = 0xD200;

    auto base = std::make_shared<std::vector<std::uint8_t>>(pArmy);

    // Pack sheet: distinct fills per sprite rect, distinct tail.
    auto packSheet = pArmy;
    FillRect(packSheet, 0, 0, 16, 14, 0x55);
    FillRect(packSheet, 16, 0, 16, 14, 0x66);
    FillRect(packSheet, 32, 0, 16, 14, 0x77);
    packSheet[pixelArea] = 0x2A;

    WriteText(packs + "partial0/pack.json", ManifestJson("partial0", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat", "sprites": [0] }])"));
    WriteFile(packs + "partial0/junarmy.dat", packSheet);
    WriteText(packs + "partial0pack/pack.json", ManifestJson("partial0pack", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat", "sprites": [0], "palette": "pack" }])"));
    WriteFile(packs + "partial0pack/junarmy.dat", packSheet);
    WriteText(packs + "partial1/pack.json", ManifestJson("partial1", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat", "sprites": [1] }])"));
    auto packSheet1 = pArmy;
    FillRect(packSheet1, 16, 0, 16, 14, 0x99);
    WriteFile(packs + "partial1/junarmy.dat", packSheet1);

    // Whole-sheet pack: every pixel byte 0x33, own tail.
    auto wholeSheet = pArmy;
    std::fill(wholeSheet.begin(), wholeSheet.begin() + pixelArea, 0x33);
    wholeSheet[pixelArea] = 0x11;
    WriteText(packs + "whole/pack.json", ManifestJson("whole", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat" }])"));
    WriteFile(packs + "whole/junarmy.dat", wholeSheet);

    // Per-release partial: CF2 only.
    WriteText(packs + "cf2partial/pack.json", ManifestJson("cf2partial", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat", "sprites": [2], "releases": ["cf2"] }])"));
    WriteFile(packs + "cf2partial/junarmy.dat", packSheet);

    // Partial pack whose sheet file is missing.
    WriteText(packs + "ghost/pack.json", ManifestJson("ghost", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat", "sprites": [0] }])"));

    // Out-of-range sprite index (fake table has 3 sprites).
    WriteText(packs + "outofrange/pack.json", ManifestJson("outofrange", target,
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat", "sprites": [7] }])"));
    WriteFile(packs + "outofrange/junarmy.dat", packSheet);

    auto manager = MakeManagerWithSprites({ root + "/" });
    gLog.clear();
    manager.Refresh();
    Check(manager.FindPack("outofrange") == nullptr, "out-of-range sprite index rejects the pack");
    Check(LogContains("outside the sprite table"), "out-of-range rejection is logged");
    Check(manager.Packs().size() == 6, "valid partial packs discovered");

    int scale = 0;
    manager.SetActivePacks({ "partial0" });
    auto composed = manager.ResolveComposed("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", base, &scale);
    Check(composed && composed->size() == pArmy.size() && scale == 1, "partial composition returns a sheet");
    Check(composed && RectEquals(*composed, packSheet, 0, 0, 16, 14), "listed sprite copied from pack");
    Check(composed && RectEquals(*composed, pArmy, 16, 0, 16, 14), "unlisted sprite 1 stays stock");
    Check(composed && RectEquals(*composed, pArmy, 32, 0, 16, 14), "unlisted sprite 2 stays stock");
    Check(composed && (*composed)[pixelArea] == pArmy[pixelArea], "base palette mode keeps stock tail");
    Check(LogContains("provides 1 sprites of junarmy.dat"), "partial supply is logged");

    manager.SetActivePacks({ "partial0pack" });
    composed = manager.ResolveComposed("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", base);
    Check(composed && (*composed)[pixelArea] == 0x2A, "pack palette mode takes pack tail");

    // Partial over whole-sheet: whole supplies the base, partial wins its sprite.
    manager.SetActivePacks({ "partial1", "whole" });
    composed = manager.ResolveComposed("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", base);
    Check(composed && RectEquals(*composed, packSheet1, 16, 0, 16, 14), "partial over whole: listed sprite from partial");
    Check(composed && RectEquals(*composed, wholeSheet, 0, 0, 16, 14), "partial over whole: rest from whole-sheet pack");
    Check(composed && (*composed)[pixelArea] == 0x11, "partial over whole: whole pack tail stands (base mode)");

    // Whole-sheet over partial resets everything below it.
    manager.SetActivePacks({ "whole", "partial1" });
    composed = manager.ResolveComposed("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", base);
    Check(composed && RectEquals(*composed, wholeSheet, 16, 0, 16, 14), "whole over partial resets listed sprite");

    // Two partials compose per-sprite by priority.
    manager.SetActivePacks({ "partial1", "partial0" });
    composed = manager.ResolveComposed("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", base);
    Check(composed && RectEquals(*composed, packSheet, 0, 0, 16, 14), "two partials: sprite 0 from lower pack");
    Check(composed && RectEquals(*composed, packSheet1, 16, 0, 16, 14), "two partials: sprite 1 from higher pack");

    // Missing sheet in the top pack falls through to the lower layer.
    manager.SetActivePacks({ "ghost", "partial0" });
    composed = manager.ResolveComposed("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", base);
    Check(composed && RectEquals(*composed, packSheet, 0, 0, 16, 14), "missing top sheet falls through to lower partial");

    // Per-release partial entry.
    manager.SetActivePacks({ "cf2partial" });
    Check(!manager.ResolveComposed("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", base),
        "cf2-only partial supplies nothing under cf1");
    composed = manager.ResolveComposed("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf2", "pc-dos", base);
    Check(composed && RectEquals(*composed, packSheet, 32, 0, 16, 14), "cf2-only partial composes under cf2");

    // Whole-sheet composition matches plain Resolve byte-for-byte.
    manager.SetActivePacks({ "whole" });
    const auto resolved = manager.Resolve("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos");
    composed = manager.ResolveComposed("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", base);
    Check(resolved && composed && *resolved == *composed, "whole-sheet composition equals Resolve");

    // No packs active / invalid base: nullptr, stock untouched.
    manager.SetActivePacks({});
    Check(!manager.ResolveComposed("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", base),
        "no active packs compose to nullptr");
    manager.SetActivePacks({ "partial0" });
    auto badBase = std::make_shared<std::vector<std::uint8_t>>(100, 0x00);
    Check(!manager.ResolveComposed("junarmy.dat", eAssetPackAsset::ArmySheet, 1, "cf1", "pc-dos", badBase),
        "invalid base sheet composes to nullptr");

    // Scale 2: 1x partial block-replicates over the upscaled stock canvas.
    composed = manager.ResolveComposed("junarmy.dat", eAssetPackAsset::ArmySheet, 2, "cf1", "pc-dos", base, &scale);
    Check(composed && composed->size() == pixelArea * 4 + (pArmy.size() - pixelArea) && scale == 2,
        "scale-2 composition size and scale");
    Check(composed && RectEquals(*composed, packSheet, 0, 0, 16, 14, 2) == false,
        "scale-2 rect differs from 1x layout (sanity)");
    // Sprite 0 at 2x: every 2x2 block equals the pack's 1x byte 0x55.
    bool blocksOk = composed != nullptr;
    if (composed) {
        for (int y = 0; y < 28 && blocksOk; ++y)
            for (int x = 0; x < 16 && blocksOk; ++x)
                blocksOk = (*composed)[static_cast<size_t>(y) * 320 + x] == 0x55;
    }
    Check(blocksOk, "scale-2 partial rect block-replicated from 1x pack sheet");
    // Unlisted sprite 1 at 2x equals the block-upscaled stock rect.
    bool stockOk = composed != nullptr;
    if (composed) {
        for (int y = 0; y < 28 && stockOk; ++y)
            for (int x = 0; x < 16 && stockOk; ++x) {
                const std::uint8_t srcByte = pArmy[static_cast<size_t>(y / 2) * 160 + 8 + x / 2];
                const std::uint8_t nibble = (x % 2 == 0) ? (srcByte >> 4) : (srcByte & 0x0F);
                stockOk = (*composed)[static_cast<size_t>(y) * 320 + 16 + x] ==
                    static_cast<std::uint8_t>((nibble << 4) | nibble);
            }
    }
    Check(stockOk, "scale-2 unlisted sprite is upscaled stock");

    // Direct rect copy: odd x offset exercises nibble alignment.
    auto dst = pArmy;
    auto src = pArmy;
    FillRect(src, 2, 0, 16, 14, 0xAB);
    Check(AssetPack_CopySpriteRect(dst, 1, src.data(), src.size(), 1, eAssetPackAsset::ArmySheet, { 3, 0, 14, 14 }),
        "odd-x rect copy reports success");
    Check(dst[0] == pArmy[0] && dst[1] == static_cast<std::uint8_t>((pArmy[1] & 0xF0) | 0x0B) &&
        dst[8] == static_cast<std::uint8_t>(0xA0 | (pArmy[8] & 0x0F)),
        "odd-x rect copy writes nibbles at the right offset");
    Check(!AssetPack_CopySpriteRect(dst, 1, src.data(), src.size(), 1, eAssetPackAsset::ArmySheet, { 400, 0, 16, 14 }),
        "fully out-of-sheet rect copies nothing");
}

void TestStackListRoundTrip() {
    const auto stack = AssetPack_ParseStackList("junarmy-4x, desert-tiles,,junarmy-4x, ice-tiles ");
    Check(stack.size() == 3 && stack[0] == "junarmy-4x" && stack[1] == "desert-tiles" && stack[2] == "ice-tiles",
        "stack list parses with order, trims, dedupes");
    Check(AssetPack_JoinStackList(stack) == "junarmy-4x,desert-tiles,ice-tiles",
        "stack list joins in priority order");
    Check(AssetPack_ParseStackList("").empty(), "empty stack list parses empty");
    Check(AssetPack_JoinStackList({}).empty(), "empty stack joins empty");
    const auto roundTrip = AssetPack_ParseStackList(AssetPack_JoinStackList(stack));
    Check(roundTrip == stack, "stack list round-trips");
}

void TestMultiRootPriority(const std::vector<std::uint8_t>& pArmy) {
    const std::string root2 = gRoot + "-root2";
    WriteText(root2 + "/Packs/full/pack.json", ManifestJson("full-shadowed",
        R"({ "release": "cf1", "platform": "pc-dos" })",
        R"([{ "kind": "sprite_sheet", "replaces": "junarmy.dat", "file": "junarmy.dat" }])"));
    WriteFile(root2 + "/Packs/full/junarmy.dat", pArmy);

    auto manager = MakeManager({ gRoot + "/", root2 + "/" });
    manager.Refresh();
    const sAssetPack* pack = manager.FindPack("full");
    Check(pack && pack->mManifest.mName == "full", "earlier root wins duplicate pack folder");
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc < 2) {
        std::printf("usage: AssetPackTest <junarmy.dat> [junarmy_highres_4x.dat] [test-root]\n");
        return 2;
    }

    const auto army = ReadWholeFile(argv[1]);
    if (army.empty()) {
        std::printf("cannot read %s\n", argv[1]);
        return 2;
    }
    std::vector<std::uint8_t> army4x;
    if (argc > 2)
        army4x = ReadWholeFile(argv[2]);
    if (army4x.empty())
        army4x = SynthesizeSheet(army, 4);

    gRoot = argc > 3 ? argv[3] : "/tmp/openfodder-assetpack-test";
    if (gRoot.find("assetpack") == std::string::npos) {
        std::printf("refusing to use test root without 'assetpack' in the path: %s\n", gRoot.c_str());
        return 2;
    }
    const std::string cleanup = "rm -rf '" + gRoot + "' '" + gRoot + "-root2' '" + gRoot + "-palette'";
    if (std::system(cleanup.c_str()) != 0) {
        std::printf("cleanup failed\n");
        return 2;
    }
    MakeDirs(gRoot + "/Packs");

    TestManifestParsing();
    TestTargetMatching();
    TestSheetValidation(army, army4x);
    TestTileValidation();
    BuildPacks(army, army4x);
    TestDiscoveryAndResolution(army);
    TestLayering(army);
    TestPaletteParsing();
    TestPaletteResolution(army);
    TestPerReleaseEntries(army);
    TestPartialParsing();
    TestPartialComposition(army);
    TestStackListRoundTrip();
    TestMultiRootPriority(army);

    std::printf("%d checks, %d failures\n", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
