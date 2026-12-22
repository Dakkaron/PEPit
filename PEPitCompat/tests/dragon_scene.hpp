/*
 * PEPitCompat — dragon game frame-0 scene builder (shared test fixture).
 *
 * Faithful init.lua state: dragon (7 textured meshes on pivots) + ground
 * plane + camera/lights + the game's 320x145 viewport. Used by the overdraw
 * measurement (Phase 0 gate) and the strip-stream parity test (Phase 3 gate).
 * Models/textures come from SDCardContent/games/dragon (not committed).
 */

#ifndef DRAGON_SCENE_HPP
#define DRAGON_SCENE_HPP

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "Arduino.h"
#include "engine3d.hpp"
#include "test_helpers.h"

namespace dragon_scene {

using pepit_test::makeSdRoot;
using pepit_test::writeSdFile;

inline std::string readRepoFile(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    REQUIRE(f.is_open());
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

inline std::filesystem::path gameRoot() {
    std::filesystem::path root = std::filesystem::path(__FILE__).parent_path()
                                 .parent_path().parent_path() / "SDCardContent" / "games" / "dragon";
    if (!std::filesystem::exists(root / "models" / "dragon_body.obj")) {
        FAIL("dragon game fixtures live in SDCardContent, which is not committed");
    }
    return root;
}

inline void seedSd(const char* rootName) {
    std::filesystem::path root = makeSdRoot(rootName);
    std::filesystem::path g = gameRoot();
    for (const char* name : {"dragon_body.obj", "dragon_tail.obj", "dragon_head.obj",
                             "dragon_arm.obj", "dragon_leg.obj", "dragon_wing_l.obj",
                             "dragon_wing_r.obj", "torch.obj", "chest_closed.obj",
                             "chest_open.obj", "gold_pile.obj", "rubble_a.obj",
                             "rubble_b.obj", "rubble_c.obj", "rubble_d.obj"})
        writeSdFile(root, std::string("models/") + name, readRepoFile(g / "models" / name));
    for (const char* name : {"skin.bmp", "wood.bmp", "ground.bmp", "ground_normal.bmp"})
        writeSdFile(root, std::string("gfx/") + name, readRepoFile(g / "gfx" / name));
}

// init.lua frame-0 scene; withProps adds torches/chests/gold/rubble around
// the dragon (upper-bound gameplay frame; exact placement is seeded-random).
inline void buildDragonScene(bool withProps) {
    resetWorld3D();

    int16_t texSkin = loadTexture3D(String("/gfx/skin.bmp"));
    int16_t texWood = loadTexture3D(String("/gfx/wood.bmp"));
    int16_t texGround = loadTexture3D(String("/gfx/ground.bmp"));
    int16_t texGroundNormal = loadTexture3D(String("/gfx/ground_normal.bmp"));
    REQUIRE(texSkin >= 0);
    REQUIRE(texGround >= 0);

    const float S = 0.47f;  // DRAGON_SCALE from init.lua
    int16_t bodyMesh = loadMesh3D(String("/models/dragon_body.obj"));
    int16_t tailMesh = loadMesh3D(String("/models/dragon_tail.obj"));
    int16_t headMesh = loadMesh3D(String("/models/dragon_head.obj"));
    int16_t armMesh = loadMesh3D(String("/models/dragon_arm.obj"));
    int16_t legMesh = loadMesh3D(String("/models/dragon_leg.obj"));
    int16_t wingLMesh = loadMesh3D(String("/models/dragon_wing_l.obj"));
    int16_t wingRMesh = loadMesh3D(String("/models/dragon_wing_r.obj"));
    REQUIRE(bodyMesh >= 0); REQUIRE(tailMesh >= 0); REQUIRE(headMesh >= 0);
    REQUIRE(armMesh >= 0); REQUIRE(legMesh >= 0); REQUIRE(wingLMesh >= 0); REQUIRE(wingRMesh >= 0);

    setMeshTexture3D(bodyMesh, texSkin);
    setMeshTexture3D(tailMesh, texSkin);
    setMeshTexture3D(headMesh, texSkin);
    setMeshTexture3D(armMesh, texSkin);
    setMeshTexture3D(legMesh, texSkin);
    setMeshTexture3D(wingLMesh, texSkin);
    setMeshTexture3D(wingRMesh, texSkin);
    setMeshEmissive3D(bodyMesh, 34, 38, 46);
    setMeshEmissive3D(tailMesh, 34, 38, 46);
    setMeshEmissive3D(headMesh, 38, 42, 50);
    setMeshEmissive3D(armMesh, 34, 38, 46);
    setMeshEmissive3D(legMesh, 34, 38, 46);
    setMeshEmissive3D(wingLMesh, 165, 115, 72);
    setMeshEmissive3D(wingRMesh, 165, 115, 72);

    int16_t rootEnt = createPivot3D();
    REQUIRE(rootEnt >= 0);

    // init.lua pattern: pivot positioned + linked to parent, entity at pivot
    // origin linked to the pivot, entity tint set.
    auto part = [&](int16_t mesh, int16_t parent, float x, float y, float z,
                    uint8_t r, uint8_t g, uint8_t b) {
        int16_t piv = createPivot3D();
        REQUIRE(piv >= 0);
        positionEntity3D(piv, x, y, z);
        REQUIRE(linkEntity3D(piv, parent));
        int16_t ent = createEntity3D(mesh);
        REQUIRE(ent >= 0);
        positionEntity3D(ent, 0, 0, 0);
        REQUIRE(linkEntity3D(ent, piv));
        entityColor3D(ent, r, g, b);
    };

    int16_t bodyEnt = createEntity3D(bodyMesh);
    REQUIRE(bodyEnt >= 0);
    positionEntity3D(bodyEnt, 0, 0, 0);
    REQUIRE(linkEntity3D(bodyEnt, rootEnt));
    entityColor3D(bodyEnt, 215, 220, 235);

    part(tailMesh, rootEnt, 0, 16 * S, -24 * S, 222, 228, 240);
    part(legMesh, rootEnt, -17 * S, 27 * S, -6 * S, 228, 234, 246);
    part(legMesh, rootEnt, 17 * S, 27 * S, -6 * S, 228, 234, 246);
    part(armMesh, rootEnt, -19 * S, 30 * S, 14 * S, 232, 238, 250);
    part(armMesh, rootEnt, 19 * S, 30 * S, 14 * S, 232, 238, 250);
    part(wingLMesh, rootEnt, -19 * S, 30 * S, 14 * S, 224, 230, 242);
    part(wingRMesh, rootEnt, 19 * S, 30 * S, 14 * S, 224, 230, 242);
    int16_t neckPiv = createPivot3D();
    REQUIRE(neckPiv >= 0);
    positionEntity3D(neckPiv, 0, 34 * S, 26 * S);
    REQUIRE(linkEntity3D(neckPiv, rootEnt));
    rotateEntity3D(neckPiv, -6 + 18 * 0.30f, 0, 0);  // IDLE_LEVEL = 0.30
    int16_t headEnt = createEntity3D(headMesh);
    REQUIRE(headEnt >= 0);
    positionEntity3D(headEnt, 0, 0, 0);
    REQUIRE(linkEntity3D(headEnt, neckPiv));
    entityColor3D(headEnt, 238, 242, 252);

    positionEntity3D(rootEnt, 0, 0, 0);  // px = pz = 0, bob = 0 at phase 0
    rotateEntity3D(rootEnt, 0, 180, 0);  // yaw = 180, bank = 0

    int16_t ground = createPlane3D(texGround, -1, true, 400);
    REQUIRE(ground >= 0);
    scaleEntity3D(ground, 64, 1, 64);  // GROUND_SNAP
    if (texGroundNormal >= 0) setPlaneNormalTexture3D(ground, texGroundNormal);
    positionEntity3D(ground, 0, 0, 0);  // snapGrid cell (0, 0)

    if (withProps) {
        // Upper-bound gameplay frame: props scattered around the dragon's view
        // cell (view center lands near z=+20 from the init camera).
        int16_t torchMesh = loadMesh3D(String("/models/torch.obj"));
        int16_t chestMesh = loadMesh3D(String("/models/chest_closed.obj"));
        int16_t goldMesh = loadMesh3D(String("/models/gold_pile.obj"));
        REQUIRE(torchMesh >= 0); REQUIRE(chestMesh >= 0); REQUIRE(goldMesh >= 0);
        setMeshTexture3D(torchMesh, texWood);
        setMeshTexture3D(chestMesh, texWood);
        setMeshEmissive3D(goldMesh, 235, 185, 70);
        for (auto p : {std::make_pair(-24.0f, -10.0f), std::make_pair(24.0f, -10.0f),
                       std::make_pair(-30.0f, 30.0f), std::make_pair(30.0f, 30.0f)}) {
            int16_t t = createEntity3D(torchMesh);
            REQUIRE(t >= 0);
            positionEntity3D(t, p.first, 0, p.second);
            entityColor3D(t, 215, 190, 160);
        }
        for (auto p : {std::make_pair(-10.0f, 26.0f), std::make_pair(12.0f, 28.0f)}) {
            int16_t c = createEntity3D(chestMesh);
            REQUIRE(c >= 0);
            positionEntity3D(c, p.first, 0, p.second);
            scaleEntity3D(c, 1, 0.8f, 1);  // CHEST_SY-ish squash
        }
        int16_t gold = createEntity3D(goldMesh);
        REQUIRE(gold >= 0);
        positionEntity3D(gold, 0, 0, 34);
        scaleEntity3D(gold, 1, 0.8f, 1);
        for (auto p : {std::make_pair(-36.0f, 8.0f), std::make_pair(38.0f, 14.0f),
                       std::make_pair(-16.0f, 44.0f), std::make_pair(20.0f, 46.0f)}) {
            int16_t r = createEntity3D(loadMesh3D(String("/models/rubble_a.obj")));
            REQUIRE(r >= 0);
            positionEntity3D(r, p.first, 0, p.second);
        }
    }

    setWorld3DViewport3D(0, 30, 320, 145);  // VP_X/Y/W/H
    int16_t cam = createCamera3D();
    REQUIRE(cam >= 0);
    cameraZoom3D(cam, 1.0f);
    cameraRange3D(cam, 20, 780);
    positionCamera3D(cam, 0, 115, -150);  // CAM_H, pz - CAM_BACK
    rotateCamera3D(cam, -34, 0, 0);       // CAM_PITCH
    ambientLight3D(12, 14, 22);           // AMBIENT_BASE_*
    int16_t flame = createLight3D(235, 125, 45, 0, 20 * S, 10 * S, 102, LIGHT3D_TYPE_POINT);
    REQUIRE(flame >= 0);
    REQUIRE(linkEntity3D(flame, headEnt));
}

}  // namespace dragon_scene

#endif  // DRAGON_SCENE_HPP
