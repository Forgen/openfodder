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
    const std::string cleanup = "rm -rf '" + gRoot + "' '" + gRoot + "-root2'";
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
    TestStackListRoundTrip();
    TestMultiRootPriority(army);

    std::printf("%d checks, %d failures\n", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
